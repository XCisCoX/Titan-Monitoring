#include "Session.hpp"
#include "Collector/LiveFeed.hpp"
#include "StorageEngine/Archive.hpp"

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
    void append(const Event& event) {
        const auto track = static_cast<std::size_t>(track_for(event.kind));
        ++total_;
        ++counts_[track];
        if (rows_.size() == retained_events) {
            rows_.pop_front();
        }
        Row row{total_, event, correlation_.consume(event)};
        retain_driver_usage(event, row.observation);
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

    std::shared_ptr<Snapshot> snapshot() const {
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
        const auto usage_start = std::max(disk_end - 5, static_cast<std::int64_t>(std::ceil(first_)));
        if (usage_start < disk_end) {
            result->driver_window_seconds = static_cast<double>(disk_end - usage_start);
            for (const auto& bin : system_samples_)
                if (bin.second >= usage_start && bin.second < disk_end)
                    result->samples_in_driver_window += bin.samples;
        }
        result->interrupt_coverage = interrupt_seen_;
        for (const auto& [path, driver] : drivers_) {
            if (!driver.mappings) continue;
            DriverUsage usage;
            usage.path = path;
            for (const auto& bin : driver.bins) {
                if (bin.second < usage_start || bin.second >= disk_end) continue;
                usage.samples += bin.samples;
                usage.dpc_seconds += bin.dpc;
                usage.isr_seconds += bin.isr;
            }
            result->drivers.push_back(std::move(usage));
        }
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
    struct UsageBin {
        std::int64_t second{-1'000'000'000'001};
        std::uint64_t samples{};
        double dpc{}, isr{};
    };
    struct DriverState {
        unsigned mappings{};
        std::array<UsageBin, 6> bins;
    };
    struct ImageMapping {
        std::int64_t start;
        std::string path;
    };
    static UsageBin& bin_for(std::array<UsageBin, 6>& bins, std::int64_t second) {
        auto& bin = bins[static_cast<std::size_t>((second % 6 + 6) % 6)];
        if (bin.second != second) bin = UsageBin{second};
        return bin;
    }

    void retain_driver_usage(const Event& event, const Observation& observation) {
        if (event.kind == Kind::loss) {
            images_.clear();
            drivers_.clear();
            return;
        }
        if ((event.kind == Kind::image_load || event.kind == Kind::image_unload) && event.pid == 0) {
            auto image = images_.find(event.address);
            if (image != images_.end() && (event.raw < image->second.start ||
                (event.kind == Kind::image_load && event.rundown))) return;
            if (image != images_.end()) {
                auto previous = drivers_.find(image->second.path);
                if (previous != drivers_.end() && --previous->second.mappings == 0)
                    drivers_.erase(previous);
                images_.erase(image);
            }
            if (event.kind == Kind::image_load && !event.name.empty() && images_.size() < 8192) {
                images_.emplace(event.address, ImageMapping{event.raw, event.name});
                ++drivers_[event.name].mappings;
            }
            return;
        }
        if (event.kind != Kind::sample && event.kind != Kind::dpc && event.kind != Kind::isr) return;
        if (!std::isfinite(event.seconds) || std::abs(event.seconds) > 1e12 || event.seconds < last_ - 5.) return;
        const auto second = static_cast<std::int64_t>(std::floor(event.seconds));
        if (event.kind == Kind::sample) ++bin_for(system_samples_, second).samples;
        if (event.has_duration && (event.kind == Kind::dpc || event.kind == Kind::isr)) interrupt_seen_ = true;
        if (observation.module.empty()) return;
        auto driver = drivers_.find(observation.module);
        if (driver == drivers_.end()) return;
        auto& bin = bin_for(driver->second.bins, second);
        if (event.kind == Kind::sample) ++bin.samples;
        else if (event.has_duration && event.kind == Kind::dpc) bin.dpc += event.duration_seconds;
        else if (event.has_duration) bin.isr += event.duration_seconds;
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
            network_.push_back(NetworkPoint{event.seconds, event.raw, event.pid,
                process == names_.end() ? 0 : process->second.first, event.value,
                event.opcode == 11 || event.opcode == 27,
                process == names_.end() ? std::string{} : process->second.second, event.name});
        }
    }

    std::deque<Row> rows_;
    std::unordered_map<std::string, DriverState> drivers_;
    std::unordered_map<std::uint64_t, ImageMapping> images_;
    std::array<UsageBin, 6> system_samples_;
    bool interrupt_seen_{};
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
    case Kind::sample: return Track::profile;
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
    case Kind::virtual_memory: return Track::memory;
    case Kind::dpc:
    case Kind::isr: return Track::interrupt;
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
            accumulator.append(event);
            if (const auto now = Clock::now(); now >= publish_at) {
                auto result = accumulator.snapshot();
                result->trace = stats;
                snapshot_.store(std::move(result), std::memory_order_release);
                publish_at = now + std::chrono::milliseconds(350);
            }
        };
        DWORD status = ERROR_SUCCESS;
        if (options.service_feed) status = live::consume(sink, stop, stats);
        else if (archive.empty()) status = run_trace(options, sink, stop, stats);
        else stats = replay_archive(archive, sink, stop);
        auto result = accumulator.snapshot();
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
