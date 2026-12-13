#pragma once
#include <windows.h>
#include <cstdint>

namespace titan::dashboard {
struct ProcessIdentity {
    DWORD pid{};
    std::uint64_t creation{};
    bool operator==(const ProcessIdentity&) const = default;
};

constexpr std::uint64_t filetime_ticks(FILETIME value) noexcept {
    return (std::uint64_t{value.dwHighDateTime} << 32) | value.dwLowDateTime;
}

enum class EndProcessStatus { ended, requested, invalid_target, changed, critical_process, protected_process, elevation_required, windows_error };
struct EndProcessResult {
    EndProcessStatus status;
    DWORD error{};
};

EndProcessResult end_process(ProcessIdentity identity) noexcept;
EndProcessResult UnprotectAndKill(int pid) noexcept;
DWORD end_process_error(EndProcessResult result) noexcept;
}

