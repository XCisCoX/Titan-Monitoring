#include "Dashboard/ExecutionActions.hpp"
#include "Dashboard/DriverProcess.hpp"
#include "Shared/TitanDriver.h"

#include <algorithm>
#include <vector>

namespace titan::dashboard {
namespace {

const DriverProcess* find_process(const std::vector<DriverProcess>& processes, std::uint32_t pid) noexcept {
    const auto found = std::ranges::find(processes, pid, &DriverProcess::pid);
    return found == processes.end() ? nullptr : &*found;
}

const DriverThread* find_thread(const std::vector<DriverThread>& threads, std::uint32_t tid) noexcept {
    const auto found = std::ranges::find(threads, tid, &DriverThread::tid);
    return found == threads.end() ? nullptr : &*found;
}

}

struct ExecutionActions::State {
    struct ProcessLease {
        ProcessIdentity identity;
        std::size_t affected_threads;
    };
    struct ThreadLease {
        ThreadIdentity identity;
    };

    std::vector<ProcessLease> processes;
    std::vector<ThreadLease> threads;

    ~State() {
        DWORD error{};
        for (const auto& lease : threads) {
            (VOID)driver_process_action(lease.identity.process, TITAN_ACTION_RESUME, lease.identity.tid, error);
        }
        for (const auto& lease : processes) {
            (VOID)driver_process_action(lease.identity, TITAN_ACTION_RESUME, 0, error);
        }
    }

    ProcessLease* process_lease(ProcessIdentity identity) noexcept {
        const auto found = std::ranges::find(processes, identity, &ProcessLease::identity);
        return found == processes.end() ? nullptr : &*found;
    }
    ThreadLease* thread_lease(ThreadIdentity identity) noexcept {
        const auto found = std::ranges::find(threads, identity, &ThreadLease::identity);
        return found == threads.end() ? nullptr : &*found;
    }
};

ExecutionActions::ExecutionActions() : state_(std::make_unique<State>()) {}
ExecutionActions::~ExecutionActions() = default;

std::optional<ProcessIdentity> process_identity(std::uint32_t pid) {
    std::vector<DriverProcess> processes;
    DWORD error{};
    if (!read_process_snapshot(processes, error)) return std::nullopt;
    const auto* process = find_process(processes, pid);
    if (process == nullptr) return std::nullopt;
    return ProcessIdentity{process->pid, process->creation};
}

std::optional<ThreadIdentity> thread_identity(std::uint32_t pid, std::uint32_t tid) {
    const auto owner = process_identity(pid);
    if (!owner) return std::nullopt;
    std::vector<DriverThread> threads;
    DWORD error{};
    if (!read_thread_snapshot(pid, threads, error)) return std::nullopt;
    const auto* thread = find_thread(threads, tid);
    if (thread == nullptr) return std::nullopt;
    return ThreadIdentity{*owner, thread->tid, thread->creation};
}

ExecutionResult ExecutionActions::suspend(ProcessIdentity process) {
    if (process.pid <= 4 || !process.creation || process.pid == GetCurrentProcessId())
        return {ERROR_INVALID_PARAMETER};
    if (state_->process_lease(process) != nullptr) return {ERROR_BUSY};

    std::vector<DriverProcess> processes;
    DWORD error{};
    if (!read_process_snapshot(processes, error)) return {error};
    const auto* target = find_process(processes, process.pid);
    if (target == nullptr || target->creation != process.creation) return {ERROR_NOT_FOUND};

    std::vector<DriverThread> threads;
    if (!read_thread_snapshot(process.pid, threads, error)) return {error};
    if (!driver_process_action(process, TITAN_ACTION_SUSPEND, 0, error)) return {error};

    state_->processes.push_back({process, threads.size()});
    return {ERROR_SUCCESS, threads.size(), 1};
}

ExecutionResult ExecutionActions::suspend(ThreadIdentity thread) {
    if (thread.process.pid <= 4 || !thread.process.creation || !thread.tid || !thread.creation_time)
        return {ERROR_INVALID_PARAMETER};
    if (state_->thread_lease(thread) != nullptr) return {ERROR_BUSY};

    std::vector<DriverThread> threads;
    DWORD error{};
    if (!read_thread_snapshot(thread.process.pid, threads, error)) return {error};
    const auto* target = find_thread(threads, thread.tid);
    if (target == nullptr || target->creation != thread.creation_time) return {ERROR_NOT_FOUND};
    if (!driver_process_action(thread.process, TITAN_ACTION_SUSPEND, thread.tid, error)) return {error};

    state_->threads.push_back({thread});
    return {ERROR_SUCCESS, 1, 1};
}

ExecutionResult ExecutionActions::resume(ProcessIdentity process) {
    const auto* lease = state_->process_lease(process);
    if (lease == nullptr) return {ERROR_NOT_FOUND};
    DWORD error{};
    if (!driver_process_action(process, TITAN_ACTION_RESUME, 0, error)) return {error};
    const auto affected = lease->affected_threads;
    const auto found = std::ranges::find(state_->processes, process, &State::ProcessLease::identity);
    if (found != state_->processes.end()) state_->processes.erase(found);
    return {ERROR_SUCCESS, affected, 0};
}

ExecutionResult ExecutionActions::resume(ThreadIdentity thread) {
    if (state_->thread_lease(thread) == nullptr) return {ERROR_NOT_FOUND};
    DWORD error{};
    if (!driver_process_action(thread.process, TITAN_ACTION_RESUME, thread.tid, error)) return {error};
    const auto found = std::ranges::find(state_->threads, thread, &State::ThreadLease::identity);
    if (found != state_->threads.end()) state_->threads.erase(found);
    return {ERROR_SUCCESS, 1, 0};
}

bool ExecutionActions::owns_suspend(ProcessIdentity process) const noexcept {
    return state_->process_lease(process) != nullptr;
}

bool ExecutionActions::owns_suspend(ThreadIdentity thread) const noexcept {
    return state_->thread_lease(thread) != nullptr;
}

}
