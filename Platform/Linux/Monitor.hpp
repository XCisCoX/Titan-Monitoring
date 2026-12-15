#pragma once
#include "Dashboard/ReportData.hpp"
#include "Platform/Linux/Protocol.hpp"
#include <atomic>
#include <deque>
#include <filesystem>
#include <map>
#include <memory>
#include <thread>

namespace titan::linux_monitor {
struct ViewSnapshot {
    std::shared_ptr<const dashboard::ReportData> report;
    std::deque<Event> rows;
    std::map<std::uint64_t, Event> endpoints;
    std::map<std::string, Event> modules;
    TraceStats trace;
    std::uint64_t total{}, evicted{}, row_offset{}, packets{};
    double first{}, last{};
    bool finished{}, saved{}, service{}, offline{};
    std::filesystem::path recording;
    std::string error, source;
};
class Monitor {
public:
    explicit Monitor(std::string socket, unsigned categories = default_categories, std::filesystem::path recording = {});
    Monitor(std::filesystem::path report, double through, std::uint64_t row_offset);
    ~Monitor();
    void stop();
    std::shared_ptr<const ViewSnapshot> snapshot() const { return snapshot_.load(); }
private:
    void live(const std::string& socket, unsigned categories, const std::filesystem::path& recording, std::stop_token stop);
    void replay(const std::filesystem::path& report, double through, std::uint64_t offset, std::stop_token stop);
    std::atomic<std::shared_ptr<const ViewSnapshot>> snapshot_;
    std::atomic_int socket_{-1};
    std::jthread worker_;
};
}
