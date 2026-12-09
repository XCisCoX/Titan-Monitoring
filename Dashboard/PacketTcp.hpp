#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace titan::dashboard {

struct TcpPacketView {
    std::span<const std::uint8_t> bytes;
    std::uint32_t frame{};
    int link_type{};
    std::optional<std::uint64_t> interface_identity;
};

struct TcpTransportView {
    std::span<const std::uint8_t> bytes;
    std::uint32_t frame{}, indicated{};
    std::uint16_t ip_version{}, source_port{}, destination_port{};
    std::array<std::uint8_t, 16> source{}, destination{};
};

struct TcpFrameSpan {
    std::size_t begin{};
    std::size_t end{};
    std::uint32_t frame{};
};

struct TcpDirection {
    std::vector<std::uint8_t> bytes;
    std::vector<TcpFrameSpan> spans;
    bool begins_at_syn{};
    bool gap{};
    bool conflicting_overlap{};
    bool limit_reached{};
};

struct TcpSelectedPayload {
    std::size_t direction{};
    std::size_t begin{};
    std::size_t end{};
    std::size_t frame_payload_offset{};
};

enum class TcpReassemblyStatus { ready, invalid_selected_frame, selected_frame_missing, capture_changed };

struct TcpReassembly {
    TcpReassemblyStatus status{TcpReassemblyStatus::invalid_selected_frame};
    std::array<TcpDirection, 2> directions;
    std::optional<TcpSelectedPayload> selected_payload;
    bool generation_ambiguous{};
    std::uint32_t first_frame{};
    std::uint32_t last_frame{};
};

// Direction 0 follows the selected frame's source and destination. Each stream
// contains the contiguous prefix before the first gap or conflicting overlap.
// The caller supplies file order and an interface identity unique within the
// capture. Equal identities identify one observation point.
// TCP sequence ranges are mapped from captured packets. IP fragments, offload
// artifacts, and an unobserved handshake can leave incomplete evidence.
class TcpReassembler {
public:
    explicit TcpReassembler(TcpPacketView selected);
    explicit TcpReassembler(TcpTransportView selected);
    ~TcpReassembler();
    TcpReassembler(const TcpReassembler&) = delete;
    TcpReassembler& operator=(const TcpReassembler&) = delete;

    [[nodiscard]] bool ready() const noexcept;
    // Returns false after the next connection generation or inconsistent input.
    bool consume(TcpPacketView packet);
    bool consume(TcpTransportView packet);
    [[nodiscard]] TcpReassembly finish();

private:
    struct State;
    std::unique_ptr<State> state_;
};

}
