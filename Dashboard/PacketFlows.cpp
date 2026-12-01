#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>

#include "Dashboard/PacketFlows.hpp"

#include <algorithm>
#include <array>
#include <compare>
#include <cstring>
#include <new>
#include <optional>
#include <set>
#include <vector>

namespace titan::dashboard {
namespace {

constexpr std::size_t max_flows = 64;
constexpr DWORD max_table_bytes = 16u * 1024u * 1024u;

struct Handle {
    HANDLE value{};
    ~Handle() { if (value) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit Handle(HANDLE handle = nullptr) noexcept : value(handle) {}
};

struct Endpoint {
    std::array<unsigned char, 16> address{};
    std::uint16_t port{};
    auto operator<=>(const Endpoint&) const = default;
};

struct Flow {
    int family{};
    Endpoint local;
    Endpoint remote;
    auto operator<=>(const Flow&) const = default;
};

PacketFlowFilter failure(PacketFlowStatus status, DWORD error = ERROR_SUCCESS,
                         std::size_t count = 0, std::size_t skipped = 0) {
    return {status, error, {}, count, skipped};
}

PacketFlowFilter windows_failure(DWORD error) {
    return failure(error == ERROR_ACCESS_DENIED ? PacketFlowStatus::access_denied :
                                                    PacketFlowStatus::windows_error, error);
}

DWORD identity_status(HANDLE handle, std::uint64_t expected_creation) {
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(handle, &creation, &exit, &kernel, &user)) return GetLastError();
    const DWORD state = WaitForSingleObject(handle, 0);
    if (state == WAIT_FAILED) return GetLastError();
    return state == WAIT_TIMEOUT && filetime_ticks(creation) == expected_creation ?
        ERROR_SUCCESS : ERROR_NOT_FOUND;
}

struct UserSid {
    alignas(DWORD) std::array<std::byte, SECURITY_MAX_SID_SIZE> storage{};
    [[nodiscard]] PSID get() noexcept { return storage.data(); }
};

DWORD token_user(HANDLE process, UserSid& sid) {
    Handle token;
    if (!OpenProcessToken(process, TOKEN_QUERY, &token.value)) return GetLastError();
    DWORD size{};
    if (GetTokenInformation(token.value, TokenUser, nullptr, 0, &size)) return ERROR_INVALID_DATA;
    const DWORD first_error = GetLastError();
    if (first_error != ERROR_INSUFFICIENT_BUFFER) return first_error;
    if (size < sizeof(TOKEN_USER) || size > 4096) return ERROR_INVALID_DATA;
    std::vector<std::byte> bytes(size);
    if (!GetTokenInformation(token.value, TokenUser, bytes.data(), size, &size)) return GetLastError();
    TOKEN_USER user{};
    std::memcpy(&user, bytes.data(), sizeof(user));
    if (!IsValidSid(user.User.Sid)) return ERROR_INVALID_SID;
    if (!CopySid(static_cast<DWORD>(sid.storage.size()), sid.get(), user.User.Sid)) return GetLastError();
    return ERROR_SUCCESS;
}

template <typename Table, typename Row>
DWORD tcp_rows(ULONG family, std::vector<Row>& rows) {
    DWORD size{};
    DWORD status = GetExtendedTcpTable(nullptr, &size, FALSE, family, TCP_TABLE_OWNER_PID_ALL, 0);
    if (status != ERROR_INSUFFICIENT_BUFFER) {
        return status == ERROR_SUCCESS ? ERROR_INVALID_DATA : status;
    }
    constexpr std::size_t begin = offsetof(Table, table);
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        if (size < begin || size > max_table_bytes) return ERROR_BUFFER_OVERFLOW;
        std::vector<std::byte> bytes(size);
        status = GetExtendedTcpTable(bytes.data(), &size, FALSE, family, TCP_TABLE_OWNER_PID_ALL, 0);
        if (status == ERROR_INSUFFICIENT_BUFFER) continue;
        if (status != ERROR_SUCCESS) return status;

        DWORD count{};
        std::memcpy(&count, bytes.data(), sizeof(count));
        if (size < begin || size > bytes.size() || count > (size - begin) / sizeof(Row)) {
            return ERROR_INVALID_DATA;
        }
        rows.resize(count);
        if (!rows.empty()) std::memcpy(rows.data(), bytes.data() + begin, rows.size() * sizeof(Row));
        return ERROR_SUCCESS;
    }
    return ERROR_RETRY;
}

bool connected(DWORD state) noexcept {
    return state >= MIB_TCP_STATE_SYN_SENT && state <= MIB_TCP_STATE_LAST_ACK;
}

bool usable_v4_endpoint(const Endpoint& endpoint) {
    return endpoint.port != 0 && endpoint.address[0] != 0 && endpoint.address[0] < 224 &&
           !(endpoint.address[0] == 169 && endpoint.address[1] == 254);
}

bool usable_v6_endpoint(const Endpoint& endpoint) {
    const auto& address = endpoint.address;
    const bool link_or_site_local = address[0] == 0xfe && (address[1] & 0x80) != 0;
    return endpoint.port != 0 && address[0] != 0xff && !link_or_site_local &&
           std::ranges::any_of(address, [](unsigned char byte) { return byte != 0; });
}

bool mapped_v4(const Endpoint& endpoint) {
    constexpr std::array<unsigned char, 12> prefix{0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    return std::equal(prefix.cbegin(), prefix.cend(), endpoint.address.cbegin());
}

std::optional<Flow> flow_from(const MIB_TCPROW_OWNER_PID& row) {
    Flow flow{AF_INET, {}, {}};
    std::memcpy(flow.local.address.data(), &row.dwLocalAddr, sizeof(row.dwLocalAddr));
    std::memcpy(flow.remote.address.data(), &row.dwRemoteAddr, sizeof(row.dwRemoteAddr));
    flow.local.port = ntohs(static_cast<u_short>(row.dwLocalPort));
    flow.remote.port = ntohs(static_cast<u_short>(row.dwRemotePort));
    if (!usable_v4_endpoint(flow.local) || !usable_v4_endpoint(flow.remote)) return std::nullopt;
    return flow;
}

std::optional<Flow> flow_from(const MIB_TCP6ROW_OWNER_PID& row) {
    if (row.dwLocalScopeId != 0 || row.dwRemoteScopeId != 0) return std::nullopt;
    Flow flow{AF_INET6, {}, {}};
    std::memcpy(flow.local.address.data(), row.ucLocalAddr, sizeof(row.ucLocalAddr));
    std::memcpy(flow.remote.address.data(), row.ucRemoteAddr, sizeof(row.ucRemoteAddr));
    flow.local.port = ntohs(static_cast<u_short>(row.dwLocalPort));
    flow.remote.port = ntohs(static_cast<u_short>(row.dwRemotePort));
    const bool local_v4 = mapped_v4(flow.local);
    const bool remote_v4 = mapped_v4(flow.remote);
    if (local_v4 != remote_v4) return std::nullopt;
    if (local_v4) {
        flow.family = AF_INET;
        for (auto* endpoint : {&flow.local, &flow.remote}) {
            std::array<unsigned char, 16> address{};
            std::copy_n(endpoint->address.cbegin() + 12, 4, address.begin());
            endpoint->address = address;
            if (!usable_v4_endpoint(*endpoint)) return std::nullopt;
        }
    } else if (!usable_v6_endpoint(flow.local) || !usable_v6_endpoint(flow.remote)) {
        return std::nullopt;
    }
    return flow;
}

Flow undirected(Flow flow) {
    if (flow.remote < flow.local) std::swap(flow.local, flow.remote);
    return flow;
}

template <typename Row>
void collect_owned(const std::vector<Row>& rows, DWORD pid, std::set<Flow>& owned,
                   std::size_t& skipped) {
    for (const auto& row : rows) {
        if (row.dwOwningPid != pid || !connected(row.dwState)) continue;
        if (const auto flow = flow_from(row)) owned.insert(*flow);
        else ++skipped;
    }
}

template <typename Row>
void collect_conflicts(const std::vector<Row>& rows, DWORD pid, const std::set<Flow>& owned,
                       std::set<Flow>& conflicts) {
    for (const auto& row : rows) {
        if (row.dwOwningPid == pid || !connected(row.dwState)) continue;
        if (const auto flow = flow_from(row); flow && owned.contains(*flow)) {
            conflicts.insert(undirected(*flow));
        }
    }
}

void add_direction(std::string& bpf, const char* src, const char* dst,
                   std::uint16_t source_port, std::uint16_t destination_port) {
    bpf += "(src host ";
    bpf += src;
    bpf += " and src port ";
    bpf += std::to_string(source_port);
    bpf += " and dst host ";
    bpf += dst;
    bpf += " and dst port ";
    bpf += std::to_string(destination_port);
    bpf += ')';
}

PacketFlowFilter build_filter(HANDLE target, ProcessIdentity process) {
    UserSid current;
    UserSid owner;
    if (const DWORD error = token_user(GetCurrentProcess(), current); error != ERROR_SUCCESS) {
        return windows_failure(error);
    }
    if (const DWORD error = token_user(target, owner); error != ERROR_SUCCESS) {
        return windows_failure(error);
    }
    if (!EqualSid(current.get(), owner.get())) {
        return failure(PacketFlowStatus::access_denied, ERROR_ACCESS_DENIED);
    }

    std::vector<MIB_TCPROW_OWNER_PID> ipv4;
    std::vector<MIB_TCP6ROW_OWNER_PID> ipv6;
    if (const DWORD error = tcp_rows<MIB_TCPTABLE_OWNER_PID>(AF_INET, ipv4); error != ERROR_SUCCESS) {
        return windows_failure(error);
    }
    if (const DWORD error = tcp_rows<MIB_TCP6TABLE_OWNER_PID>(AF_INET6, ipv6); error != ERROR_SUCCESS) {
        return windows_failure(error);
    }
    if (const DWORD error = identity_status(target, process.creation); error != ERROR_SUCCESS) {
        return error == ERROR_NOT_FOUND ? failure(PacketFlowStatus::changed) : windows_failure(error);
    }

    std::size_t skipped{};
    std::set<Flow> owned;
    collect_owned(ipv4, process.pid, owned, skipped);
    collect_owned(ipv6, process.pid, owned, skipped);
    if (owned.empty()) return failure(PacketFlowStatus::no_flows, ERROR_SUCCESS, 0, skipped);

    std::set<Flow> conflicts;
    collect_conflicts(ipv4, process.pid, owned, conflicts);
    collect_conflicts(ipv6, process.pid, owned, conflicts);
    skipped += conflicts.size();
    std::set<Flow> flows;
    for (const auto& flow : owned) {
        const auto key = undirected(flow);
        if (!conflicts.contains(key)) flows.insert(key);
    }
    if (flows.empty()) return failure(PacketFlowStatus::no_flows, ERROR_SUCCESS, 0, skipped);
    if (flows.size() > max_flows) {
        return failure(PacketFlowStatus::filter_limit, ERROR_BUFFER_OVERFLOW, flows.size(), skipped);
    }

    std::string bpf = "tcp and (";
    bool first = true;
    for (const auto& flow : flows) {
        char local[INET6_ADDRSTRLEN]{};
        char remote[INET6_ADDRSTRLEN]{};
        if (!InetNtopA(flow.family, flow.local.address.data(), local, sizeof(local)) ||
            !InetNtopA(flow.family, flow.remote.address.data(), remote, sizeof(remote))) {
            return windows_failure(static_cast<DWORD>(WSAGetLastError()));
        }
        if (!first) bpf += " or ";
        first = false;
        bpf += flow.family == AF_INET ? "(ip and (" : "(ip6 and (";
        add_direction(bpf, local, remote, flow.local.port, flow.remote.port);
        bpf += " or ";
        add_direction(bpf, remote, local, flow.remote.port, flow.local.port);
        bpf += "))";
    }
    bpf += ')';
    return {PacketFlowStatus::ready, ERROR_SUCCESS, std::move(bpf), flows.size(), skipped};
}

}

PacketFlowFilter packet_flow_filter(ProcessIdentity process) {
    if (process.pid <= 4 || process.creation == 0) {
        return failure(PacketFlowStatus::invalid_identity, ERROR_INVALID_PARAMETER);
    }
    Handle target(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, process.pid));
    if (!target.value) {
        const DWORD error = GetLastError();
        return error == ERROR_INVALID_PARAMETER ? failure(PacketFlowStatus::changed) : windows_failure(error);
    }
    if (const DWORD error = identity_status(target.value, process.creation); error != ERROR_SUCCESS) {
        return error == ERROR_NOT_FOUND ? failure(PacketFlowStatus::changed) : windows_failure(error);
    }
    try {
        return build_filter(target.value, process);
    } catch (const std::bad_alloc&) {
        return windows_failure(ERROR_OUTOFMEMORY);
    }
}

}
