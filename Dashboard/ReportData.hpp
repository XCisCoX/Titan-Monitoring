#pragma once
#include "Collector/Trace.hpp"
#include <array>
#include <deque>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <utility>

namespace titan::dashboard {
inline constexpr double report_missing = std::numeric_limits<double>::quiet_NaN();
inline constexpr unsigned report_history = 61;
struct ReportPoint {
    double seconds{}, cpu{report_missing}, memory{report_missing}, io{report_missing};
    double rx{report_missing}, tx{report_missing}, disk_read{report_missing}, disk_write{report_missing};
    double read_iops{report_missing}, write_iops{report_missing};
};
struct ReportThread {
    std::uint32_t tid{};
    std::uint64_t creation{}, kernel{}, user{}, cycles{};
    int priority{};
    double cpu{report_missing};
    std::string name;
    bool cycles_known{};
};
struct ReportProcess {
    std::uint32_t pid{}, parent{}, threads{};
    std::uint64_t creation{};
    std::int64_t first_observed{};
    std::string name, path, role;
    bool ended{}, dashboard_samples{};
    std::deque<ReportPoint> points;
    std::map<std::uint32_t, ReportThread> thread_details;
};
struct ReportSample {
    double seconds{}, ram_total{report_missing};
    unsigned cores{};
    std::array<std::array<double, 2>, 4> metrics{{
        {report_missing, report_missing}, {report_missing, report_missing},
        {report_missing, report_missing}, {report_missing, report_missing}}};
};
struct ReportData {
    std::deque<ReportSample> samples;
    std::vector<ReportProcess> processes;
    bool dashboard_samples{};
    std::uint64_t malformed{};
};

Event report_system_event(const ReportSample&, std::int64_t raw, unsigned categories);
Event report_process_event(const ReportProcess&, const ReportPoint&, std::int64_t raw, unsigned categories);
Event report_thread_event(std::uint32_t pid, const ReportThread&, std::int64_t raw);
bool is_dashboard_record(const Event&) noexcept;
std::vector<std::pair<std::string, std::string>> report_event_fields(const Event&);

// Reconstructs recorded data only. It never queries the viewing machine.
class ReportBuilder {
public:
    void consume(const Event& event);
    std::shared_ptr<const ReportData> snapshot(unsigned cores) const;
private:
    ReportProcess& process(const Event& event);
    ReportData data_;
    std::map<std::uint32_t, std::size_t> current_;
};
}
