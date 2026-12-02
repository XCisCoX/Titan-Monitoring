#pragma once
#include <cstdint>
#include <cstddef>
#include <memory>
#include <optional>
#include <span>
#include "Dashboard/DiskRates.hpp"
#include "Dashboard/PacketInspector.hpp"

struct ID3D11Device;

namespace titan::dashboard {
struct Snapshot;
class Performance {
public:
    Performance();
    ~Performance();
    void set_device(ID3D11Device* device);
    void inspect(std::uint32_t pid, bool live_packets = false);
    bool detail_ready() const;
    bool detail_transfers_ready() const;
    void draw_overview(std::span<const DiskRate> disk_rates, bool disk_loss, bool disk_capture);
    void set_network_source(std::shared_ptr<const Snapshot> source);
    bool draw_activity();
    std::optional<PacketTarget> take_packet_target();
    void find_process(std::uint32_t pid);
    void show_disk();
    void request_watch(std::uint32_t pid);
    bool ready() const;
    std::size_t ready_watches() const;
    bool watched_transfers_ready() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}

