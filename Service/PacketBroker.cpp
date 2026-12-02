#include "Service/PacketBroker.hpp"
#include "Shared/TitanPacket.h"

#include <windows.h>
#include <sddl.h>
#include <wtsapi32.h>

#include <algorithm>
#include <array>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace titan {
namespace {

constexpr DWORD no_session = std::numeric_limits<DWORD>::max();
constexpr DWORD listener_refresh_ms = 3000;
constexpr DWORD request_timeout_ms = 2500;
constexpr DWORD transfer_timeout_ms = 1000;
constexpr DWORD packet_poll_ms = 20;
constexpr DWORD packet_heartbeat_ms = 200;

struct Handle {
    HANDLE value{};
    ~Handle() { if (valid()) CloseHandle(value); }
    bool valid() const { return value && value != INVALID_HANDLE_VALUE; }
};

struct Local {
    HLOCAL value{};
    ~Local() { if (value) LocalFree(value); }
};

std::vector<unsigned char> token_information(HANDLE token, TOKEN_INFORMATION_CLASS type) {
    DWORD size{};
    GetTokenInformation(token, type, nullptr, 0, &size);
    if (!size || size > 65536) return {};
    std::vector<unsigned char> data(size);
    if (!GetTokenInformation(token, type, data.data(), size, &size)) return {};
    return data;
}

bool packet_acl(HANDLE token, Local& descriptor) {
    const auto data = token_information(token, TokenLogonSid);
    if (data.size() < sizeof(TOKEN_GROUPS)) return false;
    const auto* groups = reinterpret_cast<const TOKEN_GROUPS*>(data.data());
    if (groups->GroupCount != 1 || (groups->Groups[0].Attributes & SE_GROUP_LOGON_ID) != SE_GROUP_LOGON_ID)
        return false;
    wchar_t* text{};
    if (!ConvertSidToStringSidW(groups->Groups[0].Sid, &text)) return false;
    Local sid{text};
    // FILE_GENERIC_READ and FILE_WRITE_DATA. FILE_GENERIC_WRITE also allows creating pipe instances.
    const auto sddl = std::wstring(L"D:P(A;;GA;;;SY)(A;;0x0012008B;;;") + text + L")";
    return ConvertStringSecurityDescriptorToSecurityDescriptorW(
        sddl.c_str(), SDDL_REVISION_1, &descriptor.value, nullptr) != FALSE;
}

struct WaitContext {
    HANDLE stop{};
    DWORD session{no_session};
    HANDLE peer{};
    HANDLE target{};

    DWORD interrupted() const {
        if ((stop && WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) ||
            (session != no_session && WTSGetActiveConsoleSessionId() != session)) return ERROR_CANCELLED;
        if (peer && WaitForSingleObject(peer, 0) == WAIT_OBJECT_0) return ERROR_BROKEN_PIPE;
        if (target && WaitForSingleObject(target, 0) == WAIT_OBJECT_0) return ERROR_PROCESS_ABORTED;
        return ERROR_SUCCESS;
    }

    void pause(DWORD delay) const {
        HANDLE events[3]{};
        DWORD count{};
        if (stop) events[count++] = stop;
        if (peer) events[count++] = peer;
        if (target) events[count++] = target;
        if (count) WaitForMultipleObjects(count, events, FALSE, delay);
        else Sleep(delay);
    }
};

void cancel_io(HANDLE file, OVERLAPPED& operation) {
    CancelIoEx(file, &operation);
    DWORD ignored{};
    GetOverlappedResult(file, &operation, &ignored, TRUE);
}

DWORD await_io(HANDLE file, OVERLAPPED& operation, const WaitContext& context, ULONGLONG deadline,
               DWORD& transferred) {
    HANDLE events[4]{operation.hEvent};
    DWORD count = 1;
    if (context.stop) events[count++] = context.stop;
    if (context.peer) events[count++] = context.peer;
    if (context.target) events[count++] = context.target;
    DWORD error{};
    for (;;) {
        error = context.interrupted();
        if (error != ERROR_SUCCESS) break;
        const auto now = GetTickCount64();
        if (now >= deadline) { error = ERROR_TIMEOUT; break; }
        const auto delay = static_cast<DWORD>(std::min<ULONGLONG>(deadline - now, 100));
        const auto result = WaitForMultipleObjects(count, events, FALSE, delay);
        if (result == WAIT_OBJECT_0) {
            return GetOverlappedResult(file, &operation, &transferred, FALSE) ? ERROR_SUCCESS : GetLastError();
        }
        if (result == WAIT_FAILED) { error = GetLastError(); break; }
    }
    cancel_io(file, operation);
    return error;
}

DWORD connect_pipe(HANDLE pipe, HANDLE wake, const WaitContext& context) {
    ResetEvent(wake);
    OVERLAPPED operation{};
    operation.hEvent = wake;
    if (ConnectNamedPipe(pipe, &operation)) return ERROR_SUCCESS;
    const DWORD error = GetLastError();
    if (error == ERROR_PIPE_CONNECTED) return ERROR_SUCCESS;
    DWORD transferred{};
    return error == ERROR_IO_PENDING ?
        await_io(pipe, operation, context, GetTickCount64() + listener_refresh_ms, transferred) : error;
}

DWORD read_request(HANDLE pipe, HANDLE wake, const WaitContext& context, TITAN_PACKET_REQUEST& request) {
    auto* cursor = reinterpret_cast<unsigned char*>(&request);
    auto remaining = static_cast<DWORD>(sizeof(request));
    const auto deadline = GetTickCount64() + request_timeout_ms;
    while (remaining) {
        if (auto error = context.interrupted(); error != ERROR_SUCCESS) return error;
        ResetEvent(wake);
        OVERLAPPED operation{};
        operation.hEvent = wake;
        DWORD used{};
        if (!ReadFile(pipe, cursor, remaining, &used, &operation)) {
            auto error = GetLastError();
            if (error == ERROR_IO_PENDING) error = await_io(pipe, operation, context, deadline, used);
            if (error != ERROR_SUCCESS) return error;
        }
        if (!used || used > remaining) return ERROR_INVALID_DATA;
        remaining -= used;
        cursor += used;
    }
    return ERROR_SUCCESS;
}

bool send(HANDLE pipe, HANDLE wake, const WaitContext& context, const void* data, DWORD size) {
    if (!size) return true;
    if (context.interrupted() != ERROR_SUCCESS) return false;
    ResetEvent(wake);
    OVERLAPPED operation{};
    operation.hEvent = wake;
    DWORD used{};
    if (!WriteFile(pipe, data, size, &used, &operation)) {
        if (GetLastError() != ERROR_IO_PENDING ||
            await_io(pipe, operation, context, GetTickCount64() + transfer_timeout_ms, used) != ERROR_SUCCESS)
            return false;
    }
    return used == size;
}

DWORD device_io(HANDLE device, HANDLE wake, const WaitContext& context, DWORD control,
                const void* input, DWORD input_size, void* output, DWORD output_size, DWORD& used) {
    used = 0;
    if (auto error = context.interrupted(); error != ERROR_SUCCESS) return error;
    ResetEvent(wake);
    OVERLAPPED operation{};
    operation.hEvent = wake;
    if (DeviceIoControl(device, control, const_cast<void*>(input), input_size, output, output_size, &used, &operation))
        return ERROR_SUCCESS;
    const auto error = GetLastError();
    return error == ERROR_IO_PENDING ?
        await_io(device, operation, context, GetTickCount64() + transfer_timeout_ms, used) : error;
}

struct PeerWatch {
    Handle until_closed{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    HANDLE pipe{};
    OVERLAPPED operation{};
    unsigned char unwanted_data{};
    bool pending{};

    explicit PeerWatch(HANDLE value) : pipe(value) {}

    bool start() {
        if (!until_closed.valid()) return false;
        operation.hEvent = until_closed.value;
        DWORD used{};
        // After the one request, any additional client data terminates the capture.
        if (ReadFile(pipe, &unwanted_data, sizeof(unwanted_data), &used, &operation)) return false;
        pending = GetLastError() == ERROR_IO_PENDING;
        return pending;
    }

    ~PeerWatch() { if (pending) cancel_io(pipe, operation); }
};

bool valid_request(const TITAN_PACKET_REQUEST& request) {
    const auto& target = request.target;
    return target.version == TITAN_PACKET_VERSION && target.size == sizeof(target) &&
        target.pid > 4 && target.pid != std::numeric_limits<DWORD>::max() && target.creation &&
        target.snaplen > 0 && target.snaplen <= TITAN_PACKET_BYTES && request.reserved == 0 &&
        request.duration_ms >= TITAN_PACKET_MIN_DURATION_MS && request.duration_ms <= TITAN_PACKET_MAX_DURATION_MS;
}

std::optional<DWORD> integrity_level(HANDLE token) {
    const auto data = token_information(token, TokenIntegrityLevel);
    if (data.size() < sizeof(TOKEN_MANDATORY_LABEL)) return std::nullopt;
    const auto* label = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(data.data());
    if (!IsValidSid(label->Label.Sid)) return std::nullopt;
    const auto count = *GetSidSubAuthorityCount(label->Label.Sid);
    if (!count) return std::nullopt;
    return *GetSidSubAuthority(label->Label.Sid, count - 1);
}

std::optional<DWORD> peer_integrity(HANDLE pipe) {
    if (!ImpersonateNamedPipeClient(pipe)) return std::nullopt;
    Handle identity;
    const auto opened = OpenThreadToken(GetCurrentThread(), TOKEN_QUERY, TRUE, &identity.value);
    if (!RevertToSelf() && !SetThreadToken(nullptr, nullptr)) return std::nullopt;
    return opened ? integrity_level(identity.value) : std::nullopt;
}

DWORD validate_process(const TITAN_PACKET_CONFIG& config, HANDLE console_token, DWORD session, Handle& target,
                       DWORD maximum_integrity = SECURITY_MANDATORY_MEDIUM_RID) {
    target.value = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE, FALSE, config.pid);
    if (!target.valid()) return GetLastError();
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(target.value, &creation, &exit, &kernel, &user)) return GetLastError();
    const auto initial = (TITAN_UINT64{creation.dwHighDateTime} << 32) | creation.dwLowDateTime;
    if (initial != config.creation || WaitForSingleObject(target.value, 0) != WAIT_TIMEOUT) return ERROR_NOT_FOUND;

    Handle token;
    if (!OpenProcessToken(target.value, TOKEN_QUERY, &token.value)) return GetLastError();
    DWORD target_session{};
    DWORD size{};
    if (!GetTokenInformation(token.value, TokenSessionId, &target_session, sizeof(target_session), &size))
        return GetLastError();
    if (target_session != session) return ERROR_ACCESS_DENIED;
    const auto integrity = integrity_level(token.value);
    if (!integrity || *integrity > maximum_integrity) return ERROR_ACCESS_DENIED;
    const auto expected = token_information(console_token, TokenUser);
    const auto actual = token_information(token.value, TokenUser);
    if (expected.size() < sizeof(TOKEN_USER) || actual.size() < sizeof(TOKEN_USER)) return ERROR_ACCESS_DENIED;
    const auto* expected_user = reinterpret_cast<const TOKEN_USER*>(expected.data());
    const auto* actual_user = reinterpret_cast<const TOKEN_USER*>(actual.data());
    return EqualSid(expected_user->User.Sid, actual_user->User.Sid) ? ERROR_SUCCESS : ERROR_ACCESS_DENIED;
}

struct Batch {
    TITAN_PACKET_BATCH header{};
    std::array<TITAN_PACKET_RECORD, TITAN_PACKET_MAX_BATCH> records{};
};
static_assert(offsetof(Batch, records) == sizeof(TITAN_PACKET_BATCH));

struct ClearBatch {
    Batch& batch;
    ~ClearBatch() { SecureZeroMemory(&batch, sizeof(batch)); }
};

bool validate_batch(Batch& batch, DWORD used, const TITAN_PACKET_CONFIG& target, TITAN_UINT64 frequency) {
    const auto& header = batch.header;
    if (used < sizeof(TITAN_PACKET_BATCH) || header.version != TITAN_PACKET_VERSION ||
        header.size != sizeof(TITAN_PACKET_BATCH) || header.event_size != sizeof(TITAN_PACKET_RECORD) ||
        header.count > TITAN_PACKET_MAX_BATCH || header.qpc_frequency != frequency ||
        used != sizeof(TITAN_PACKET_BATCH) + header.count * sizeof(TITAN_PACKET_RECORD)) return false;
    for (DWORD i = 0; i < header.count; ++i) {
        auto& record = batch.records[i];
        if (record.pid != target.pid || !record.qpc || !record.sequence || record.captured > record.indicated ||
            record.captured > target.snaplen || (record.flags & ~TITAN_PACKET_KNOWN_FLAGS) ||
            (record.family != 4 && record.family != 6) || (record.protocol != 6 && record.protocol != 17) ||
            ((record.flags & TITAN_PACKET_COPY_FAILED) && record.captured)) return false;
        SecureZeroMemory(record.bytes + record.captured, sizeof(record.bytes) - record.captured);
        if (record.family == 4) {
            SecureZeroMemory(record.local_address + 4, sizeof(record.local_address) - 4);
            SecureZeroMemory(record.remote_address + 4, sizeof(record.remote_address) - 4);
        }
    }
    return true;
}

struct DriverCapture {
    HANDLE device;
    HANDLE wake;
    bool configured{};

    ~DriverCapture() {
        if (!configured) return;
        const TITAN_PACKET_CONFIG request{TITAN_PACKET_VERSION, sizeof(TITAN_PACKET_CONFIG), 0, 0, 0};
        DWORD ignored{};
        device_io(device, wake, {}, TITAN_IOCTL_PACKET_CONFIG, &request, sizeof(request), nullptr, 0, ignored);
    }
};

TITAN_PACKET_MESSAGE message(TITAN_UINT64 origin = 0, TITAN_UINT64 frequency = 0) {
    return {TITAN_PACKET_VERSION, sizeof(TITAN_PACKET_MESSAGE), ERROR_SUCCESS, 0,
            {TITAN_PACKET_VERSION, sizeof(TITAN_PACKET_BATCH), 0, sizeof(TITAN_PACKET_RECORD), 0, frequency}, origin};
}

DWORD collect(HANDLE pipe, HANDLE wake, const WaitContext& context, const TITAN_PACKET_REQUEST& request,
              TITAN_PACKET_MESSAGE& reply) {
    Handle device{CreateFileW(TITAN_PACKET_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
                              FILE_FLAG_OVERLAPPED, nullptr)};
    if (!device.valid()) return GetLastError();
    Handle io_event{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
    if (!io_event.valid()) return GetLastError();
    DriverCapture capture{device.value, io_event.value};
    LARGE_INTEGER frequency{}, origin{};
    if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&origin) ||
        frequency.QuadPart <= 0 || origin.QuadPart <= 0) return ERROR_INVALID_DATA;

    DWORD used{};
    auto error = device_io(device.value, io_event.value, context, TITAN_IOCTL_PACKET_CONFIG,
                           &request.target, sizeof(request.target), nullptr, 0, used);
    if (error != ERROR_SUCCESS) return error;
    capture.configured = true;
    if (used != 0) return ERROR_INVALID_DATA;
    reply = message(origin.QuadPart, frequency.QuadPart);
    if (!send(pipe, wake, context, &reply, sizeof(reply))) return ERROR_BROKEN_PIPE;
    const auto deadline = GetTickCount64() + request.duration_ms;
    auto last_message = GetTickCount64();
    Batch batch;
    const ClearBatch clear{batch};
    const TITAN_DRIVER_REQUEST read{TITAN_PACKET_VERSION, sizeof(TITAN_DRIVER_REQUEST), TITAN_PACKET_MAX_BATCH, 0};
    while (GetTickCount64() < deadline) {
        error = device_io(device.value, io_event.value, context, TITAN_IOCTL_PACKET_READ, &read, sizeof(read),
                          &batch, sizeof(batch), used);
        if (error != ERROR_SUCCESS) return error;
        if (!validate_batch(batch, used, request.target, reply.batch.qpc_frequency)) return ERROR_INVALID_DATA;
        const auto count = batch.header.count;
        if (count || batch.header.dropped != reply.batch.dropped ||
            GetTickCount64() - last_message >= packet_heartbeat_ms) {
            reply.batch = batch.header;
            if (!send(pipe, wake, context, &reply, sizeof(reply)) ||
                !send(pipe, wake, context, batch.records.data(), count * sizeof(TITAN_PACKET_RECORD)))
                return ERROR_BROKEN_PIPE;
            last_message = GetTickCount64();
        }
        if (!count) context.pause(packet_poll_ms);
    }
    return ERROR_SUCCESS;
}

void handle_client(HANDLE pipe, HANDLE wake, WaitContext context, HANDLE console_token) {
    ULONG client_session{};
    if (!GetNamedPipeClientSessionId(pipe, &client_session) || client_session != context.session) return;
    TITAN_PACKET_REQUEST request{};
    const auto receive = read_request(pipe, wake, context, request);
    if (receive != ERROR_SUCCESS) return;
    const bool request_valid = valid_request(request);
    const auto integrity = request_valid ? peer_integrity(pipe) : std::nullopt;
    PeerWatch peer(pipe);
    if (!peer.start()) return;
    context.peer = peer.until_closed.value;

    TITAN_PACKET_MESSAGE reply = message();
    Handle target;
    DWORD error = request_valid ? ERROR_ACCESS_DENIED : ERROR_INVALID_PARAMETER;
    if (integrity) error = validate_process(request.target, console_token, context.session, target, *integrity);
    if (error == ERROR_SUCCESS) {
        auto active_capture = context;
        active_capture.target = target.value;
        error = collect(pipe, wake, active_capture, request, reply);
    }
    // A canceled write may leave a partial message on the pipe. Closing preserves stream framing.
    if (error == ERROR_BROKEN_PIPE) return;
    reply.status = error;
    reply.finished = 1;
    reply.batch.count = 0;
    if (send(pipe, wake, context, &reply, sizeof(reply))) context.pause(100);
}

void serve(std::stop_token stop) noexcept {
    try {
        Handle stopped{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        Handle wake{CreateEventW(nullptr, TRUE, FALSE, nullptr)};
        if (!stopped.valid() || !wake.valid()) return;
        const std::stop_callback cancel(stop, [&] { SetEvent(stopped.value); });
        while (!stop.stop_requested()) {
            const auto session = WTSGetActiveConsoleSessionId();
            Handle token;
            Local descriptor;
            if (session == no_session || !WTSQueryUserToken(session, &token.value) ||
                !packet_acl(token.value, descriptor)) {
                WaitForSingleObject(stopped.value, 400);
                continue;
            }
            const auto name = std::wstring(TITAN_PACKET_PIPE_PREFIX) + std::to_wstring(session);
            SECURITY_ATTRIBUTES security{sizeof(security), descriptor.value, FALSE};
            Handle pipe{CreateNamedPipeW(name.c_str(),
                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_REJECT_REMOTE_CLIENTS,
                1, 128 * 1024, 4096, 0, &security)};
            if (!pipe.valid()) {
                WaitForSingleObject(stopped.value, 400);
                continue;
            }
            const WaitContext context{stopped.value, session};
            if (connect_pipe(pipe.value, wake.value, context) == ERROR_SUCCESS)
                handle_client(pipe.value, wake.value, context, token.value);
        }
    } catch (...) {
        // Allocation failure must not stop ETW service collection. The dashboard sees a missing pipe.
    }
}

}

PacketBroker::PacketBroker() : worker_(serve) {}
PacketBroker::~PacketBroker() = default;

}
