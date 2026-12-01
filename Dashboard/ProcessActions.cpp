#include "Dashboard/ProcessActions.hpp"

namespace titan::dashboard {
EndProcessResult end_process(ProcessIdentity identity) noexcept {
    using Status = EndProcessStatus;
    if (identity.pid <= 4 || !identity.creation || identity.pid == GetCurrentProcessId())
        return {Status::invalid_target};

    const HANDLE handle = OpenProcess(PROCESS_TERMINATE | PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                                      FALSE, identity.pid);
    if (!handle) return {Status::windows_error, GetLastError()};
    struct Close {
        HANDLE handle;
        ~Close() { CloseHandle(handle); }
    } close{handle};

    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(handle, &creation, &exit, &kernel, &user)) return {Status::windows_error, GetLastError()};
    const auto state = WaitForSingleObject(handle, 0);
    if (state == WAIT_FAILED) return {Status::windows_error, GetLastError()};
    if (filetime_ticks(creation) != identity.creation || state == WAIT_OBJECT_0)
        return {Status::changed};

    BOOL critical{};
    if (!IsProcessCritical(handle, &critical)) return {Status::windows_error, GetLastError()};
    PROCESS_PROTECTION_LEVEL_INFORMATION protection{};
    if (!GetProcessInformation(handle, ProcessProtectionLevelInfo, &protection, sizeof(protection)))
        return {Status::windows_error, GetLastError()};
    if (critical || protection.ProtectionLevel != PROTECTION_LEVEL_NONE) return {Status::protected_process};

    if (!TerminateProcess(handle, ERROR_PROCESS_ABORTED)) return {Status::windows_error, GetLastError()};
    switch (WaitForSingleObject(handle, 0)) {
    case WAIT_OBJECT_0: return {Status::ended};
    case WAIT_TIMEOUT: return {Status::requested};
    default: return {Status::windows_error, GetLastError()};
    }
}
}

