#include <winsock2.h>
#include <ws2tcpip.h>

#include "Dashboard/WfpCapture.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <string_view>
#include <thread>

namespace {

using namespace std::chrono_literals;
using titan::dashboard::ProcessIdentity;
using titan::dashboard::filetime_ticks;

struct Socket {
    SOCKET value = INVALID_SOCKET;
    ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
    explicit operator bool() const { return value != INVALID_SOCKET; }
};

struct Winsock {
    WSADATA data{};
    const int status = WSAStartup(MAKEWORD(2, 2), &data);
    ~Winsock() { if (!status) WSACleanup(); }
};

constexpr std::string_view tcp_bytes = "TITAN controlled TCP loopback payload";
constexpr std::string_view udp_bytes = "TITAN controlled UDP loopback payload";

bool bind_loopback(SOCKET socket, sockaddr_in& address) {
    address = {};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int size = sizeof(address);
    return bind(socket, reinterpret_cast<const sockaddr*>(&address), size) == 0 &&
        getsockname(socket, reinterpret_cast<sockaddr*>(&address), &size) == 0;
}

bool generate_tcp() {
    Socket listener{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    Socket client{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    sockaddr_in address{};
    if (!listener || !client || !bind_loopback(listener.value, address) || listen(listener.value, 1) != 0 ||
        connect(client.value, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0) return false;
    Socket peer{accept(listener.value, nullptr, nullptr)};
    if (!peer) return false;
    std::this_thread::sleep_for(150ms);
    const int length = static_cast<int>(tcp_bytes.size());
    if (send(client.value, tcp_bytes.data(), length, 0) != length) return false;
    if (send(peer.value, tcp_bytes.data(), length, 0) != length) return false;
    std::this_thread::sleep_for(150ms);
    return true;
}

bool generate_udp() {
    Socket listener{socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)};
    Socket client{socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP)};
    sockaddr_in address{};
    if (!listener || !client || !bind_loopback(listener.value, address)) return false;
    const int length = static_cast<int>(udp_bytes.size());
    for (unsigned attempt = 0; attempt < 4; ++attempt) {
        if (sendto(client.value, udp_bytes.data(), length, 0, reinterpret_cast<const sockaddr*>(&address),
                   sizeof(address)) != length) return false;
        std::this_thread::sleep_for(90ms);
    }
    return true;
}

}

int wmain() {
    Winsock sockets;
    if (sockets.status) return 1;
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(GetCurrentProcess(), &creation, &exit, &kernel, &user)) return 2;
    const ProcessIdentity target{GetCurrentProcessId(), filetime_ticks(creation)};

    std::mutex mutex;
    std::condition_variable changed;
    bool ready{}, finished{};
    std::atomic_uint seen_tcp{}, seen_udp{};
    DWORD status{};
    std::jthread receiver([&](std::stop_token stop) {
        status = titan::dashboard::capture_wfp(target, 8s, [&](const auto& packet) {
            std::string_view bytes;
            if (!packet.bytes.empty())
                bytes = {reinterpret_cast<const char*>(packet.bytes.data()), packet.bytes.size()};
            if (packet.ip_version == 4 && packet.protocol == IPPROTO_TCP && bytes.contains(tcp_bytes)) ++seen_tcp;
            if (packet.ip_version == 4 && packet.protocol == IPPROTO_UDP && bytes.contains(udp_bytes)) ++seen_udp;
        }, [&](const auto& info) {
            if (!info.qpc_frequency) return;
            std::lock_guard lock(mutex);
            ready = true;
            changed.notify_all();
        }, stop);
        std::lock_guard lock(mutex);
        finished = true;
        changed.notify_all();
    });

    bool capturing{};
    {
        std::unique_lock lock(mutex);
        changed.wait_for(lock, 10s, [&] { return ready || finished; });
        capturing = ready && !finished;
    }
    if (!capturing) {
        receiver.request_stop();
        receiver.join();
        std::printf("Capture did not start. Windows status %lu.\n", status);
        return 3;
    }

    const bool tcp_sent = generate_tcp();
    const bool udp_sent = generate_udp();
    receiver.join();
    std::printf("TCP payload indications %u. UDP payload indications %u. Windows status %lu.\n",
                seen_tcp.load(), seen_udp.load(), status);
    if (status || !tcp_sent || !udp_sent || !seen_tcp || !seen_udp) return 4;

    const ProcessIdentity stale{target.pid, target.creation + 1};
    std::uint32_t leaked{};
    const auto rejected = titan::dashboard::capture_wfp(stale, 5s, [&](const auto&) { ++leaked; }, {}, {});
    if (!rejected || leaked) return 5;
    std::puts("Stale process identity rejected without delivering packets.");
    return 0;
}
