#pragma once

#include "Dashboard/ProcessActions.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <span>
#include <stop_token>

namespace titan::dashboard {

struct WfpPacket {
    std::uint64_t qpc{};
    std::uint32_t indicated_bytes{};
    std::uint16_t ip_version{}, protocol{}, local_port{}, remote_port{};
    std::array<std::uint8_t, 16> local{}, remote{};
    std::span<const std::uint8_t> bytes;
    bool inbound{}, transport_header{}, copy_failed{};
};

struct WfpReadStatus {
    std::uint64_t qpc_frequency{}, qpc_origin{};
    std::uint64_t dropped{};
};

// Invoke on a worker. The byte span is valid only during the packet callback.
DWORD capture_wfp(ProcessIdentity target, std::chrono::seconds duration,
                  const std::function<void(const WfpPacket&)>& packet,
                  const std::function<void(const WfpReadStatus&)>& status,
                  std::stop_token stop);

}
