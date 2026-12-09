#include "Collector/ETW/Decode.hpp"
#include "SDK/TitanInstrumentation.hpp"
#include "Shared/Utf.hpp"
#include "Shared/DriverForward.hpp"
#include <tdh.h>
#include <ws2tcpip.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <optional>
#include <span>

namespace titan {
namespace {
constexpr GUID classic(std::uint32_t tag) {
    return GUID{tag, 0xfe05, 0x11d0, {0x9d,0xda,0x00,0xc0,0x4f,0xd7,0xba,0x7c}};
}

constexpr GUID process = classic(0x3d6fa8d0), thread = classic(0x3d6fa8d1),
    memory = classic(0x3d6fa8d3), disk = classic(0x3d6fa8d4);
constexpr GUID image{0x2cb15d1d,0x5fc1,0x11d2,{0xab,0xe1,0x00,0xa0,0xc9,0x11,0xf5,0x18}};
constexpr GUID file{0x90cbdc39,0x4a3e,0x11d1,{0x84,0xf4,0x00,0x00,0xf8,0x04,0x64,0xe3}};
constexpr GUID registry{0xae53722e,0xc863,0x11d2,{0x86,0x59,0x00,0xc0,0x4f,0xa3,0x21,0xa1}};
constexpr GUID tcp{0x9a280ac0,0xc8e0,0x11d1,{0x84,0xe2,0x00,0xc0,0x4f,0xb9,0x98,0xa2}};
constexpr GUID udp{0xbf3a50c5,0xa9c9,0x4988,{0xa0,0x05,0x2d,0xf0,0xb7,0xc8,0x0f,0x80}};
constexpr GUID stack{0xdef2fe46,0x7bd6,0x4b80,{0xbd,0x94,0xf5,0x7f,0xe2,0x0d,0x0c,0xe3}};
constexpr GUID lost{0x6a399ae0,0x4bc6,0x4de9,{0x87,0x0b,0x36,0x57,0xf8,0x94,0x7e,0x7e}};

using Payload = std::span<const unsigned char>;
template<class T>
bool read(Payload data, std::size_t offset, T& result) {
    if (offset > data.size() || sizeof(T) > data.size() - offset) return false;
    std::memcpy(&result, data.data() + offset, sizeof(T));
    return true;
}

bool pointer(Payload data, std::size_t offset, bool wide, std::uint64_t& result) {
    if (wide) return read(data, offset, result);
    std::uint32_t narrow{};
    if (!read(data, offset, narrow)) return false;
    result = narrow;
    return true;
}

bool unicode_name(Payload data, std::size_t offset, std::string& result) {
    std::wstring name;
    for (std::size_t pos = offset; pos < data.size(); pos += sizeof(wchar_t)) {
        wchar_t ch{};
        if (!read(data, pos, ch)) return false;
        if (!ch) {
            result = utf8(name);
            return true;
        }
        name.push_back(ch);
    }
    return false;
}

ULONG property(EVENT_RECORD& record, const wchar_t* name, unsigned char* output, ULONG capacity) {
    PROPERTY_DATA_DESCRIPTOR descriptor{};
    descriptor.PropertyName = reinterpret_cast<ULONGLONG>(name);
    descriptor.ArrayIndex = ULONG_MAX;
    ULONG size{};
    if (TdhGetPropertySize(&record, 0, nullptr, 1, &descriptor, &size) != ERROR_SUCCESS ||
        !size || size > capacity) return 0;
    return TdhGetProperty(&record, 0, nullptr, 1, &descriptor, size, output) == ERROR_SUCCESS ? size : 0;
}

std::optional<std::uint64_t> number(EVENT_RECORD& record, const wchar_t* name) {
    std::uint64_t value{};
    const auto size = property(record, name, reinterpret_cast<unsigned char*>(&value), sizeof(value));
    if (size == 4 || size == 8) return value;
    return {};
}

std::string endpoint(EVENT_RECORD& record, const wchar_t* address, const wchar_t* port) {
    std::array<unsigned char, 16> binary{};
    const auto size = property(record, address, binary.data(), static_cast<ULONG>(binary.size()));
    char presentation[INET6_ADDRSTRLEN]{};
    if (size != 4 && size != 16) return {};
    if (!InetNtopA(size == 4 ? AF_INET : AF_INET6, binary.data(), presentation, sizeof(presentation)))
        return {};
    unsigned char encoded_port[2]{};
    if (property(record, port, encoded_port, sizeof(encoded_port)) != sizeof(encoded_port))
        return presentation;
    auto label = size == 16 ? "[" + std::string(presentation) + "]" : std::string(presentation);
    label += ":" + std::to_string(unsigned(encoded_port[0]) * 256 + encoded_port[1]);
    return label;
}

std::string name_property(EVENT_RECORD& record, const wchar_t* name, bool wide) {
    std::array<unsigned char, 4096> bytes{};
    const auto size = property(record, name, bytes.data(), static_cast<ULONG>(bytes.size()));
    if (wide) {
        if (size % sizeof(wchar_t)) return {};
        std::wstring name_value;
        for (std::size_t i = 0; i < size; i += sizeof(wchar_t)) {
            wchar_t ch{};
            if (!read(Payload(bytes.data(), size), i, ch) || !ch) break;
            name_value.push_back(ch);
        }
        return utf8(name_value);
    }
    const auto end = std::find(bytes.begin(), bytes.begin() + size, 0);
    return ansi_utf8({reinterpret_cast<const char*>(bytes.data()), static_cast<std::size_t>(end - bytes.begin())});
}

bool lifetime(std::uint8_t opcode) { return opcode >= 1 && opcode <= 4; }
}

const char* kind_name(Kind kind) noexcept {
    switch (kind) {
    case Kind::process_start: return "Process start";
    case Kind::process_end: return "Process end";
    case Kind::thread_start: return "Thread start";
    case Kind::thread_end: return "Thread end";
    case Kind::image_load: return "Image load";
    case Kind::image_unload: return "Image unload";
    case Kind::context_switch: return "Context switch";
    case Kind::thread_ready: return "Thread ready";
    case Kind::sample: return "CPU sample";
    case Kind::disk_read: return "Disk read";
    case Kind::disk_write: return "Disk write";
    case Kind::file: return "File event";
    case Kind::registry: return "Registry event";
    case Kind::network: return "Transport event";
    case Kind::page_fault: return "Page fault";
    case Kind::virtual_memory: return "Virtual memory";
    case Kind::dpc: return "DPC";
    case Kind::isr: return "ISR";
    case Kind::custom: return "Provider event";
    case Kind::stack: return "Stack walk";
    case Kind::loss: return "ETW loss marker";
    case Kind::profile_interval: return "CPU sample interval";
    case Kind::pool_allocate: return "Pool allocation";
    case Kind::pool_free: return "Pool free";
    case Kind::irp_call: return "IRP dispatch";
    case Kind::irp_return: return "IRP dispatch return";
    case Kind::pmc_sample: return "Hardware counter sample";
    case Kind::driver: return "TitanMonitor callback";
    default: return "Unknown";
    }
}

const char* record_quality(const Event& event) noexcept {
    switch (event.kind) {
    case Kind::unknown: return "UNAVAILABLE";
    case Kind::sample:
    case Kind::stack: return "SAMPLED";
    case Kind::pmc_sample: return "SAMPLED";
    case Kind::file:
    case Kind::registry:
    case Kind::network:
    case Kind::loss: return "PARTIAL";
    default: return "DIRECTLY MEASURED";
    }
}

bool decode(EVENT_RECORD& record, Event& event) {
    const auto& header = record.EventHeader;
    const auto& descriptor = header.EventDescriptor;
    event.raw = header.TimeStamp.QuadPart;
    event.provider = header.ProviderId;
    event.activity = header.ActivityId;
    event.opcode = descriptor.Opcode;
    event.version = descriptor.Version;
    event.id = descriptor.Id;
    event.pid = header.ProcessId;
    event.tid = header.ThreadId;
    event.cpu = (header.Flags & EVENT_HEADER_FLAG_PROCESSOR_INDEX)
        ? record.BufferContext.ProcessorIndex : record.BufferContext.ProcessorNumber;
    if (record.UserDataLength && !record.UserData) return false;
    const Payload data(static_cast<const unsigned char*>(record.UserData), record.UserDataLength);
    const auto& provider = event.provider;
    const auto op = event.opcode;
    const bool wide = (header.Flags & EVENT_HEADER_FLAG_32_BIT_HEADER) == 0;
    const std::size_t ptr_size = wide ? 8 : 4;
    if (provider == driver_forward_provider && event.version == 1 && event.id == 1) {
        TITAN_DRIVER_EVENT callback{};
        if (data.size() != sizeof(callback) || !read(data, 0, callback) ||
            !valid_driver_event(callback) || callback.qpc > INT64_MAX) return false;
        const auto id32 = [](std::uint64_t id) {
            return id < unknown_id ? static_cast<std::uint32_t>(id) : unknown_id;
        };
        event.kind = Kind::driver;
        event.opcode = static_cast<std::uint8_t>(callback.kind);
        event.related_raw = static_cast<std::int64_t>(callback.qpc);
        event.pid = id32(callback.pid);
        event.tid = id32(callback.tid);
        event.cpu = callback.cpu_index;
        event.cpu_group = callback.cpu_group;
        event.cpu_number = callback.cpu_number;
        event.source_sequence = callback.sequence;
        event.source_flags = callback.flags;
        event.source_status = callback.status;
        event.peer = id32(callback.related_pid);
        event.value = callback.value;
        event.has_value = callback.kind == TITAN_DRIVER_IMAGE_MAP || callback.kind == TITAN_DRIVER_REGISTRY_POST;
        std::wstring name;
        name.assign(callback.name, callback.name + callback.name_chars);
        event.name = utf8(name);
        return true;
    }
    if (provider == instrumentation::provider && event.version == 1 && event.id >= 1 && event.id <= 4) {
        std::uint16_t size{};
        if (!read(data, 0, event.address) || !read(data, 8, event.value) ||
            !read(data, 16, size) || size > 240 || data.size() != 18u + size) return false;
        event.kind = Kind::custom;
        event.has_value = event.id == 3;
        event.name.assign(reinterpret_cast<const char*>(data.data() + 18), size);
        return true;
    }
    if ((header.Flags & EVENT_HEADER_FLAG_CLASSIC_HEADER) == 0) {
        event.kind = Kind::custom;
        return true;
    }

    if (provider == process && lifetime(op)) {
        const auto pid = number(record, L"ProcessId");
        if (!pid || *pid > UINT32_MAX) return false;
        event.kind = op == 2 ? Kind::process_end : Kind::process_start;
        event.rundown = op >= 3;
        event.pid = static_cast<std::uint32_t>(*pid);
        event.tid = unknown_id;
        const auto parent = number(record, L"ParentId");
        if (parent && *parent <= UINT32_MAX) event.peer = static_cast<std::uint32_t>(*parent);
        event.name = name_property(record, L"ImageFileName", false);
    } else if (provider == thread && lifetime(op) && event.version >= 2 && event.version <= 4) {
        if (!read(data, 0, event.pid) || !read(data, 4, event.tid)) return false;
        event.kind = op == 2 ? Kind::thread_end : Kind::thread_start;
        event.rundown = op >= 3;
    } else if (provider == thread && op == 36 && event.version >= 2 && event.version <= 4) {
        if (!read(data, 0, event.tid) || !read(data, 4, event.peer) ||
            !read(data, 12, event.wait_reason) || !read(data, 14, event.thread_state)) return false;
        event.pid = unknown_id;
        event.kind = Kind::context_switch;
    } else if (provider == thread && op == 50 && event.version >= 2 && event.version <= 4) {
        if (!read(data, 0, event.tid)) return false;
        event.pid = unknown_id;
        event.kind = Kind::thread_ready;
    } else if (provider == image && (lifetime(op) || op == 10)) {
        if (event.version == 2 || event.version == 3) {
            const auto path_offset = 44 + 3 * (ptr_size - 4);
            if (!pointer(data, 0, wide, event.address) || !pointer(data, ptr_size, wide, event.value) ||
                !read(data, 2 * ptr_size, event.pid) || !read(data, 2 * ptr_size + 8, event.image_stamp) ||
                !unicode_name(data, path_offset, event.name)) return false;
        } else {
            const auto pid = number(record, L"ProcessId");
            const auto base = number(record, L"ImageBase");
            const auto size = number(record, L"ImageSize");
            if (!pid || *pid > UINT32_MAX || !base || !size) return false;
            event.pid = static_cast<std::uint32_t>(*pid);
            event.address = *base;
            event.value = *size;
            event.name = name_property(record, L"FileName", true);
        }
        event.tid = unknown_id;
        event.has_value = true;
        event.kind = op == 2 ? Kind::image_unload : Kind::image_load;
        event.rundown = op == 3 || op == 4;
    } else if (provider == performance_provider && op == 46 && event.version == 2) {
        if (!pointer(data, 0, wide, event.address) || !read(data, ptr_size, event.tid)) return false;
        event.pid = unknown_id;
        event.kind = Kind::sample;
    } else if (provider == performance_provider && op == 47 && event.version == 2) {
        if (!pointer(data, 0, wide, event.address) || !read(data, ptr_size, event.tid) ||
            !read(data, ptr_size + 4, event.id) || data.size() < ptr_size + 8) return false;
        event.pid = unknown_id;
        event.kind = Kind::pmc_sample;
    } else if (provider == performance_provider && op >= 72 && op <= 74 && event.version == 2) {
        std::uint32_t source{}, interval{};
        if (!read(data, 0, source) || !read(data, 4, interval) || data.size() < 12) return false;
        if (source == 0) {
            event.kind = Kind::profile_interval;
            event.has_value = true;
            event.value = op == 74 ? 0 : interval;
        }
    } else if (provider == performance_provider && op >= 66 && op <= 69 && event.version == 2) {
        if (!read(data, 0, event.related_raw) || !pointer(data, 8, wide, event.address)) return false;
        event.pid = event.tid = unknown_id;
        event.kind = op == 67 ? Kind::isr : Kind::dpc;
    } else if (provider == pool_provider && op >= 32 && op <= 35 && event.version == 2) {
        if (!read(data, 0, event.source_flags) || !read(data, 4, event.peer) ||
            !pointer(data, 8, wide, event.value) ||
            !pointer(data, 8 + ptr_size, wide, event.address) ||
            data.size() < 8 + 2 * ptr_size + ((op % 2) ? 4 : 0)) return false;
        event.kind = op < 34 ? Kind::pool_allocate : Kind::pool_free;
        event.has_value = true;
    } else if (provider == disk && (op == 34 || op == 35) && event.version >= 2 && event.version <= 3) {
        std::uint32_t match{};
        if (op == 34) {
            std::uint32_t major{};
            if (!read(data, 0, major) || major > UINT16_MAX || !read(data, 4, event.source_flags) ||
                !pointer(data, 8, wide, event.address) ||
                !pointer(data, 8 + 2 * ptr_size, wide, event.source_sequence) ||
                !read(data, 8 + 3 * ptr_size, match)) return false;
            event.id = static_cast<std::uint16_t>(major);
            event.kind = Kind::irp_call;
        } else {
            if (!pointer(data, 0, wide, event.source_sequence) || !read(data, ptr_size, match)) return false;
            event.kind = Kind::irp_return;
        }
        event.value = match;
        event.has_value = true;
    } else if (provider == disk && (op == 10 || op == 11) && event.version <= 3) {
        std::uint32_t bytes{};
        if (!read(data, 8, bytes)) return false;
        event.kind = op == 10 ? Kind::disk_read : Kind::disk_write;
        event.value = bytes;
        event.has_value = true;
        event.pid = event.tid = unknown_id;
        if (const auto tid = number(record, L"IssuingThreadId"); tid && *tid <= UINT32_MAX)
            event.tid = static_cast<std::uint32_t>(*tid);
    } else if (provider == file) {
        event.kind = Kind::file;
        if (op == 0 || op == 32 || op == 35 || op == 36) {
            if (!pointer(data, 0, wide, event.address) || !unicode_name(data, ptr_size, event.name)) return false;
        } else if (op == 67 || op == 68) {
            event.name = op == 67 ? "Read request" : "Write request";
            if (const auto bytes = number(record, L"IoSize")) {
                event.value = *bytes;
                event.has_value = true;
            }
        }
    } else if (provider == tcp || provider == udp) {
        event.kind = Kind::network;
        event.pid = event.tid = unknown_id;
        event.name = provider == tcp ? "TCP" : "UDP";
        if (const auto pid = number(record, L"PID"); pid && *pid <= UINT32_MAX)
            event.pid = static_cast<std::uint32_t>(*pid);
        const auto source = endpoint(record, L"saddr", L"sport");
        const auto destination = endpoint(record, L"daddr", L"dport");
        if (!source.empty() && !destination.empty())
            event.name += " " + source + " -> " + destination;
        if (op == 10 || op == 11 || op == 26 || op == 27) {
            if (const auto value = number(record, L"size")) {
                event.value = *value;
                event.has_value = true;
            }
        }
    } else if (provider == registry) {
        event.kind = Kind::registry;
    } else if (provider == memory) {
        if (op == 98 || op == 99) event.kind = Kind::virtual_memory;
        else if ((op >= 10 && op <= 15) || op == 32) event.kind = Kind::page_fault;
    } else if (provider == stack && op == 32 && event.version == 2) {
        if (!read(data, 0, event.related_raw) || !read(data, 8, event.pid) ||
            !read(data, 12, event.tid) || (data.size() - 16) % ptr_size) return false;
        event.kind = Kind::stack;
        for (std::size_t offset = 16; offset < data.size() && event.frames.size() < 192; offset += ptr_size) {
            std::uint64_t address{};
            if (!pointer(data, offset, wide, address)) return false;
            event.frames.push_back(address);
        }
    } else if (provider == lost && op == 32) {
        event.kind = Kind::loss;
        event.pid = event.tid = unknown_id;
    }
    return true;
}
}

