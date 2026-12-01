#pragma once
#include <cstdint>
#include <cstddef>
#include <memory>
#include <span>
#include "Dashboard/DiskRates.hpp"

namespace titan::dashboard {
struct Snapshot;
class Performance {
public:
    Performance();
    ~Performance();
    void draw_overview(std::span<const DiskRate> disk_rates, bool disk_loss, bool disk_capture);
    void set_network_source(std::shared_ptr<const Snapshot> source);
    bool draw_activity();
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

