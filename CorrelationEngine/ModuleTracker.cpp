#include "CorrelationEngine/ModuleTracker.hpp"
#include <algorithm>

namespace titan {
namespace {
constexpr std::size_t module_limit = 8192;
}

void ModuleTracker::retire(std::map<std::uint64_t, KernelImage>::iterator at, const Event& event, bool unloaded) {
    auto& image = at->second;
    image.end_raw = event.raw;
    if (unloaded) image.unload_seconds = event.seconds;
    if (!image.opaque) retired_span_ = (std::max)(retired_span_, image.size);
    retired_order_.push_back(at->first);
    retired_[at->first].push_back(std::move(image));
    active_.erase(at);
    if (retired_order_.size() > module_limit) {
        const auto old = retired_.find(retired_order_.front());
        retired_order_.pop_front();
        old->second.pop_front();
        if (old->second.empty()) retired_.erase(old);
    }
}

void ModuleTracker::consume(const Event& event) {
    if (event.kind == Kind::loss) {
        active_.clear();
        retired_.clear();
        retired_order_.clear();
        ends_.clear();
        end_order_.clear();
        retired_span_ = 0;
        loss_boundary_ = event.raw;
        return;
    }
    if ((event.kind != Kind::image_load && event.kind != Kind::image_unload) ||
        event.pid != 0 || !event.address) return;
    // A feed rundown can restate images first seen before a delivery gap. The
    // privileged producer still resolves them before sending the redacted records.
    if (loss_boundary_ && event.raw < *loss_boundary_ && !(event.rundown && event.address_opaque)) {
        ++rejected_;
        return;
    }
    const auto at = active_.find(event.address);
    if (event.kind == Kind::image_unload) {
        if (at != active_.end() && (event.raw < at->second.first_raw ||
            (event.image_stamp && at->second.stamp && event.image_stamp != at->second.stamp))) {
            ++rejected_;
            return;
        }
        if (event.rundown) return;
        if (at != active_.end()) retire(at, event, (event.source_flags & reconciled_image_flag) == 0);
        const auto end = ends_.find(event.address);
        if (end == ends_.end() || event.raw > end->second) {
            ends_[event.address] = event.raw;
            end_order_.emplace_back(event.address, event.raw);
            if (end_order_.size() > module_limit) {
                const auto [base, raw] = end_order_.front();
                const auto old = ends_.find(base);
                if (old != ends_.end() && old->second == raw) ends_.erase(old);
                end_order_.pop_front();
            }
        }
        return;
    }
    if (!event.has_value || !event.value || event.value > UINT32_MAX || event.name.empty() ||
        (!event.address_opaque && event.value - 1 > UINT64_MAX - event.address)) return;
    const auto end = ends_.find(event.address);
    if (end != ends_.end() && (event.raw < end->second ||
        (event.raw == end->second && (event.source_flags & reconciled_image_flag) == 0))) {
        ++rejected_;
        return;
    }
    if (at != active_.end()) {
        if (event.raw < at->second.first_raw || event.rundown) return;
        if (event.raw == at->second.first_raw && !at->second.rundown) {
            if (event.name == at->second.path && event.value == at->second.size &&
                event.image_stamp == at->second.stamp) return;
            retire(at, event, false);
            ++rejected_;
            return;
        }
        retire(at, event, false);
    } else if (active_.size() == module_limit) {
        ++rejected_;
        return;
    }
    active_.emplace(event.address, KernelImage{event.address, event.value, event.raw, event.seconds,
        {}, {}, event.image_stamp, event.name, event.rundown, event.address_opaque});
}

const KernelImage* ModuleTracker::at_base(std::uint64_t base) const {
    const auto found = active_.find(base);
    return found == active_.end() ? nullptr : &found->second;
}

std::optional<KernelAddress> ModuleTracker::resolve(std::uint64_t address, std::int64_t raw) const {
    if (!address || (loss_boundary_ && raw < *loss_boundary_)) return {};
    const auto covers = [&](const KernelImage& image) {
        return !image.opaque && address - image.base < image.size && raw >= image.first_raw &&
            (!image.end_raw || raw < *image.end_raw);
    };
    const auto next = active_.upper_bound(address);
    if (next != active_.begin()) {
        const auto& image = std::prev(next)->second;
        if (covers(image)) return KernelAddress{&image, address - image.base};
    }
    auto past = retired_.upper_bound(address);
    std::optional<KernelAddress> result;
    while (past != retired_.begin()) {
        --past;
        if (address - past->first >= retired_span_) break;
        for (const auto& image : past->second) {
            if (!covers(image)) continue;
            if (result) return {};
            result = KernelAddress{&image, address - image.base};
        }
    }
    return result;
}

}
