#pragma once

#include "Collector/Trace.hpp"
#include "Dashboard/DiskRates.hpp"
#include "CorrelationEngine/Scheduling.hpp"
#include "CorrelationEngine/DriverProfiler.hpp"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace titan::dashboard {

enum class Track : std::size_t {
    scheduler, profile, process, storage, files, network, memory, interrupt, driver, integrity, other, count
};

inline constexpr auto track_count = static_cast<std::size_t>(Track::count);
inline constexpr std::size_t retained_events = 16'384;

struct Row {
    std::uint64_t id;
    Event event;
    Observation observation;
    bool detail_truncated{};
};

struct Bucket {
    double midpoint;
    std::array<std::uint64_t, track_count> counts;
};

struct NetworkPoint {
    double seconds{};
    std::int64_t raw{};
    std::uint32_t pid{};
    std::int64_t generation{};
    std::uint64_t bytes{};
    bool incoming{};
    // True when an endpoint is a loopback address. Physical adapter counters
    // never see this traffic, which is why the two totals can legitimately
    // differ in either direction.
    bool loopback{};
    std::string app, endpoints;
};
struct ProcessDiskPoint {
    double seconds{};
    std::int64_t raw{};
    std::uint32_t pid{};
    std::uint64_t bytes{};
    bool write{};
};

struct MonitoringHealth {
    std::optional<double> service_cpu_pct, events_per_second, driver_bytes_per_second;
    std::optional<std::uint64_t> service_working_set, service_private_bytes,
        driver_buffer_bytes, driver_full_drops, driver_busy_drops, driver_initialization_ticks;
};

struct Snapshot {
    std::vector<Row> rows;
    std::vector<Bucket> buckets;
    std::vector<NetworkPoint> network;
    std::vector<ProcessDiskPoint> process_disks;
    double process_disk_retained_from{};
    std::vector<DiskRate> disks;
    DriverReport driver_profile;
    MonitoringHealth monitoring;
    double network_retained_from{};
    std::array<std::uint64_t, track_count> counts{};
    TraceStats trace{};
    std::uint64_t total{};
    std::uint64_t evicted{};
    std::uint64_t scheduling_gaps{};
    double first{};
    double last{};
    double bucket_width{0.001};
    DWORD status{};
    bool finished{};
    bool cancelled{};
};

Track track_for(Kind kind) noexcept;
const char* track_name(Track track) noexcept;

class Session {
public:
    explicit Session(TraceOptions options, std::wstring archive = {});
    std::shared_ptr<const Snapshot> snapshot() const noexcept;
    void stop() noexcept;
    void set_refresh_interval(unsigned milliseconds) noexcept { refresh_ms_.store(milliseconds); }

private:
    void run(const TraceOptions& options, const std::wstring& archive, std::stop_token stop,
             const std::shared_ptr<Snapshot>& failure) noexcept;

    std::atomic<std::shared_ptr<const Snapshot>> snapshot_;
    std::atomic_uint refresh_ms_{500};
    std::jthread worker_;
};

}
