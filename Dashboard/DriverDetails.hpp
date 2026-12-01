#pragma once

namespace titan::dashboard {

struct Snapshot;
struct DriverUsage;

void draw_driver_details(const Snapshot&, const DriverUsage&, bool dark, bool allow_actions = false);

}
