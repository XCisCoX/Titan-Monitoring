#pragma once

#include "Dashboard/ProcessActions.hpp"

#include <cstddef>
#include <string>

namespace titan::dashboard {

enum class PacketFlowStatus {
    ready,
    invalid_identity,
    changed,
    access_denied,
    windows_error,
    no_flows,
    filter_limit
};

struct PacketFlowFilter {
    PacketFlowStatus status{PacketFlowStatus::windows_error};
    DWORD error{};
    std::string bpf;
    std::size_t tcp_flows{};
    std::size_t skipped_flows{};

    [[nodiscard]] explicit operator bool() const noexcept {
        return status == PacketFlowStatus::ready && !bpf.empty();
    }
};

// The IP Helper tables identify the process that bound each connection. This
// snapshot cannot establish packet ownership after a tuple is reused. Revalidate
// during collection and pause if the target or its filter changes.
// Coverage is concrete TCP connections. UDP tables lack remote peers and
// exclusive-binding information. Scoped addresses require interface metadata.
// A no_flows result has no filter. Keep packet collection paused for that result.
[[nodiscard]] PacketFlowFilter packet_flow_filter(ProcessIdentity process);

}
