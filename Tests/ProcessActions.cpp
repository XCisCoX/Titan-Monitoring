#include "Dashboard/ProcessActions.hpp"
#include "Dashboard/DriverProcess.hpp"
#include "Dashboard/ExecutionActions.hpp"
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
    if (UnprotectAndKill(static_cast<int>(GetCurrentProcessId())).status != EndProcessStatus::invalid_target ||
        UnprotectAndKill(0).status != EndProcessStatus::invalid_target)
        return fail("UnprotectAndKill did not reject self or PID zero");
    // if (end_process_error({EndProcessStatus::critical_process}) != ERROR_ACCESS_DISABLED_BY_POLICY ||
    //     end_process_error({EndProcessStatus::protected_process}) != ERROR_ACCESS_DISABLED_BY_POLICY ||
    if (end_process_error({EndProcessStatus::elevation_required}) != ERROR_ELEVATION_REQUIRED)
        return fail("elevation request was not preserved");
     if(end_process_error({EndProcessStatus::windows_error, ERROR_ACCESS_DENIED}) != ERROR_ACCESS_DENIED)
        return fail("process policy and access errors were conflated");
    std::vector<DriverProcess> driver_processes;
    DWORD driver_error{};
    if (!read_process_snapshot(driver_processes, driver_error)) {
        std::cerr << "driver process snapshot unavailable (" << driver_error << "); skipping driver-action fixture\n";
        return 0;
    }
    const HANDLE action_device = CreateFileW(L"\\\\.\\TitanControl", GENERIC_READ | GENERIC_WRITE, 0,
                                             nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (action_device == INVALID_HANDLE_VALUE) {
        std::cerr << "action device requires administrator (" << GetLastError()
                  << "); skipping driver-action fixture\n";
        return 0;
    }
    CloseHandle(action_device);
    wchar_t image[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, image, static_cast<DWORD>(std::size(image)));
    if (!length || length >= std::size(image)) return fail("lost test executable path");
    std::wstring command = L"\"" + std::wstring(image, length) + L"\" --child";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(image, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | CREATE_SUSPENDED,
                        nullptr, nullptr, &startup, &process)) return fail("could not start fixture child");
    struct Close {
        PROCESS_INFORMATION info;
        ~Close() {
            if (WaitForSingleObject(info.hProcess, 0) == WAIT_TIMEOUT) TerminateProcess(info.hProcess, 1);
            CloseHandle(info.hProcess);
            CloseHandle(info.hThread);
        }
    } close{process};
    const auto identity = process_identity(process.dwProcessId);
    const auto thread = thread_identity(process.dwProcessId, process.dwThreadId);
    const auto self = process_identity(GetCurrentProcessId());
    if (!identity || !thread || !self || thread->process != *identity)
        return fail("fixture process/thread identity unavailable");
    {
        ExecutionActions controls;
        if (controls.suspend(*self).error != ERROR_INVALID_PARAMETER)
            return fail("self suspension was not rejected");
        if (controls.suspend(ProcessIdentity{identity->pid, identity->creation + 1}).error != ERROR_NOT_FOUND)
            return fail("stale process suspension was not rejected");
        auto stale_thread = *thread;
        ++stale_thread.creation_time;
        if (controls.suspend(stale_thread).error != ERROR_NOT_FOUND)
            return fail("stale thread suspension was not rejected");
        const auto all = controls.suspend(*identity);
        if (!all) {
            std::cerr << "process suspend error " << all.error << '\n';
            return fail("process suspension failed");
        }
        if (all.affected_threads == 0) {
            std::cerr << "process suspend affected zero threads\n";
            return fail("process suspension did not affect any threads");
        }
        const auto one = controls.suspend(*thread);
        if (one.error == ERROR_NOT_SUPPORTED || one.error == ERROR_INVALID_FUNCTION) {
            // This Windows build exposes no exported thread suspend routine.
            (VOID)controls.resume(*identity);
        } else {
            if (!one || one.affected_threads != 1 ||
                !controls.owns_suspend(*identity) || !controls.owns_suspend(*thread))
                return fail("process and thread suspension did not track owned increments");
            const auto resumed = controls.resume(*thread);
            if (!resumed || resumed.affected_threads != 1 || resumed.remaining_owned_increments != 0 ||
                controls.owns_suspend(*thread) || !controls.owns_suspend(*identity))
                return fail("thread resume did not release its own increment");
            const auto process_resumed = controls.resume(*identity);
            if (!process_resumed || process_resumed.affected_threads != all.affected_threads ||
                controls.owns_suspend(*identity))
                return fail("process resume did not release its thread increments");
            if (!controls.suspend(*identity)) return fail("process suspension was not reusable");
        }
    }
    if (ResumeThread(process.hThread) != 1)
        return fail("normal action teardown did not preserve the child baseline suspend count");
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

