#pragma once
#include "CorrelationEngine/DriverProfiler.hpp"
#include <span>
#include <string_view>
#include <vector>

namespace titan::dashboard {

struct Snapshot;
std::vector<DriverUsage> running_driver_services();
DWORD request_driver_stop(const std::wstring& image, const std::wstring& service);
bool same_driver_image(std::string_view first, std::string_view second);

void draw_driver_details(const Snapshot&, const DriverUsage&, bool dark, bool allow_actions = false,
                         bool check_unload = false, std::span<const DriverUsage> services = {},
                         bool show_heading = true);

}
