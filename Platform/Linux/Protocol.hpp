#pragma once
#include "Collector/Trace.hpp"
#include <span>
#include <string>
#include <vector>

namespace titan::linux_monitor {
inline constexpr std::uint32_t protocol_magic = 0x584c4954, protocol_version = 1;
inline constexpr unsigned supported_categories = 1u | 2u | 4u | 16u | 64u | 256u | 2048u;
inline constexpr unsigned default_categories = supported_categories & ~2048u;
inline constexpr std::size_t maximum_frame = 2 * 1024 * 1024;
inline constexpr std::uint16_t endpoint_id = 0x6f01, module_id = 0x6f02, packet_id = 0x6f03;
inline constexpr GUID linux_provider{0x614e2697,0xb035,0x459e,{0x8c,0xa7,0xe7,0x6c,0x49,0x55,0x4e,0x58}};
struct Request { std::uint32_t magic{protocol_magic}, version{protocol_version}, categories{default_categories}, reserved{}; };
struct Header {
    std::uint32_t magic{protocol_magic}, version{protocol_version}, bytes{}, count{};
    std::int64_t frequency{1'000'000'000}, origin{};
    std::uint64_t dropped{};
    std::int32_t error{};
    std::uint32_t reserved{};
};
std::int64_t monotonic_ns();
void encode_event(std::vector<unsigned char>& output, const Event& event);
bool decode_event(std::span<const unsigned char>& input, Event& event);
std::vector<unsigned char> frame(std::span<const Event> events, std::int64_t origin, std::uint64_t dropped = 0, int error = 0);
int connect_service(const std::string& path);
bool write_all(int fd, std::span<const unsigned char> bytes);
bool read_all(int fd, std::span<unsigned char> bytes);
Event select_categories(Event event, unsigned categories);
bool category_selected(const Event&, unsigned categories);
}
