# Test report

## Executed locally

- Native x64 Release build using CMake, Ninja, GCC 16.2.0 and MinGW-w64. All five requested user-mode executables linked.
- All five CTest checks passed. They cover statistics, scheduler and span logic, protocol layout/constants, DbgHelp export resolution and mismatched image rejection, real ETL import and SQLite/Zstandard archive round-trip with matching JSON. The archive test also replayed committed blocks after a writer exited before sealing.
- The 19-record PerfView fixture exported a parseable Perfetto trace-event JSON with 19 entries.
- Native DX11 dashboard smoke ran ETL and compressed archive replay and exited successfully after rendering.
- PowerShell parsed all four installer and removal scripts without syntax errors.
- A public 418,366-record Microsoft trace replayed with zero malformed recognized records and zero ETW losses reported in its file metadata. Complete and circular compressed replay both reconciled with the input record count.
- TitanBenchmark ran four workers and verified 16 MiB of scratch file writes and reads.
- The optional C17 driver compiled and linked with MSVC 14.44 and WDK 26100 using direct tool invocations. Compiler flags included `/W4 /WX`. InfVerif `/w` passed. Inf2Cat generated an unsigned catalog for Windows 10 and 11 x64 target families.
- Live system and user-provider ETW attempts from the unelevated host returned Windows status 5. The capture failure was surfaced to callers.

## Remaining release gates

The standard WDK MSBuild solution and GitHub Actions workflow were authored locally. The executed driver build used direct tool invocations, and hosted CI has yet to run. The signed driver, Driver Verifier, WDK runtime/static analysis, kernel I/O validation, SCM recovery, malformed IOCTL stress, HVCI coexistence, protected-process coverage and cross-version validation need an isolated Windows VM. No driver or service was installed on the host.

On an isolated VM, use a properly signed package and run `TitanDriverProtocolTests --live` as LocalSystem while the collector service is stopped. Exercise repeated disconnect, service restart and unload under Driver Verifier. Collect parallel traces from WPA/WPR and TITAN for controlled workloads and compare time intervals, counts, attribution and overhead before marking the relevant phases complete.

