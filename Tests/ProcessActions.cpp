#include "Dashboard/ProcessActions.hpp"
#include <iostream>
#include <string>

int wmain(int argc, wchar_t**) {
    using namespace titan::dashboard;
    if (argc > 1) {
        Sleep(15'000);
        return 2;
    }
    const auto fail = [](const char* reason) { std::cerr << reason << '\n'; return 1; };
    if (end_process({GetCurrentProcessId(), 1}).status != EndProcessStatus::invalid_target)
        return fail("self protection failed");
    wchar_t image[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, image, static_cast<DWORD>(std::size(image)));
    if (!length || length >= std::size(image)) return fail("lost test executable path");
    std::wstring command = L"\"" + std::wstring(image, length) + L"\" --child";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(image, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup, &process)) return fail("could not start fixture child");
    struct Close {
        PROCESS_INFORMATION info;
        ~Close() {
            if (WaitForSingleObject(info.hProcess, 0) == WAIT_TIMEOUT) TerminateProcess(info.hProcess, 1);
            CloseHandle(info.hProcess);
            CloseHandle(info.hThread);
        }
    } close{process};
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(process.hProcess, &creation, &exit, &kernel, &user)) return fail("fixture time unavailable");
    const auto born = filetime_ticks(creation);
    const auto stale = end_process({process.dwProcessId, born + 1});
    if (stale.status != EndProcessStatus::changed || WaitForSingleObject(process.hProcess, 0) != WAIT_TIMEOUT)
        return fail("stale identity was not rejected");
    const auto result = end_process({process.dwProcessId, born});
    if (result.status != EndProcessStatus::ended && result.status != EndProcessStatus::requested) {
        std::cerr << "end process status " << static_cast<int>(result.status) << " Windows " << result.error << '\n';
        return 1;
    }
    if (WaitForSingleObject(process.hProcess, 3000) != WAIT_OBJECT_0) return fail("fixture process still running");
    return 0;
}

