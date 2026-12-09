#include "Dashboard/PacketDecode.hpp"
#include "Dashboard/PacketFile.hpp"
#include "Dashboard/PacketTcp.hpp"
#include "Dashboard/TlsRecords.hpp"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <optional>
#include <vector>

namespace titan::dashboard {
namespace {

constexpr std::size_t key_log_limit = 4 * 1024 * 1024;
constexpr std::size_t raw_limit = 4096;

struct SensitiveBuffer {
    std::vector<std::uint8_t> bytes;
    ~SensitiveBuffer() {
        if (!bytes.empty()) SecureZeroMemory(bytes.data(), bytes.size());
    }
};

std::optional<std::filesystem::path> local_file(const std::filesystem::path& path) {
    if (!path.is_absolute()) return {};
    HANDLE file = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    struct Close { HANDLE file; ~Close() { CloseHandle(file); } } close{file};
    BY_HANDLE_FILE_INFORMATION info{};
    if (GetFileType(file) != FILE_TYPE_DISK || !GetFileInformationByHandle(file, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return {};
    std::wstring name(32768, L'\0');
    const auto size = GetFinalPathNameByHandleW(file, name.data(), static_cast<DWORD>(name.size()), VOLUME_NAME_DOS);
    if (size < 8 || size >= name.size() || !name.starts_with(L"\\\\?\\") || name[5] != L':' || name[6] != L'\\')
        return {};
    name.resize(size);
    const wchar_t drive[]{name[4], L':', L'\\', L'\0'};
    const auto type = GetDriveTypeW(drive);
    if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE && type != DRIVE_RAMDISK) return {};
    return std::filesystem::path(name);
}

bool read_key_log(const std::filesystem::path& path, SensitiveBuffer& output) {
    if (path.empty()) return true;
    const auto file = local_file(path);
    if (!file) return false;
    std::ifstream input(*file, std::ios::binary | std::ios::ate);
    if (!input) return false;
    const auto size = input.tellg();
    if (size <= 0 || size > static_cast<std::streamoff>(key_log_limit)) return false;
    output.bytes.resize(static_cast<std::size_t>(size));
    input.seekg(0);
    return static_cast<bool>(input.read(reinterpret_cast<char*>(output.bytes.data()), size));
}

TcpPacketView tcp_view(const PacketFileFrame& frame) {
    return {frame.bytes, frame.number, frame.link_type, (frame.section << 32) | frame.interface_id};
}

PacketDecodeResult decode_stream(TcpReassembly stream, Bytes external, Bytes embedded, bool capture_limited,
                                std::stop_token stop) {
    if (stop.stop_requested()) return {PacketDecodeStatus::cancelled, {}, {}};
    if (stream.status != TcpReassemblyStatus::ready || !stream.selected_payload)
        return {PacketDecodeStatus::unavailable, {},
            "The selected packet has no contiguous TCP payload available for TLS decryption."};

    const auto& selected = *stream.selected_payload;
    const std::array<Bytes, 2> bytes{stream.directions[0].bytes, stream.directions[1].bytes};
    auto tls = decode_tls_records(bytes, static_cast<unsigned>(selected.direction), selected.begin, selected.end,
                                  external, embedded, stop);
    if (stop.stop_requested()) return {PacketDecodeStatus::cancelled, {}, {}};
    PacketDecodeResult result{PacketDecodeStatus::success, std::move(tls.text), std::move(tls.diagnostic),
                              tls.truncated, tls.authenticated_records, tls.application_bytes};
    if (stream.generation_ambiguous) {
        if (!result.diagnostic.empty()) result.diagnostic += "\n";
        result.diagnostic += "The TCP handshake is incomplete. Connection boundaries are inferred.";
    }
    if (capture_limited || std::ranges::any_of(stream.directions, [](const auto& direction) {
            return direction.gap || direction.conflicting_overlap || direction.limit_reached;
        })) {
        if (!result.diagnostic.empty()) result.diagnostic += "\n";
        result.diagnostic += "Only complete records from the available TCP prefix were decoded.";
    }
    return result;
}

}

PacketDecodeResult decode_live_packet(TcpTransportView selected, std::span<const TcpTransportView> packets,
                                      const std::filesystem::path& key_log, bool capture_limited,
                                      std::stop_token stop) {
    if (stop.stop_requested()) return {PacketDecodeStatus::cancelled, {}, {}};
    TcpReassembler reassembler(selected);
    if (!reassembler.ready())
        return {PacketDecodeStatus::unavailable, {}, "The selected observation is missing a usable TCP header."};
    SensitiveBuffer keys;
    if (key_log.empty() || !read_key_log(key_log, keys))
        return {PacketDecodeStatus::invalid_input, {}, "Choose a readable local TLS key log of 4 MiB or less."};
    for (const auto& packet : packets) {
        if (stop.stop_requested()) return {PacketDecodeStatus::cancelled, {}, {}};
        if (!reassembler.consume(packet)) break;
    }
    return decode_stream(reassembler.finish(), keys.bytes, {}, capture_limited, stop);
}

PacketDecodeResult decode_packet(const std::filesystem::path& capture, std::uint32_t frame,
                                 const std::filesystem::path& key_log, std::stop_token stop) {
    if (stop.stop_requested()) return {PacketDecodeStatus::cancelled, {}, {}};
    if (!frame) return {PacketDecodeStatus::invalid_input, {}, "Select a frame numbered 1 or higher."};
    const auto file = local_file(capture);
    if (!file) return {PacketDecodeStatus::invalid_input, {}, "Select an accessible local capture file."};
    std::vector<std::uint8_t> original;
    std::optional<PacketFileFrame> picked;
    const auto scan = read_packet_file(*file, [&](const PacketFileFrame& item) {
        if (item.number != frame) return true;
        original.assign(item.bytes.begin(), item.bytes.end());
        picked = item;
        picked->bytes = original;
        return false;
    }, {}, stop);
    if (stop.stop_requested()) return {PacketDecodeStatus::cancelled, {}, {}};
    if (!picked) {
        if (scan == PacketReadStatus::limited)
            return {PacketDecodeStatus::unavailable, {}, "This frame is beyond the 64 MiB decoder scan limit."};
        return {PacketDecodeStatus::invalid_input, {}, "The capture is invalid or does not contain this frame."};
    }
    PacketDecodeResult result{PacketDecodeStatus::success, {}, {}};
    char header[170]{};
    std::snprintf(header, sizeof(header), "Frame %u  |  %zu saved bytes  |  %u wire bytes  |  Link type %d\n",
        frame, original.size(), picked->wire_length, picked->link_type);
    std::string raw = header;
    raw += packet_hex(original, raw_limit);
    result.truncated = original.size() > raw_limit;
    TcpReassembler reassembler(tcp_view(*picked));
    if (!reassembler.ready()) {
        result.text = std::move(raw);
        result.diagnostic = "TLS decryption requires a TCP packet with a supported IP and link-layer header.";
        return result;
    }

    SensitiveBuffer external, embedded;
    if (!read_key_log(key_log, external)) {
        result.status = PacketDecodeStatus::invalid_input;
        result.text = std::move(raw);
        result.diagnostic = "Choose a readable local TLS key log of 4 MiB or less.";
        return result;
    }
    bool collect_tcp{true};
    bool keys_limited{};
    const auto reassembly_scan = read_packet_file(*file, [&](const PacketFileFrame& item) {
        if (collect_tcp) collect_tcp = reassembler.consume(tcp_view(item));
        return true;
    }, [&](Bytes keys) {
        if (keys_limited || keys.size() + 1 > key_log_limit - embedded.bytes.size()) {
            keys_limited = true;
            return;
        }
        if (embedded.bytes.empty()) embedded.bytes.reserve(key_log_limit);
        embedded.bytes.insert(embedded.bytes.end(), keys.begin(), keys.end());
        embedded.bytes.push_back('\n');
    }, stop);
    if (stop.stop_requested()) return {PacketDecodeStatus::cancelled, {}, {}};
    result = decode_stream(reassembler.finish(), external.bytes, embedded.bytes,
                           reassembly_scan != PacketReadStatus::success || keys_limited, stop);
    if (result.status == PacketDecodeStatus::cancelled) return result;
    // The raw offline frame remains available even when it contains no TLS payload.
    result.status = PacketDecodeStatus::success;
    if (!result.text.empty()) result.text += "\nCaptured frame bytes\n";
    result.text += raw;
    result.truncated |= original.size() > raw_limit;
    return result;
}

}
