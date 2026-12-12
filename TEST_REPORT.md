# Test report

## Executed locally

- Native x64 Release build using CMake, Ninja, GCC 16.2.0 and MinGW-w64. All five requested user-mode executables linked.
- The automated suite covers statistics, scheduler and span logic, live-feed encoding and address redaction, driver protocol layout/constants, DbgHelp export resolution and mismatched image rejection, real ETL import, SQLite/Zstandard archive round-trip, process actions, and a native TLS 1.3 test vector. The archive test also replayed committed blocks after a writer exited before sealing.
- The 19-record PerfView fixture exported a parseable Perfetto trace-event JSON with 19 entries.
- Native DX11 dashboard smoke ran ETL and compressed archive replay and exited successfully after rendering.
- PowerShell parsed all four installer and removal scripts without syntax errors.
- A public 418,366-record Microsoft trace replayed with zero malformed recognized records and zero ETW losses reported in its file metadata. Complete and circular compressed replay both reconciled with the input record count.
- TitanBenchmark ran four workers and verified 16 MiB of scratch file writes and reads.
- The optional C17 driver compiled and linked with MSVC 14.44 and WDK 26100 using direct tool invocations. Compiler flags included `/W4 /WX`. InfVerif `/w` passed. Inf2Cat generated an unsigned catalog for Windows 10 and 11 x64 target families.
- Direct ETW control from the unelevated dashboard originally returned Windows status 5. After switching the installed dashboard to the LocalSystem service feed, a smoke test verified an unelevated process token, physical disk activity, process-attributed file and localhost TCP transfers, and nonzero driver CPU samples. TitanService and the test-signed TitanMonitor were running.
- The process action test exercised suspension and resumption of a controlled child process and its primary thread, including identity validation and release of TITAN's suspend increments on clean shutdown. The installed unelevated process details view reported live thread data, physical disk writes and write IOPS, and TCP send and receive activity from a controlled host workload.
- The installed unelevated driver details view displayed live attributed sample offsets for the Windows kernel image. Driver stop was not exercised on the host.
- Packet inspection opened classic PCAP and PCAPNG fixtures and rejected a truncated capture. The WFP user-mode broker passed request framing, ACL, process creation and session checks, malformed batch rejection and padding redaction tests. The WFP driver compiled as C17 with MSVC and WDK 26100 at `/W4 /WX`. InfVerif and Inf2Cat passed. SignTool verified the test-signed driver and its catalog membership.
- Installed the test-signed WFP package in the authorized VMware guest and matched the Driver Store binary to the signed build. An unelevated IPv4 smoke test observed four TCP and eight UDP payload indications. A separate IPv6 loopback run observed the same counts. Both rejected a stale process creation time. WFP unload and long-duration stability still require dedicated validation.
- The unelevated dashboard smoke test opened a controlled process's WFP view, received real TCP and UDP indications, and verified automatic selection of a readable payload.
- TITAN's native decoder authenticated TLS 1.2 records and recovered an HTTP request and response from a PCAPNG fixture with embedded session keys. It also recovered application data from a TLS 1.3 PCAP with a separate key log and authenticated no records from that PCAP when the keys were omitted. Native crypto vectors verified both AES-GCM key sizes, TLS 1.3 key updates and rejection of an invalid authentication tag.

## Remaining release gates

The standard WDK MSBuild solution and GitHub Actions workflow were authored locally. The executed driver build used direct tool invocations, and hosted CI has yet to run. Driver Verifier, WDK runtime/static analysis, kernel I/O validation, SCM recovery, malformed IOCTL stress, HVCI coexistence, protected-process coverage and cross-version validation remain release gates for an isolated Windows VM.

On an isolated VM, use a properly signed package and run `TitanDriverProtocolTests --live` as LocalSystem while the collector service is stopped. Exercise repeated disconnect, service restart and unload under Driver Verifier. Collect parallel traces from WPA/WPR and TITAN for controlled workloads and compare time intervals, counts, attribution and overhead before marking the relevant phases complete.

## Driver profiling validation

- The x64 Release build and all eight CTest checks passed. Driver profiler cases exercise module lifetimes and address reuse, malformed buffers, CPU normalization, recursive stack deduplication, allocation/free correlation, interrupt timing, dispatch pairing and PMC attribution.
- The Windows 11 build 22000 PerfView ETL replayed 418,366 records, with zero malformed records and zero reported ETW losses. The profiling replay identified 1,602 exclusive samples for the kernel image and 137 for NTFS. It reported 72 ambiguous stack keys and excluded them from stack correlation. No time-profile interval was available in that recording.
- Native ETL replay and normalized schema 5 archive replay produced matching profile observations. The same build replayed an existing schema 4 archive successfully. The unelevated dashboard opened the kernel image inspector from the real ETL and passed its attribution check.
- WDK 26100 and MSVC 14.44 compiled and linked the updated production driver and the independent workload fixture with warnings as errors. Inf2Cat produced the Windows 10/11 x64 catalog. Current-user test signing created signed SYS and catalog files for the development setup package. The new drivers were not loaded in this session.
- The installed previous service feed connected as a standard user but delivered no kernel image inventory during the probe after prior ETW loss. The shell lacked system ETW controller privileges. The new LocalSystem module-snapshot recovery path requires live testing with the updated signed package. Windows reported no hardware sources through the local discovery API.
- WPR/WPA, PoolMon, WinDbg, LatencyMon and Driver Verifier comparisons, loss recovery under stress, sleep/resume, low-memory and cross-version validation remain open.

The Drivers CPU update resolved the live Windows profiling interval using the installed service connection and a read-only system query. A five-second window produced CPU estimates for 193 images on the two-logical-processor test host. The kernel image registered 4.96% while idle thread samples were excluded from driver totals. The unload path checks the selected service through SCM and requests user-approved elevation if required. Arbitrary driver removal remains outside Windows service control.

