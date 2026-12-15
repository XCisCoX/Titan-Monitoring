#pragma once
#include <cstdint>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include "Dashboard/DiskRates.hpp"
#include "Dashboard/PacketInspector.hpp"

struct ID3D11Device;

namespace titan::dashboard {
struct Snapshot;
struct ReportData;
struct RecordingChannel;
// Real workspace actions offered by the Overview header. They are the same
// operations as the navigation-level commands; nothing new is privileged.
struct OverviewActions {
    std::function<void()> start_capture, open_recording;
};
class Performance {
public:
    explicit Performance(bool report_viewer = false);
    ~Performance();
    void set_device(ID3D11Device* device);
    void inspect(std::uint32_t pid, bool live_packets = false);
    bool detail_ready() const;
    bool detail_transfers_ready() const;
    void draw_overview(std::span<const DiskRate> disk_rates, bool disk_loss, bool disk_capture,
                       const OverviewActions& actions = {});
    void set_network_source(std::shared_ptr<const Snapshot> source);
    void set_report_source(std::shared_ptr<const ReportData> source, bool view_only);
    void set_recording_channel(std::shared_ptr<RecordingChannel> channel);
    bool draw_activity();
    std::optional<PacketTarget> take_packet_target();
    void find_process(std::uint32_t pid);
    void show_disk();
    void show_metric(int metric);
    void set_filter(std::string filter);
    void pause_presentation(bool paused);
    bool presentation_paused() const;
    void request_watch(std::uint32_t pid);
    bool ready() const;
    bool report_view_only() const;
    std::size_t ready_watches() const;
    bool watched_transfers_ready() const;
    // Latest physical-adapter throughput from the performance sampler, in
    // megabits per second. Empty until a valid interval exists.
    std::optional<std::pair<double, double>> network_adapter_mbps() const;
    // Current name of a running PID, or empty when the process snapshot does
    // not know it. Used to label transport rows whose own event carried no name.
    std::string process_name(std::uint32_t pid) const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}

