#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

namespace titan::dashboard {

struct PacketAdapter {
    std::string name;
    std::string description;
    std::optional<int> link_type;
};

struct Packet {
    std::int64_t unix_microseconds{};
    std::vector<std::uint8_t> bytes;
    std::uint32_t wire_length{};
    std::uint32_t captured_length{};
    int link_type{};
    bool truncated{};
    bool payload_omitted{};
};

struct PacketCaptureOptions {
    std::string adapter;
    std::string filter;
    unsigned snaplen{96};
    bool include_payload{false};
};

struct PacketCaptureStats {
    std::uint64_t packets{};
    std::uint64_t bytes{};
    std::uint64_t truncated{};
    std::uint64_t malformed{};
    std::optional<std::uint32_t> dropped;
    std::optional<std::uint32_t> interface_dropped;
    std::string warning;
};

// Empty error string means success. Enumeration does not activate adapters.
std::string enumerate_packet_adapters(std::vector<PacketAdapter>& adapters);

// Run on a worker. Filters must be nonempty. An empty filter update ends capture.
// The output stats are owned by this invocation until it returns.
std::string capture_packets(const PacketCaptureOptions& options,
                            const std::function<void(const Packet&)>& sink,
                            std::stop_token cancel,
                            PacketCaptureStats& stats,
                            const std::function<std::optional<std::string>()>& changed_filter = {});

}
