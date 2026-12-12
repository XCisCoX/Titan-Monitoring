/* Run live tests as LocalSystem in a dedicated Windows test VM. */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <winioctl.h>
#include <stdio.h>
#include <wchar.h>
#include "TitanDriver.h"

_Static_assert(TITAN_IOCTL_QUERY ==
               CTL_CODE(TITAN_DRIVER_DEVICE_TYPE, 0x800, METHOD_BUFFERED,
                        FILE_READ_DATA | FILE_WRITE_DATA), "Query CTL_CODE");
_Static_assert(TITAN_IOCTL_CONFIGURE ==
               CTL_CODE(TITAN_DRIVER_DEVICE_TYPE, 0x801, METHOD_BUFFERED,
                        FILE_READ_DATA | FILE_WRITE_DATA), "Configure CTL_CODE");
_Static_assert(TITAN_IOCTL_READ ==
               CTL_CODE(TITAN_DRIVER_DEVICE_TYPE, 0x802, METHOD_BUFFERED,
                        FILE_READ_DATA | FILE_WRITE_DATA), "Read CTL_CODE");
_Static_assert(TITAN_IOCTL_TIMING ==
               CTL_CODE(TITAN_DRIVER_DEVICE_TYPE, 0x803, METHOD_BUFFERED,
                        FILE_READ_DATA | FILE_WRITE_DATA), "Timing CTL_CODE");
_Static_assert(sizeof(TITAN_DRIVER_TIMING) == 40, "Timing ABI");
_Static_assert(TITAN_IOCTL_MODULES ==
               CTL_CODE(TITAN_DRIVER_DEVICE_TYPE, 0x804, METHOD_BUFFERED,
                        FILE_READ_DATA | FILE_WRITE_DATA), "Module snapshot CTL_CODE");

typedef struct BATCH_BUFFER {
    TITAN_DRIVER_BATCH header;
    TITAN_DRIVER_EVENT events[TITAN_DRIVER_MAX_BATCH];
} BATCH_BUFFER;

static BOOL Invoke(HANDLE device, DWORD code, TITAN_DRIVER_REQUEST *request,
                   void *output, DWORD length, DWORD *written)
{
    return DeviceIoControl(device, code, request, sizeof(*request),
                           output, length, written, NULL);
}

static BOOL FuzzRequestBoundaries(HANDLE device)
{
    DWORD commands[] = {TITAN_IOCTL_QUERY, TITAN_IOCTL_CONFIGURE, TITAN_IOCTL_READ};
    DWORD state = 0x6cb3f437u;
    for (unsigned i = 0; i < 4096; ++i) {
        state = state * 1664525u + 1013904223u;
        DWORD candidate = state ^ (state >> 16);
        DWORD length = candidate % 32;
        DWORD code = commands[(candidate >> 8) % 3];
        DWORD written = 0;
        BYTE output[512];
        union {
            TITAN_DRIVER_REQUEST request;
            BYTE raw[32];
        } input = {{TITAN_DRIVER_VERSION, sizeof(TITAN_DRIVER_REQUEST), 1, 0}};
        /* Any full request has exactly one invalid field. */
        if (length == sizeof(input.request)) {
            switch ((candidate >> 12) % 4) {
            case 0:
                input.request.size = candidate | 0x80000000u;
                break;
            case 1:
                input.request.version = candidate | 0x80000000u;
                break;
            case 2:
                input.request.reserved = candidate | 0x80000000u;
                break;
            default:
                input.request.arg = candidate | 0x80000000u;
                break;
            }
        }
        if (DeviceIoControl(device, code, input.raw, length, output,
                            candidate % sizeof(output), &written, NULL) || written != 0) {
            fprintf(stderr, "Malformed request %u was accepted or returned output.\n", i);
            return FALSE;
        }
    }

    TITAN_DRIVER_REQUEST request = {TITAN_DRIVER_VERSION, sizeof(request), 1, 0};
    BYTE tooSmall[sizeof(TITAN_DRIVER_BATCH)];
    DWORD written = 0;
    if (Invoke(device, TITAN_IOCTL_READ, &request, tooSmall, sizeof(tooSmall), &written) ||
        written != 0) {
        fprintf(stderr, "Read with insufficient output capacity was accepted.\n");
        return FALSE;
    }
    return TRUE;
}

static BOOL ObserveProcess(HANDLE device, ULONGLONG frequency)
{
    WCHAR path[MAX_PATH];
    UINT length = GetSystemDirectoryW(path, ARRAYSIZE(path));
    const WCHAR suffix[] = L"\\cmd.exe";
    if (length == 0 || length >= ARRAYSIZE(path) - ARRAYSIZE(suffix)) {
        return FALSE;
    }
    memcpy(path + length, suffix, sizeof(suffix));
    WCHAR command[] = L"cmd.exe /c exit 0";
    STARTUPINFOW startup = {0};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process;
    if (!CreateProcessW(path, command, NULL, NULL, FALSE, CREATE_NO_WINDOW,
                        NULL, NULL, &startup, &process)) {
        return FALSE;
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);

    TITAN_DRIVER_REQUEST request = {TITAN_DRIVER_VERSION, sizeof(request),
                                    TITAN_DRIVER_MAX_BATCH, 0};
    BATCH_BUFFER batch;
    LARGE_INTEGER start;
    if (!QueryPerformanceCounter(&start)) {
        return FALSE;
    }
    for (;;) {
        DWORD written = 0;
        if (!Invoke(device, TITAN_IOCTL_READ, &request, &batch, sizeof(batch), &written)) {
            return FALSE;
        }
        if (batch.header.version != TITAN_DRIVER_VERSION || batch.header.size != sizeof(batch.header) ||
            batch.header.count > TITAN_DRIVER_MAX_BATCH ||
            batch.header.event_size != sizeof(batch.events[0]) ||
            written != sizeof(batch.header) + batch.header.count * sizeof(batch.events[0])) {
            return FALSE;
        }
        for (DWORD i = 0; i < batch.header.count; ++i) {
            const TITAN_DRIVER_EVENT *event = &batch.events[i];
            if (event->kind == TITAN_DRIVER_PROCESS_CREATE && event->pid == process.dwProcessId &&
                event->qpc != 0 && event->sequence != 0 && event->name_chars <= TITAN_DRIVER_NAME_CHARS) {
                return TRUE;
            }
        }
        LARGE_INTEGER now;
        if (!QueryPerformanceCounter(&now) || (ULONGLONG)(now.QuadPart - start.QuadPart) >= frequency * 2) {
            return FALSE;
        }
        Sleep(5);
    }
}

int main(int argc, char **argv)
{
    if (argc == 2 && strcmp(argv[1], "--abi") == 0) {
        puts("TITAN driver ABI and IOCTL constants passed.");
        return 0;
    }
    if (argc != 2 || strcmp(argv[1], "--live") != 0) {
        fputs("Use --abi for the portable ABI test or --live in a dedicated driver test VM.\n", stderr);
        return 2;
    }

    HANDLE device = CreateFileW(TITAN_DRIVER_DEVICE_PATH, GENERIC_READ | GENERIC_WRITE, 0,
                                NULL, OPEN_EXISTING, 0, NULL);
    if (device == INVALID_HANDLE_VALUE) {
        fprintf(stderr, "Opening TitanMonitor failed with Windows error %lu.\n", GetLastError());
        return 1;
    }

    TITAN_DRIVER_REQUEST request = {0, sizeof(request), 0, 0};
    TITAN_DRIVER_HEALTH health;
    DWORD written = 0;
    BOOL ok = Invoke(device, TITAN_IOCTL_QUERY, &request, &health, sizeof(health), &written) &&
              written == sizeof(health) && health.version == TITAN_DRIVER_VERSION &&
              health.size == sizeof(health) && health.qpc_frequency != 0 &&
              health.enabled_mask == 0 && (health.available_mask & TITAN_MASK_PROCESS) != 0;
    if (ok) {
        ok = FuzzRequestBoundaries(device);
    }
    if (ok) {
        request.version = TITAN_DRIVER_VERSION;
        request.arg = TITAN_MASK_PROCESS;
        ok = Invoke(device, TITAN_IOCTL_CONFIGURE, &request, NULL, 0, &written);
    }
    if (ok) {
        ok = ObserveProcess(device, health.qpc_frequency);
    }
    CloseHandle(device);
    if (!ok) {
        fputs("TITAN driver runtime protocol or process observation failed.\n", stderr);
        return 1;
    }
    puts("TITAN driver runtime protocol, 4096 malformed inputs, and process observation passed.");
    return 0;
}
