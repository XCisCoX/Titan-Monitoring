#include <winsock2.h>

#include "Dashboard/WfpCapture.hpp"
#include "Shared/TitanPacket.h"

#include <algorithm>
#include <array>
#include <string>

namespace titan::dashboard {
namespace {

struct KernelHandle {
    HANDLE value{};
    ~KernelHandle() {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
    }
};

struct ServiceHandle {
    SC_HANDLE value{};
    ~ServiceHandle() {
        if (value) CloseServiceHandle(value);
    }
};

DWORD verify_server(HANDLE pipe) {
    ULONG pid{};
    if (!GetNamedPipeServerProcessId(pipe, &pid)) return GetLastError();
    ServiceHandle manager{OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT)};
    if (!manager.value) return GetLastError();
    ServiceHandle service{OpenServiceW(manager.value, L"TitanService", SERVICE_QUERY_STATUS)};
    if (!service.value) return GetLastError();
    SERVICE_STATUS_PROCESS status{};
    DWORD used{};
    if (!QueryServiceStatusEx(service.value, SC_STATUS_PROCESS_INFO, reinterpret_cast<BYTE*>(&status),
                              sizeof(status), &used)) return GetLastError();
    return status.dwCurrentState == SERVICE_RUNNING && pid == status.dwProcessId ? ERROR_SUCCESS : ERROR_ACCESS_DENIED;
}

enum class Direction { read, write };

DWORD transfer(HANDLE pipe, HANDLE wake, HANDLE cancel, void* buffer, DWORD size, Direction direction) {
    auto* bytes = static_cast<std::uint8_t*>(buffer);
    const auto deadline = GetTickCount64() + 4000;
    while (size) {
        if (WaitForSingleObject(cancel, 0) == WAIT_OBJECT_0) return ERROR_CANCELLED;
        if (!ResetEvent(wake)) return GetLastError();
        OVERLAPPED operation{};
        operation.hEvent = wake;
        DWORD count{};
        const auto started = direction == Direction::read ? ReadFile(pipe, bytes, size, &count, &operation)
                                                           : WriteFile(pipe, bytes, size, &count, &operation);
        if (!started) {
            const auto code = GetLastError();
            if (code != ERROR_IO_PENDING) return code;
            const auto now = GetTickCount64();
            const HANDLE events[]{cancel, wake};
            const auto ready = WaitForMultipleObjects(2, events, FALSE, now < deadline ? static_cast<DWORD>(deadline - now) : 0);
            if (ready != WAIT_OBJECT_0 + 1) {
                const auto failure = ready == WAIT_TIMEOUT ? ERROR_TIMEOUT :
                                     ready == WAIT_OBJECT_0 ? ERROR_CANCELLED : GetLastError();
                CancelIoEx(pipe, &operation);
                GetOverlappedResult(pipe, &operation, &count, TRUE);
                return failure;
            }
            if (!GetOverlappedResult(pipe, &operation, &count, FALSE)) return GetLastError();
        }
        if (!count || count > size) return ERROR_BROKEN_PIPE;
        bytes += count;
        size -= count;
    }
    return ERROR_SUCCESS;
}

bool valid(const TITAN_PACKET_RECORD& record, DWORD pid) {
    return record.pid == pid && record.qpc != 0 &&
           (record.flags & ~static_cast<TITAN_UINT32>(TITAN_PACKET_KNOWN_FLAGS)) == 0 &&
           (record.family == 4 || record.family == 6) &&
           (record.protocol == IPPROTO_TCP || record.protocol == IPPROTO_UDP) &&
           record.captured <= TITAN_PACKET_BYTES && record.captured <= record.indicated &&
           (!(record.flags & TITAN_PACKET_COPY_FAILED) || record.captured == 0);
}

}

DWORD capture_wfp(ProcessIdentity target, std::chrono::seconds duration,
                  const std::function<void(const WfpPacket&)>& packet,
                  const std::function<void(const WfpReadStatus&)>& status,
                  std::stop_token stop) {
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(duration).count();
    if (target.pid <= 4 || !target.creation || elapsed < TITAN_PACKET_MIN_DURATION_MS ||
        elapsed > TITAN_PACKET_MAX_DURATION_MS) return ERROR_INVALID_PARAMETER;
    KernelHandle cancel{CreateEventW(nullptr, TRUE, FALSE, nullptr)}, wake{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!cancel.value || !wake.value) return GetLastError();
    const std::stop_callback on_stop(stop, [&] { SetEvent(cancel.value); });
    DWORD session{};
    if (!ProcessIdToSessionId(GetCurrentProcessId(), &session)) return GetLastError();
    const auto name = std::wstring(TITAN_PACKET_PIPE_PREFIX) + std::to_wstring(session);
    const auto connect_deadline = GetTickCount64() + 2000;
    KernelHandle pipe;
    DWORD error{};
    do {
        if (stop.stop_requested()) return ERROR_CANCELLED;
        pipe.value = CreateFileW(name.c_str(), GENERIC_READ | FILE_WRITE_DATA, 0, nullptr, OPEN_EXISTING,
                                 FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr);
        if (pipe.value != INVALID_HANDLE_VALUE) break;
        error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY) return error;
        if (WaitForSingleObject(cancel.value, 100) == WAIT_OBJECT_0) return ERROR_CANCELLED;
    } while (GetTickCount64() < connect_deadline);
    if (pipe.value == INVALID_HANDLE_VALUE) return error;
    if (const auto trust = verify_server(pipe.value); trust) return trust;

    TITAN_PACKET_REQUEST request{};
    request.target = {TITAN_PACKET_VERSION, sizeof(TITAN_PACKET_CONFIG), target.pid, TITAN_PACKET_BYTES, target.creation};
    request.duration_ms = static_cast<TITAN_UINT32>(elapsed);
    error = transfer(pipe.value, wake.value, cancel.value, &request, sizeof(request), Direction::write);
    if (error) return error;

    std::array<TITAN_PACKET_RECORD, TITAN_PACKET_MAX_BATCH> records;
    WfpReadStatus source{};
    const auto receive_deadline = GetTickCount64() + elapsed + 8000;
    while (!stop.stop_requested() && GetTickCount64() < receive_deadline) {
        TITAN_PACKET_MESSAGE message{};
        error = transfer(pipe.value, wake.value, cancel.value, &message, sizeof(message), Direction::read);
        if (error) return error;
        const auto& batch = message.batch;
        if (message.version != TITAN_PACKET_VERSION || message.size != sizeof(message) || message.finished > 1 ||
            batch.count > TITAN_PACKET_MAX_BATCH || (message.finished && batch.count)) return ERROR_INVALID_DATA;
        if (message.status) return message.finished ? message.status : ERROR_INVALID_DATA;
        if (batch.version != TITAN_PACKET_VERSION || batch.size != sizeof(batch) ||
            batch.event_size != sizeof(TITAN_PACKET_RECORD) || !batch.qpc_frequency || !message.qpc_origin ||
            (!source.qpc_frequency && batch.count) ||
            (source.qpc_frequency && (source.qpc_frequency != batch.qpc_frequency ||
                source.qpc_origin != message.qpc_origin || source.dropped > batch.dropped))) return ERROR_INVALID_DATA;

        const auto count = static_cast<DWORD>(batch.count * sizeof(TITAN_PACKET_RECORD));
        if (count) {
            error = transfer(pipe.value, wake.value, cancel.value, records.data(), count, Direction::read);
            if (error) return error;
        }
        const auto received = std::span(records).first(batch.count);
        if (!std::ranges::all_of(received, [&](const auto& record) { return valid(record, target.pid); }))
            return ERROR_INVALID_DATA;
        source = {batch.qpc_frequency, message.qpc_origin, batch.dropped};
        status(source);
        for (const auto& record : received) {
            WfpPacket item{};
            item.qpc = record.qpc;
            item.indicated_bytes = record.indicated;
            item.ip_version = record.family;
            item.protocol = record.protocol;
            item.local_port = record.local_port;
            item.remote_port = record.remote_port;
            std::ranges::copy(record.local_address, item.local.begin());
            std::ranges::copy(record.remote_address, item.remote.begin());
            item.bytes = std::span(record.bytes).first(record.captured);
            item.inbound = (record.flags & TITAN_PACKET_INBOUND) != 0;
            item.transport_header = (record.flags & TITAN_PACKET_TRANSPORT_HEADER) != 0;
            item.copy_failed = (record.flags & TITAN_PACKET_COPY_FAILED) != 0;
            packet(item);
        }
        if (message.finished) return ERROR_SUCCESS;
    }
    return stop.stop_requested() ? ERROR_CANCELLED : ERROR_TIMEOUT;
}

}
