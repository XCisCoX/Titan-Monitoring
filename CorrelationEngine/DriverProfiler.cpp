#include "CorrelationEngine/DriverProfiler.hpp"
#include <algorithm>
#include <deque>
#include <set>
#include <tuple>
#include <unordered_map>

namespace titan {
namespace {
constexpr std::int64_t history_seconds = 120;
constexpr std::int64_t current_seconds = 5;
constexpr std::size_t sample_limit = 256;
constexpr std::size_t driver_limit = 4096;
constexpr std::size_t correlation_limit = 65'536;
constexpr std::size_t join_limit = 8192;
constexpr std::size_t detail_limit = 512;

struct RecentValues {
    std::deque<double> values;
    void add(double value) {
        if (values.size() == sample_limit) values.pop_front();
        values.push_back(value);
    }
    std::optional<Distribution> summarize() const {
        return distribution({values.begin(), values.end()});
    }
};

struct Latency {
    std::uint64_t count{}, timed{};
    double total{}, maximum{};
    RecentValues recent;
    std::optional<double> maximum_seconds;
    std::optional<std::uint64_t> maximum_rva;
    std::uint32_t maximum_cpu{unknown_id};
    void add(std::optional<double> duration, double time, std::optional<std::uint64_t> rva = {},
             std::uint32_t cpu = unknown_id) {
        ++count;
        if (!duration || !std::isfinite(*duration) || *duration < 0) return;
        if (!timed || *duration > maximum) {
            maximum = *duration;
            maximum_seconds = time;
            maximum_rva = rva;
            maximum_cpu = cpu;
        }
        ++timed;
        total += *duration;
        recent.add(*duration);
    }
    DriverLatency summarize() const {
        return {count, timed, total, maximum, recent.summarize(), recent.values.size(),
            maximum_seconds, maximum_rva, maximum_cpu};
    }
};

struct Bin {
    std::uint64_t samples{}, weighted{}, allocated{}, freed{}, allocations{}, frees{};
    double cpu{}, dpc{}, isr{};
    std::uint32_t processors{};
};

using HotspotKey = std::tuple<std::uint32_t, std::uint32_t, std::uint64_t>;
struct Driver {
    std::optional<KernelImage> image;
    std::size_t active{};
    bool uncertain{};
    std::map<std::int64_t, Bin> bins;
    std::uint64_t samples{}, weighted{}, inclusive{}, stack_samples{}, dropped{};
    double cpu_seconds{};
    Latency dpc, isr, irp;
    std::map<std::uint16_t, std::uint64_t> major;
    std::map<std::uint16_t, std::uint64_t> pmc;
    std::map<std::pair<bool, HotspotKey>, DriverInterruptRoutine> routines;
    std::map<std::uint32_t, std::array<double, 2>> interrupt_processors;
    std::set<std::uint32_t> threads;
    std::map<std::uint32_t, std::uint64_t> processors;
    std::map<HotspotKey, DriverHotspot> hotspots;
    std::map<std::pair<std::uint32_t, std::vector<std::uint64_t>>, std::uint64_t> stacks;
    DriverPool pool;
    std::array<std::uint64_t, 3> outstanding{};
    std::map<std::uint32_t, DriverTag> tags;
    std::deque<DriverPoolEvent> pool_events;
    RecentValues sizes, lifetimes;
};

struct Allocation {
    std::int64_t raw{};
    double allocated{};
    std::optional<double> freed;
    std::int64_t free_raw{};
    std::uint64_t bytes{}, caller_rva{};
    std::uint32_t tag{}, type{}, tid{unknown_id}, cpu{unknown_id}, free_tid{unknown_id}, free_cpu{unknown_id};
    Driver* owner{};
    bool discarded{};
};

struct Dispatch {
    Driver* driver{};
    std::int64_t raw{};
    double seconds{};
};

using JoinKey = std::pair<std::int64_t, std::uint32_t>;
struct StackJoin {
    enum class Target { none, sample, allocation };
    Target target{};
    std::shared_ptr<Allocation> allocation;
    Driver* leaf{};
    std::uint64_t address{};
    std::vector<std::uint64_t> frames;
    bool ambiguous{};
};

std::string base_name(std::string_view path) {
    std::string name(path.substr(path.find_last_of("/\\") + 1));
    for (auto& ch : name) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
    return name;
}

bool allocator_image(std::string_view path) {
    const auto name = base_name(path);
    return name == "ntoskrnl.exe" || name == "ntkrnlmp.exe" || name == "ntkrnlpa.exe" || name == "ntkrpamp.exe";
}

bool shared_framework(std::string_view path) {
    const auto name = base_name(path);
    return name == "wdf01000.sys" || name == "fltmgr.sys" || name == "ndis.sys" ||
        name == "tcpip.sys" || name == "netio.sys" || name == "hal.dll" || name == "storport.sys";
}

std::size_t pool_class(std::uint32_t type) {
    switch (type) {
    case 1: case 5: case 33: case 37: return 0;
    case 0: case 2: case 4: case 6: case 32: case 34: case 36: case 38:
    case 512: case 516: case 544: return 1;
    default: return 2;
    }
}

std::uint64_t outstanding(const Driver& driver) {
    return driver.outstanding[0] + driver.outstanding[1] + driver.outstanding[2];
}

std::int64_t second(double value) {
    return static_cast<std::int64_t>(std::floor(value));
}
}

struct DriverProfiler::Impl {
    std::map<std::string, Driver, std::less<>> drivers;
    std::unordered_map<std::uint64_t, Driver*> active;
    std::map<std::int64_t, Bin> system;
    std::map<JoinKey, StackJoin> joins;
    std::unordered_map<std::uint64_t, std::shared_ptr<Allocation>> allocations;
    std::map<std::pair<std::uint64_t, std::uint64_t>, Dispatch> dispatches;
    std::uint64_t samples{}, kernel{}, unknown{}, pool_records{}, irp_records{};
    std::uint64_t pool_unknown{}, unmatched_frees{}, unmatched_returns{}, drops{};
    std::uint64_t interval{}, last_interval{}, lost_events{}, lost_buffers{}, delivery_lost{}, ambiguous_stacks{};
    std::uint32_t processors{};
    std::int64_t watermark{}, interval_raw{};
    double first{}, last{};
    bool started{}, interrupts{}, partial{}, have_interval{}, observed_stack{};

    Driver* driver_for(std::string_view path) {
        const auto found = drivers.find(path);
        return found == drivers.end() ? nullptr : &found->second;
    }

    Bin* bin(std::map<std::int64_t, Bin>& bins, double timestamp) const {
        const auto cutoff = second(last) - history_seconds;
        if (timestamp < cutoff) return nullptr;
        bins.erase(bins.begin(), bins.lower_bound(cutoff));
        return &bins[second(timestamp)];
    }

    void lifecycle(const Event& event, const ModuleTracker& modules) {
        if (event.pid != 0 || !event.address) return;
        const auto* image = modules.at_base(event.address);
        const auto prior = active.find(event.address);
        if (prior != active.end()) {
            if (image && prior->second->image && prior->second->image->first_raw == image->first_raw) return;
            auto& previous = *prior->second;
            if (previous.active) --previous.active;
            if (previous.image && previous.image->base == event.address) {
                if (!image && event.kind == Kind::image_unload && !event.rundown &&
                    (event.source_flags & reconciled_image_flag) == 0) {
                    previous.image->unload_seconds = event.seconds;
                    previous.image->end_raw = event.raw;
                    if (!previous.active && previous.pool.allocations)
                        previous.pool.observed_outstanding_at_unload = outstanding(previous);
                } else {
                    previous.uncertain = true;
                }
            }
            active.erase(prior);
        }
        if (!image) return;
        if (drivers.size() == driver_limit && !drivers.contains(image->path)) { ++drops; return; }
        auto& next = drivers[image->path];
        ++next.active;
        next.image = *image;
        next.uncertain = false;
        active.emplace(event.address, &next);
    }

    void hotspot(Driver& driver, std::uint32_t stamp, std::uint32_t size,
                 std::uint64_t rva, bool inclusive) {
        const HotspotKey key{stamp, size, rva};
        if (driver.hotspots.size() == detail_limit && !driver.hotspots.contains(key)) { ++driver.dropped; return; }
        auto& hit = driver.hotspots.try_emplace(key, DriverHotspot{stamp, size, rva}).first->second;
        if (inclusive) ++hit.inclusive;
        else ++hit.exclusive;
    }

    void cpu_sample(const Event& event, const Observation& observation, Driver* leaf) {
        ++samples;
        const bool weighted = interval && event.raw >= interval_raw;
        const double seconds = weighted ? static_cast<double>(interval) / 10'000'000. : 0.;
        if (auto* at = bin(system, event.seconds)) {
            ++at->samples;
            if (weighted) {
                ++at->weighted;
                if (at->weighted == 1) at->processors = processors;
                else if (at->processors != processors) at->processors = 0;
            }
        }
        if (event.tid == 0) return; // Windows idle thread costs do not belong to an image.
        if (!leaf) {
            if (observation.module.empty()) ++unknown;
            return;
        }
        ++kernel;
        ++leaf->samples;
        if (weighted) {
            ++leaf->weighted;
            leaf->cpu_seconds += seconds;
        }
        if (auto* at = bin(leaf->bins, event.seconds)) {
            ++at->samples;
            at->cpu += seconds;
        }
        if (event.cpu != unknown_id) ++leaf->processors[event.cpu];
        if (event.tid != unknown_id) {
            if (leaf->threads.size() < detail_limit) leaf->threads.insert(event.tid);
            else if (!leaf->threads.contains(event.tid)) ++leaf->dropped;
        }
        if (observation.module_size > observation.module_rva && observation.module_size <= UINT32_MAX)
            hotspot(*leaf, observation.module_stamp, static_cast<std::uint32_t>(observation.module_size),
                    observation.module_rva, false);
    }

    void interrupt(const Event& event, const Observation& observation, Driver* driver) {
        if (event.has_duration) interrupts = true;
        if (!driver) return;
        const bool dpc = event.kind == Kind::dpc;
        auto& latency = dpc ? driver->dpc : driver->isr;
        const auto mapped = observation.module_size > observation.module_rva && observation.module_size <= UINT32_MAX;
        const bool timed = event.has_duration && std::isfinite(event.duration_seconds) && event.duration_seconds >= 0;
        latency.add(timed ? std::optional(event.duration_seconds) : std::nullopt, event.seconds,
            mapped ? std::optional(observation.module_rva) : std::nullopt, event.cpu);
        if (mapped) {
            const auto size = static_cast<std::uint32_t>(observation.module_size);
            const auto key = std::pair{dpc, HotspotKey{observation.module_stamp, size, observation.module_rva}};
            if (driver->routines.size() < detail_limit || driver->routines.contains(key)) {
                auto& routine = driver->routines.try_emplace(key, DriverInterruptRoutine{
                    dpc, observation.module_stamp, size, observation.module_rva}).first->second;
                ++routine.events;
                if (timed) {
                    ++routine.timed;
                    routine.seconds += event.duration_seconds;
                }
            } else ++driver->dropped;
        }
        if (timed) {
            if (event.cpu != unknown_id && event.cpu < 4096)
                driver->interrupt_processors[event.cpu][dpc ? 0 : 1] += event.duration_seconds;
            if (auto* at = bin(driver->bins, event.seconds)) {
                auto& elapsed = dpc ? at->dpc : at->isr;
                elapsed += event.duration_seconds;
            }
        }
    }

    void freed(Driver& owner, const Allocation& allocation) {
        ++owner.pool.frees;
        owner.pool.bytes_freed += allocation.bytes;
        if (auto* at = bin(owner.bins, *allocation.freed)) {
            at->freed += allocation.bytes;
            ++at->frees;
        }
        owner.lifetimes.add(*allocation.freed - allocation.allocated);
        pool_event(owner, {allocation.free_raw, *allocation.freed, *allocation.freed - allocation.allocated,
            allocation.bytes, allocation.caller_rva, allocation.tag, allocation.type,
            allocation.free_tid, allocation.free_cpu, false});
    }

    static void pool_event(Driver& owner, const DriverPoolEvent& event) {
        if (owner.pool_events.size() == 128) owner.pool_events.pop_front();
        owner.pool_events.push_back(event);
    }

    void remove_outstanding(Driver& owner, const Allocation& allocation) {
        owner.outstanding[pool_class(allocation.type)] -= allocation.bytes;
        --owner.pool.outstanding_count;
        if (const auto tag = owner.tags.find(allocation.tag); tag != owner.tags.end())
            tag->second.outstanding -= allocation.bytes;
    }

    void pool(const Event& event, bool allocate) {
        ++pool_records;
        if (!event.address || !event.has_value) return;
        const auto prior = allocations.find(event.address);
        if (!allocate) {
            if (prior == allocations.end() || event.raw < prior->second->raw ||
                event.seconds < prior->second->allocated) { ++unmatched_frees; return; }
            auto& allocation = *prior->second;
            allocation.freed = event.seconds;
            allocation.free_raw = event.raw;
            allocation.free_tid = event.tid;
            allocation.free_cpu = event.cpu;
            if (allocation.owner) {
                remove_outstanding(*allocation.owner, allocation);
                freed(*allocation.owner, allocation);
            }
            allocations.erase(prior);
            return;
        }
        if (prior != allocations.end()) {
            if (event.raw <= prior->second->raw) { ++drops; return; }
            auto& allocation = *prior->second;
            if (allocation.owner) remove_outstanding(*allocation.owner, allocation);
            allocation.discarded = true;
            allocations.erase(prior);
            ++drops;
        }
        if (allocations.size() == correlation_limit) { ++drops; ++pool_unknown; return; }
        auto allocation = std::make_shared<Allocation>();
        allocation->raw = event.raw;
        allocation->allocated = event.seconds;
        allocation->bytes = event.value;
        allocation->tag = event.peer;
        allocation->type = event.source_flags;
        allocation->tid = event.tid;
        allocation->cpu = event.cpu;
        allocations.emplace(event.address, allocation);
        if (event.tid == unknown_id) { ++pool_unknown; return; }
        auto& join = joins[{event.raw, event.tid}];
        join.ambiguous |= join.target != StackJoin::Target::none;
        if (join.ambiguous && join.allocation) ++pool_unknown;
        join.target = StackJoin::Target::allocation;
        join.allocation = std::move(allocation);
    }

    void attribute_pool(Allocation& allocation, const std::vector<std::uint64_t>& stack,
                        const ModuleTracker& modules) {
        if (allocation.discarded) { ++pool_unknown; return; }
        Driver* owner{};
        bool seen_allocator{};
        for (auto address : stack) {
            const auto mapped = modules.resolve(address, allocation.raw);
            if (!mapped) break;
            if (allocator_image(mapped->image->path)) { seen_allocator = true; continue; }
            if (seen_allocator && !shared_framework(mapped->image->path)) {
                owner = driver_for(mapped->image->path);
                allocation.caller_rva = mapped->rva;
            }
            break;
        }
        if (!owner) { ++pool_unknown; return; }
        allocation.owner = owner;
        auto& pool = owner->pool;
        ++pool.allocations;
        pool.bytes_allocated += allocation.bytes;
        pool.largest = (std::max)(pool.largest, allocation.bytes);
        owner->sizes.add(static_cast<double>(allocation.bytes));
        pool_event(*owner, {allocation.raw, allocation.allocated, {}, allocation.bytes,
            allocation.caller_rva, allocation.tag, allocation.type, allocation.tid, allocation.cpu, true});
        if (auto* at = bin(owner->bins, allocation.allocated)) {
            at->allocated += allocation.bytes;
            ++at->allocations;
        }
        DriverTag* tag{};
        if (owner->tags.size() < detail_limit || owner->tags.contains(allocation.tag)) {
            tag = &owner->tags.try_emplace(allocation.tag, DriverTag{allocation.tag}).first->second;
            ++tag->allocations;
            tag->allocated += allocation.bytes;
        } else ++owner->dropped;
        if (allocation.freed) freed(*owner, allocation);
        else {
            owner->outstanding[pool_class(allocation.type)] += allocation.bytes;
            ++pool.outstanding_count;
            pool.peak = (std::max)(pool.peak, outstanding(*owner));
            if (tag) tag->outstanding += allocation.bytes;
        }
    }

    void attribute_stack(const StackJoin& join, std::int64_t raw, const ModuleTracker& modules) {
        if (join.frames.empty() || join.frames.front() != join.address) return;
        if (join.leaf) ++join.leaf->stack_samples;
        std::set<Driver*> included;
        std::set<std::pair<Driver*, HotspotKey>> visited;
        std::map<Driver*, std::pair<std::uint32_t, std::vector<std::uint64_t>>> paths;
        for (auto address : join.frames) {
            const auto mapped = modules.resolve(address, raw);
            if (!mapped || mapped->image->size > UINT32_MAX) continue;
            auto* driver = driver_for(mapped->image->path);
            if (!driver) continue;
            if (included.insert(driver).second) ++driver->inclusive;
            const auto size = static_cast<std::uint32_t>(mapped->image->size);
            const auto stamp = mapped->image->stamp;
            if (visited.emplace(driver, HotspotKey{stamp, size, mapped->rva}).second)
                hotspot(*driver, stamp, size, mapped->rva, true);
            auto& path = paths[driver];
            if (path.second.empty()) path.first = stamp;
            if (path.first == stamp && path.second.size() < 16) path.second.push_back(mapped->rva);
        }
        for (auto& [driver, path] : paths) {
            if (driver->stacks.size() < 128 || driver->stacks.contains(path))
                ++driver->stacks[std::move(path)];
            else ++driver->dropped;
        }
    }

    void drain(const ModuleTracker& modules, std::int64_t age, bool all = false) {
        while (!joins.empty()) {
            const auto at = joins.begin();
            const bool full = joins.size() > join_limit;
            if (!all && !full && (!age || watermark < at->first.first ||
                static_cast<std::uint64_t>(watermark) - static_cast<std::uint64_t>(at->first.first) <
                    static_cast<std::uint64_t>(age))) break;
            auto& join = at->second;
            if (join.target == StackJoin::Target::allocation && join.allocation) {
                if (!join.ambiguous) attribute_pool(*join.allocation, join.frames, modules);
                else ++pool_unknown;
            }
            if (!join.ambiguous && join.target == StackJoin::Target::sample)
                attribute_stack(join, at->first.first, modules);
            if (join.ambiguous) ++ambiguous_stacks;
            if (full && (observed_stack || join.target == StackJoin::Target::allocation)) ++drops;
            joins.erase(at);
        }
    }

    void irp(const Event& event, Driver* driver) {
        ++irp_records;
        const auto key = std::pair{event.source_sequence, event.value};
        if (!key.first || !event.has_value) return;
        auto at = dispatches.find(key);
        if (event.kind == Kind::irp_call) {
            if (!driver) return;
            ++driver->major[event.id];
            ++driver->irp.count;
            if (at != dispatches.end()) {
                at->second.driver = nullptr;
                ++drops;
            } else if (dispatches.size() < correlation_limit) {
                dispatches.emplace(key, Dispatch{driver, event.raw, event.seconds});
            } else ++drops;
            return;
        }
        if (at == dispatches.end() || event.raw < at->second.raw || event.seconds < at->second.seconds) {
            ++unmatched_returns;
            return;
        }
        if (auto* owner = at->second.driver) {
            --owner->irp.count;
            owner->irp.add(event.seconds - at->second.seconds, event.seconds);
        }
        dispatches.erase(at);
    }

    void gap(bool lifecycle) {
        partial = true;
        interval = 0;
        if (lifecycle) active.clear();
        joins.clear();
        allocations.clear();
        dispatches.clear();
        for (auto& [path, driver] : drivers) {
            driver.outstanding.fill(0);
            driver.pool.outstanding_count = 0;
            for (auto& [key, tag] : driver.tags) tag.outstanding = 0;
            if (lifecycle) { driver.active = 0; driver.uncertain = true; }
        }
    }
};

DriverProfiler::DriverProfiler() : impl_(std::make_unique<Impl>()) {}
DriverProfiler::~DriverProfiler() = default;

void DriverProfiler::consume(const Event& event, const Observation& observation, const ModuleTracker& modules,
                             const TraceStats& trace) {
    auto& p = *impl_;
    if (!std::isfinite(event.seconds) || std::abs(event.seconds) > 1e12) return;
    if (!p.started) {
        p.first = p.last = event.seconds;
        p.lost_events = trace.events_lost;
        p.lost_buffers = trace.buffers_lost;
        p.delivery_lost = trace.live_delivery_lost;
        p.started = true;
    }
    p.first = (std::min)(p.first, event.seconds);
    p.last = (std::max)(p.last, event.seconds);
    p.watermark = (std::max)(p.watermark, event.raw);
    const bool lost = trace.events_lost > p.lost_events || trace.buffers_lost > p.lost_buffers ||
        trace.live_delivery_lost > p.delivery_lost;
    p.lost_events = trace.events_lost;
    p.lost_buffers = trace.buffers_lost;
    p.delivery_lost = trace.live_delivery_lost;
    if (event.kind == Kind::loss || lost) p.gap(event.kind == Kind::loss);
    if (event.kind == Kind::image_load || event.kind == Kind::image_unload)
        p.lifecycle(event, modules);
    const bool legacy_feed = !event.attributed_module.empty();
    Driver* owner = p.driver_for(observation.module);
    if (!owner && event.attributed_kernel && legacy_feed && observation.module_size > observation.module_rva &&
        p.drivers.size() < driver_limit) {
        owner = &p.drivers[observation.module];
        owner->uncertain = true;
    }
    if (!observation.kernel_module &&
        !(legacy_feed && owner && owner->active && owner->image && owner->image->opaque &&
          owner->image->stamp == observation.module_stamp && owner->image->size == observation.module_size))
        owner = nullptr;
    switch (event.kind) {
    case Kind::profile_interval:
        if (!p.have_interval || event.raw >= p.interval_raw) {
            p.have_interval = true;
            p.interval_raw = event.raw;
            p.interval = event.has_value && event.value <= 10'000'000 ? event.value : 0;
            if (p.interval) p.last_interval = p.interval;
            p.processors = event.peer == unknown_id ? 0 : event.peer;
        }
        break;
    case Kind::sample:
        p.cpu_sample(event, observation, owner);
        if (event.address && event.tid && event.tid != unknown_id) {
            auto& join = p.joins[{event.raw, event.tid}];
            join.ambiguous |= join.target != StackJoin::Target::none;
            if (!join.ambiguous) {
                join.target = StackJoin::Target::sample;
                join.address = event.address;
                join.leaf = owner;
            }
        }
        break;
    case Kind::stack:
        if (event.tid != unknown_id && !event.frames.empty()) {
            p.observed_stack = true;
            auto& join = p.joins[{event.related_raw, event.tid}];
            join.ambiguous |= !join.frames.empty();
            if (!join.ambiguous)
                join.frames.assign(event.frames.begin(), event.frames.begin() +
                    (std::min)(event.frames.size(), std::size_t{192}));
        }
        break;
    case Kind::dpc:
    case Kind::isr: p.interrupt(event, observation, owner); break;
    case Kind::pool_allocate:
    case Kind::pool_free: p.pool(event, event.kind == Kind::pool_allocate); break;
    case Kind::irp_call:
    case Kind::irp_return: p.irp(event, owner); break;
    case Kind::pmc_sample:
        if (owner && (owner->pmc.size() < 128 || owner->pmc.contains(event.id))) ++owner->pmc[event.id];
        break;
    default: break;
    }
    p.drain(modules, trace.clock_frequency / 4);
}

void DriverProfiler::finish(const ModuleTracker& modules) {
    impl_->drain(modules, 0, true);
}

DriverReport DriverProfiler::report(const TraceStats& trace) const {
    const auto& p = *impl_;
    DriverReport result;
    result.observed_start = p.first;
    result.observed_end = p.last;
    result.interrupt_coverage = p.interrupts;
    result.kernel_samples = p.kernel;
    result.unassigned_samples = p.unknown;
    result.pool_records = p.pool_records;
    result.irp_records = p.irp_records;
    result.pool_unknown = p.pool_unknown;
    result.unmatched_frees = p.unmatched_frees;
    result.unmatched_returns = p.unmatched_returns;
    result.correlation_drops = p.drops;
    result.ambiguous_stack_keys = p.ambiguous_stacks;
    result.partial = p.partial || p.drops || trace.events_lost || trace.buffers_lost ||
        trace.live_delivery_lost || trace.partial_recording || trace.retention_evicted;
    result.sampling_interval_100ns = p.last_interval;
    result.logical_processors = p.processors;
    const auto end = second(p.last);
    const auto begin = (std::max)(end - current_seconds, static_cast<std::int64_t>(std::ceil(p.first)));
    if (end > begin) result.window_seconds = static_cast<double>(end - begin);
    for (auto at = p.system.lower_bound(begin); at != p.system.end() && at->first < end; ++at)
        result.delivered_samples += at->second.samples;

    std::map<const Driver*, double> oldest;
    for (const auto& [key, allocation] : p.allocations) if (allocation->owner) {
        auto& age = oldest[allocation->owner];
        age = (std::max)(age, p.last - allocation->allocated);
    }
    for (const auto& [path, driver] : p.drivers) {
        DriverUsage usage;
        usage.path = path;
        usage.image = driver.image;
        usage.active = driver.active != 0;
        usage.lifecycle_uncertain = driver.uncertain;
        usage.session_samples = driver.samples;
        usage.inclusive_samples = driver.inclusive;
        usage.stack_samples = driver.stack_samples;
        usage.sampled_threads = driver.threads.size();
        usage.thread_ids.assign(driver.threads.begin(), driver.threads.end());
        usage.dropped_detail = driver.dropped;
        if (driver.weighted && driver.weighted == driver.samples) usage.estimated_cpu_seconds = driver.cpu_seconds;
        usage.dpc = driver.dpc.summarize();
        usage.isr = driver.isr.summarize();
        usage.irp = driver.irp.summarize();
        for (const auto& [key, routine] : driver.routines) usage.interrupt_routines.push_back(routine);
        usage.interrupt_processors.assign(driver.interrupt_processors.begin(), driver.interrupt_processors.end());
        usage.irp_major.assign(driver.major.begin(), driver.major.end());
        usage.pmc_sources.assign(driver.pmc.begin(), driver.pmc.end());
        usage.processors.assign(driver.processors.begin(), driver.processors.end());
        usage.pool = driver.pool;
        usage.pool.paged = driver.outstanding[0];
        usage.pool.nonpaged = driver.outstanding[1];
        usage.pool.other = driver.outstanding[2];
        usage.pool.sizes = driver.sizes.summarize();
        usage.pool.lifetimes = driver.lifetimes.summarize();
        usage.pool.recent_events.assign(driver.pool_events.begin(), driver.pool_events.end());
        std::ranges::sort(usage.pool.recent_events, {}, &DriverPoolEvent::raw);
        if (const auto age = oldest.find(&driver); age != oldest.end()) usage.pool.oldest_seconds = age->second;
        for (const auto& [tag, totals] : driver.tags) usage.pool.tags.push_back(totals);
        for (const auto& [key, totals] : driver.hotspots) usage.hotspots.push_back(totals);
        for (const auto& [key, count] : driver.stacks) usage.stacks.push_back({key.first, key.second, count});

        double capacity_sum{};
        std::int64_t weighted_bins{};
        std::vector<double> capacities;
        std::array<double, 3> growth{};
        Bin window;
        const bool has_activity = driver.samples || driver.dpc.count || driver.isr.count || driver.pool.allocations;
        const auto history_begin = has_activity
            ? (std::max)(end - history_seconds, static_cast<std::int64_t>(std::ceil(p.first))) : begin;
        for (auto time = history_begin; time < end && (has_activity || usage.active); ++time) {
            const auto at = driver.bins.find(time);
            const auto total = p.system.find(time);
            const Bin empty;
            const auto& value = at == driver.bins.end() ? empty : at->second;
            const auto& denominator = total == p.system.end() ? empty : total->second;
            if (time >= begin) {
                usage.samples += value.samples;
                usage.dpc_seconds += value.dpc;
                usage.isr_seconds += value.isr;
                window.allocated += value.allocated;
                window.freed += value.freed;
                window.allocations += value.allocations;
                window.frees += value.frees;
            }
            const bool full_lifetime = usage.image && usage.image->first_seconds <= static_cast<double>(time) &&
                (!usage.image->unload_seconds || *usage.image->unload_seconds >= time + 1) &&
                !usage.lifecycle_uncertain;
            std::optional<double> capacity;
            if (denominator.samples && denominator.samples == denominator.weighted && denominator.processors &&
                (value.samples || full_lifetime)) {
                const double percent = 100. * value.cpu / denominator.processors;
                if (percent <= 100.) {
                    capacity = percent;
                    capacities.push_back(percent);
                    if (time >= begin) { capacity_sum += percent; ++weighted_bins; }
                }
            }
            if (time >= end - 30)
                growth[static_cast<std::size_t>((time - (end - 30)) / 10)] +=
                    static_cast<double>(value.allocated) - static_cast<double>(value.freed);
            usage.history.push_back({static_cast<double>(time), value.samples, denominator.samples, capacity,
                value.dpc, value.isr, value.allocated, value.freed, value.allocated != 0 || value.freed != 0,
                denominator.samples && (value.samples || full_lifetime)});
        }
        if (weighted_bins) {
            usage.current_capacity = capacity_sum / weighted_bins;
            usage.capacity_window_seconds = static_cast<unsigned>(weighted_bins);
        }
        usage.sampled_window = result.delivered_samples &&
            (usage.samples || (usage.active && usage.image && !usage.lifecycle_uncertain &&
                usage.image->first_seconds <= static_cast<double>(begin)));
        usage.cpu_windows = distribution(std::move(capacities));
        if (result.window_seconds && (window.allocations || window.frees)) {
            usage.pool.allocated_per_second = window.allocated / result.window_seconds;
            usage.pool.freed_per_second = window.freed / result.window_seconds;
            usage.pool.allocations_per_second = window.allocations / result.window_seconds;
            usage.pool.frees_per_second = window.frees / result.window_seconds;
            usage.pool.net_bytes_per_second = *usage.pool.allocated_per_second - *usage.pool.freed_per_second;
        }
        usage.pool.sustained_growth = !result.partial && usage.pool.oldest_seconds &&
            *usage.pool.oldest_seconds >= 30 && std::ranges::all_of(growth, [](double bytes) { return bytes > 0; });
        result.drivers.push_back(std::move(usage));
    }
    return result;
}
}
