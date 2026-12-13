# Driver profiling

The Drivers tab uses the same event model for live capture, ETL and TITAN archive replay. For the standard desktop session it connects to TitanService, which owns the privileged ETW logger. For detailed profiling use a separate local ETW session from a Windows token with system trace and profiling permissions. The production kernel driver supplies lifecycle notifications, its own initialization timing and a bounded loaded-image snapshot for the LocalSystem service. CPU, pool, interrupt and I/O analysis run in user mode.

## Capture and replay

| Profile | Sources and settings |
|---|---|
| Lightweight | Process, thread and image lifecycle. Suitable for module inventory and load/unload observations. |
| Balanced | Lightweight plus sampled CPU, scheduler, disk, file, TCP/UDP and DPC/ISR events. TitanService uses this preset. |
| Deep | Balanced plus registry, virtual allocation and memory fault events. The dashboard enables CPU stack walking for this preset. In the CLI use `--stacks` to request it. |
| Custom | Choose CPU, scheduler, DPC/ISR, disk, file, TCP/UDP, registry and virtual-memory events independently. Lifecycle supplies correlation context. Adjust ETW buffer size and maximum count. Add pool and IRP tracing separately. |
| Boot analysis | Read an ETL recorded by Windows Performance Recorder with a boot profile. Use `--boot-analysis` to include the header's boot-to-session interval and observed image load times. |

In the dashboard expand **Driver capture and refresh**. The UI refresh options are 250 ms, 500 ms, one second and five seconds. They change snapshot publication frequency. A profile change applies to a new session after the current profiling session stops. Pool stack collection and IRP dispatch tracing are opt-in. The service feed keeps raw kernel addresses, pool keys, IRP pointers and raw stacks within the privileged collector. Use a protected directory for captures with these fields. [SystemTraceProvider sessions](https://learn.microsoft.com/en-us/windows/win32/etw/configuring-and-starting-a-systemtraceprovider-session) · [System provider keywords](https://learn.microsoft.com/en-us/windows/win32/etw/system-providers)

```powershell
$bin = '.\build-dashboard\bin'
& "$bin\TitanCLI.exe" --service-feed --seconds 10 --driver-report --format json
& "$bin\TitanCLI.exe" --mode lightweight --seconds 15 --record inventory.etl
& "$bin\TitanCLI.exe" --mode deep --stacks --pool --driver-io --seconds 30 --record workload.etl
& "$bin\TitanCLI.exe" --mode custom --collectors cpu,interrupt --buffer-kb 128 --max-buffers 256 --seconds 20 --record timing.etl
& "$bin\TitanCLI.exe" --input workload.etl --archive workload.titan --max-mb 256
& "$bin\TitanCLI.exe" --archive-input workload.titan --driver-report --format json --workload "Storage workload" > workload.json
& "$bin\TitanCLI.exe" --input workload.etl --compare baseline.etl --format csv > comparison.csv
& "$bin\TitanCLI.exe" --hardware-sources
```

In the driver table, Ctrl-click rows to build a comparison selection and enable **Compare selected**. Use **Loaded only** to hide historical images. Right-click a table header to show additional columns. Driver details include CPU time and sample history, pool evidence, IRP calls, interrupt distributions and routines, sampled thread IDs, resolved instruction sites and a stack-derived flame graph. The timeline supports a frozen view, text filters and in-memory bookmarks. Native recording and `--archive` provide durable history. Use the existing Trace event export for selected normalized events.

Right-click a live driver and choose **Request driver unload** to check its matching Windows service. Eligible requests ask for administrator approval if the current token lacks stop access. TITAN waits for Windows to report the resulting service state. Boot, system-start and critical drivers require Windows servicing. Windows enforces stop support and active dependencies. [Service Control Manager stop requests](https://learn.microsoft.com/en-us/windows/win32/api/winsvc/nf-winsvc-controlservice)

## Reading the measurements

| Measurement | Definition |
|---|---|
| Delivered sample share | Exclusive kernel samples mapped to the image divided by all delivered time-profile records in the most recent five completed seconds. The denominator includes user-mode and unassigned records. |
| System CPU capacity estimate | Sum of non-idle sample weights assigned to the image divided by covered wall time times logical processor count. A sample weight comes from the time-profile interval recorded in the trace or queried for the live view. Hover over the Drivers table CPU reading for the number of seconds with usable coverage. |
| Exclusive and inclusive | An exclusive sample has one mapped instruction site. Inclusive results are counted once per image per matched stack. Recursive hits at the same RVA count once per stack for that RVA. Use exclusive values for additive attribution. |
| Interrupt time | ETW records provide entry time and an attributed DPC or ISR routine. Timing uses the QPC delta. Preemption can be included in an elapsed interval, and DPC and ISR intervals can overlap. Use them as separate distributions. |
| Pool accounting | Allocation and free events pair by native allocation identity inside the authorized trace. A matching allocation stack must lead from the Windows kernel into a non-framework image immediately. Tags describe the allocation and can be shared. Outstanding bytes describe the tracked population since capture began. |
| Dispatch time | ETW dispatch call and return pair by IRP identity and match ID. Elapsed time can include other activity on the thread. This measurement ends when the dispatch routine returns, independently of request completion. |
| Hardware sources | The local query discovers available source IDs, names and interval limits. Replay attributes captured PMC samples by capture-local source ID and address. The local list does not identify source IDs from a different host. |

CPU percentiles use retained one-second capacity bins. Interrupt, dispatch and allocation distributions use up to 256 recent observations per driver and nearest-rank percentiles. P99.9 in a 256-observation window is the largest retained observation. Pool records without a reliable owner remain unassigned. The profiler bounds associations and history, and reports loss and unmatched correlation separately. [ETW CPU sampling](https://learn.microsoft.com/en-us/windows/win32/etw/sampledprofile) · [DPC](https://learn.microsoft.com/en-us/windows/win32/etw/dpc) · [ISR](https://learn.microsoft.com/en-us/windows/win32/etw/isr) · [Pool observations](https://learn.microsoft.com/en-us/windows-hardware/test/wpt/memory-footprint-optimization-exercise-3) · [Driver dispatch records](https://learn.microsoft.com/en-us/windows/win32/etw/drivermajorfunctioncall)

Lifecycle stats and cumulative measurements are grouped by trace image path. Hotspots preserve PE stamp and image size as an additional identity. A path loaded more than once can contain observations from more than one generation. Load times, ranges and status reflect the latest observed generation for the path. Rundown and module snapshots confirm presence at observation time. For a build-to-build benchmark, record each build in a separate session, use identical workloads and duration, and supply exact matching local binaries and PDBs with `--symbol-dir` to resolve separately. CSV exports numeric comparison columns when evidence permits. JSON includes measured sources, scope and both profile values and eligible baseline deltas.

Authenticode checks evaluate the matching local PE, use the local trust state and try installed catalogs. They report the available signer and issuer. For an ETL replay, local metadata is shown only when the PE stamp and image size match. The PDB field identifies a reference in the image. Resolved symbols carry a separate PDB or PE-export label.

## Boot recording

Use an elevated WPR session in the intended test environment. WPR's built-in profiles vary by Windows build. Run `wpr -profiles` to check availability. A recording starts when Windows enables the requested boot logger. The interval before logger start remains outside the trace. WPR can merge multiple segments, so the header interval describes the reported session and may differ from the first event TITAN decodes. [WPR command-line options](https://learn.microsoft.com/en-us/windows-hardware/test/wpt/wpr-command-line-options) · [ETL header clocks](https://learn.microsoft.com/en-us/windows/win32/api/evntrace/ns-evntrace-trace_logfile_header)

```powershell
wpr -boottrace -addboot GeneralProfile -addboot Pool -filemode
# Reboot the dedicated test machine.
wpr -boottrace -stopboot boot.etl
& "$bin\TitanCLI.exe" --input boot.etl --boot-analysis --format json > boot.json
```

## Controlled workload fixture

Build `Driver\Tests\Workload\TitanWorkload.vcxproj` with the x64 WDK and use a signed binary accepted by the dedicated test VM's Windows policy. The fixture is a separate demand-start service and is excluded from production setup. It runs two finite system-thread CPU routines, 32 paged and 32 nonpaged allocate/free sequences, up to four retained 16 KiB nonpaged allocations, eight short DPCs, and matching runs of its device-control dispatch. Release and unload free retained allocations.

```powershell
msbuild Driver\Tests\Workload\TitanWorkload.vcxproj /p:Configuration=Release /p:Platform=x64
# From an elevated shell in the authorized test VM with a signed binary.
sc.exe create TitanWorkload type= kernel start= demand binPath= C:\Test\TitanWorkload.sys
sc.exe start TitanWorkload
& "$bin\TitanDriverWorkload.exe" 4 10000
& "$bin\TitanDriverWorkload.exe" --release
sc.exe stop TitanWorkload
sc.exe delete TitanWorkload
```

To exercise a kernel-side stop of the separate fixture, build TitanMonitor with `/p:EnableTitanWorkloadStop=true` and sign the resulting package from `build\driver-workload-stop` for the test VM. After running `--release` above, close fixture clients and stop `TitanService` so the test client can open TitanMonitor's exclusive handle. Run `TitanDriverProtocolTests.exe --stop-workload` as LocalSystem in the VM in place of `sc.exe stop TitanWorkload`. TitanMonitor calls the Windows unload routine for the fixed `TitanWorkload` service. The test verifies that the fixture image disappears from the loaded-module snapshot. Use `sc.exe delete TitanWorkload` to remove its service registration and restart `TitanService` afterward. The default TitanMonitor build keeps this test request disabled. [WDK unload routine](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/wdm/nf-wdm-zwunloaddriver)

Allow the ETW logger to start before loading the test driver to validate its load timestamp. Run the fixed workload alongside a WPR reference capture or repeat with matching settings. Compare CPU stacks, pool tag sizes, DPC routine and dispatch pairing against the same timestamp range in the ETL. Capture WPR/WPA, PoolMon, WinDbg, LatencyMon and Driver Verifier observations as independent results. See the [capability matrix](DriverCapabilityMatrix.md) for per-metric coverage.
