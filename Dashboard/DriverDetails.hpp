#pragma once
#include "CorrelationEngine/DriverProfiler.hpp"
#include <vector>

namespace titan::dashboard {

struct Snapshot;
std::vector<DriverUsage> running_driver_services();

void draw_driver_details(const Snapshot&, const DriverUsage&, bool dark, bool allow_actions = false,
                         bool check_unload = false);

}
