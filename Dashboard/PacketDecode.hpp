#pragma once

#include "Dashboard/PacketTcp.hpp"

#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <stop_token>
#include <string>

namespace titan::dashboard {

enum class PacketDecodeStatus { success, unavailable, invalid_input, cancelled };

struct PacketDecodeResult {
    PacketDecodeStatus status;
    std::string text;
    std::string diagnostic;
    bool truncated{};
    std::size_t authenticated_records{}, application_bytes{};
};

// Run on a worker. Diagnostics and decoded bytes are returned in memory.
PacketDecodeResult decode_packet(const std::filesystem::path& capture, std::uint32_t frame,
                                 const std::filesystem::path& key_log = {}, std::stop_token stop = {});
PacketDecodeResult decode_live_packet(TcpTransportView selected, std::span<const TcpTransportView> packets,
                                      const std::filesystem::path& key_log, bool capture_limited,
                                      std::stop_token stop = {});

}
