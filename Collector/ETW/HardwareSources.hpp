#pragma once

#include "Collector/Trace.hpp"

namespace titan {
struct HardwareSource {
    std::uint32_t id{}, minimum_interval{}, maximum_interval{};
    std::string name;
};
DWORD query_hardware_sources(std::vector<HardwareSource>&);
std::uint32_t query_time_profile_interval() noexcept;
}
