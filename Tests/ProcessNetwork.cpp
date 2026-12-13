#include "Dashboard/ProcessNetwork.hpp"

#include <array>
#include <cmath>
#include <iostream>

#define CHECK(condition) do { if (!(condition)) { std::cerr << __LINE__ << ": " #condition << '\n'; return 1; } } while (false)

int main() {
    using namespace titan::dashboard;
    Snapshot source;
    source.trace.clock_type = 1;
    source.trace.clock_frequency = 1000;
    source.trace.origin = 100000;
    source.first = 0.;
    source.last = 10.;
    const auto packet = [&](std::uint32_t pid, double seconds, std::uint64_t bytes, bool incoming) {
        NetworkPoint point;
        point.pid = pid;
        point.seconds = seconds;
        point.raw = source.trace.origin + static_cast<std::int64_t>(seconds * 1000.);
        point.bytes = bytes;
        point.incoming = incoming;
        source.network.push_back(point);
    };
    packet(42, 4., 999999, true); // Outside the five-second rate window.
    packet(42, 6., 10240, true);
    packet(42, 8., 5120, false);
    packet(77, 9.5, 2048, true);
    packet(999, 9., 999999, true); // Another process must not affect these rows.
    packet(42, 11., 999999, true); // Do not count future events.
    std::array<ProcessNetworkSample, 3> processes{{{42, 100000}, {77, 109000}, {88, 100000}}};
    sample_process_network(processes, &source, 110000);
    CHECK(processes[0].rx == 2. && processes[0].tx == 1.);
    CHECK(processes[1].rx == 2. && processes[1].tx == 0.);
    CHECK(processes[2].rx == 0. && processes[2].tx == 0.); // A sampled idle process is zero, not unavailable.

    // A reused PID must not inherit its previous owner's traffic.
    processes[0] = {42, 109000};
    sample_process_network(processes, &source, 110000);
    CHECK(processes[0].rx == 0. && processes[0].tx == 0.);

    // When the event buffer is trimmed, divide by the retained interval only.
    source.network_retained_from = 9.;
    processes[1] = {77, 100000};
    sample_process_network(processes, &source, 110000);
    CHECK(processes[1].rx == 2.);

    // Wall-clock QPC keeps old traffic from being displayed forever on an idle trace.
    source.network.clear();
    packet(42, 8., 5120, true);
    processes[0] = {42, 100000};
    sample_process_network(processes, &source, 116000);
    CHECK(processes[0].rx == 0. && processes[0].tx == 0.);

    // New processes need a real interval before a rate can be calculated.
    processes[0] = {42, 109900};
    sample_process_network(processes, &source, 110000);
    CHECK(std::isnan(processes[0].rx) && std::isnan(processes[0].tx));

    // Invalid/offline/failed sources must preserve driver fallback readings.
    const auto fallback_preserved = [&](const Snapshot* input, std::int64_t now = 110000) {
        std::array<ProcessNetworkSample, 1> fallback{{{42, 100000, 3., 4.}}};
        sample_process_network(fallback, input, now);
        return fallback[0].rx == 3. && fallback[0].tx == 4.;
    };
    CHECK(fallback_preserved(nullptr));
    CHECK(fallback_preserved(&source, 100000));
    source.finished = true;
    CHECK(fallback_preserved(&source));
    source.finished = false;
    source.status = ERROR_ACCESS_DENIED;
    CHECK(fallback_preserved(&source));
    source.status = 0;
    source.trace.clock_type = 2;
    CHECK(fallback_preserved(&source));
    source.trace.clock_type = 1;
    source.trace.clock_frequency = 0;
    CHECK(fallback_preserved(&source));
    std::cout << "Per-process TCP/UDP rates, idle intervals, PID reuse and fallback passed.\n";
    return 0;
}
