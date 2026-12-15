#include "Session.hpp"
#include "Collector/LiveFeed.hpp"
#include "StorageEngine/Archive.hpp"
#include "SDK/TitanInstrumentation.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <map>
#include <new>
#include <utility>
#include <unordered_map>

namespace titan::dashboard {
namespace {

using Counts = std::array<std::uint64_t, track_count>;
using Clock = std::chrono::steady_clock;
constexpr std::int64_t bucket_limit = 2048;

std::int64_t half_index(std::int64_t value) noexcept {
    return value / 2 - (value < 0 && value % 2 != 0 ? 1 : 0);
}

class Accumulator {
public:
    void append(const Event& event, const TraceStats& trace) {
        const auto track = static_cast<std::size_t>(track_for(event.kind));
        ++total_;
        ++counts_[track];
        if (rows_.size() == retained_events) {
            rows_.pop_front();
        }
        Row row{total_, event, correlation_.consume(event)};
        driver_profiler_.consume(event, row.observation, correlation_.kernel_images(), trace);
        monitor(event, trace);
        constexpr std::size_t displayed_name_bytes = 768;
        constexpr std::size_t displayed_frames = 256;
        if (row.event.name.size() > displayed_name_bytes) {
            std::size_t length = displayed_name_bytes;
            while (length && (static_cast<unsigned char>(row.event.name[length]) & 0xC0) == 0x80) {
                --length;
            }
            row.event.name = row.event.name.substr(0, length);
            row.detail_truncated = true;
        }
        if (row.event.frames.size() > displayed_frames) {
            row.event.frames = std::vector<std::uint64_t>(row.event.frames.begin(),
                                                          row.event.frames.begin() + displayed_frames);
            row.detail_truncated = true;
        }
        rows_.push_back(std::move(row));

        if (!std::isfinite(event.seconds) || std::abs(event.seconds) > 1e12) {
            return;
        }
        first_ = buckets_.empty() ? event.seconds : std::min(first_, event.seconds);
        last_ = buckets_.empty() ? event.seconds : std::max(last_, event.seconds);
        retain_network(event);
        if (event.has_value && (event.kind == Kind::disk_read || event.kind == Kind::disk_write) &&
            event.seconds >= last_ - 61.) {
            auto& counters = disks_[static_cast<std::int64_t>(std::floor(event.seconds))];
            counters[event.kind == Kind::disk_read ? 0 : 1] += static_cast<double>(event.value);
            disks_.erase(disks_.begin(), disks_.lower_bound(static_cast<std::int64_t>(std::floor(last_)) - 60));
            const auto pid = correlation_.process_for_thread(event.tid, event.raw);
            if (pid != unknown_id) {
                if (process_disks_.size() == 8192) {
                    process_disk_trimmed_ = std::max(process_disk_trimmed_, process_disks_.front().seconds);
                    process_disks_.pop_front();
                }
                process_disks_.push_back({event.seconds, event.raw, pid, event.value, event.kind == Kind::disk_write});
            }
        }
        auto index = static_cast<std::int64_t>(std::floor(event.seconds / width_));
        while (!buckets_.empty() &&
               std::max(index, buckets_.rbegin()->first) - std::min(index, buckets_.begin()->first)
                   >= bucket_limit) {
            std::map<std::int64_t, Counts> merged;
            for (const auto& [key, values] : buckets_) {
                auto& destination = merged[half_index(key)];
                for (std::size_t i = 0; i < values.size(); ++i) {
                    destination[i] += values[i];
                }
            }
            buckets_ = std::move(merged);
            index = half_index(index);
            width_ *= 2.0;
        }
        ++buckets_[index][track];
    }

    void finish() { driver_profiler_.finish(correlation_.kernel_images()); }

    std::shared_ptr<Snapshot> snapshot(const TraceStats& trace) const {
        auto result = std::make_shared<Snapshot>();
        result->total = total_;
        result->evicted = total_ - rows_.size();
        result->scheduling_gaps = correlation_.gaps();
        result->counts = counts_;
        result->first = first_;
        result->last = last_;
        result->bucket_width = width_;
        result->network.assign(network_.begin(), network_.end());
        result->process_disks.assign(process_disks_.begin(), process_disks_.end());
        result->process_disk_retained_from = std::max(first_, process_disk_trimmed_);
        result->network_retained_from = std::max(first_, network_trimmed_);
        const auto disk_end = static_cast<std::int64_t>(std::floor(last_));
        const auto disk_start = std::max(disk_end - 60, static_cast<std::int64_t>(std::ceil(first_)));
        for (auto second = disk_start; second < disk_end; ++second) {
            const auto stats = disks_.find(second);
            result->disks.push_back({second + .5, stats == disks_.end() ? 0. : stats->second[0],
                stats == disks_.end() ? 0. : stats->second[1]});
        }
        result->driver_profile = driver_profiler_.report(trace);
        result->monitoring = monitoring_;
        result->rows.assign(rows_.begin(), rows_.end());
        std::sort(result->rows.begin(), result->rows.end(), [](const Row& a, const Row& b) {
            const auto time_a = std::isfinite(a.event.seconds) ? a.event.seconds : 0.0;
            const auto time_b = std::isfinite(b.event.seconds) ? b.event.seconds : 0.0;
            return time_a == time_b ? a.id < b.id : time_a < time_b;
        });
        result->buckets.reserve(buckets_.size());
        for (const auto& [key, counts] : buckets_) {
            result->buckets.push_back(Bucket{(static_cast<double>(key) + 0.5) * width_, counts});
        }
        return result;
    }

private:
    struct Counter {
        std::optional<std::pair<double, std::uint64_t>> previous;
        std::optional<double> add(double time, std::uint64_t value) {
            std::optional<double> rate;
            if (previous && time > previous->first && value >= previous->second)
                rate = (value - previous->second) / (time - previous->first);
            previous = std::pair{time, value};
            return rate;
        }
    };

    void monitor(const Event& event, const TraceStats& trace) {
        if (event.kind != Kind::custom || !event.has_value || event.provider != instrumentation::provider ||
            trace.service_pid == unknown_id || event.pid != trace.service_pid) return;
        if (event.name == "Collector working set") monitoring_.service_working_set = event.value;
        else if (event.name == "Collector private bytes") monitoring_.service_private_bytes = event.value;
        else if (event.name == "Collector delivered events")
            monitoring_.events_per_second = delivery_.add(event.seconds, event.value);
        else if (event.name == "Collector kernel cumulative 100ns") service_kernel_ = event.value;
        else if (event.name == "Collector user cumulative 100ns" && service_kernel_ &&
                 trace.logical_processors && event.value <= UINT64_MAX - *service_kernel_) {
            if (auto rate = service_cpu_.add(event.seconds, *service_kernel_ + event.value))
                monitoring_.service_cpu_pct = *rate / (100'000. * trace.logical_processors);
            else monitoring_.service_cpu_pct.reset();
            service_kernel_.reset();
        } else if (event.name == "Monitor lifecycle buffer bytes") monitoring_.driver_buffer_bytes = event.value;
        else if (event.name == "Monitor driver initialization ticks") monitoring_.driver_initialization_ticks = event.value;
        else if (event.name == "Driver full drops") monitoring_.driver_full_drops = event.value;
        else if (event.name == "Driver contention drops") monitoring_.driver_busy_drops = event.value;
        else if (event.name == "Driver cumulative batch bytes")
            monitoring_.driver_bytes_per_second = driver_bytes_.add(event.seconds, event.value);
    }

    void retain_network(const Event& event) {
        while (!network_.empty() && network_.front().seconds < last_ - 60.) {
            network_trimmed_ = std::max(network_trimmed_, network_.front().seconds);
            network_.pop_front();
        }
        if (event.kind == Kind::loss) {
            names_.clear();
        } else if (event.kind == Kind::process_start && event.pid != unknown_id) {
            if (names_.size() == 65536 && !names_.contains(event.pid)) names_.clear();
            if (!event.rundown || !names_.contains(event.pid))
                names_[event.pid] = {event.raw, event.name.substr(0, 512)};
        } else if (event.kind == Kind::process_end) {
            const auto prior = names_.find(event.pid);
            if (prior != names_.end() && event.raw >= prior->second.first) names_.erase(prior);
        } else if (event.kind == Kind::network && event.has_value &&
                   (event.opcode == 10 || event.opcode == 11 || event.opcode == 26 || event.opcode == 27)) {
            if (network_.size() >= 8192) {
                network_trimmed_ = std::max(network_trimmed_, network_.front().seconds);
                network_.pop_front();
            }
            auto process = names_.find(event.pid);
            if (process != names_.end() && process->second.first > event.raw) process = names_.end();
            // Transport events describe the local socket, so a loopback peer is
            // visible here while physical interface counters never see it.
            const auto is_loopback = [](std::string_view endpoints) {
                return endpoints.find("127.") != std::string_view::npos ||
                    endpoints.find("::1") != std::string_view::npos;
            };
            network_.push_back(NetworkPoint{event.seconds, event.raw, event.pid,
                process == names_.end() ? 0 : process->second.first, event.value,
                event.opcode == 11 || event.opcode == 27, is_loopback(event.name),
                process == names_.end() ? std::string{} : process->second.second, event.name});
        }
    }

    std::deque<Row> rows_;
    MonitoringHealth monitoring_;
    std::optional<std::uint64_t> service_kernel_;
    Counter service_cpu_, delivery_, driver_bytes_;
    DriverProfiler driver_profiler_;
    std::deque<NetworkPoint> network_;
    std::deque<ProcessDiskPoint> process_disks_;
    double process_disk_trimmed_{-1e12};
    std::map<std::int64_t, std::array<double, 2>> disks_;
    std::unordered_map<std::uint32_t, std::pair<std::int64_t, std::string>> names_;
    double network_trimmed_{-1e12};
    Correlation correlation_;
    std::map<std::int64_t, Counts> buckets_;
    Counts counts_{};
    std::uint64_t total_{};
    double width_{0.001};
    double first_{};
    double last_{};
};

}

Track track_for(Kind kind) noexcept {
    switch (kind) {
    case Kind::context_switch:
    case Kind::thread_ready: return Track::scheduler;
    case Kind::sample:
    case Kind::pmc_sample: return Track::profile;
    case Kind::process_start:
    case Kind::process_end:
    case Kind::thread_start:
    case Kind::thread_end:
    case Kind::image_load:
    case Kind::image_unload: return Track::process;
    case Kind::disk_read:
    case Kind::disk_write: return Track::storage;
    case Kind::file: return Track::files;
    case Kind::network: return Track::network;
    case Kind::page_fault:
    case Kind::virtual_memory:
    case Kind::pool_allocate:
    case Kind::pool_free: return Track::memory;
    case Kind::dpc:
    case Kind::isr: return Track::interrupt;
    case Kind::irp_call:
    case Kind::irp_return:
    case Kind::driver: return Track::driver;
    case Kind::loss: return Track::integrity;
    default: return Track::other;
    }
}

const char* track_name(Track track) noexcept {
    switch (track) {
    case Track::scheduler: return "Scheduler";
    case Track::profile: return "CPU samples";
    case Track::process: return "Process and image";
    case Track::storage: return "Disk I/O";
    case Track::files: return "File system";
    case Track::network: return "Network";
    case Track::memory: return "Memory";
    case Track::interrupt: return "DPC and ISR";
    case Track::driver: return "Driver notifications";
    case Track::integrity: return "Trace loss markers";
    case Track::other: return "Other providers";
    case Track::count: return "";
    }
    return "";
}

Session::Session(TraceOptions options, std::wstring archive)
    : snapshot_(std::make_shared<Snapshot>()),
      worker_([this, options = std::move(options), archive = std::move(archive),
               failure = std::make_shared<Snapshot>()]
              (const std::stop_token stop) {
          run(options, archive, stop, failure);
      }) {}

std::shared_ptr<const Snapshot> Session::snapshot() const noexcept {
    return snapshot_.load(std::memory_order_acquire);
}

void Session::stop() noexcept {
    worker_.request_stop();
}

void Session::run(const TraceOptions& options, const std::wstring& archive, std::stop_token stop,
                  const std::shared_ptr<Snapshot>& failure) noexcept {
    TraceStats stats{};
    try {
        Accumulator accumulator;
        auto publish_at = Clock::now();
        const auto sink = [&](const Event& event) {
            accumulator.append(event, stats);
            if (const auto now = Clock::now(); now >= publish_at) {
                auto result = accumulator.snapshot(stats);
                result->trace = stats;
                snapshot_.store(std::move(result), std::memory_order_release);
                publish_at = now + std::chrono::milliseconds(refresh_ms_.load());
            }
        };
        DWORD status = ERROR_SUCCESS;
        if (options.service_feed) status = live::consume(sink, stop, stats);
        else if (archive.empty()) status = run_trace(options, sink, stop, stats);
        else stats = replay_archive(archive, sink, stop, -INFINITY, INFINITY, &stats);
        accumulator.finish();
        auto result = accumulator.snapshot(stats);
        result->trace = stats;
        result->status = status;
        result->finished = true;
        result->cancelled = stop.stop_requested();
        snapshot_.store(std::move(result), std::memory_order_release);
        return;
    } catch (const std::bad_alloc&) {
        failure->status = ERROR_NOT_ENOUGH_MEMORY;
    } catch (...) {
        failure->status = ERROR_UNHANDLED_EXCEPTION;
    }
    failure->trace = stats;
    failure->finished = true;
    failure->cancelled = stop.stop_requested();
    snapshot_.store(failure, std::memory_order_release);
}

}
