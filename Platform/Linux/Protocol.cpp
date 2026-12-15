#include "Protocol.hpp"
#include <algorithm>
#include <bit>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

namespace titan::linux_monitor {
namespace {
template<class T> void put(std::vector<unsigned char>& out, const T& value) {
    const auto* bytes = reinterpret_cast<const unsigned char*>(&value);
    out.insert(out.end(), bytes, bytes + sizeof(value));
}
template<class T> bool take(std::span<const unsigned char>& in, T& value) {
    if (in.size() < sizeof(value)) return false;
    std::memcpy(&value, in.data(), sizeof(value)); in = in.subspan(sizeof(value)); return true;
}
}
std::int64_t monotonic_ns() {
    timespec time{};
    if (clock_gettime(CLOCK_MONOTONIC, &time)) throw std::runtime_error("Cannot read the monotonic clock");
    return std::int64_t(time.tv_sec) * 1'000'000'000 + time.tv_nsec;
}
void encode_event(std::vector<unsigned char>& output, const Event& event) {
    static_assert(std::endian::native == std::endian::little);
    if (event.name.size() > 128 * 1024 || event.frames.size() > 256 || !std::isfinite(event.seconds))
        throw std::runtime_error("Linux event exceeds protocol limits");
    put(output, static_cast<std::uint32_t>(event.kind));
    put(output, event.raw); put(output, event.seconds);
    put(output, event.pid); put(output, event.tid); put(output, event.cpu); put(output, event.peer);
    put(output, event.value); put(output, event.address); put(output, event.related_raw);
    put(output, event.source_sequence); put(output, event.source_flags); put(output, event.source_status);
    put(output, event.provider); put(output, event.id); put(output, event.opcode); put(output, event.version);
    put(output, static_cast<std::uint32_t>(event.has_value | (event.rundown << 1)));
    put(output, static_cast<std::uint32_t>(event.name.size()));
    put(output, static_cast<std::uint32_t>(event.frames.size()));
    output.insert(output.end(), event.name.begin(), event.name.end());
    for (auto value : event.frames) put(output, value);
}
bool decode_event(std::span<const unsigned char>& input, Event& event) {
    std::uint32_t kind{}, flags{}, length{}, frames{};
    if (!take(input, kind) || kind > static_cast<unsigned>(Kind::pmc_sample) ||
        !take(input, event.raw) || !take(input, event.seconds) || !std::isfinite(event.seconds) ||
        !take(input, event.pid) || !take(input, event.tid) || !take(input, event.cpu) || !take(input, event.peer) ||
        !take(input, event.value) || !take(input, event.address) || !take(input, event.related_raw) ||
        !take(input, event.source_sequence) || !take(input, event.source_flags) || !take(input, event.source_status) ||
        !take(input, event.provider) || !take(input, event.id) || !take(input, event.opcode) || !take(input, event.version) ||
        !take(input, flags) || flags > 3 || !take(input, length) || length > 128 * 1024 ||
        !take(input, frames) || frames > 256 || length + frames * sizeof(std::uint64_t) > input.size()) return false;
    event.kind = static_cast<Kind>(kind); event.has_value = flags & 1; event.rundown = flags & 2;
    event.name.assign(reinterpret_cast<const char*>(input.data()), length); input = input.subspan(length);
    event.frames.resize(frames);
    for (auto& value : event.frames) if (!take(input, value)) return false;
    return true;
}
std::vector<unsigned char> frame(std::span<const Event> events, std::int64_t origin, std::uint64_t dropped, int error) {
    Header header; header.origin = origin; header.count = static_cast<unsigned>(events.size());
    header.dropped = dropped; header.error = error;
    std::vector<unsigned char> result(sizeof(header));
    for (const auto& event : events) encode_event(result, event);
    if (result.size() - sizeof(header) > maximum_frame) throw std::runtime_error("Linux event batch is too large");
    header.bytes = static_cast<unsigned>(result.size() - sizeof(header));
    std::memcpy(result.data(), &header, sizeof(header));
    return result;
}
int connect_service(const std::string& path) {
    sockaddr_un address{}; address.sun_family = AF_UNIX;
    if (path.size() >= sizeof(address.sun_path)) { errno = ENAMETOOLONG; return -1; }
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    const int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    timeval timeout{3, 0}; setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
    if (connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address))) { const auto error = errno; close(fd); errno = error; return -1; }
    // Reject a user-created replacement for the installed root-owned collector.
    ucred server{}; socklen_t length = sizeof(server);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &server, &length) || (server.uid != 0 && server.uid != geteuid())) {
        close(fd); errno = EACCES; return -1;
    }
    return fd;
}
bool write_all(int fd, std::span<const unsigned char> bytes) {
    while (!bytes.empty()) {
        const auto count = send(fd, bytes.data(), bytes.size(), MSG_NOSIGNAL);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        bytes = bytes.subspan(static_cast<std::size_t>(count));
    }
    return true;
}
bool read_all(int fd, std::span<unsigned char> bytes) {
    while (!bytes.empty()) {
        const auto count = recv(fd, bytes.data(), bytes.size(), 0);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        bytes = bytes.subspan(static_cast<std::size_t>(count));
    }
    return true;
}
bool category_selected(const Event& event, unsigned mask) {
    if (event.id == packet_id && event.kind == Kind::network) return mask & 2048;
    if (event.kind == Kind::network) return mask & 16;
    if (event.kind == Kind::driver) return mask & 256;
    if (event.id == 0x7f03) return mask & 2;
    return true;
}
Event select_categories(Event event, unsigned mask) {
    const auto missing = std::bit_cast<std::uint64_t>(std::numeric_limits<double>::quiet_NaN());
    if (event.id == 0x7f01 && event.frames.size() == 9) {
        for (unsigned i = 0; i < 8; ++i)
            if (!(mask & (i < 2 ? 1u : i < 4 ? 64u : i < 6 ? 4u : 16u))) event.frames[i] = missing;
        if (!(mask & 64)) event.frames[8] = missing;
    } else if (event.id == 0x7f02 && event.frames.size() == 9) {
        for (unsigned i = 0; i < 9; ++i)
            if (!(mask & (i == 0 ? 1u : i == 1 ? 64u : i == 3 || i == 4 ? 16u : 4u))) event.frames[i] = missing;
    }
    if (event.id == 0x7f01 || event.id == 0x7f02) event.source_flags = mask;
    return event;
}
}

namespace titan {
const char* kind_name(Kind kind) noexcept {
    static constexpr const char* names[] = {"Unknown", "Process start", "Process end", "Thread start", "Thread end",
        "Image load", "Image unload", "Context switch", "Thread ready", "CPU sample", "Disk read", "Disk write",
        "File", "Registry", "Network", "Page fault", "Virtual memory", "DPC", "ISR", "Measurement", "Stack",
        "Loss", "Kernel module", "Profile interval", "Pool allocation", "Pool free", "IRP call", "IRP return", "PMC sample"};
    const auto index = static_cast<unsigned>(kind);
    return index < std::size(names) ? names[index] : "Unknown";
}
}
