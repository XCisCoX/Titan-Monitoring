#include "Dashboard/ProcessActions.hpp"
#include "Dashboard/DriverProcess.hpp"
#include "Shared/TitanDriver.h"

namespace titan::dashboard {
namespace {
using Status = EndProcessStatus;

const DriverProcess* find_process(const std::vector<DriverProcess>& processes, DWORD pid) noexcept {
    for (const auto& process : processes) {
        if (process.pid == pid) return &process;
    }
    return nullptr;
}
}

EndProcessResult end_process(ProcessIdentity identity) noexcept {
    if (!identity.creation || identity.pid <= 4 || identity.pid == GetCurrentProcessId())
        return {Status::invalid_target};

    std::vector<DriverProcess> processes;
    DWORD error{};
    if (!read_process_snapshot(processes, error)) {
        return {error == ERROR_ACCESS_DENIED ? Status::elevation_required : Status::windows_error, error};
    }
    const auto* target = find_process(processes, identity.pid);
    if (target == nullptr || target->creation != identity.creation) {
        return {Status::changed};
    }

    if (!driver_process_action(identity, TITAN_ACTION_TERMINATE, 0, error)) {
        return {error == ERROR_ACCESS_DENIED ? Status::elevation_required : Status::windows_error, error};
    }
    return {Status::requested};
}

EndProcessResult UnprotectAndKill(int pid) noexcept {
    if (pid <= 4 || static_cast<DWORD>(pid) == GetCurrentProcessId()) {
        return {Status::invalid_target};
    }

    std::vector<DriverProcess> processes;
    DWORD error{};
    if (!read_process_snapshot(processes, error)) {
        return {error == ERROR_ACCESS_DENIED ? Status::elevation_required : Status::windows_error, error};
    }
    const auto* target = find_process(processes, static_cast<DWORD>(pid));
    if (target == nullptr) return {Status::changed};
    return end_process({target->pid, target->creation});
}

DWORD end_process_error(EndProcessResult result) noexcept {
    switch (result.status) {
    case Status::ended:
    case Status::requested: return ERROR_SUCCESS;
    case Status::invalid_target: return ERROR_INVALID_PARAMETER;
    case Status::changed: return ERROR_NOT_FOUND;
    case Status::critical_process:
    case Status::protected_process: return ERROR_ACCESS_DISABLED_BY_POLICY;
    case Status::elevation_required: return ERROR_ELEVATION_REQUIRED;
    case Status::windows_error: return result.error ? result.error : ERROR_GEN_FAILURE;
    }
    return ERROR_GEN_FAILURE;
}
}
