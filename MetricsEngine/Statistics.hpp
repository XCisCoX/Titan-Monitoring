#pragma once
#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

namespace titan {
struct Distribution {
    double minimum{}, maximum{}, mean{}, population_stddev{};
    double p50{}, p75{}, p90{}, p95{}, p99{}, p999{};
};

// Exact nearest-rank percentiles. Caller owns the size bound and input units.
inline std::optional<Distribution> distribution(std::vector<double> values) {
    if (values.empty() ||
        !std::ranges::all_of(values, [](double value) { return std::isfinite(value); })) return {};
    std::ranges::sort(values);
    double mean = 0, m2 = 0;
    std::size_t n = 0;
    for (double value : values) {
        ++n;
        const double delta = value - mean;
        mean += delta / static_cast<double>(n);
        m2 += delta * (value - mean);
    }
    const auto rank = [&](std::size_t per_mille) {
        const auto count = n / 1000 * per_mille + ((n % 1000) * per_mille + 999) / 1000;
        return values[count - 1];
    };
    return Distribution{values.front(), values.back(), mean, std::sqrt((std::max)(m2, 0.0) / n),
        rank(500), rank(750), rank(900), rank(950), rank(990), rank(999)};
}
}

