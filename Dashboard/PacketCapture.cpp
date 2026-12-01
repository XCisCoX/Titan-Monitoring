#include "PacketCapture.hpp"

#include <winsock2.h>
#include <windows.h>

#include "Shared/Utf.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstring>
#include <memory>
#include <span>
#include <string_view>
#include <utility>

namespace titan::dashboard {
namespace {

constexpr std::size_t error_capacity = 256;
constexpr std::size_t maximum_filter_bytes = 8192;
constexpr unsigned maximum_snaplen = 262144;
constexpr std::uint32_t unknown_netmask = UINT32_MAX;
constexpr DWORD idle_poll_ms = 25;
constexpr std::string_view local_adapter_prefix = "\\Device\\NPF_";

// The documented Win32 libpcap ABI. The DLL comes from the user's installed
// Npcap distribution. The dashboard neither links to it nor distributes it.
struct Pcap;
struct Instruction;
struct PcapAddress;
struct PcapInterface {
    PcapInterface* next;
    char* name;
    char* description;
    PcapAddress* addresses;
    std::uint32_t flags;
};
struct PcapHeader {
    timeval timestamp;
    std::uint32_t caplen;
    std::uint32_t wirelen;
};
struct BpfProgram {
    unsigned length;
    Instruction* instructions;
};
struct PcapStat {
    unsigned received;
    unsigned dropped;
    unsigned interface_dropped;
    unsigned captured;
    unsigned sent;
    unsigned network_dropped;
};

static_assert(sizeof(timeval) == 8 && sizeof(PcapHeader) == 16);

class Npcap {
public:
    Npcap() = default;
    Npcap(const Npcap&) = delete;
    Npcap& operator=(const Npcap&) = delete;
    ~Npcap() {
        if (module_) {
            FreeLibrary(module_);
        }
    }

    std::string load() {
        std::array<wchar_t, MAX_PATH> system{};
        const auto count = GetSystemDirectoryW(system.data(), static_cast<UINT>(system.size()));
        if (!count || count >= system.size()) {
            return "Windows did not provide the system directory.";
        }
        std::wstring path(system.data(), count);
        path += L"\\Npcap\\wpcap.dll";
        module_ = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                                       LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!module_) {
            const auto code = GetLastError();
            return "Could not load the optional System32/Npcap/wpcap.dll. Windows error " +
                std::to_string(code) + ".";
        }
        const bool available = bind(find_devices, "pcap_findalldevs") && bind(free_devices, "pcap_freealldevs") &&
            bind(create, "pcap_create") && bind(close, "pcap_close") && bind(activate, "pcap_activate") &&
            bind(set_snaplen, "pcap_set_snaplen") && bind(set_promiscuous, "pcap_set_promisc") &&
            bind(set_timeout, "pcap_set_timeout") && bind(set_nonblocking, "pcap_setnonblock") &&
            bind(datalink, "pcap_datalink") && bind(next, "pcap_next_ex") && bind(get_error, "pcap_geterr") &&
            bind(compile, "pcap_compile") && bind(set_filter, "pcap_setfilter") &&
            bind(free_code, "pcap_freecode") && bind(offline_filter, "pcap_offline_filter");
        bind(get_event, "pcap_getevent");
        bind(statistics, "pcap_stats");
        bind(status_text, "pcap_statustostr");
        return available ? std::string{} : "The installed Npcap DLL is missing required exports.";
    }

    int (__cdecl* find_devices)(PcapInterface**, char*){};
    void (__cdecl* free_devices)(PcapInterface*){};
    Pcap* (__cdecl* create)(const char*, char*){};
    void (__cdecl* close)(Pcap*){};
    int (__cdecl* activate)(Pcap*){};
    int (__cdecl* set_snaplen)(Pcap*, int){};
    int (__cdecl* set_promiscuous)(Pcap*, int){};
    int (__cdecl* set_timeout)(Pcap*, int){};
    int (__cdecl* set_nonblocking)(Pcap*, int, char*){};
    int (__cdecl* datalink)(Pcap*){};
    int (__cdecl* next)(Pcap*, PcapHeader**, const std::uint8_t**){};
    char* (__cdecl* get_error)(Pcap*){};
    int (__cdecl* compile)(Pcap*, BpfProgram*, const char*, int, std::uint32_t){};
    int (__cdecl* set_filter)(Pcap*, BpfProgram*){};
    void (__cdecl* free_code)(BpfProgram*){};
    unsigned (__cdecl* offline_filter)(const BpfProgram*, const PcapHeader*, const std::uint8_t*){};
    HANDLE (__cdecl* get_event)(Pcap*){};
    int (__cdecl* statistics)(Pcap*, PcapStat*){};
    const char* (__cdecl* status_text)(int){};

private:
    template <class Function>
    bool bind(Function& result, const char* name) const {
        result = std::bit_cast<Function>(GetProcAddress(module_, name));
        return result != nullptr;
    }

    HMODULE module_{};
};

std::string with_error(std::string operation, const char* detail) {
    if (detail && *detail) {
        operation += " ";
        operation += ansi_utf8(detail);
    }
    return operation;
}

std::string access_policy() {
    constexpr wchar_t modern[] = L"SYSTEM\\CurrentControlSet\\Services\\npcap\\Parameters";
    constexpr wchar_t legacy[] = L"SYSTEM\\CurrentControlSet\\Services\\npcap";
    DWORD admin_only{};
    DWORD bytes = sizeof(admin_only);
    auto status = RegGetValueW(HKEY_LOCAL_MACHINE, modern, L"AdminOnly", RRF_RT_REG_DWORD,
                               nullptr, &admin_only, &bytes);
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) {
        bytes = sizeof(admin_only);
        status = RegGetValueW(HKEY_LOCAL_MACHINE, legacy, L"AdminOnly", RRF_RT_REG_DWORD,
                              nullptr, &admin_only, &bytes);
    }
    if (status == ERROR_FILE_NOT_FOUND || status == ERROR_PATH_NOT_FOUND) {
        return {};
    }
    if (status != ERROR_SUCCESS) {
        return "Windows could not verify Npcap's access policy.";
    }
    if (admin_only) {
        alignas(DWORD) std::array<std::uint8_t, SECURITY_MAX_SID_SIZE> sid{};
        DWORD length = static_cast<DWORD>(sid.size());
        BOOL administrator{};
        if (!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid.data(), &length) ||
            !CheckTokenMembership(nullptr, sid.data(), &administrator) || !administrator) {
            return "Npcap is restricted to administrators by its installation policy.";
        }
    }
    return {};
}

bool valid_filter(std::string_view filter) noexcept {
    return filter.size() <= maximum_filter_bytes && filter.find('\0') == std::string_view::npos &&
           filter.find_first_not_of(" \t\r\n") != std::string_view::npos;
}

std::string enumerate(const Npcap& api, std::vector<PacketAdapter>& result) {
    PcapInterface* list{};
    std::array<char, error_capacity> detail{};
    const auto status = api.find_devices(&list, detail.data());
    const std::unique_ptr<PcapInterface, decltype(api.free_devices)> devices(list, api.free_devices);
    if (status != 0) {
        return with_error("Npcap adapter enumeration failed.", detail.data());
    }
    for (auto* device = devices.get(); device; device = device->next) {
        const std::string_view name = device->name ? device->name : "";
        if (!name.starts_with(local_adapter_prefix)) {
            continue;
        }
        const auto is_loopback = name == "\\Device\\NPF_Loopback";
        result.push_back({std::string(name), device->description ? ansi_utf8(device->description) : std::string{},
                          is_loopback ? std::optional<int>(0) : std::nullopt});
    }
    return {};
}

class Filter {
public:
    explicit Filter(const Npcap& api) : api_(api) {}
    Filter(const Filter&) = delete;
    Filter& operator=(const Filter&) = delete;
    ~Filter() {
        if (program_.instructions) {
            api_.free_code(&program_);
        }
    }

    std::string apply(Pcap* handle, const std::string& expression) {
        if (!valid_filter(expression)) {
            return "BPF must contain a nonempty expression of at most 8192 bytes.";
        }
        BpfProgram candidate{};
        if (api_.compile(handle, &candidate, expression.c_str(), 1, unknown_netmask) != 0) {
            return with_error("BPF compilation failed.", api_.get_error(handle));
        }
        if (api_.set_filter(handle, &candidate) != 0) {
            auto error = with_error("Npcap could not install the BPF program.", api_.get_error(handle));
            api_.free_code(&candidate);
            return error;
        }
        if (program_.instructions) {
            api_.free_code(&program_);
        }
        program_ = candidate;
        return {};
    }

    bool admits(const PcapHeader& header, const std::uint8_t* bytes) const {
        // Check the effective filter at delivery even when Npcap retained older buffered data.
        return api_.offline_filter(&program_, &header, bytes) != 0;
    }

private:
    const Npcap& api_;
    BpfProgram program_{};
};

using ByteSpan = std::span<const std::uint8_t>;

std::uint16_t be16(ByteSpan bytes, std::size_t offset) noexcept {
    return static_cast<std::uint16_t>((static_cast<unsigned>(bytes[offset]) << 8) | bytes[offset + 1]);
}

std::size_t transport_header(ByteSpan bytes, std::uint8_t protocol) noexcept {
    switch (protocol) {
    case 1:
    case 58: // common ICMP header before message-dependent data
        return std::min<std::size_t>(bytes.size(), 4);
    case 6: // TCP
        if (bytes.size() >= 20) {
            const auto length = static_cast<std::size_t>(bytes[12] >> 4) * 4;
            return length >= 20 ? std::min(bytes.size(), length) : 0;
        }
        return std::min<std::size_t>(bytes.size(), 20);
    case 17: // UDP
        return std::min<std::size_t>(bytes.size(), 8);
    case 132: // SCTP common header
        return std::min<std::size_t>(bytes.size(), 12);
    default:
        return 0;
    }
}

std::size_t ipv4_headers(ByteSpan bytes) noexcept {
    if (bytes.empty() || (bytes[0] >> 4) != 4) {
        return 0;
    }
    const auto header_length = static_cast<std::size_t>(bytes[0] & 15) * 4;
    if (header_length < 20) {
        return 0;
    }
    if (bytes.size() < header_length) {
        return std::min<std::size_t>(bytes.size(), 20);
    }
    const auto total = static_cast<std::size_t>(be16(bytes, 2));
    if (total < header_length) {
        return 20;
    }
    if ((be16(bytes, 6) & 0x1FFF) != 0) {
        return header_length;
    }
    const auto payload = bytes.first(std::min(bytes.size(), total)).subspan(header_length);
    return header_length + transport_header(payload, bytes[9]);
}

std::size_t ipv6_headers(ByteSpan bytes) noexcept {
    if (bytes.empty() || (bytes[0] >> 4) != 6) {
        return 0;
    }
    constexpr std::size_t base_header = 40;
    if (bytes.size() < base_header) {
        return bytes.size();
    }
    const auto payload = static_cast<std::size_t>(be16(bytes, 4));
    if (!payload) {
        return base_header;
    }
    const auto end = std::min(bytes.size(), base_header + payload);
    auto next = bytes[6];
    auto offset = base_header;
    for (unsigned i = 0; i < 8 && end - offset >= 2; ++i) {
        std::size_t length{};
        switch (next) {
        case 0:
        case 43:
        case 60:
            length = (static_cast<std::size_t>(bytes[offset + 1]) + 1) * 8;
            break;
        case 44:
            if (end - offset < 8 || (be16(bytes, offset + 2) & 0xFFF8) != 0) {
                return end - offset < 8 ? offset : offset + 8;
            }
            length = 8;
            break;
        case 51:
            length = (static_cast<std::size_t>(bytes[offset + 1]) + 2) * 4;
            break;
        default:
            return offset + transport_header(bytes.subspan(offset, end - offset), next);
        }
        if (length > end - offset) {
            return offset;
        }
        next = bytes[offset];
        offset += length;
    }
    return offset;
}

std::size_t metadata_size(ByteSpan bytes, int link) noexcept {
    if (link == 0) { // DLT_NULL on Windows
        if (bytes.size() < 4) {
            return bytes.size();
        }
        std::uint32_t family{};
        std::memcpy(&family, bytes.data(), 4);
        const auto ip = bytes.subspan(4);
        return 4 + (family == 2 ? ipv4_headers(ip) : family == 24 ? ipv6_headers(ip) : 0);
    }
    if (link == 12 && !bytes.empty()) { // DLT_RAW on Windows
        return (bytes[0] >> 4) == 4 ? ipv4_headers(bytes) : ipv6_headers(bytes);
    }
    if (link != 1) { // Ethernet
        return 0;
    }
    if (bytes.size() < 14) {
        return bytes.size();
    }
    std::size_t offset = 14;
    auto type = be16(bytes, 12);
    for (unsigned i = 0; i < 8 && (type == 0x8100 || type == 0x88A8 || type == 0x9100); ++i) {
        if (bytes.size() - offset < 4) {
            return offset;
        }
        type = be16(bytes, offset + 2);
        offset += 4;
    }
    const auto ip = bytes.subspan(offset);
    return offset + (type == 0x0800 ? ipv4_headers(ip) : type == 0x86DD ? ipv6_headers(ip) : 0);
}

struct ReadStats {
    const Npcap& api;
    Pcap* handle;
    PacketCaptureStats& output;
    ~ReadStats() {
        PcapStat raw{};
        if (api.statistics && api.statistics(handle, &raw) == 0) {
            output.dropped = raw.dropped;
            // Npcap can return zero when the NIC counter is unavailable.
            if (raw.interface_dropped) {
                output.interface_dropped = raw.interface_dropped;
            }
        }
    }
};

}

std::string enumerate_packet_adapters(std::vector<PacketAdapter>& adapters) {
    adapters.clear();
    if (const auto error = access_policy(); !error.empty()) {
        return error;
    }
    Npcap api;
    if (const auto error = api.load(); !error.empty()) {
        return error;
    }
    return enumerate(api, adapters);
}

std::string capture_packets(const PacketCaptureOptions& options,
                            const std::function<void(const Packet&)>& sink,
                            std::stop_token cancel, PacketCaptureStats& stats,
                            const std::function<std::optional<std::string>()>& changed_filter) {
    stats = {};
    if (cancel.stop_requested()) {
        return {};
    }
    if (!sink || !valid_filter(options.filter) || !options.snaplen || options.snaplen > maximum_snaplen ||
        !std::string_view(options.adapter).starts_with(local_adapter_prefix) ||
        options.adapter.find('\0') != std::string::npos) {
        return "Select a local Npcap adapter, a nonempty BPF expression, and a valid snapshot size.";
    }
    if (const auto error = access_policy(); !error.empty()) {
        return error;
    }
    Npcap api;
    if (const auto error = api.load(); !error.empty()) {
        return error;
    }
    std::vector<PacketAdapter> adapters;
    if (const auto error = enumerate(api, adapters); !error.empty()) {
        return error;
    }
    if (std::ranges::none_of(adapters, [&](const PacketAdapter& adapter) { return options.adapter == adapter.name; })) {
        return "The selected local Npcap adapter is unavailable.";
    }

    std::array<char, error_capacity> detail{};
    const std::unique_ptr<Pcap, decltype(api.close)> handle(api.create(options.adapter.c_str(), detail.data()), api.close);
    if (!handle) {
        return with_error("Npcap could not open the selected adapter.", detail.data());
    }
    const auto snaplen = options.include_payload ? options.snaplen : std::min(options.snaplen, 256U);
    auto* session = handle.get();
    if (api.set_snaplen(session, static_cast<int>(snaplen)) != 0 ||
        api.set_promiscuous(session, 0) != 0 ||
        api.set_timeout(session, static_cast<int>(idle_poll_ms)) != 0) {
        return with_error("Npcap rejected the capture settings.", api.get_error(session));
    }
    const auto activated = api.activate(session);
    if (activated < 0) {
        auto detail_text = api.get_error(session);
        if ((!detail_text || !*detail_text) && api.status_text) {
            return with_error("Npcap activation failed.", api.status_text(activated));
        }
        return with_error("Npcap activation failed.", detail_text);
    }
    if (activated > 0) {
        stats.warning = with_error("Npcap reported an activation warning.",
                                  api.status_text ? api.status_text(activated) : api.get_error(session));
    }
    ReadStats on_close{api, session, stats};
    auto expression = options.filter;
    Filter filter(api);
    if (const auto error = filter.apply(session, expression); !error.empty()) {
        return error;
    }
    detail.fill(0);
    if (api.set_nonblocking(session, 1, detail.data()) != 0) {
        return with_error("Npcap could not enable cancellation-safe reads.", detail.data());
    }
    const auto link_type = api.datalink(session);
    if (link_type < 0) {
        return with_error("Npcap could not identify the adapter link type.", api.get_error(session));
    }

    const std::unique_ptr<void, decltype(&CloseHandle)> stop_event(CreateEventW(nullptr, TRUE, FALSE, nullptr),
                                                                 CloseHandle);
    if (!stop_event) {
        return "Windows could not create the packet capture cancellation event.";
    }
    const std::stop_callback stop_signal(cancel, [&] { SetEvent(stop_event.get()); });
    const auto packet_ready = api.get_event ? api.get_event(session) : nullptr;
    auto next_update = std::chrono::steady_clock::now();
    while (!cancel.stop_requested()) {
        if (const auto now = std::chrono::steady_clock::now(); changed_filter && now >= next_update) {
            next_update = now + std::chrono::milliseconds(100);
            if (auto update = changed_filter(); update && *update != expression) {
                if (update->empty()) {
                    return {};
                }
                if (const auto error = filter.apply(session, *update); !error.empty()) {
                    return error;
                }
                expression = std::move(*update);
            }
        }
        PcapHeader* header{};
        const std::uint8_t* data{};
        const auto next = api.next(session, &header, &data);
        if (next == 0) {
            const HANDLE events[]{stop_event.get(), packet_ready};
            const auto status = packet_ready && packet_ready != INVALID_HANDLE_VALUE
                ? WaitForMultipleObjects(2, events, FALSE, idle_poll_ms)
                : WaitForSingleObject(stop_event.get(), idle_poll_ms);
            if (status == WAIT_FAILED) {
                return "Windows could not wait for the next packet capture event.";
            }
            continue;
        }
        if (next < 0) {
            return cancel.stop_requested() ? std::string{} :
                with_error("Npcap stopped returning live packets.", api.get_error(session));
        }
        if (cancel.stop_requested()) {
            break;
        }
        if (!header || !data || header->caplen > snaplen || header->caplen > header->wirelen ||
            header->timestamp.tv_usec < 0 || header->timestamp.tv_usec >= 1000000) {
            ++stats.malformed;
            continue;
        }
        if (!filter.admits(*header, data)) {
            continue;
        }
        const ByteSpan raw(data, header->caplen);
        const auto visible_bytes = options.include_payload ? raw.size() : metadata_size(raw, link_type);
        Packet packet;
        packet.unix_microseconds = static_cast<std::int64_t>(header->timestamp.tv_sec) * 1000000 +
            header->timestamp.tv_usec;
        packet.bytes.assign(raw.begin(), raw.begin() + static_cast<std::ptrdiff_t>(visible_bytes));
        packet.wire_length = header->wirelen;
        packet.captured_length = header->caplen;
        packet.link_type = link_type;
        packet.truncated = packet.captured_length < packet.wire_length;
        packet.payload_omitted = visible_bytes < raw.size();
        ++stats.packets;
        stats.bytes += packet.wire_length;
        stats.truncated += packet.truncated;
        sink(packet);
    }
    return {};
}

}
