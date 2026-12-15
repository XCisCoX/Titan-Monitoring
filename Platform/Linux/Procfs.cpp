#include "Procfs.hpp"
#include "Dashboard/ReportData.hpp"
#include <algorithm>
#include <arpa/inet.h>
#include <charconv>
#include <fstream>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>

namespace titan::linux_monitor {
namespace {
constexpr double mib = 1024. * 1024., gib = mib * 1024.;
std::string read(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) return {};
    std::string result((std::istreambuf_iterator<char>(input)), {});
    if (result.size() > 32 * 1024 * 1024) return {};
    return result;
}
std::uint64_t number(std::string_view text, unsigned base = 10) {
    std::uint64_t result{};
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), result, base);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() ? result : 0;
}
bool numeric(std::string_view text) {
    return !text.empty() && std::all_of(text.begin(), text.end(), [](unsigned char ch) { return ch >= '0' && ch <= '9'; });
}
std::map<std::string, std::uint64_t> counters(const std::string& text) {
    std::map<std::string, std::uint64_t> result;
    std::istringstream input(text);
    std::string line;
    while (std::getline(input, line)) {
        std::istringstream row(line); std::string key; std::uint64_t value{};
        if (row >> key >> value) { if (key.ends_with(':')) key.pop_back(); result[key] = value; }
    }
    return result;
}
std::string endpoint(std::string_view encoded, bool ipv6) {
    const auto colon = encoded.find(':');
    if (colon == std::string_view::npos) return "Unavailable";
    const auto ip = encoded.substr(0, colon);
    if (ip.size() != (ipv6 ? 32u : 8u)) return "Unavailable";
    std::array<std::uint32_t, 4> address{};
    for (unsigned i = 0; i < (ipv6 ? 4u : 1u); ++i) address[i] = static_cast<std::uint32_t>(number(ip.substr(i * 8, 8), 16));
    char readable[INET6_ADDRSTRLEN]{};
    if (!inet_ntop(ipv6 ? AF_INET6 : AF_INET, address.data(), readable, sizeof(readable))) return "Unavailable";
    return std::string(ipv6 ? "[" : "") + readable + (ipv6 ? "]:" : ":") + std::to_string(number(encoded.substr(colon + 1), 16));
}
}
bool parse_process_stat(std::string_view text, ProcessStat& result) {
    const auto left = text.find('('), right = text.rfind(')');
    if (left == std::string_view::npos || right == std::string_view::npos || left >= right) return false;
    auto pid = text.substr(0, left); while (!pid.empty() && pid.back() == ' ') pid.remove_suffix(1);
    if (!numeric(pid)) return false;
    std::istringstream input(std::string(text.substr(right + 1)));
    std::vector<std::string> fields; std::string field;
    while (input >> field) fields.push_back(field);
    if (fields.size() < 22 || !numeric(fields[1]) || !numeric(fields[11]) || !numeric(fields[12]) ||
        !numeric(fields[17]) || !numeric(fields[19])) return false;
    result.pid = static_cast<unsigned>(number(pid)); result.name = std::string(text.substr(left + 1, right - left - 1));
    result.parent = static_cast<unsigned>(number(fields[1])); result.user = number(fields[11]); result.kernel = number(fields[12]);
    result.cpu = result.user + result.kernel;
    result.threads = static_cast<unsigned>(number(fields[17])); result.start = number(fields[19]); result.resident = number(fields[21]);
    std::from_chars(fields[15].data(), fields[15].data() + fields[15].size(), result.priority);
    return true;
}
ProcfsSampler::ProcfsSampler(std::filesystem::path proc, std::filesystem::path sys)
    : proc_(std::move(proc)), sys_(std::move(sys)), origin_(monotonic_ns()) {}

SampleBatch ProcfsSampler::sample(bool include_threads, bool include_endpoints) {
    using namespace dashboard;
    SampleBatch batch;
    const auto now = monotonic_ns();
    const auto elapsed = last_ && now > last_ ? (now - last_) / 1e9 : 0.;
    const auto timestamp = [&](Event event) {
        event.raw = now; event.seconds = (now - origin_) / 1e9; batch.events.push_back(std::move(event));
    };
    const auto proc_stat = read(proc_ / "stat");
    std::istringstream cpus(proc_stat); std::string line;
    std::uint64_t total{}, idle{}; unsigned cores{};
    while (std::getline(cpus, line)) {
        std::istringstream row(line); std::string label; row >> label;
        if (label == "cpu") {
            // Guest time is already counted in user/nice; exclude it from the sum.
            for (unsigned i = 0; i < 8; ++i) { std::uint64_t value{}; if (!(row >> value)) break; total += value; if (i == 3 || i == 4) idle += value; }
        } else if (label.starts_with("cpu") && numeric(std::string_view(label).substr(3))) ++cores;
    }
    ReportSample sample; sample.seconds = (now - origin_) / 1e9; sample.cores = cores;
    if (elapsed > 0 && total > total_ && idle >= idle_)
        sample.metrics[0][0] = std::clamp(100. * (1. - double(idle - idle_) / double(total - total_)), 0., 100.);
    const auto memory = counters(read(proc_ / "meminfo"));
    const auto mem_total = memory.contains("MemTotal") ? memory.at("MemTotal") : 0;
    if (mem_total && memory.contains("MemAvailable") && memory.at("MemAvailable") <= mem_total) {
        sample.ram_total = mem_total * 1024. / gib;
        sample.metrics[1][0] = (mem_total - memory.at("MemAvailable")) * 1024. / gib;
    }
    std::uint64_t rx{}, tx{}; bool network_known{};
    std::istringstream interfaces(read(proc_ / "net/dev"));
    while (std::getline(interfaces, line)) {
        const auto colon = line.find(':'); if (colon == std::string::npos) continue;
        std::istringstream row(line.substr(colon + 1)); std::array<std::uint64_t, 16> values{};
        bool valid = true; for (auto& value : values) if (!(row >> value)) { valid = false; break; }
        if (!valid) continue;
        // Include loopback explicitly: these are interface counters, not per-process rates.
        network_known = true; rx += values[0]; tx += values[8];
    }
    if (elapsed > 0 && network_known && network_known_ && rx >= rx_ && tx >= tx_)
        sample.metrics[3] = {double(rx - rx_) * 8. / (elapsed * 1e6), double(tx - tx_) * 8. / (elapsed * 1e6)};
    std::uint64_t disk_read{}, disk_write{}; bool disk_known{};
    std::istringstream disks(read(proc_ / "diskstats"));
    while (std::getline(disks, line)) {
        std::istringstream row(line); unsigned major{}, minor{}; std::string name;
        std::array<std::uint64_t, 11> values{};
        if (!(row >> major >> minor >> name)) continue;
        bool valid = true; for (auto& value : values) if (!(row >> value)) { valid = false; break; }
        std::error_code error;
        const auto slaves = sys_ / "class/block" / name / "slaves";
        const bool stacked = std::filesystem::exists(slaves, error) && !std::filesystem::is_empty(slaves, error) && !error;
        if (!valid || std::filesystem::exists(sys_ / "class/block" / name / "partition", error) ||
            stacked || name.starts_with("loop") || name.starts_with("ram") || name.starts_with("dm-")) continue;
        disk_known = true; disk_read += values[2] * 512; disk_write += values[6] * 512;
    }
    if (elapsed > 0 && disk_known && disk_known_ && disk_read >= disk_read_ && disk_write >= disk_write_)
        sample.metrics[2] = {double(disk_read - disk_read_) / (elapsed * mib), double(disk_write - disk_write_) / (elapsed * mib)};
    timestamp(report_system_event(sample, now, default_categories));

    std::map<unsigned, Previous> next;
    std::map<std::uint64_t, unsigned> sockets;
    const auto hz = sysconf(_SC_CLK_TCK), pages = sysconf(_SC_PAGESIZE);
    std::error_code iterator_error;
    for (const auto& directory : std::filesystem::directory_iterator(proc_, std::filesystem::directory_options::skip_permission_denied, iterator_error)) {
        if (!numeric(directory.path().filename().string())) continue;
        try {
        ProcessStat process;
        if (!parse_process_stat(read(directory.path() / "stat"), process) || !process.pid) continue;
        struct stat metadata{};
        if (::stat(directory.path().c_str(), &metadata)) continue;
        const auto io = counters(read(directory.path() / "io"));
        Previous current{process, metadata.st_uid};
        current.io = io.contains("read_bytes") && io.contains("write_bytes");
        if (current.io) { current.read = io.at("read_bytes"); current.write = io.at("write_bytes"); }
        else ++batch.restricted;
        const auto before = previous_.find(process.pid);
        const bool same = before != previous_.end() && before->second.stat.start == process.start;
        ReportProcess app; app.pid = process.pid; app.parent = process.parent;
        app.creation = process.start ? process.start : 1; app.first_observed = process.start && hz > 0 ?
            static_cast<std::int64_t>(process.start * (1e9 / hz)) : now;
        app.name = process.name; app.threads = process.threads;
        std::error_code error;
        app.path = std::filesystem::read_symlink(directory.path() / "exe", error).string();
        ReportPoint point; point.seconds = sample.seconds;
        if (pages > 0) point.memory = process.resident * double(pages) / mib;
        if (same && elapsed > 0 && hz > 0 && cores && process.cpu >= before->second.stat.cpu)
            point.cpu = std::clamp(100. * (process.cpu - before->second.stat.cpu) / (elapsed * hz * cores), 0., 100.);
        if (same && elapsed > 0 && current.io && before->second.io && current.read >= before->second.read && current.write >= before->second.write) {
            point.disk_read = (current.read - before->second.read) / (elapsed * mib);
            point.disk_write = (current.write - before->second.write) / (elapsed * mib); point.io = point.disk_read + point.disk_write;
        }
        if (!same) {
            if (before != previous_.end()) {
                Event ended; ended.kind = Kind::process_end; ended.pid = process.pid; timestamp(std::move(ended));
            }
            Event start; start.kind = Kind::process_start; start.pid = process.pid; start.peer = process.parent;
            start.name = process.name; start.rundown = !last_; timestamp(std::move(start));
        }
        auto measured = report_process_event(app, point, now, default_categories);
        measured.rundown = include_threads; // This process record introduces a complete thread inventory.
        timestamp(std::move(measured));
        batch.owners[process.pid] = current.uid;
        next.emplace(process.pid, std::move(current));
        if (include_threads) {
            for (const auto& task : std::filesystem::directory_iterator(directory.path() / "task", std::filesystem::directory_options::skip_permission_denied, error)) {
                ProcessStat thread;
                if (!parse_process_stat(read(task.path() / "stat"), thread)) continue;
                ReportThread value; value.tid = thread.pid; value.name = thread.name;
                value.priority = thread.priority;
                // procfs exposes cumulative CPU ticks; no cycle count or instantaneous thread CPU is invented.
                value.creation = thread.start; value.kernel = hz > 0 ? thread.kernel * (10'000'000 / hz) : 0;
                value.user = hz > 0 ? thread.user * (10'000'000 / hz) : 0;
                timestamp(report_thread_event(process.pid, value, now));
            }
        }
        if (include_endpoints) {
            for (const auto& fd : std::filesystem::directory_iterator(directory.path() / "fd", std::filesystem::directory_options::skip_permission_denied, error)) {
                const auto link = std::filesystem::read_symlink(fd.path(), error).string();
                if (link.starts_with("socket:[") && link.ends_with(']')) sockets[number(std::string_view(link).substr(8, link.size() - 9))] = process.pid;
            }
        }
        } catch (const std::filesystem::filesystem_error&) { ++batch.restricted; }
    }
    for (const auto& [pid, old] : previous_) if (!next.contains(pid)) {
        Event ended; ended.kind = Kind::process_end; ended.pid = pid; ended.name = old.stat.name;
        timestamp(std::move(ended)); if (!batch.owners.contains(pid)) batch.owners[pid] = old.uid;
    }
    if (include_endpoints) for (const auto* name : {"tcp", "tcp6", "udp", "udp6"}) {
        const bool ipv6 = std::string_view(name).ends_with('6');
        std::istringstream rows(read(proc_ / "net" / name)); std::getline(rows, line);
        while (std::getline(rows, line)) {
            std::istringstream row(line); std::array<std::string, 10> fields;
            bool valid = true; for (auto& field : fields) if (!(row >> field)) { valid = false; break; }
            if (!valid) continue;
            const auto inode = number(fields[9]);
            Event event; event.kind = Kind::network; event.id = endpoint_id; event.provider = linux_provider;
            event.pid = sockets.contains(inode) ? sockets.at(inode) : unknown_id;
            event.source_sequence = inode; event.source_flags = static_cast<unsigned>(number(fields[3], 16));
            event.name = std::string(std::string_view(name).starts_with("tcp") ? "TCP " : "UDP ") + endpoint(fields[1], ipv6) + " -> " + endpoint(fields[2], ipv6);
            timestamp(std::move(event));
        }
    }
    std::istringstream modules(read(proc_ / "modules"));
    while (std::getline(modules, line)) {
        std::istringstream row(line); std::string name, dependencies, state; std::uint64_t bytes{}, references{};
        if (!(row >> name >> bytes >> references >> dependencies >> state)) continue;
        Event event; event.kind = Kind::driver; event.id = module_id; event.provider = linux_provider;
        event.name = name + " | " + state + " | " + dependencies; event.value = bytes; event.has_value = true;
        event.peer = static_cast<unsigned>(references); timestamp(std::move(event));
    }
    Event health; health.kind = Kind::custom; health.provider = linux_provider;
    health.name = "Linux process I/O unavailable count"; health.has_value = true; health.value = batch.restricted;
    timestamp(std::move(health));
    Event complete; complete.kind = Kind::custom; complete.provider = linux_provider;
    complete.id = 0x6fff; complete.name = "Linux snapshot complete"; timestamp(std::move(complete));
    previous_ = std::move(next); total_ = total; idle_ = idle; rx_ = rx; tx_ = tx;
    disk_read_ = disk_read; disk_write_ = disk_write; network_known_ = network_known; disk_known_ = disk_known;
    last_ = now;
    return batch;
}
}
