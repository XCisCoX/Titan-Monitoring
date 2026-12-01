#pragma once

namespace titan::dashboard {
struct DiskRate {
    double midpoint;
    double read_bytes_per_second;
    double write_bytes_per_second;
};
}

