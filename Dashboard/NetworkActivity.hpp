#pragma once
#include "Dashboard/Session.hpp"
#include "Dashboard/ProcessActions.hpp"
#include <memory>
#include <functional>
#include <optional>

namespace titan::dashboard {
struct ProcessNetworkScope {
    ProcessIdentity identity;
    std::int64_t first_observed;
    bool operator==(const ProcessNetworkScope&) const = default;
};

// Physical-adapter throughput for the same interval, in megabits per second.
// Transport events and adapter counters cover different traffic (loopback and
// tunnels are only visible to the former), so the workspace can explain a
// difference instead of implying that one of the numbers is wrong.
struct AdapterRate {
    double receive_mbps{}, send_mbps{};
};

class NetworkActivity {
public:
    NetworkActivity();
    ~NetworkActivity();
    using Inspect = std::function<void(std::uint32_t, std::int64_t, const std::string&)>;
    // Resolves a PID to a live process name when the transport event itself did
    // not carry one (for example a process that started before the capture).
    using NameResolver = std::function<std::string(std::uint32_t)>;
    void draw(std::shared_ptr<const Snapshot> snapshot, const Inspect& inspect,
              std::optional<ProcessNetworkScope> process = {}, bool show_heading = true,
              std::optional<AdapterRate> adapter = {}, const NameResolver& resolve_name = {});

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
}

