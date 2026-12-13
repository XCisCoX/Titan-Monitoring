#include "Dashboard/DriverProcess.hpp"
#include "Shared/TitanDriver.h"

#include <cstddef>
#include <cstdint>

namespace titan::dashboard {
namespace {
constexpr wchar_t control_device[] = L"\\\\.\\TitanControl";

HANDLE open_control(DWORD access, DWORD& error) noexcept {
    const HANDLE device = CreateFileW(control_device, access, 0, nullptr, OPEN_EXISTING,
                                      FILE_ATTRIBUTE_NORMAL, nullptr);
    if (device == INVALID_HANDLE_VALUE) {
        error = GetLastError();
        return INVALID_HANDLE_VALUE;
    }
    return device;
}

std::wstring wide_field(const TITAN_UINT16* value, TITAN_UINT32 chars) noexcept {
    if (value == nullptr || chars == 0) return {};
    const auto limit = static_cast<std::size_t>(chars);
    return std::wstring(reinterpret_cast<const wchar_t*>(value), limit);
}
}

bool read_process_snapshot(std::vector<DriverProcess>& processes, DWORD& error) noexcept {
    processes.clear();
    error = ERROR_SUCCESS;
    const HANDLE device = open_control(GENERIC_READ, error);
    if (device == INVALID_HANDLE_VALUE) return false;

    constexpr std::size_t capacity = TITAN_DRIVER_PROCESS_LIMIT;
    constexpr std::size_t bytes = sizeof(TITAN_DRIVER_PROCESS_SNAPSHOT) +
                                  capacity * sizeof(TITAN_DRIVER_PROCESS);
    std::vector<std::uint8_t> buffer(bytes);
    TITAN_DRIVER_REQUEST request{};
    request.version = TITAN_DRIVER_VERSION;
    request.size = sizeof(request);
    DWORD returned{};
    const BOOL ok = DeviceIoControl(device, TITAN_IOCTL_PROCESS_SNAPSHOT, &request, sizeof(request),
                                    buffer.data(), static_cast<DWORD>(buffer.size()), &returned, nullptr);
    if (!ok) {
        error = GetLastError();
        CloseHandle(device);
        return false;
    }
    CloseHandle(device);

    if (returned < sizeof(TITAN_DRIVER_PROCESS_SNAPSHOT)) {
        error = ERROR_INVALID_DATA;
        return false;
    }
    const auto* header = reinterpret_cast<const TITAN_DRIVER_PROCESS_SNAPSHOT*>(buffer.data());
    if (header->version != TITAN_DRIVER_VERSION || header->size != sizeof(*header) ||
        header->entry_size != sizeof(TITAN_DRIVER_PROCESS) || header->count > capacity ||
        returned < sizeof(*header) + header->count * sizeof(TITAN_DRIVER_PROCESS)) {
        error = ERROR_INVALID_DATA;
        return false;
    }

    processes.reserve(header->count);
    const auto* records = reinterpret_cast<const TITAN_DRIVER_PROCESS*>(buffer.data() + sizeof(*header));
    for (TITAN_UINT32 index = 0; index < header->count; ++index) {
        const auto& record = records[index];
        DriverProcess process;
        process.pid = static_cast<std::uint32_t>(record.pid);
        process.parent_pid = static_cast<std::uint32_t>(record.parent_pid);
        process.creation = record.creation;
        process.kernel_time = record.kernel_time;
        process.user_time = record.user_time;
        process.read_bytes = record.read_bytes;
        process.write_bytes = record.write_bytes;
        process.other_bytes = record.other_bytes;
        process.working_set = record.working_set;
        process.private_bytes = record.private_bytes;
        process.virtual_bytes = record.virtual_bytes;
        process.thread_count = record.thread_count;
        process.handle_count = record.handle_count;
        process.session_id = record.session_id;
        process.protection = record.protection;
        process.flags = record.flags;
        process.name = wide_field(record.name, record.name_chars);
        process.path = wide_field(record.path, record.path_chars);
        processes.push_back(std::move(process));
    }
    return true;
}

bool read_thread_snapshot(std::uint32_t pid, std::vector<DriverThread>& threads, DWORD& error) noexcept {
    threads.clear();
    error = ERROR_SUCCESS;
    const HANDLE device = open_control(GENERIC_READ, error);
    if (device == INVALID_HANDLE_VALUE) return false;

    constexpr std::size_t capacity = 4096;
    constexpr std::size_t bytes = sizeof(TITAN_DRIVER_THREAD_SNAPSHOT) +
                                  capacity * sizeof(TITAN_DRIVER_THREAD);
    std::vector<std::uint8_t> buffer(bytes);
    TITAN_DRIVER_REQUEST request{};
    request.version = TITAN_DRIVER_VERSION;
    request.size = sizeof(request);
    request.arg = pid;
    DWORD returned{};
    const BOOL ok = DeviceIoControl(device, TITAN_IOCTL_THREAD_SNAPSHOT, &request, sizeof(request),
                                    buffer.data(), static_cast<DWORD>(buffer.size()), &returned, nullptr);
    if (!ok) {
        error = GetLastError();
        CloseHandle(device);
        return false;
    }
    CloseHandle(device);

    if (returned < sizeof(TITAN_DRIVER_THREAD_SNAPSHOT)) {
        error = ERROR_INVALID_DATA;
        return false;
    }
    const auto* header = reinterpret_cast<const TITAN_DRIVER_THREAD_SNAPSHOT*>(buffer.data());
    if (header->version != TITAN_DRIVER_VERSION || header->size != sizeof(*header) ||
        header->entry_size != sizeof(TITAN_DRIVER_THREAD) || header->count > capacity ||
        returned < sizeof(*header) + header->count * sizeof(TITAN_DRIVER_THREAD)) {
        error = ERROR_INVALID_DATA;
        return false;
    }

    threads.reserve(header->count);
    const auto* records = reinterpret_cast<const TITAN_DRIVER_THREAD*>(buffer.data() + sizeof(*header));
    for (TITAN_UINT32 index = 0; index < header->count; ++index) {
        const auto& record = records[index];
        DriverThread thread;
        thread.pid = static_cast<std::uint32_t>(record.pid);
        thread.tid = static_cast<std::uint32_t>(record.tid);
        thread.creation = record.creation;
        thread.kernel_time = record.kernel_time;
        thread.user_time = record.user_time;
        thread.state = record.state;
        thread.wait_reason = record.wait_reason;
        thread.priority = record.priority;
        thread.base_priority = record.base_priority;
        thread.context_switches = record.context_switches;
        threads.push_back(thread);
    }
    return true;
}

bool read_network_snapshot(std::vector<DriverNetwork>& network, DWORD& error) noexcept {
    network.clear();
    error = ERROR_SUCCESS;
    const HANDLE device = open_control(GENERIC_READ, error);
    if (device == INVALID_HANDLE_VALUE) return false;

    constexpr std::size_t capacity = 256;
    constexpr std::size_t bytes = sizeof(TITAN_DRIVER_NETWORK_SNAPSHOT) +
                                  capacity * sizeof(TITAN_DRIVER_NETWORK);
    std::vector<std::uint8_t> buffer(bytes);
    TITAN_DRIVER_REQUEST request{};
    request.version = TITAN_DRIVER_VERSION;
    request.size = sizeof(request);
    DWORD returned{};
    const BOOL ok = DeviceIoControl(device, TITAN_IOCTL_NETWORK_SNAPSHOT, &request, sizeof(request),
                                    buffer.data(), static_cast<DWORD>(buffer.size()), &returned, nullptr);
    if (!ok) {
        error = GetLastError();
        CloseHandle(device);
        return false;
    }
    CloseHandle(device);

    if (returned < sizeof(TITAN_DRIVER_NETWORK_SNAPSHOT)) {
        error = ERROR_INVALID_DATA;
        return false;
    }
    const auto* header = reinterpret_cast<const TITAN_DRIVER_NETWORK_SNAPSHOT*>(buffer.data());
    if (header->version != TITAN_DRIVER_VERSION || header->size != sizeof(*header) ||
        header->entry_size != sizeof(TITAN_DRIVER_NETWORK) || header->count > capacity ||
        returned < sizeof(*header) + header->count * sizeof(TITAN_DRIVER_NETWORK)) {
        error = ERROR_INVALID_DATA;
        return false;
    }

    network.reserve(header->count);
    const auto* records = reinterpret_cast<const TITAN_DRIVER_NETWORK*>(buffer.data() + sizeof(*header));
    for (TITAN_UINT32 index = 0; index < header->count; ++index) {
        DriverNetwork entry;
        entry.pid = static_cast<std::uint32_t>(records[index].pid);
        entry.incoming = records[index].incoming;
        entry.outgoing = records[index].outgoing;
        network.push_back(entry);
    }
    return true;
}

bool driver_process_action(ProcessIdentity identity, std::uint32_t action, std::uint32_t tid,
                           DWORD& error) noexcept {
    error = ERROR_SUCCESS;
    const HANDLE device = open_control(GENERIC_READ | GENERIC_WRITE, error);
    if (device == INVALID_HANDLE_VALUE) return false;

    TITAN_DRIVER_ACTION request{};
    request.version = TITAN_DRIVER_VERSION;
    request.size = sizeof(request);
    request.pid = identity.pid;
    request.tid = tid;
    request.action = action;
    request.creation = identity.creation;
    DWORD returned{};
    const BOOL ok = DeviceIoControl(device, TITAN_IOCTL_PROCESS_ACTION, &request, sizeof(request),
                                    nullptr, 0, &returned, nullptr);
    error = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(device);
    return ok != FALSE;
}

}
