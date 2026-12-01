#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <stop_token>

namespace titan::dashboard {

enum class PacketReadStatus { success, limited, cancelled, unreadable, malformed };

struct PacketFileFrame {
    std::uint32_t number{};
    std::uint32_t wire_length{};
    double seconds{};
    int link_type{};
    std::span<const std::uint8_t> bytes;
    std::uint64_t section{};
    std::uint32_t interface_id{};
};

// Packet numbers start at one. Sections and interfaces start at zero. Time is
// relative to the first timestamped packet, or NaN when the packet has no time.
// Callback spans expire when the callback returns. False from frame ends a successful read.
PacketReadStatus read_packet_file(
    const std::filesystem::path& path,
    const std::function<bool(const PacketFileFrame&)>& frame,
    const std::function<void(std::span<const std::uint8_t>)>& tls_secrets,
    std::stop_token stop = {});

}
