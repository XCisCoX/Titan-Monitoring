#pragma once
#include "Collector/Trace.hpp"
#include <cstddef>
#include <span>

namespace titan::live {
constexpr unsigned magic = 0x4C544954;
constexpr unsigned revision = 2;
constexpr std::size_t batch_limit = 256;
constexpr std::size_t text_limit = 512;

struct Header {
    std::uint32_t magic_number{}, version{}, bytes{}, count{};
    std::int64_t frequency{}, origin{};
    std::uint64_t events_lost{}, buffers_lost{}, delivery_lost{};
    std::uint32_t clock_type{}, loss_known{};
};

std::wstring pipe_name(DWORD session_id);
void encode(std::vector<unsigned char>& output, const Event& event);
bool decode(std::span<const unsigned char>& buffer, Event& event);
DWORD consume(const std::function<void(const Event&)>& sink, std::stop_token stop, TraceStats& stats);
}

