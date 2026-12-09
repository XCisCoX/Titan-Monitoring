#include "Dashboard/PacketTcp.hpp"

#include <algorithm>
#include <bit>
#include <limits>
#include <utility>

namespace titan::dashboard {
namespace {

using Bytes = std::span<const std::uint8_t>;
constexpr std::size_t max_payload = 16u * 1024u * 1024u;
constexpr std::size_t max_segments = 65'536;
constexpr std::uint8_t fin_flag = 1u, syn_flag = 2u, rst_flag = 4u, ack_flag = 16u;

std::uint16_t wire16(Bytes bytes, std::size_t offset) {
    return static_cast<std::uint16_t>((bytes[offset] << 8) | bytes[offset + 1]);
}

std::uint32_t wire32(Bytes bytes, std::size_t offset) {
    return (std::uint32_t{wire16(bytes, offset)} << 16) | wire16(bytes, offset + 2);
}

struct Link {
    Bytes ip;
    std::size_t offset{};
    std::uint8_t version{};
    std::array<std::uint32_t, 4> vlans{};
    std::size_t vlan_count{};
};

std::uint8_t loop_version(std::uint32_t family) {
    if (family == 2) return 4;
    // Platform AF_INET6 values observed in BSD, Linux, and Windows captures.
    if (family == 10 || family == 23 || family == 24 || family == 28 || family == 30) return 6;
    return 0;
}

std::optional<Link> link_payload(Bytes bytes, int link_type) {
    Link link{};
    switch (link_type) {
    case 1: { // Ethernet
        if (bytes.size() < 14) return std::nullopt;
        auto protocol = wire16(bytes, 12);
        link.offset = 14;
        while (protocol == 0x8100 || protocol == 0x88a8 || protocol == 0x9100) {
            if (link.vlan_count == link.vlans.size() || bytes.size() - link.offset < 4) {
                return std::nullopt;
            }
            const auto vid = wire16(bytes, link.offset) & 0x0fffu;
            link.vlans[link.vlan_count++] = (std::uint32_t{protocol} << 16) | vid;
            protocol = wire16(bytes, link.offset + 2);
            link.offset += 4;
        }
        if (protocol == 0x0800) link.version = 4;
        else if (protocol == 0x86dd) link.version = 6;
        else return std::nullopt;
        break;
    }
    case 0: // LINKTYPE_NULL, capture host byte order
    case 108: { // LINKTYPE_LOOP, network byte order
        if (bytes.size() < 4) return std::nullopt;
        link.offset = 4;
        const auto family = wire32(bytes, 0);
        link.version = loop_version(family);
        if (link_type == 0 && !link.version) link.version = loop_version(std::byteswap(family));
        if (!link.version) return std::nullopt;
        break;
    }
    case 12:  // DLT_RAW in live Windows capture
    case 101: // LINKTYPE_RAW in a capture file
        break;
    case 228: link.version = 4; break;
    case 229: link.version = 6; break;
    default: return std::nullopt;
    }
    link.ip = bytes.subspan(link.offset);
    if (link.ip.empty()) return std::nullopt;
    const std::uint8_t version = link.ip.front() >> 4;
    if (link.version && link.version != version) return std::nullopt;
    link.version = version;
    return link;
}

struct Endpoint {
    std::array<std::uint8_t, 16> address{};
    std::uint16_t port{};
    bool operator==(const Endpoint&) const = default;
};

struct Segment {
    Endpoint source;
    Endpoint destination;
    std::array<std::uint32_t, 4> vlans{};
    std::size_t vlan_count{};
    std::uint8_t ip_version{};
    std::uint8_t flags{};
    std::uint32_t sequence{};
    std::uint32_t acknowledgement{};
    std::size_t declared_payload{};
    std::size_t frame_payload_offset{};
    Bytes captured_payload;

    [[nodiscard]] bool syn() const { return (flags & syn_flag) != 0; }
    [[nodiscard]] bool ack() const { return (flags & ack_flag) != 0; }
    [[nodiscard]] bool fin() const { return (flags & fin_flag) != 0; }
    [[nodiscard]] bool rst() const { return (flags & rst_flag) != 0; }
    [[nodiscard]] std::uint32_t first_byte() const { return sequence + (syn() ? 1u : 0u); }
};

bool ipv6_tcp_offset(Bytes ip, std::size_t declared, std::size_t& offset) {
    std::uint8_t protocol = ip[6];
    offset = 40;
    for (unsigned count = 0; count <= 16; ++count) {
        if (protocol == 6) return true;
        if (offset > declared || declared - offset < 2 ||
            offset > ip.size() || ip.size() - offset < 2) return false;
        std::size_t length{};
        switch (protocol) {
        case 0: case 43: case 60: // Hop-by-hop, Routing, Destination options
            length = (std::size_t{ip[offset + 1]} + 1) * 8;
            break;
        case 44: // Atomic fragments contain a complete transport segment.
            if (declared - offset < 8 || ip.size() - offset < 8 || wire16(ip, offset + 2) != 0) {
                return false;
            }
            length = 8;
            break;
        case 51: // Authentication Header
            if (ip[offset + 1] < 1) return false;
            length = (std::size_t{ip[offset + 1]} + 2) * 4;
            break;
        default: return false;
        }
        if (length > declared - offset || length > ip.size() - offset) return false;
        protocol = ip[offset];
        offset += length;
    }
    return false;
}

bool read_tcp_header(Segment& segment, Bytes tcp, std::size_t declared, std::size_t offset) {
    if (tcp.size() < 20) return false;
    const auto header = static_cast<std::size_t>(tcp[12] >> 4) * 4;
    if (header < 20 || header > tcp.size() || header > declared) return false;
    segment.source.port = wire16(tcp, 0);
    segment.destination.port = wire16(tcp, 2);
    if (!segment.source.port || !segment.destination.port || segment.source == segment.destination) return false;
    segment.sequence = wire32(tcp, 4);
    segment.acknowledgement = wire32(tcp, 8);
    segment.flags = tcp[13];
    if (segment.syn() && (segment.fin() || segment.rst())) return false;
    segment.declared_payload = declared - header;
    segment.frame_payload_offset = offset + header;
    segment.captured_payload = tcp.subspan(header);
    return true;
}

std::optional<Segment> parse_segment(TcpTransportView view) {
    if (view.ip_version != 4 && view.ip_version != 6) return std::nullopt;
    Segment segment{};
    segment.ip_version = static_cast<std::uint8_t>(view.ip_version);
    segment.source.address = view.source;
    segment.destination.address = view.destination;
    const auto tcp = view.bytes.first(std::min<std::size_t>(view.bytes.size(), view.indicated));
    if (!read_tcp_header(segment, tcp, view.indicated, 0) || segment.source.port != view.source_port ||
        segment.destination.port != view.destination_port) return std::nullopt;
    return segment;
}

std::optional<Segment> parse_segment(TcpPacketView view) {
    const auto link = link_payload(view.bytes, view.link_type);
    if (!link) return std::nullopt;
    const auto ip = link->ip;
    Segment segment{};
    segment.ip_version = link->version;
    segment.vlan_count = link->vlan_count;
    segment.vlans = link->vlans;
    std::size_t tcp_offset{};
    std::size_t declared{};
    if (link->version == 4) {
        if (ip.size() < 20 || ip[9] != 6 || (wire16(ip, 6) & 0x3fffu)) return std::nullopt;
        tcp_offset = static_cast<std::size_t>(ip.front() & 0x0f) * 4;
        if (tcp_offset < 20) return std::nullopt;
        declared = wire16(ip, 2);
        std::copy_n(ip.begin() + 12, 4, segment.source.address.begin());
        std::copy_n(ip.begin() + 16, 4, segment.destination.address.begin());
    } else if (link->version == 6) {
        if (ip.size() < 40 || wire16(ip, 4) == 0) return std::nullopt;
        declared = 40u + wire16(ip, 4);
        if (!ipv6_tcp_offset(ip, declared, tcp_offset)) return std::nullopt;
        std::copy_n(ip.begin() + 8, 16, segment.source.address.begin());
        std::copy_n(ip.begin() + 24, 16, segment.destination.address.begin());
    } else {
        return std::nullopt;
    }

    const auto captured = std::min(ip.size(), declared);
    if (tcp_offset > captured || captured - tcp_offset < 20) return std::nullopt;
    const auto tcp = ip.subspan(tcp_offset, captured - tcp_offset);
    if (!read_tcp_header(segment, tcp, declared - tcp_offset, link->offset + tcp_offset)) return std::nullopt;
    return segment;
}

std::int64_t sequence_delta(std::uint32_t value, std::uint32_t reference) {
    const std::uint32_t distance = value - reference;
    if (distance <= static_cast<std::uint32_t>(std::numeric_limits<std::int32_t>::max())) {
        return distance;
    }
    return static_cast<std::int64_t>(distance) - (std::int64_t{1} << 32);
}

struct Stored {
    std::uint32_t sequence{};
    std::uint32_t frame{};
    std::size_t declared{};
    std::vector<std::uint8_t> payload;
};

struct Syn {
    std::uint32_t sequence{};
    std::uint32_t acknowledgement{};
    std::uint32_t data{};
    bool acknowledges{};
};

struct Direction {
    std::optional<Syn> syn;
    std::optional<std::uint32_t> fin_sequence;
    std::optional<std::uint32_t> highest_ack;
    std::vector<Stored> segments;
    std::size_t stored_bytes{};
    bool limited{};
};

bool valid_syn_ack(std::uint32_t acknowledgement, const Syn& peer) {
    const std::uint32_t credited_data = acknowledgement - (peer.sequence + 1u);
    return credited_data <= peer.data;
}

struct Generation {
    std::array<Direction, 2> directions;
    std::uint32_t first_frame{};
    std::uint32_t last_frame{};
    bool saw_initial_syn{};
    bool saw_non_syn{};
    bool saw_non_syn_data{};
    bool closed{};
    bool ambiguous{};

    [[nodiscard]] bool boundary(const Segment& packet, std::size_t direction) const {
        if (!first_frame) return false;
        if (!packet.syn()) {
            if (!closed || !packet.declared_payload || packet.rst()) return false;
            const auto& stream = directions[direction];
            const auto end = packet.first_byte() + static_cast<std::uint32_t>(packet.declared_payload);
            return !stream.fin_sequence || sequence_delta(end, *stream.fin_sequence) > 0;
        }
        if (closed) return true;
        const auto& other = directions[direction ^ 1u].syn;
        if (const auto& own = directions[direction].syn) {
            return own->sequence != packet.sequence ||
                (!packet.ack() && saw_non_syn_data) ||
                (packet.ack() && other && !valid_syn_ack(packet.acknowledgement, *other));
        }
        if (!other) return saw_non_syn;
        if (packet.ack()) return !valid_syn_ack(packet.acknowledgement, *other);
        const Syn incoming{packet.sequence, 0, static_cast<std::uint32_t>(packet.declared_payload), false};
        return saw_non_syn || (other->acknowledges && !valid_syn_ack(other->acknowledgement, incoming));
    }

    void add(const Segment& packet, std::size_t direction, std::uint32_t frame) {
        if (!first_frame) first_frame = frame;
        last_frame = frame;

        auto& stream = directions[direction];
        auto& peer = directions[direction ^ 1u];
        if (packet.syn()) {
            if (!stream.syn) {
                stream.syn = {packet.sequence, packet.acknowledgement,
                              static_cast<std::uint32_t>(packet.declared_payload), packet.ack()};
            }
            if (!packet.ack()) saw_initial_syn = true;
        } else {
            saw_non_syn = true;
            saw_non_syn_data = saw_non_syn_data || (packet.declared_payload > 0 && !packet.rst());
        }
        if (packet.ack() && !packet.rst() &&
            (!peer.highest_ack || sequence_delta(packet.acknowledgement, *peer.highest_ack) > 0)) {
            peer.highest_ack = packet.acknowledgement;
        }
        if (packet.fin()) {
            const auto position = packet.first_byte() + static_cast<std::uint32_t>(packet.declared_payload);
            if (stream.fin_sequence && *stream.fin_sequence != position) ambiguous = true;
            else stream.fin_sequence = position;
        }
        closed = closed || packet.rst() || (stream.fin_sequence && peer.fin_sequence);
        if (!packet.declared_payload || packet.rst() || stream.limited) return;
        if (stream.segments.size() == max_segments ||
            packet.captured_payload.size() > max_payload - stream.stored_bytes) {
            stream.limited = true;
            return;
        }
        stream.segments.push_back({packet.first_byte(), frame, packet.declared_payload,
                                  {packet.captured_payload.begin(), packet.captured_payload.end()}});
        stream.stored_bytes += packet.captured_payload.size();
    }
};

struct Stream {
    TcpDirection output;
    std::optional<std::uint32_t> reference;
    std::int64_t origin{};
};

void trim_stream(TcpDirection& output, std::size_t length) {
    output.bytes.resize(length);
    while (!output.spans.empty() && output.spans.back().begin >= length) output.spans.pop_back();
    if (!output.spans.empty()) output.spans.back().end = length;
}

Stream assemble(Direction& direction) {
    Stream stream;
    auto& output = stream.output;
    output.begins_at_syn = direction.syn.has_value();
    output.limit_reached = direction.limited;
    if (direction.syn) stream.reference = direction.syn->sequence + 1u;
    else if (!direction.segments.empty()) stream.reference = direction.segments.front().sequence;
    if (!stream.reference) return stream;
    const auto relative = [&](std::uint32_t sequence) {
        return sequence_delta(sequence, *stream.reference);
    };

    std::sort(direction.segments.begin(), direction.segments.end(), [&](const Stored& left, const Stored& right) {
        const auto a = relative(left.sequence);
        const auto b = relative(right.sequence);
        return a == b ? left.frame < right.frame : a < b;
    });
    if (!direction.syn && !direction.segments.empty()) {
        stream.origin = relative(direction.segments.front().sequence);
    }

    const auto fin = direction.fin_sequence ?
        std::optional<std::int64_t>(relative(*direction.fin_sequence) - stream.origin) : std::nullopt;
    std::int64_t declared_end = 0;
    for (const auto& segment : direction.segments) {
        const auto start = relative(segment.sequence) - stream.origin;
        const auto end = start + static_cast<std::int64_t>(segment.declared);
        declared_end = std::max(declared_end, fin ? std::min(end, *fin) : end);
        if (end <= 0 || (fin && start >= *fin)) continue;
        const auto byte_count = fin ?
            static_cast<std::size_t>(std::min<std::int64_t>(segment.payload.size(), *fin - start)) :
            segment.payload.size();
        const auto leading = static_cast<std::size_t>(std::max<std::int64_t>(0, -start));
        if (leading >= byte_count) continue;
        const auto offset = static_cast<std::size_t>(std::max<std::int64_t>(0, start));
        if (offset > output.bytes.size()) {
            output.gap = true;
            break;
        }
        const auto payload = Bytes(segment.payload).subspan(leading, byte_count - leading);
        const auto overlap = std::min(output.bytes.size() - offset, payload.size());
        const auto previous = Bytes(output.bytes).subspan(offset, overlap);
        const auto difference = std::mismatch(previous.begin(), previous.end(), payload.begin());
        if (difference.first != previous.end()) {
            trim_stream(output, offset + static_cast<std::size_t>(difference.first - previous.begin()));
            output.conflicting_overlap = true;
            break;
        }
        if (overlap < payload.size()) {
            const auto begin = output.bytes.size();
            output.bytes.insert(output.bytes.end(), payload.begin() + overlap, payload.end());
            output.spans.push_back({begin, output.bytes.size(), segment.frame});
        }
    }

    if (fin) declared_end = std::max(declared_end, *fin);
    if (direction.highest_ack && !output.limit_reached) {
        const auto acknowledged = relative(*direction.highest_ack) - stream.origin;
        declared_end = std::max(declared_end, fin ? std::min(acknowledged, *fin) : acknowledged);
    }
    output.gap = output.gap || (!output.conflicting_overlap &&
        static_cast<std::int64_t>(output.bytes.size()) < declared_end);
    return stream;
}

std::optional<TcpSelectedPayload> selected_range(const Stream& stream, const Segment& selected,
                                                Bytes selected_bytes) {
    if (!stream.reference || selected_bytes.empty()) return std::nullopt;
    const auto start = sequence_delta(selected.first_byte(), *stream.reference) - stream.origin;
    const auto skipped = static_cast<std::size_t>(std::max<std::int64_t>(0, -start));
    if (skipped >= selected_bytes.size()) return std::nullopt;
    const auto out_start = static_cast<std::size_t>(std::max<std::int64_t>(0, start));
    if (out_start >= stream.output.bytes.size()) return std::nullopt;
    const auto available = std::min(stream.output.bytes.size() - out_start, selected_bytes.size() - skipped);
    const auto output = Bytes(stream.output.bytes).subspan(out_start, available);
    const auto input = selected_bytes.subspan(skipped, available);
    if (!std::equal(output.begin(), output.end(), input.begin())) return std::nullopt;
    return TcpSelectedPayload{0, out_start, out_start + available, selected.frame_payload_offset + skipped};
}

}

struct TcpReassembler::State {
    State(std::uint32_t frame, std::optional<std::uint64_t> source_interface, std::optional<Segment> segment)
        : selected_frame(frame), interface_identity(source_interface), selected(std::move(segment)) {
        if (!selected_frame) selected.reset();
        if (selected) {
            const auto payload = selected->captured_payload;
            selected_bytes.assign(payload.begin(), payload.end());
            selected->captured_payload = {};
        }
    }

    bool consume(std::uint32_t frame, const std::optional<Segment>& parsed);
    std::uint32_t selected_frame{};
    std::optional<std::uint64_t> interface_identity;
    std::optional<Segment> selected;
    std::vector<std::uint8_t> selected_bytes;
    Generation generation;
    std::uint32_t last_read{};
    bool found{};
    bool changed{};
    bool stopped{};
    bool finished{};
};

TcpReassembler::TcpReassembler(TcpPacketView selected)
    : state_(std::make_unique<State>(selected.frame, selected.interface_identity, parse_segment(selected))) {}
TcpReassembler::TcpReassembler(TcpTransportView selected)
    : state_(std::make_unique<State>(selected.frame, std::nullopt, parse_segment(selected))) {}
TcpReassembler::~TcpReassembler() = default;

bool TcpReassembler::ready() const noexcept {
    return state_->selected.has_value();
}

bool TcpReassembler::consume(TcpPacketView packet) {
    return state_->consume(packet.frame, packet.interface_identity == state_->interface_identity ?
                           parse_segment(packet) : std::nullopt);
}

bool TcpReassembler::consume(TcpTransportView packet) {
    return state_->consume(packet.frame, parse_segment(packet));
}

bool TcpReassembler::State::consume(std::uint32_t frame, const std::optional<Segment>& parsed) {
    if (!selected || stopped || finished) return false;
    if (frame <= last_read) {
        changed = true;
        stopped = true;
        return false;
    }
    last_read = frame;

    const auto& target = *selected;
    const bool compatible = parsed && parsed->ip_version == target.ip_version &&
        parsed->vlan_count == target.vlan_count && parsed->vlans == target.vlans;
    const bool forward = compatible && parsed->source == target.source && parsed->destination == target.destination;
    const bool reverse = compatible && parsed->source == target.destination && parsed->destination == target.source;
    if (frame == selected_frame) {
        const bool same = forward && parsed->sequence == target.sequence &&
            parsed->flags == target.flags && parsed->acknowledgement == target.acknowledgement &&
            parsed->declared_payload == target.declared_payload &&
            parsed->frame_payload_offset == target.frame_payload_offset &&
            std::ranges::equal(parsed->captured_payload, selected_bytes);
        if (!same) {
            changed = true;
            stopped = true;
            return false;
        }
    }
    if (!forward && !reverse) return true;

    const std::size_t direction = forward ? 0 : 1;
    if (generation.boundary(*parsed, direction)) {
        if (found) {
            stopped = true;
            return false;
        }
        generation = {};
    }
    generation.add(*parsed, direction, frame);
    if (frame == selected_frame) found = true;
    return true;
}

TcpReassembly TcpReassembler::finish() {
    auto& state = *state_;
    TcpReassembly result;
    if (!ready() || state.finished) return result;
    state.finished = true;
    if (state.changed) {
        result.status = TcpReassemblyStatus::capture_changed;
        return result;
    }
    if (!state.found) {
        result.status = TcpReassemblyStatus::selected_frame_missing;
        return result;
    }
    auto& generation = state.generation;
    result.status = TcpReassemblyStatus::ready;
    result.first_frame = generation.first_frame;
    result.last_frame = generation.last_frame;
    result.generation_ambiguous = generation.ambiguous || !generation.saw_initial_syn ||
        !generation.directions[0].syn || !generation.directions[1].syn;
    for (std::size_t i = 0; i < result.directions.size(); ++i) {
        auto stream = assemble(generation.directions[i]);
        if (i == 0) result.selected_payload = selected_range(stream, *state.selected, state.selected_bytes);
        result.directions[i] = std::move(stream.output);
    }
    return result;
}

}
