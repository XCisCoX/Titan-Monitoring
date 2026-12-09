#pragma once

#include "Collector/Trace.hpp"
#include <deque>
#include <map>
#include <optional>

namespace titan {

struct KernelImage {
    std::uint64_t base{}, size{};
    std::int64_t first_raw{};
    double first_seconds{};
    std::optional<std::int64_t> end_raw;
    std::optional<double> unload_seconds;
    std::uint32_t stamp{};
    std::string path;
    bool rundown{}, opaque{};
};

struct KernelAddress {
    const KernelImage* image;
    std::uint64_t rva;
};

class ModuleTracker {
public:
    void consume(const Event&);
    // The returned image is valid until the next mutation.
    std::optional<KernelAddress> resolve(std::uint64_t address, std::int64_t raw) const;
    const KernelImage* at_base(std::uint64_t base) const;
    std::uint64_t rejected() const noexcept { return rejected_; }

private:
    void retire(std::map<std::uint64_t, KernelImage>::iterator, const Event&, bool unloaded);
    std::map<std::uint64_t, KernelImage> active_;
    std::map<std::uint64_t, std::deque<KernelImage>> retired_;
    std::deque<std::uint64_t> retired_order_;
    std::map<std::uint64_t, std::int64_t> ends_;
    std::deque<std::pair<std::uint64_t, std::int64_t>> end_order_;
    std::optional<std::int64_t> loss_boundary_;
    std::uint64_t retired_span_{};
    std::uint64_t rejected_{};
};

}
