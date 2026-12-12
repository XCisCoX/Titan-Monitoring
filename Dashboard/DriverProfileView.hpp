#pragma once

#include "Dashboard/Session.hpp"

namespace titan::dashboard {
void draw_driver_profile(const Snapshot&, const DriverUsage&, const std::wstring& local_image,
                         const DriverUsage* matched_service);
}
