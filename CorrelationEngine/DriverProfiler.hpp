#pragma once

#include "CorrelationEngine/Scheduling.hpp"
#include "MetricsEngine/Statistics.hpp"
#include <array>
#include <memory>

namespace titan {

struct DriverLatency {
    std::uint64_t count{}, timed{};
    double total{}, maximum{};
    std::optional<Distribution> recent;
    std::uint64_t recent_count{};
    std::optional<double> maximum_seconds;
    std::optional<std::uint64_t> maximum_rva;
    std::uint32_t maximum_cpu{unknown_id};
};

struct DriverInterruptRoutine {
    bool dpc{};
    std::uint32_t stamp{}, size{};
    std::uint64_t rva{}, events{}, timed{};
    double seconds{};
};

struct DriverCpuPoint {
    double second{};
    std::uint64_t samples{}, delivered{};
    std::optional<double> capacity_percent;
    double dpc_seconds{}, isr_seconds{};
    std::uint64_t allocated{}, freed{};
    bool pool_activity{}, sample_coverage{};
};

struct DriverHotspot {
    std::uint32_t stamp{}, size{};
    std::uint64_t rva{}, exclusive{}, inclusive{};
};

struct DriverStack {
    std::uint32_t stamp{};
    std::vector<std::uint64_t> rvas;
    std::uint64_t samples{};
};

struct DriverTag {
    std::uint32_t tag{};
    std::uint64_t allocations{}, allocated{}, outstanding{};
};

struct DriverPoolEvent {
    std::int64_t raw{};
    double seconds{};
    std::optional<double> lifetime;
    std::uint64_t bytes{}, caller_rva{};
    std::uint32_t tag{}, type{}, tid{unknown_id}, cpu{unknown_id};
    bool allocation{};
};

struct DriverPool {
    std::uint64_t allocations{}, frees{}, bytes_allocated{}, bytes_freed{}, outstanding_count{};
    std::uint64_t paged{}, nonpaged{}, other{}, peak{}, largest{};
    std::optional<double> oldest_seconds, allocated_per_second, freed_per_second;
    std::optional<double> allocations_per_second, frees_per_second, net_bytes_per_second;
    std::optional<std::uint64_t> observed_outstanding_at_unload;
    std::optional<Distribution> sizes, lifetimes;
    std::vector<DriverTag> tags;
    std::vector<DriverPoolEvent> recent_events;
    bool sustained_growth{};
};

struct DriverUsage {
    std::string path;
    std::string service_name, service_display, service_dependencies;
    std::optional<DWORD> service_type, start_type;
    std::optional<KernelImage> image;
    bool active{}, lifecycle_uncertain{}, sampled_window{};
    std::uint64_t samples{}, session_samples{}, stack_samples{}, inclusive_samples{};
    std::uint64_t sampled_threads{}, dropped_detail{};
    std::vector<std::uint32_t> thread_ids;
    std::optional<double> current_capacity, estimated_cpu_seconds;
    unsigned capacity_window_seconds{};
    std::optional<Distribution> cpu_windows;
    double dpc_seconds{}, isr_seconds{};
    DriverLatency dpc, isr, irp;
    std::vector<DriverInterruptRoutine> interrupt_routines;
    std::vector<std::pair<std::uint32_t, std::array<double, 2>>> interrupt_processors;
    std::vector<std::pair<std::uint16_t, std::uint64_t>> irp_major;
    std::vector<std::pair<std::uint16_t, std::uint64_t>> pmc_sources;
    std::vector<std::pair<std::uint32_t, std::uint64_t>> processors;
    std::vector<DriverHotspot> hotspots;
    std::vector<DriverStack> stacks;
    std::vector<DriverCpuPoint> history;
    DriverPool pool;
};

struct DriverReport {
    std::vector<DriverUsage> drivers;
    std::uint64_t delivered_samples{}, kernel_samples{}, unassigned_samples{}, pool_records{}, irp_records{};
    std::uint64_t pool_unknown{}, unmatched_frees{}, unmatched_returns{}, correlation_drops{};
    std::uint64_t ambiguous_stack_keys{};
    std::uint64_t sampling_interval_100ns{}, logical_processors{};
    double window_seconds{}, observed_start{}, observed_end{};
    bool interrupt_coverage{}, partial{};
};

class DriverProfiler {
public:
    DriverProfiler();
    ~DriverProfiler();
    DriverProfiler(const DriverProfiler&) = delete;
    DriverProfiler& operator=(const DriverProfiler&) = delete;
    void consume(const Event&, const Observation&, const ModuleTracker&, const TraceStats&);
    void finish(const ModuleTracker&);
    [[nodiscard]] DriverReport report(const TraceStats&) const;
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
