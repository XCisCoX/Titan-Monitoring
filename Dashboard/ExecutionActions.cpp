#include "Dashboard/ExecutionActions.hpp"

#include <tlhelp32.h>
#include <algorithm>
#include <list>
#include <map>
#include <new>
#include <utility>

namespace titan::dashboard {
namespace {

class Handle {
public:
    explicit Handle(HANDLE value = nullptr) noexcept : value_(value) {}
    ~Handle() { if (*this) CloseHandle(value_); }
    Handle(Handle&& other) noexcept : value_(std::exchange(other.value_, nullptr)) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;

    [[nodiscard]] HANDLE get() const noexcept { return value_; }
    [[nodiscard]] explicit operator bool() const noexcept {
        return value_ != nullptr && value_ != INVALID_HANDLE_VALUE;
    }

private:
    HANDLE value_;
};

constexpr DWORD process_access = PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
constexpr DWORD inspect_thread = THREAD_QUERY_LIMITED_INFORMATION | SYNCHRONIZE;
constexpr DWORD change_thread = inspect_thread | THREAD_SUSPEND_RESUME;
constexpr DWORD action_failed = static_cast<DWORD>(-1);

DWORD check_alive(HANDLE handle) {
    const auto state = WaitForSingleObject(handle, 0);
    if (state == WAIT_TIMEOUT) return ERROR_SUCCESS;
    if (state == WAIT_OBJECT_0) return ERROR_NOT_FOUND;
    return GetLastError();
}

DWORD read_process_identity(HANDLE handle, DWORD pid, ProcessIdentity& identity) {
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(handle, &creation, &exit, &kernel, &user)) return GetLastError();
    if (const auto status = check_alive(handle); status != ERROR_SUCCESS) return status;
    identity = {pid, filetime_ticks(creation)};
    return ERROR_SUCCESS;
}

DWORD read_thread_identity(HANDLE handle, ProcessIdentity process, DWORD tid,
                           ThreadIdentity& identity) {
    const DWORD owner = GetProcessIdOfThread(handle);
    if (owner == 0) return GetLastError();
    if (owner != process.pid) return ERROR_NOT_FOUND;
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetThreadTimes(handle, &creation, &exit, &kernel, &user)) return GetLastError();
    if (const auto status = check_alive(handle); status != ERROR_SUCCESS) return status;
    identity = {process, tid, filetime_ticks(creation)};
    return ERROR_SUCCESS;
}

DWORD verify_action_target(HANDLE handle, ProcessIdentity expected) {
    ProcessIdentity actual{};
    if (const auto status = read_process_identity(handle, expected.pid, actual);
        status != ERROR_SUCCESS) return status;
    if (actual != expected) return ERROR_NOT_FOUND;
    BOOL critical{};
    if (!IsProcessCritical(handle, &critical)) return GetLastError();
    PROCESS_PROTECTION_LEVEL_INFORMATION protection{};
    if (!GetProcessInformation(handle, ProcessProtectionLevelInfo, &protection, sizeof(protection))) {
        return GetLastError();
    }
    return critical || protection.ProtectionLevel != PROTECTION_LEVEL_NONE ?
        ERROR_ACCESS_DENIED : ERROR_SUCCESS;
}

struct ThreadIncrement {
    explicit ThreadIncrement(Handle handle) noexcept : handle(std::move(handle)) {}
    ThreadIncrement(const ThreadIncrement&) = delete;
    ThreadIncrement& operator=(const ThreadIncrement&) = delete;

    ~ThreadIncrement() {
        if (held) ResumeThread(handle.get());
    }

    Handle handle;
    bool held{};
};

struct Lease {
    Lease(ProcessIdentity process, std::optional<ThreadIdentity> selected, Handle owner) noexcept
        : process(process), selected(selected), owner(std::move(owner)) {}

    ProcessIdentity process;
    std::optional<ThreadIdentity> selected;
    Handle owner;
    std::map<DWORD, ThreadIncrement> threads;
};

DWORD acquire_increment(Lease& lease, DWORD tid, Handle handle) {
    auto [entry, inserted] = lease.threads.try_emplace(tid, std::move(handle));
    if (!inserted) return ERROR_BUSY;
    if (SuspendThread(entry->second.handle.get()) == action_failed) {
        const auto error = GetLastError();
        lease.threads.erase(entry);
        return error;
    }
    entry->second.held = true;
    return ERROR_SUCCESS;
}

ExecutionResult release_increments(Lease& lease) {
    ExecutionResult result{};
    for (auto entry = lease.threads.begin(); entry != lease.threads.end();) {
        const auto handle = entry->second.handle.get();
        if (check_alive(handle) == ERROR_NOT_FOUND) {
            entry->second.held = false;
            entry = lease.threads.erase(entry);
            continue;
        }

        const DWORD previous = ResumeThread(handle);
        if (previous == action_failed) {
            const auto error = GetLastError();
            if (check_alive(handle) != ERROR_NOT_FOUND) {
                if (!result.error) result.error = error;
                ++entry;
                continue;
            }
        } else if (previous != 0) {
            ++result.affected_threads;
        } else if (!result.error) {
            result.error = ERROR_NOT_READY;
        }
        entry->second.held = false;
        entry = lease.threads.erase(entry);
    }
    result.remaining_owned_increments = lease.threads.size();
    return result;
}

DWORD acquire_snapshot(Lease& lease, std::size_t& added) {
    Handle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0));
    if (!snapshot) return GetLastError();
    THREADENTRY32 entry{};
    entry.dwSize = sizeof(entry);
    if (!Thread32First(snapshot.get(), &entry)) {
        const auto error = GetLastError();
        return error == ERROR_NO_MORE_FILES ? ERROR_SUCCESS : error;
    }
    do {
        if (entry.dwSize < offsetof(THREADENTRY32, th32OwnerProcessID) +
                           sizeof(entry.th32OwnerProcessID)) {
            return ERROR_INVALID_DATA;
        }
        const auto tid = entry.th32ThreadID;
        entry.dwSize = sizeof(entry);
        if (entry.th32OwnerProcessID != lease.process.pid) continue;

        if (const auto existing = lease.threads.find(tid); existing != lease.threads.end()) {
            const auto status = check_alive(existing->second.handle.get());
            if (status == ERROR_SUCCESS) continue;
            if (status != ERROR_NOT_FOUND) return status;
            existing->second.held = false;
            lease.threads.erase(existing);
        }

        Handle handle(OpenThread(change_thread, FALSE, tid));
        if (!handle) {
            const auto status = GetLastError();
            if (status == ERROR_INVALID_PARAMETER || status == ERROR_NOT_FOUND) continue;
            return status;
        }
        ThreadIdentity actual{};
        const auto status = read_thread_identity(handle.get(), lease.process, tid, actual);
        if (status == ERROR_NOT_FOUND) continue;
        if (status != ERROR_SUCCESS) return status;
        if (const auto suspended = acquire_increment(lease, tid, std::move(handle));
            suspended != ERROR_SUCCESS) return suspended;
        ++added;
    } while (Thread32Next(snapshot.get(), &entry));
    const auto error = GetLastError();
    return error == ERROR_NO_MORE_FILES ? ERROR_SUCCESS : error;
}

}

struct ExecutionActions::State {
    std::list<Lease> leases;

    auto find(ProcessIdentity process, std::optional<ThreadIdentity> thread) noexcept {
        return std::find_if(leases.begin(), leases.end(), [&](const Lease& lease) {
            return lease.process == process && lease.selected == thread;
        });
    }

    ExecutionResult finish(std::list<Lease>::iterator position, DWORD original = ERROR_SUCCESS) {
        ExecutionResult result = release_increments(*position);
        if (position->threads.empty()) leases.erase(position);
        if (original != ERROR_SUCCESS) result.error = original;
        return result;
    }

    ExecutionResult suspend(ProcessIdentity process, std::optional<ThreadIdentity> thread) {
        if (process.pid <= 4 || process.creation == 0 || process.pid == GetCurrentProcessId() ||
            (thread && (!thread->tid || !thread->creation_time))) return {ERROR_INVALID_PARAMETER};
        if (const auto existing = find(process, thread); existing != leases.end()) {
            return {ERROR_BUSY, 0, existing->threads.size()};
        }

        Handle owner(OpenProcess(process_access, FALSE, process.pid));
        if (!owner) return {GetLastError()};
        if (const auto status = verify_action_target(owner.get(), process); status != ERROR_SUCCESS) {
            return {status};
        }
        auto position = leases.end();
        try {
            position = leases.emplace(position, process, thread, std::move(owner));
            if (thread) {
                Handle handle(OpenThread(change_thread, FALSE, thread->tid));
                if (!handle) return finish(position, GetLastError());
                ThreadIdentity actual{};
                const auto status = read_thread_identity(handle.get(), process, thread->tid, actual);
                if (status != ERROR_SUCCESS) return finish(position, status);
                if (actual != *thread) return finish(position, ERROR_NOT_FOUND);
                if (const auto changed = acquire_increment(*position, thread->tid, std::move(handle));
                    changed != ERROR_SUCCESS) return finish(position, changed);
                return {ERROR_SUCCESS, 1, 1};
            }

            for (int attempt = 0; attempt < 4; ++attempt) {
                std::size_t added{};
                const auto status = acquire_snapshot(*position, added);
                if (status != ERROR_SUCCESS) return finish(position, status);
                if (const auto alive = check_alive(position->owner.get()); alive != ERROR_SUCCESS) {
                    return finish(position, alive);
                }
                if (added == 0) {
                    const auto count = position->threads.size();
                    if (count == 0) return finish(position, ERROR_NOT_FOUND);
                    return {ERROR_SUCCESS, count, count};
                }
            }
            return finish(position, ERROR_RETRY);
        } catch (const std::bad_alloc&) {
            if (position != leases.end()) return finish(position, ERROR_OUTOFMEMORY);
            return {ERROR_OUTOFMEMORY};
        }
    }

    ExecutionResult resume(ProcessIdentity process, std::optional<ThreadIdentity> thread) {
        const auto position = find(process, thread);
        if (position == leases.end()) return {ERROR_NOT_FOUND};
        return finish(position);
    }
};

std::optional<ProcessIdentity> process_identity(std::uint32_t pid) {
    Handle handle(OpenProcess(process_access, FALSE, pid));
    if (!handle) return std::nullopt;
    ProcessIdentity result{};
    if (read_process_identity(handle.get(), pid, result) != ERROR_SUCCESS) return std::nullopt;
    return result;
}

std::optional<ThreadIdentity> thread_identity(std::uint32_t pid, std::uint32_t tid) {
    Handle owner(OpenProcess(process_access, FALSE, pid));
    if (!owner) return std::nullopt;
    ProcessIdentity process{};
    if (read_process_identity(owner.get(), pid, process) != ERROR_SUCCESS) return std::nullopt;
    Handle handle(OpenThread(inspect_thread, FALSE, tid));
    if (!handle) return std::nullopt;
    ThreadIdentity result{};
    if (read_thread_identity(handle.get(), process, tid, result) != ERROR_SUCCESS ||
        check_alive(owner.get()) != ERROR_SUCCESS) return std::nullopt;
    return result;
}

ExecutionActions::ExecutionActions() : state_(std::make_unique<State>()) {}
ExecutionActions::~ExecutionActions() = default;

ExecutionResult ExecutionActions::suspend(ProcessIdentity process) {
    return state_->suspend(process, std::nullopt);
}

ExecutionResult ExecutionActions::suspend(ThreadIdentity thread) {
    return state_->suspend(thread.process, thread);
}

ExecutionResult ExecutionActions::resume(ProcessIdentity process) {
    return state_->resume(process, std::nullopt);
}

ExecutionResult ExecutionActions::resume(ThreadIdentity thread) {
    return state_->resume(thread.process, thread);
}

bool ExecutionActions::owns_suspend(ProcessIdentity process) const noexcept {
    return state_->find(process, std::nullopt) != state_->leases.end();
}

bool ExecutionActions::owns_suspend(ThreadIdentity thread) const noexcept {
    return state_->find(thread.process, thread) != state_->leases.end();
}

}
