#include "ReportData.hpp"
#include "Shared/InstrumentationProvider.hpp"
#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <string_view>
#include <sstream>
#include <iomanip>
#include <cstring>

namespace titan::dashboard {
namespace {
constexpr std::uint16_t system_id = 0x7f01, process_id = 0x7f02, thread_id = 0x7f03;
constexpr std::string_view system_name = "TITAN dashboard sample v1";
constexpr std::string_view process_name = "TITAN process sample v1";
std::uint64_t bits(double value) { return std::bit_cast<std::uint64_t>(value); }
double value(std::uint64_t bits) {
    const auto number = std::bit_cast<double>(bits);
    return std::isfinite(number) ? number : report_missing;
}
bool provider(const GUID& guid) { return std::memcmp(&guid, &instrumentation::provider, sizeof(GUID)) == 0; }
Event base(std::uint16_t id, std::int64_t raw, unsigned categories) {
    Event event; event.kind = Kind::custom; event.provider = instrumentation::provider;
    event.id = id; event.raw = raw; event.source_flags = categories;
    return event;
}
void point(ReportProcess& process, ReportPoint value) {
    if (!process.points.empty() && process.points.back().seconds == value.seconds) process.points.back() = value;
    else process.points.push_back(value);
    while (process.points.size() > report_history) process.points.pop_front();
}
std::vector<std::string> strings(const std::string& encoded) {
    std::vector<std::string> result;
    std::size_t begin{};
    while (begin <= encoded.size()) {
        const auto end = encoded.find('\0', begin);
        result.push_back(encoded.substr(begin, end == std::string::npos ? end : end - begin));
        if (end == std::string::npos) break;
        begin = end + 1;
    }
    return result;
}
}
Event report_system_event(const ReportSample& sample, std::int64_t raw, unsigned categories) {
    auto event = base(system_id, raw, categories);
    event.name = system_name; event.value = sample.cores; event.has_value = true;
    for (unsigned index = 0; index < 4; ++index) {
        const bool selected = (categories & (index == 0 ? 1u : index == 1 ? 64u : index == 2 ? 12u : 16u)) != 0;
        for (const auto metric : sample.metrics[index]) event.frames.push_back(bits(selected ? metric : report_missing));
    }
    event.frames.push_back(bits((categories & 64u) ? sample.ram_total : report_missing));
    return event;
}
Event report_process_event(const ReportProcess& process, const ReportPoint& point, std::int64_t raw, unsigned categories) {
    auto event = base(process_id, raw, categories);
    event.pid = process.pid; event.peer = process.parent;
    event.source_sequence = process.creation; event.related_raw = process.first_observed;
    event.value = process.threads; event.has_value = true;
    event.name = process_name;
    for (const auto* text : {&process.name, &process.path, &process.role}) { event.name.push_back('\0'); event.name += *text; }
    event.frames = {bits((categories & 1u) ? point.cpu : report_missing),
        bits((categories & 64u) ? point.memory : report_missing),
        bits((categories & 12u) ? point.io : report_missing), bits((categories & 16u) ? point.rx : report_missing),
        bits((categories & 16u) ? point.tx : report_missing), bits((categories & 12u) ? point.disk_read : report_missing),
        bits((categories & 12u) ? point.disk_write : report_missing),
        bits((categories & 4u) ? point.read_iops : report_missing), bits((categories & 4u) ? point.write_iops : report_missing)};
    return event;
}
Event report_thread_event(std::uint32_t pid, const ReportThread& thread, std::int64_t raw) {
    auto event = base(thread_id, raw, 0);
    event.pid = pid; event.tid = thread.tid; event.source_sequence = thread.creation;
    event.name = thread.name;
    event.frames = {thread.kernel, thread.user, thread.cycles, static_cast<std::uint64_t>(thread.priority),
        bits(thread.cpu), thread.cycles_known ? 1u : 0u};
    return event;
}

ReportProcess& ReportBuilder::process(const Event& event) {
    auto found = current_.find(event.pid);
    if (found == current_.end()) {
        ReportProcess process;
        process.pid = event.pid; process.creation = event.raw > 0 ? static_cast<std::uint64_t>(event.raw) : 1;
        process.first_observed = event.raw;
        process.name = "PID " + std::to_string(event.pid);
        current_[event.pid] = data_.processes.size();
        data_.processes.push_back(std::move(process));
        return data_.processes.back();
    }
    return data_.processes[found->second];
}
void ReportBuilder::consume(const Event& event) {
    if (!std::isfinite(event.seconds)) return;
    if (event.kind == Kind::custom && provider(event.provider)) {
        if (event.id == system_id) {
            if (event.name != system_name || event.frames.size() != 9 || event.value > 65536) { ++data_.malformed; return; }
            ReportSample sample; sample.seconds = event.seconds; sample.cores = static_cast<unsigned>(event.value);
            for (unsigned i = 0; i < 8; ++i) sample.metrics[i / 2][i % 2] = value(event.frames[i]);
            sample.ram_total = value(event.frames[8]);
            data_.samples.push_back(sample);
            while (data_.samples.size() > report_history) data_.samples.pop_front();
            data_.dashboard_samples = true;
            return;
        }
        if (event.id == process_id) {
            const auto text = strings(event.name);
            if (text.size() != 4 || text[0] != process_name || event.frames.size() != 9 || event.pid == unknown_id ||
                event.value > UINT32_MAX) { ++data_.malformed; return; }
            auto found = current_.find(event.pid);
            if (found != current_.end() && event.source_sequence &&
                data_.processes[found->second].creation != event.source_sequence &&
                data_.processes[found->second].creation != static_cast<std::uint64_t>(data_.processes[found->second].first_observed)) {
                data_.processes[found->second].ended = true;
                current_.erase(found);
            }
            auto& app = process(event);
            if (event.source_sequence) app.creation = event.source_sequence;
            app.first_observed = event.related_raw; app.parent = event.peer; app.threads = static_cast<std::uint32_t>(event.value);
            app.name = text[1]; app.path = text[2]; app.role = text[3]; app.ended = false; app.dashboard_samples = true;
            if (event.rundown) app.thread_details.clear();
            point(app, {event.seconds, value(event.frames[0]), value(event.frames[1]), value(event.frames[2]),
                value(event.frames[3]), value(event.frames[4]), value(event.frames[5]), value(event.frames[6]),
                value(event.frames[7]), value(event.frames[8])});
            return;
        }
        if (event.id == thread_id) {
            if (event.frames.size() != 6 || event.pid == unknown_id || event.tid == unknown_id) { ++data_.malformed; return; }
            auto& app = process(event);
            app.thread_details[event.tid] = {event.tid, event.source_sequence, event.frames[0], event.frames[1],
                event.frames[2], static_cast<int>(event.frames[3]), value(event.frames[4]), event.name, event.frames[5] != 0};
            return;
        }
        if (event.name == "System CPU usage (% x 1000)" && event.has_value && !data_.dashboard_samples) {
            ReportSample sample; sample.seconds = event.seconds;
            sample.metrics[0][0] = event.value / 1000.;
            data_.samples.push_back(sample);
            while (data_.samples.size() > report_history) data_.samples.pop_front();
        } else if (event.name.starts_with("Process CPU usage (% x 1000): ") && event.has_value) {
            auto& app = process(event);
            if (!app.dashboard_samples) {
                if (event.source_sequence) app.creation = event.source_sequence;
                app.name = event.name.substr(std::string_view("Process CPU usage (% x 1000): ").size());
                point(app, {event.seconds, event.value / 1000.});
            }
        }
    }
    if (event.pid == unknown_id || event.pid == 0) return;
    if (event.kind == Kind::process_start) {
        if (!event.rundown) {
            if (const auto old = current_.find(event.pid); old != current_.end()) {
                data_.processes[old->second].ended = true; current_.erase(old);
            }
        }
        auto& app = process(event); app.parent = event.peer;
        if (!event.name.empty()) app.name = event.name;
    } else if (event.kind == Kind::process_end) {
        auto& app = process(event); app.ended = true; current_.erase(event.pid);
    } else if (event.kind == Kind::thread_start) {
        auto& app = process(event); app.thread_details.try_emplace(event.tid, ReportThread{event.tid});
    } else if (event.kind == Kind::thread_end) {
        if (const auto found = current_.find(event.pid); found != current_.end())
            data_.processes[found->second].thread_details.erase(event.tid);
    }
}
std::shared_ptr<const ReportData> ReportBuilder::snapshot(unsigned cores) const {
    auto result = std::make_shared<ReportData>(data_);
    for (auto& sample : result->samples) if (!sample.cores) sample.cores = cores;
    return result;
}
bool is_dashboard_record(const Event& event) noexcept {
    return event.kind == Kind::custom && provider(event.provider) && event.id >= system_id && event.id <= thread_id;
}
std::vector<std::pair<std::string, std::string>> report_event_fields(const Event& event) {
    if (!is_dashboard_record(event)) return {};
    ReportBuilder builder; builder.consume(event);
    const auto report = builder.snapshot(0);
    if (report->malformed) return {{"Record", "Malformed dashboard data"}};
    std::vector<std::pair<std::string, std::string>> result;
    const auto add = [&](const char* label, double value, const char* unit) {
        std::ostringstream text;
        if (std::isfinite(value)) text << std::setprecision(7) << value << ' ' << unit;
        else text << "Unavailable";
        result.emplace_back(label, text.str());
    };
    if (event.id == system_id && !report->samples.empty()) {
        const auto& sample = report->samples.back();
        result.emplace_back("Logical processors", std::to_string(sample.cores));
        add("CPU", sample.metrics[0][0], "%"); add("Memory", sample.metrics[1][0], "GiB");
        add("Physical memory", sample.ram_total, "GiB");
        add("Disk read", sample.metrics[2][0], "MiB/s"); add("Disk write", sample.metrics[2][1], "MiB/s");
        add("Receive", sample.metrics[3][0], "Mbps"); add("Send", sample.metrics[3][1], "Mbps");
    } else if (event.id == process_id && !report->processes.empty()) {
        const auto& process = report->processes.front();
        result.emplace_back("Process", process.name); result.emplace_back("Executable", process.path);
        result.emplace_back("Role", process.role); result.emplace_back("Threads", std::to_string(process.threads));
        const auto& point = process.points.back();
        add("CPU", point.cpu, "%"); add("Working set", point.memory, "MiB");
        add("Process I/O", point.io, "MiB/s"); add("Read", point.disk_read, "MiB/s"); add("Write", point.disk_write, "MiB/s");
        add("Receive", point.rx, "KiB/s"); add("Send", point.tx, "KiB/s");
    } else if (event.id == thread_id && !report->processes.empty()) {
        const auto& thread = report->processes.front().thread_details.at(event.tid);
        result.emplace_back("Thread", thread.name); add("CPU", thread.cpu, "%");
        add("Kernel", thread.kernel / 10000., "ms"); add("User", thread.user / 10000., "ms");
    }
    return result;
}
}
