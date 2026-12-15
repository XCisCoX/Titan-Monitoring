#include "Procfs.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <grp.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#ifndef TITAN_VERSION
#define TITAN_VERSION "0.2.0"
#endif
using namespace titan;
using namespace titan::linux_monitor;
namespace {
volatile std::sig_atomic_t stopping{};
void stop(int) { stopping = 1; }
bool privileged(uid_t uid) {
    if (uid == 0) return true;
    const auto* group = getgrnam("titan-monitor");
    if (!group) return false;
    const auto target = group->gr_gid;
    const auto* user = getpwuid(uid);
    if (!user) return false;
    const std::string name = user->pw_name;
    int count{}; getgrouplist(name.c_str(), user->pw_gid, nullptr, &count);
    if (count < 1 || count > 65536) return false;
    std::vector<gid_t> groups(static_cast<std::size_t>(count));
    if (getgrouplist(name.c_str(), user->pw_gid, groups.data(), &count) < 0) return false;
    return std::find(groups.begin(), groups.begin() + count, target) != groups.begin() + count;
}
struct Client {
    int fd{-1}; uid_t uid{}; bool full{}, ready{};
    std::int64_t connected{};
    Request request;
    std::size_t request_bytes{}, sent{};
    std::uint64_t dropped{}, packet_origin{};
    std::vector<unsigned char> output;
};
void enqueue(Client& client, std::span<const Event> events, std::int64_t origin, std::uint64_t packet_drops = 0) {
    auto encoded = frame(events, origin, client.dropped + ((client.request.categories & 2048) ? packet_drops - client.packet_origin : 0));
    if (client.output.size() - client.sent + encoded.size() > 4 * maximum_frame) {
        client.dropped += events.size(); return;
    }
    if (client.sent) {
        client.output.erase(client.output.begin(), client.output.begin() + static_cast<std::ptrdiff_t>(client.sent)); client.sent = 0;
    }
    client.output.insert(client.output.end(), encoded.begin(), encoded.end());
}
void send_sample(Client& client, const SampleBatch& sample, std::int64_t origin, std::uint64_t packet_drops) {
    std::vector<Event> selected;
    for (const auto& event : sample.events) {
        if (!category_selected(event, client.request.categories)) continue;
        if (!client.full && event.pid != unknown_id &&
            (!sample.owners.contains(event.pid) || sample.owners.at(event.pid) != client.uid)) continue;
        selected.push_back(select_categories(event, client.request.categories));
        if (selected.size() == 128) { enqueue(client, selected, origin, packet_drops); selected.clear(); }
    }
    if (!selected.empty()) enqueue(client, selected, origin, packet_drops);
}
}
int main(int argc, char** argv) {
    std::string path = "/run/titan-monitor/collector.sock";
    for (int i = 1; i < argc; ++i) {
        const std::string_view option(argv[i]);
        if (option == "--version") { std::printf("Titan Monitor Linux service %s\n", TITAN_VERSION); return 0; }
        if (option == "--help") { std::puts("TitanService [--socket PATH]\nRead-only Linux monitoring collector. Raw packets are opt-in."); return 0; }
        if (option == "--socket" && i + 1 < argc) path = argv[++i];
        else { std::fputs("Unknown or incomplete service option\n", stderr); return 2; }
    }
    if (path.size() >= sizeof(sockaddr_un::sun_path)) { std::fputs("Collector socket path is too long\n", stderr); return 2; }
    struct stat existing{};
    if (!lstat(path.c_str(), &existing)) {
        // A running collector must never be replaced by a second instance.
        const auto active = connect_service(path);
        if (active >= 0) { close(active); std::fputs("Collector is already running\n", stderr); return 1; }
        if (!S_ISSOCK(existing.st_mode) || existing.st_uid != geteuid() || unlink(path.c_str())) {
            std::fputs("Refusing to replace an unexpected socket path\n", stderr); return 1;
        }
    }
    std::signal(SIGINT, stop); std::signal(SIGTERM, stop); std::signal(SIGPIPE, SIG_IGN);
    const auto listener = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (listener < 0) { std::perror("collector socket"); return 1; }
    sockaddr_un address{}; address.sun_family = AF_UNIX; std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    // General telemetry is UID-scoped. Group authorization is checked on every new connection
    // using the account database so an installing sudo user need not log out and back in.
    if (bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) || chmod(path.c_str(), 0666) || listen(listener, 8)) {
        std::perror("start collector listener"); close(listener); return 1;
    }
    int packets = -1;
    std::vector<Client> clients;
    int result{};
    try {
        ProcfsSampler sampler;
        SampleBatch latest;
        auto next_sample = monotonic_ns();
        std::uint64_t packet_drops{};
        while (!stopping) {
            if (clients.size() < 8) {
                const int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
                if (fd >= 0) {
                    ucred peer{}; socklen_t bytes = sizeof(peer);
                    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &bytes)) close(fd);
                    else { Client client; client.fd = fd; client.uid = peer.uid; client.full = privileged(peer.uid);
                        client.connected = monotonic_ns(); clients.push_back(std::move(client)); }
                }
            }
            for (auto& client : clients) {
                if (!client.ready) {
                    auto* bytes = reinterpret_cast<unsigned char*>(&client.request);
                    const auto received = recv(client.fd, bytes + client.request_bytes, sizeof(Request) - client.request_bytes, MSG_DONTWAIT);
                    if (received > 0) client.request_bytes += static_cast<std::size_t>(received);
                    else if (!received || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { close(client.fd); client.fd = -1; continue; }
                    if (client.request_bytes == sizeof(Request)) {
                        const auto& request = client.request;
                        int error{};
                        if (request.magic != protocol_magic || request.version != protocol_version || request.reserved ||
                            (request.categories & ~supported_categories)) error = EINVAL;
                        if ((request.categories & 2048) && !client.full) error = EACCES;
                        if (!error && (request.categories & 2048) && packets < 0) {
                            packets = socket(AF_PACKET, SOCK_RAW | SOCK_NONBLOCK | SOCK_CLOEXEC, htons(ETH_P_ALL));
                            if (packets < 0) error = errno;
                        }
                        if (error) {
                            const auto message = frame({}, sampler.origin(), 0, error);
                            send(client.fd, message.data(), message.size(), MSG_NOSIGNAL); close(client.fd); client.fd = -1; continue;
                        }
                        client.packet_origin = packet_drops;
                        client.ready = true;
                        // Force a fresh inventory, even when the previous client disconnected long ago.
                        next_sample = 0;
                    } else if (monotonic_ns() - client.connected > 3'000'000'000LL) { close(client.fd); client.fd = -1; continue; }
                }
                if (client.fd >= 0 && client.sent < client.output.size()) {
                    const auto count = send(client.fd, client.output.data() + client.sent, client.output.size() - client.sent, MSG_NOSIGNAL | MSG_DONTWAIT);
                    if (count > 0) client.sent += static_cast<std::size_t>(count);
                    else if (count == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) { close(client.fd); client.fd = -1; continue; }
                    if (client.sent == client.output.size()) { client.output.clear(); client.sent = 0; }
                }
                if (client.fd >= 0 && client.ready) {
                    unsigned char value{}; const auto count = recv(client.fd, &value, 1, MSG_PEEK | MSG_DONTWAIT);
                    if (!count || count > 0 || (count < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                        close(client.fd); client.fd = -1;
                    }
                }
            }
            std::erase_if(clients, [](const Client& client) { return client.fd < 0; });
            const bool wants_packets = std::any_of(clients.begin(), clients.end(), [](const Client& c) { return c.ready && (c.request.categories & 2048); });
            if (!wants_packets && packets >= 0) { close(packets); packets = -1; }
            const auto now = monotonic_ns();
            if (now >= next_sample) {
                const bool threads = std::any_of(clients.begin(), clients.end(), [](const Client& c) { return c.ready && (c.request.categories & 2); });
                const bool endpoints = std::any_of(clients.begin(), clients.end(), [](const Client& c) { return c.ready && (c.request.categories & 16); });
                latest = sampler.sample(threads, endpoints);
                if (packets >= 0) {
                    tpacket_stats stats{}; socklen_t size = sizeof(stats);
                    if (!getsockopt(packets, SOL_PACKET, PACKET_STATISTICS, &stats, &size)) packet_drops += stats.tp_drops;
                }
                for (auto& client : clients) if (client.ready) send_sample(client, latest, sampler.origin(), packet_drops);
                next_sample = now + 1'000'000'000;
            }
            if (packets >= 0) for (unsigned i = 0; i < 64; ++i) {
                std::array<unsigned char, 65536> bytes{}; sockaddr_ll from{}; socklen_t size = sizeof(from);
                const auto count = recvfrom(packets, bytes.data(), bytes.size(), MSG_DONTWAIT | MSG_TRUNC, reinterpret_cast<sockaddr*>(&from), &size);
                if (count <= 0) break;
                Event event; event.kind = Kind::network; event.id = packet_id; event.provider = linux_provider;
                event.raw = monotonic_ns(); event.seconds = (event.raw - sampler.origin()) / 1e9;
                event.value = static_cast<std::uint64_t>(count); event.has_value = true;
                event.peer = static_cast<unsigned>(from.sll_ifindex); event.opcode = from.sll_pkttype;
                event.source_flags = count > static_cast<ssize_t>(bytes.size()) ? 1u : 0u;
                event.name.assign(reinterpret_cast<const char*>(bytes.data()), std::min<std::size_t>(count, bytes.size()));
                for (auto& client : clients) if (client.ready && (client.request.categories & 2048))
                    enqueue(client, std::span<const Event>(&event, 1), sampler.origin(), packet_drops);
            }
            std::vector<pollfd> waits{{listener, POLLIN, 0}};
            if (packets >= 0) waits.push_back({packets, POLLIN, 0});
            for (const auto& client : clients) waits.push_back({client.fd, short(POLLIN | (client.output.empty() ? 0 : POLLOUT)), 0});
            poll(waits.data(), waits.size(), 50);
        }
    } catch (const std::exception& error) { std::fprintf(stderr, "TitanService: %s\n", error.what()); result = 1; }
    for (const auto& client : clients) close(client.fd);
    if (packets >= 0) close(packets);
    close(listener); unlink(path.c_str());
    return result;
}
