#include "CorrelationEngine/Scheduling.hpp"
#include "SDK/TitanInstrumentation.hpp"
#include <cstring>

namespace titan {
bool Correlation::GuidLess::operator()(const GUID& left, const GUID& right) const noexcept {
    return std::memcmp(&left, &right, sizeof(GUID)) < 0;
}

std::uint32_t Correlation::process_for_thread(std::uint32_t tid, std::int64_t raw) const noexcept {
    const auto thread = threads_.find(tid);
    if (thread == threads_.end() || raw < thread->second.identity.start) return unknown_id;
    const auto process = processes_.find(thread->second.process.id);
    if (process == processes_.end() || process->second.start != thread->second.process.start)
        return unknown_id;
    return process->first;
}

Observation Correlation::consume(const Event& event) {
    Observation result;
    kernel_images_.consume(event);
    const auto erase_modules = [&](std::uint32_t pid) {
        if (const auto owner = modules_.find(pid); owner != modules_.end()) {
            active_modules_ -= owner->second.size();
            modules_.erase(owner);
        }
    };
    switch (event.kind) {
    case Kind::loss:
        processes_.clear();
        threads_.clear();
        running_.clear();
        modules_.clear();
        active_modules_ = 0;
        spans_.clear();
        result.gap = true;
        break;
    case Kind::process_start:
        if (event.pid != unknown_id && (!event.rundown || !processes_.contains(event.pid))) {
            if (processes_.contains(event.pid)) erase_modules(event.pid);
            processes_[event.pid] = Identity{event.pid, event.raw, event.rundown};
        }
        break;
    case Kind::process_end:
        if (auto process = processes_.find(event.pid); process != processes_.end() &&
            event.raw >= process->second.start) {
            processes_.erase(process);
            erase_modules(event.pid);
        }
        break;
    case Kind::thread_start:
        if (event.tid != unknown_id && (!event.rundown || !threads_.contains(event.tid))) {
            Identity process{};
            if (auto parent = processes_.find(event.pid); parent != processes_.end() &&
                parent->second.start <= event.raw) process = parent->second;
            threads_[event.tid] = Thread{{event.tid, event.raw, event.rundown}, process, {}};
        }
        break;
    case Kind::thread_end:
        if (auto thread = threads_.find(event.tid); thread != threads_.end() &&
            event.raw >= thread->second.identity.start) threads_.erase(thread);
        break;
    case Kind::thread_ready:
        if (auto thread = threads_.find(event.tid); thread != threads_.end() &&
            event.raw >= thread->second.identity.start && !thread->second.ready)
            thread->second.ready = event.seconds;
        break;
    case Kind::context_switch: {
        if (event.cpu == unknown_id) break;
        if (auto prev = running_.find(event.cpu); prev != running_.end()) {
            const auto tid = prev->second.thread.id;
            const auto known = threads_.find(event.peer);
            const bool reused = known != threads_.end() && prev->second.thread.start &&
                known->second.identity.start != prev->second.thread.start;
            if (tid == event.peer && !reused && event.seconds >= prev->second.begin) {
                result.running = RunningInterval{prev->second.thread, prev->second.process,
                    event.cpu, prev->second.begin, event.seconds, event.wait_reason, event.thread_state};
            } else {
                result.gap = true;
                // The loss interval is unknown. Discard outstanding ready timestamps.
                for (auto& [id, thread] : threads_) thread.ready.reset();
            }
        }
        Running next{{event.tid}, {}, event.seconds};
        if (auto thread = threads_.find(event.tid); thread != threads_.end() &&
            event.raw >= thread->second.identity.start) {
            next.thread = thread->second.identity;
            next.process = thread->second.process;
            if (thread->second.ready && *thread->second.ready <= event.seconds) {
                result.ready_seconds = event.seconds - *thread->second.ready;
                thread->second.ready.reset();
            }
        }
        running_.insert_or_assign(event.cpu, next);
        break;
    }
    case Kind::image_load:
        if (event.pid != 0 && event.pid != unknown_id && event.has_value && event.value) {
            auto& images = modules_[event.pid];
            const auto prior = images.find(event.address);
            if (prior == images.end()) {
                images.emplace(event.address, Module{event.value, event.seconds, event.name, event.image_stamp});
                ++active_modules_;
            } else if (!event.rundown && prior->second.loaded <= event.seconds) {
                prior->second = Module{event.value, event.seconds, event.name, event.image_stamp};
            }
        }
        break;
    case Kind::image_unload:
        if (auto owner = modules_.find(event.pid); event.pid != 0 && owner != modules_.end()) {
            const auto module = owner->second.find(event.address);
            if (module != owner->second.end() && event.seconds >= module->second.loaded) {
                owner->second.erase(module);
                --active_modules_;
            }
            if (owner->second.empty()) modules_.erase(owner);
        }
        break;
    case Kind::sample:
    case Kind::dpc:
    case Kind::isr:
    case Kind::pmc_sample:
    case Kind::irp_call: {
        if (!event.attributed_module.empty()) {
            result.module = event.attributed_module;
            result.module_size = event.attributed_module_size;
            result.module_rva = event.attributed_module_rva;
            result.module_stamp = event.attributed_module_stamp;
            result.kernel_module = event.attributed_kernel;
            break;
        }
        if (!event.address) break;
        const auto find_module = [&](std::uint32_t pid) {
            auto owner = modules_.find(pid);
            if (owner == modules_.end()) return false;
            auto next = owner->second.upper_bound(event.address);
            if (next == owner->second.begin()) return false;
            auto it = std::prev(next);
            if (event.address - it->first >= it->second.size || event.seconds < it->second.loaded)
                return false;
            result.module = it->second.name;
            result.module_stamp = it->second.stamp;
            result.module_size = it->second.size;
            result.module_rva = event.address - it->first;
            return true;
        };
        const auto timestamp = (event.kind == Kind::dpc || event.kind == Kind::isr) && event.has_duration
            ? event.related_raw : event.raw;
        if (auto kernel = kernel_images_.resolve(event.address, timestamp)) {
            result.module = kernel->image->path;
            result.module_size = kernel->image->size;
            result.module_rva = kernel->rva;
            result.module_stamp = kernel->image->stamp;
            result.kernel_module = true;
            break;
        }
        if (event.kind != Kind::sample) break;
        if (auto thread = threads_.find(event.tid); thread != threads_.end() &&
            thread->second.process.id != unknown_id && event.raw >= thread->second.identity.start)
            find_module(thread->second.process.id);
        break;
    }
    case Kind::custom: {
        if (event.provider != instrumentation::provider || event.version != 1 || event.activity == GUID{})
            break;
        using instrumentation::Operation;
        if (event.id == static_cast<std::uint16_t>(Operation::begin)) {
            auto [span, added] = spans_.try_emplace(event.activity, Span{event.seconds, event.name});
            if (!added) span->second.ambiguous = true;
        } else if (event.id == static_cast<std::uint16_t>(Operation::end)) {
            const auto span = spans_.find(event.activity);
            if (span == spans_.end()) break;
            if (!span->second.ambiguous && event.seconds >= span->second.begin && event.name == span->second.name)
                result.instrumented_seconds = event.seconds - span->second.begin;
            spans_.erase(span);
        }
        break;
    }
    default:
        break;
    }
    // A missed teardown must not allow stale active identities to grow indefinitely.
    if (threads_.size() > 262144 || processes_.size() > 65536 || active_modules_ > 262144 ||
        spans_.size() > 65536) {
        processes_.clear();
        threads_.clear();
        modules_.clear();
        active_modules_ = 0;
        spans_.clear();
        running_.clear();
        result.gap = true;
    }
    if (result.gap) ++gaps_;
    return result;
}
}

