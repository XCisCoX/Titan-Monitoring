#include "PacketFile.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <fstream>
#include <limits>
#include <optional>
#include <vector>

namespace titan::dashboard {
namespace {

using Bytes = std::span<const std::uint8_t>;
using Status = PacketReadStatus;
constexpr std::uint64_t capture_limit = 64 * 1024 * 1024;
constexpr std::uint64_t block_limit = 4 * 1024 * 1024;
constexpr std::uint64_t packet_limit = 262144;
constexpr std::uint32_t section_type = 0x0A0D0D0A;
constexpr std::uint32_t secrets_type = 0x0A;
constexpr std::uint32_t tls_key_log = 0x544C534B;

struct Consumer {
    const std::function<bool(const PacketFileFrame&)>& frame;
    const std::function<void(Bytes)>& tls_secrets;
    std::stop_token stop;
};

bool read_bytes(std::istream& source, std::span<std::uint8_t> bytes) {
    return bytes.empty() || static_cast<bool>(
        source.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())));
}

Status failed_read(const std::istream& source) {
    return source.bad() ? Status::unreadable : Status::malformed;
}

std::uint64_t number(Bytes bytes, std::size_t offset, std::size_t count, bool little) {
    std::uint64_t result{};
    for (std::size_t i = 0; i < count; ++i) {
        const auto index = little ? offset + count - 1 - i : offset + i;
        result = (result << 8) | bytes[index];
    }
    return result;
}

std::uint64_t padded(std::uint64_t length) {
    return (length + 3) & ~std::uint64_t{3};
}

struct Timestamp {
    std::uint64_t seconds{};
    double subsecond{};
    std::int64_t offset{};
};

double difference(std::uint64_t left, std::uint64_t right) {
    return left >= right ? static_cast<double>(left - right) : -static_cast<double>(right - left);
}

double relative_time(Timestamp time, std::optional<Timestamp>& origin) {
    if (!origin) {
        origin = time;
    }
    constexpr auto sign = std::uint64_t{1} << 63;
    const auto offset = static_cast<std::uint64_t>(time.offset) ^ sign;
    const auto origin_offset = static_cast<std::uint64_t>(origin->offset) ^ sign;
    return difference(time.seconds, origin->seconds) + difference(offset, origin_offset) +
        (time.subsecond - origin->subsecond);
}

struct Resolution {
    std::uint64_t units{1'000'000};
    double extended_units{};

    void set(std::uint8_t encoded) {
        const auto base = encoded & 0x80 ? 2U : 10U;
        const auto exponent = static_cast<unsigned>(encoded & 0x7F);
        const auto limit = base == 2 ? 63U : 19U;
        if (exponent > limit) {
            units = 0;
            extended_units = std::pow(static_cast<double>(base), exponent);
            return;
        }
        units = 1;
        for (unsigned i = 0; i < exponent; ++i) {
            units *= base;
        }
    }

    Timestamp time(std::uint64_t ticks, std::int64_t offset) const {
        if (!units) {
            return {0, static_cast<double>(ticks) / extended_units, offset};
        }
        return {ticks / units, static_cast<double>(ticks % units) / static_cast<double>(units), offset};
    }
};

Status read_pcap(std::istream& source, const Consumer& consumer) {
    std::array<std::uint8_t, 24> header{};
    if (!read_bytes(source, header)) {
        return failed_read(source);
    }
    const auto magic = number(header, 0, 4, false);
    const bool little = magic == 0xD4C3B2A1 || magic == 0x4D3CB2A1;
    const std::uint64_t units = magic == 0xA1B23C4D || magic == 0x4D3CB2A1 ? 1'000'000'000 : 1'000'000;
    if ((!little && magic != 0xA1B2C3D4 && magic != 0xA1B23C4D) ||
        number(header, 4, 2, little) != 2 || number(header, 6, 2, little) != 4) {
        return Status::malformed;
    }
    const auto snap = number(header, 16, 4, little);
    const auto link_type = static_cast<int>(number(header, 20, 4, little) & 0xFFFF);
    std::array<std::uint8_t, 16> metadata{};
    std::vector<std::uint8_t> payload;
    std::optional<Timestamp> origin;
    std::uint64_t consumed = header.size();
    std::uint32_t frame{};
    while (!consumer.stop.stop_requested() && source.peek() != std::char_traits<char>::eof()) {
        if (metadata.size() > capture_limit - consumed) {
            return Status::limited;
        }
        if (!read_bytes(source, metadata)) {
            return failed_read(source);
        }
        consumed += metadata.size();
        const auto seconds = number(metadata, 0, 4, little);
        const auto subsecond = number(metadata, 4, 4, little);
        const auto captured = number(metadata, 8, 4, little);
        const auto wire = number(metadata, 12, 4, little);
        if (captured > wire || captured > packet_limit || (snap && captured > snap) || subsecond >= units) {
            return Status::malformed;
        }
        if (captured > capture_limit - consumed) {
            return Status::limited;
        }
        payload.resize(static_cast<std::size_t>(captured));
        if (!read_bytes(source, payload)) {
            return failed_read(source);
        }
        if (consumer.stop.stop_requested()) {
            return Status::cancelled;
        }
        consumed += captured;
        const auto time = relative_time({seconds, static_cast<double>(subsecond) / static_cast<double>(units), 0},
                                        origin);
        if (consumer.frame && !consumer.frame({++frame, static_cast<std::uint32_t>(wire), time, link_type, payload})) {
            return Status::success;
        }
    }
    return consumer.stop.stop_requested() ? Status::cancelled : source.bad() ? Status::unreadable : Status::success;
}

struct Interface {
    int link_type;
    std::uint32_t snaplen;
    Resolution resolution{};
    std::int64_t offset{};
};

template <class Callback>
bool options(Bytes bytes, bool little, Callback option) {
    while (!bytes.empty()) {
        if (bytes.size() < 4) {
            return false;
        }
        const auto type = number(bytes, 0, 2, little);
        const auto size = number(bytes, 2, 2, little);
        if (type == 0) {
            return size == 0;
        }
        if (padded(size) > bytes.size() - 4 || !option(type, bytes.subspan(4, static_cast<std::size_t>(size)))) {
            return false;
        }
        bytes = bytes.subspan(4 + static_cast<std::size_t>(padded(size)));
    }
    return true;
}

bool ignore_options(Bytes bytes, bool little) {
    return options(bytes, little, [](std::uint64_t, Bytes) { return true; });
}

bool read_interface(Bytes body, bool little, std::vector<Interface>& interfaces) {
    if (body.size() < 8 || interfaces.size() == 4096) {
        return false;
    }
    Interface adapter{static_cast<int>(number(body, 0, 2, little)),
                      static_cast<std::uint32_t>(number(body, 4, 4, little))};
    if (!options(body.subspan(8), little, [&](std::uint64_t type, Bytes value) {
        if (type == 9) {
            if (value.size() != 1) return false;
            adapter.resolution.set(value.front());
        } else if (type == 14) {
            if (value.size() != 8) return false;
            adapter.offset = std::bit_cast<std::int64_t>(number(value, 0, 8, little));
        }
        return true;
    })) {
        return false;
    }
    interfaces.push_back(adapter);
    return true;
}

std::optional<PacketFileFrame> read_frame(Bytes body, bool little, std::uint64_t type,
                                          const std::vector<Interface>& interfaces,
                                          std::optional<Timestamp>& origin) {
    PacketFileFrame frame;
    if (type == 3) {
        if (body.size() < 4 || interfaces.empty()) {
            return std::nullopt;
        }
        const auto& adapter = interfaces.front();
        const auto wire = number(body, 0, 4, little);
        const auto captured = adapter.snaplen ? std::min<std::uint64_t>(adapter.snaplen, wire) : wire;
        if (captured > packet_limit || padded(captured) != body.size() - 4) {
            return std::nullopt;
        }
        frame.wire_length = static_cast<std::uint32_t>(wire);
        frame.seconds = std::numeric_limits<double>::quiet_NaN();
        frame.link_type = adapter.link_type;
        frame.bytes = body.subspan(4, static_cast<std::size_t>(captured));
        return frame;
    }
    if (body.size() < 20) {
        return std::nullopt;
    }
    const auto id = number(body, 0, type == 6 ? 4 : 2, little);
    const auto captured = number(body, 12, 4, little);
    const auto wire = number(body, 16, 4, little);
    if (id >= interfaces.size() || captured > wire || captured > packet_limit ||
        padded(captured) > body.size() - 20 ||
        !ignore_options(body.subspan(20 + static_cast<std::size_t>(padded(captured))), little)) {
        return std::nullopt;
    }
    const auto& adapter = interfaces[static_cast<std::size_t>(id)];
    if (adapter.snaplen && captured > adapter.snaplen) {
        return std::nullopt;
    }
    const auto ticks = (number(body, 4, 4, little) << 32) | number(body, 8, 4, little);
    frame.wire_length = static_cast<std::uint32_t>(wire);
    frame.seconds = relative_time(adapter.resolution.time(ticks, adapter.offset), origin);
    frame.link_type = adapter.link_type;
    frame.bytes = body.subspan(20, static_cast<std::size_t>(captured));
    frame.interface_id = static_cast<std::uint32_t>(id);
    return frame;
}

bool read_secrets(Bytes body, bool little, const Consumer& consumer) {
    if (body.size() < 8) {
        return false;
    }
    const auto type = number(body, 0, 4, little);
    const auto size = number(body, 4, 4, little);
    if (padded(size) > body.size() - 8 ||
        !ignore_options(body.subspan(8 + static_cast<std::size_t>(padded(size))), little)) {
        return false;
    }
    if (type == tls_key_log && size && consumer.tls_secrets) {
        consumer.tls_secrets(body.subspan(8, static_cast<std::size_t>(size)));
    }
    return true;
}

Status read_pcapng(std::istream& source, const Consumer& consumer) {
    std::vector<Interface> interfaces;
    std::array<std::uint8_t, 12> header{};
    std::vector<std::uint8_t> block;
    std::optional<Timestamp> origin;
    std::uint64_t consumed{};
    std::uint64_t sections{};
    std::uint32_t frame_number{};
    bool little{};
    while (!consumer.stop.stop_requested() && source.peek() != std::char_traits<char>::eof()) {
        if (header.size() > capture_limit - consumed) {
            return Status::limited;
        }
        if (!read_bytes(source, header)) {
            return failed_read(source);
        }
        if (number(header, 0, 4, false) == section_type) {
            const auto signature = number(header, 8, 4, false);
            little = signature == 0x4D3C2B1A;
            if (!little && signature != 0x1A2B3C4D) {
                return Status::malformed;
            }
        } else if (!sections) {
            return Status::malformed;
        }
        const auto length = number(header, 4, 4, little);
        if (length < header.size() || length > block_limit || length != padded(length)) {
            return Status::malformed;
        }
        if (length > capture_limit - consumed) {
            return Status::limited;
        }
        block.resize(static_cast<std::size_t>(length));
        std::ranges::copy(header, block.begin());
        if (!read_bytes(source, std::span(block).subspan(header.size()))) {
            return failed_read(source);
        }
        if (consumer.stop.stop_requested()) {
            return Status::cancelled;
        }
        consumed += length;
        if (number(block, block.size() - 4, 4, little) != length) {
            return Status::malformed;
        }
        const auto body = Bytes(block).subspan(8, block.size() - 12);
        const auto type = number(header, 0, 4, little);
        if (type == section_type) {
            if (body.size() < 16 || number(body, 4, 2, little) != 1 ||
                !ignore_options(body.subspan(16), little)) {
                return Status::malformed;
            }
            ++sections;
            interfaces.clear();
        } else if (type == 1) {
            if (!read_interface(body, little, interfaces)) {
                return Status::malformed;
            }
        } else if (type == 2 || type == 3 || type == 6) {
            auto frame = read_frame(body, little, type, interfaces, origin);
            if (!frame) {
                return Status::malformed;
            }
            frame->number = ++frame_number;
            frame->section = sections - 1;
            if (consumer.frame && !consumer.frame(*frame)) {
                return Status::success;
            }
        } else if (type == secrets_type && !read_secrets(body, little, consumer)) {
            return Status::malformed;
        }
    }
    if (consumer.stop.stop_requested()) {
        return Status::cancelled;
    }
    return source.bad() ? Status::unreadable : sections ? Status::success : Status::malformed;
}

}

PacketReadStatus read_packet_file(
    const std::filesystem::path& path,
    const std::function<bool(const PacketFileFrame&)>& frame,
    const std::function<void(std::span<const std::uint8_t>)>& tls_secrets,
    std::stop_token stop) {
    if (stop.stop_requested()) {
        return Status::cancelled;
    }
    std::ifstream source(path, std::ios::binary);
    if (!source) {
        return Status::unreadable;
    }
    std::array<std::uint8_t, 4> magic{};
    if (!read_bytes(source, magic)) {
        return failed_read(source);
    }
    if (!source.seekg(0)) {
        return Status::unreadable;
    }
    const Consumer consumer{frame, tls_secrets, stop};
    return number(magic, 0, 4, false) == section_type ? read_pcapng(source, consumer)
                                                    : read_pcap(source, consumer);
}

}
