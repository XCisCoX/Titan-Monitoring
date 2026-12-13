#pragma once

#include "Dashboard/Session.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <unordered_map>

namespace titan::dashboard {

struct ProcessNetworkSample {
    std::uint32_t pid{};
    std::int64_t first_observed{};
    double rx{std::numeric_limits<double>::quiet_NaN()};
    double tx{std::numeric_limits<double>::quiet_NaN()};
};

// Rates are KiB/s, matching the process table and its history. Leave existing
// driver readings intact when a live ETW interval is not available yet.
inline void sample_process_network(std::span<ProcessNetworkSample> processes,
                                   const Snapshot* source, std::int64_t now) {
    if (!source || source->status || source->finished || source->trace.clock_type != 1 ||
        source->trace.clock_frequency <= 0 || source->trace.origin <= 0 || now <= source->trace.origin)
        return;

    const auto frequency = static_cast<double>(source->trace.clock_frequency);
    const double end = static_cast<double>(now - source->trace.origin) / frequency;
    struct Traffic {
        ProcessNetworkSample* process;
        double start;
    };
    std::unordered_map<std::uint32_t, Traffic> traffic;
    traffic.reserve(processes.size());
    for (auto& process : processes) {
        if (process.first_observed <= 0) continue;
        const double observed = static_cast<double>(process.first_observed - source->trace.origin) / frequency;
        const double start = std::max({end - 5., source->first, source->network_retained_from, observed});
        if (end - start < .25) continue;
        process.rx = process.tx = 0.;
        traffic.emplace(process.pid, Traffic{&process, start});
    }
    for (const auto& point : source->network) {
        const auto found = traffic.find(point.pid);
        if (found == traffic.end()) continue;
        const auto& item = found->second;
        // The raw timestamp excludes traffic belonging to a previous PID owner.
        if (point.raw < item.process->first_observed || point.seconds < item.start || point.seconds > end)
            continue;
        auto& rate = point.incoming ? item.process->rx : item.process->tx;
        rate += static_cast<double>(point.bytes) / (1024. * (end - item.start));
    }
}

}
