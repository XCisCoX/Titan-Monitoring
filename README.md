# Titan Monitor

**A native Windows observability console for processes, drivers, network flows, and ETW traces.**

Titan Monitor is an x64 desktop application for understanding what a Windows system is doing in real time — and for investigating what happened after the fact. It combines a Direct3D 11 dashboard, a LocalSystem telemetry service, an optional kernel driver, Windows Filtering Platform (WFP) packet observation, and native ETW/ETL analysis in one place.

> **Name:** the product is **Titan Monitor**. Some binary, service, and installer identifiers retain the historical `TITAN` prefix for compatibility with existing installations.

## Contents

- [What Titan Monitor gives you](#what-titan-monitor-gives-you)
- [Architecture at a glance](#architecture-at-a-glance)
- [Requirements](#requirements)
- [Quick start](#quick-start)
- [Build everything](#build-everything)
- [Using Titan Monitor](#using-titan-monitor)
- [Security model](#security-model)
- [Project layout](#project-layout)
- [Limitations](#limitations)
- [Documentation](#documentation)

![Titan Monitor live packet inspection](Documentation/Images/titan-wfp-live.png)

*Live WFP inspection of a controlled TCP and UDP workload. The selected packet is shown as raw bytes and decoded payload text.*

---

## What Titan Monitor gives you

| Area | What you get |
| --- | --- |
| **Performance** | Live CPU, physical memory, disk throughput, and network activity, with per-process overlays and history. |
| **Process activity** | Driver-backed process and thread snapshots: PID, parent, image path, creation time, protection, threads, handles, CPU time, working set, private/virtual bytes, and I/O counters. Sort, search, group, watch, and inspect without polling Toolhelp. |
| **Process actions** | Terminate, suspend, and resume from the UI. Protected-process unprotect-and-terminate is handled by the kernel driver through an administrator-only control path. |
| **Network activity** | TCP/UDP activity grouped by application and endpoint, with per-process receive/send rates and a live packet inspector. |
| **Live packets** | WFP observations for a selected process: endpoints, direction, indicated/captured lengths, raw bytes, payload text, TCP/TLS view, drops, truncation, and copy failures. |
| **Drivers** | Observed kernel modules, sampled CPU share, image-relative hotspots, and DPC/ISR attribution where the trace provides it. |
| **Trace** | Live ETW sessions and recorded ETL replay: timeline, execution tracks, event details, stack evidence, loss counters, filters, and export. |
| **CLI and archives** | `TitanCLI` for capture, replay, JSON/CSV/Perfetto export, and compressed `.titan` archives backed by SQLite and Zstandard. |

Titan Monitor is built for engineering and incident-response workflows where Task Manager is too shallow and a full kernel debugger is too heavy.

---

## Architecture at a glance

```text
┌──────────────────────────────────────────────────────────────┐
│ Titan Monitor dashboard (Win32 + Direct3D 11 + ImGui/ImPlot) │
│  render, search, select, confirm, export                     │
└───────────────┬───────────────────────────────┬──────────────┘
                │ read-only snapshots           │ admin actions
                ▼                               ▼
       \\.\TitanQuery                    \\.\TitanControl
       process/thread/network            terminate / suspend /
       snapshots                         resume / unprotect
                │                               │
                └──────────────┬────────────────┘
                               ▼
                 TitanMonitor.sys (kernel driver)
                 EPROCESS snapshots · thread state · WFP counters
                               │
                ┌──────────────┴──────────────┐
                ▼                             ▼
        LocalSystem service             ETW / ETL pipeline
        WFP packet broker               trace decode + correlation
        live feed + recordings          storage + archive
```

- **The driver owns the privileged work.** Process/thread snapshots, per-process CPU/disk/network counters, and process/thread actions are implemented in kernel mode.
- **The query device is read-only by design.** `\\.\TitanQuery` exposes snapshot IOCTLs to normal users so the process table works without elevation. It rejects action requests.
- **The control device is administrator-only.** `\\.\TitanControl` performs terminate, suspend, resume, and protected-process unprotect. The dashboard requests UAC elevation when the action needs it.
- **The service owns live capture.** It runs as LocalSystem, brokers WFP requests over a local named pipe, records ETW, and never exposes a command channel to the dashboard.

More detail: [Architecture](ARCHITECTURE.md) · [Driver design](DRIVER_DESIGN.md) · [Event protocol](EVENT_PROTOCOL.md) · [Security](SECURITY.md).

---

## Requirements

### Windows (full application)

- Windows 10 x64 (1903 or later) or Windows 11 x64.
- Administrator rights to install the service and driver.
- For development builds: Visual Studio 2022 with the C++ toolset, CMake 3.25+, and the Windows Driver Kit (WDK). A portable MSVC/SDK/WDK toolchain is also supported by the build script.
- NSIS, SignTool, and Inf2Cat for the packaged test-signed installer.

The kernel driver is **test-signed** in development builds. Enable test signing in an isolated VM, or use a properly signed production package. Do not deploy the test-signed driver on a production machine.

### Linux (portable archive core)

Titan Monitor builds a Linux x64 **archive/replay CLI**. The dashboard, service, ETW collector, WFP capture, and kernel driver are Windows-only and are excluded by the platform guard, not stubbed.

```bash
sudo apt install cmake ninja-build g++ libsqlite3-0
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux --parallel
ctest --test-dir build-linux --output-on-failure
./build-linux/bin/TitanMonitorCLI --version
./build-linux/bin/TitanMonitorCLI --archive-input capture.titan --stats
```

Linux needs a runtime `libsqlite3.so.0` (the CLI loads it dynamically) and a C++23 compiler. The Linux target is intentionally headless; it does not pretend to provide kernel telemetry.

---

## Quick start

### Install the packaged build

1. Run `TITAN-Setup-x64-TestSigned.exe` from `build-full/latest.json` / `build-full/releases/<run-id>/`.
2. Approve the UAC prompt.
3. Start the installed dashboard.
4. Open **Process activity** for the driver-backed process table.
5. Open **Network activity** → right-click an application → **Live packets...** for WFP inspection.

The installer places the dashboard under `Program Files`, registers the LocalSystem service, installs the test-signed driver package, and starts both components.

### Run from a build tree

```powershell
cmake -S . -B build-vs -G "Visual Studio 17 2022" -A x64
cmake --build build-vs --config Release --parallel
ctest --test-dir build-vs -C Release --output-on-failure

.\build-vs\bin\Release\TitanDashboard.exe --open Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl
.\build-vs\bin\Release\TitanCLI.exe --input Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl --stats
```

Offline replay needs no service and no elevation. Live process and packet data require the installed service and driver.

---

## Build everything

The root build script produces the complete test-signed package, including the dashboard, service, CLI, benchmarks, validation tools, driver, catalog, and installer.

```powershell
.\Build-Full.ps1 -CleanUnused
```

Useful options:

```powershell
.\Build-Full.ps1 -Toolchain Portable -Jobs 8
.\Build-Full.ps1 -Toolchain VisualStudio -Configuration Release
.\Build-Full.ps1 -WhatIf
```

Results are written to `build-full/releases/<timestamp>-<id>/`. The latest run, certificate thumbprint, and installer SHA-256 are recorded in `build-full/latest.json`.

The script runs CTest before packaging. Current validation covers the driver ABI, ETW replay, archive round-trip, TLS, and process-action boundaries.

For detailed build, driver deployment, and test-signing instructions, see [BUILD.md](BUILD.md) and the [Windows setup guide](Installer/README.md).

---

## Using Titan Monitor

### Process activity

The process table is populated from the kernel driver, not from Toolhelp or per-process `OpenProcess` calls. That gives a consistent view of process identity (PID + creation time), protection state, thread/handle counts, memory, CPU time, and I/O counters.

- Sort by CPU, memory, PID, threads, process I/O, or network.
- Search by name, role, or PID.
- Enable **Group subprocesses** to fold related processes into one row.
- Select rows for batch actions, or right-click for **Watch**, **Network**, **Live packets**, and process actions.
- Open a process to see its history and per-thread CPU.

A process action is committed against the captured identity, not just the PID. If the target exits or the PID is reused, Titan Monitor reports the change instead of acting on the wrong process.

### Process actions and protection

All process and thread actions go through the administrator-only driver control path. The dashboard requests elevation when the current token cannot open the control device. Protected-process actions additionally require the driver’s unprotect step.

Protected-process modification uses undocumented `EPROCESS` fields. On Windows 10 18362 and later, PatchGuard may bugcheck after a protected process is changed. Use this capability only in an isolated test VM with a kernel debugger or PatchGuard disabled, exactly as with PPLKiller. It is not a production-safe security bypass.

### Live packet inspection

1. Select an application in **Process activity** or **Network activity**.
2. Choose **Live packets...**.
3. Press **Start WFP capture**.
4. Open a **new TCP or UDP connection** in the selected application.
5. Select an observation to inspect payload text, raw bytes, or the TCP/TLS view.

WFP capture is scoped to the selected process and the active console session. It reports new flows attributed after capture starts; connections that were already open before capture are not reconstructed from the WFP flow table. The inspector shows drops, truncation, and byte-copy failures so a partial capture is visible rather than silently presented as complete.

### Drivers

The Drivers view shows observed kernel images and their sampled CPU share, image-relative hotspots, and attributed DPC/ISR time where the trace provides it. Driver stop requests use the Service Control Manager and the current token’s service rights; Windows makes the final unload decision.

### Trace and storage

Titan Monitor can consume live ETW or open an ETL/`.titan` archive. The trace view includes:

- execution tracks and timeline selection;
- event detail and stack evidence;
- provider/process filters;
- loss and data-quality indicators;
- CSV, JSON, Perfetto, and archive export through the CLI.

The `.titan` archive keeps native ETL as the full-fidelity source and adds bounded, Zstandard-compressed normalized chunks with SQLite indexes. See [BUILD.md](BUILD.md#packets-and-tls) and [ARCHITECTURE.md](ARCHITECTURE.md).

---

## Security model

Titan Monitor is an observability tool with privileged controls, not a transparent user-mode monitor.

- **Read path:** `\\.\TitanQuery` accepts snapshot requests. It does not expose action IOCTLs.
- **Action path:** `\\.\TitanControl` is restricted to SYSTEM and Administrators. It performs process/thread actions and protected-process changes.
- **Live capture:** the LocalSystem service accepts one bounded WFP request per connection, verifies the server PID, and checks the target session, SID, integrity, and creation time.
- **No command channel from the service to the dashboard.** The service sends packet observations and trace data; it does not accept process-control commands over the live feed.
- **Test signing is not production security.** The development driver and installer are test-signed. A production deployment needs a trusted signing chain and a review of Code Integrity/HVCI policy.

See [SECURITY.md](SECURITY.md) for the detailed trust boundaries.

---

## Project layout

```text
Dashboard/          Win32/D3D11/ImGui dashboard, process table, packet inspector
Driver/Core/        TitanMonitor.sys, process snapshots/actions, WFP counters
Driver/Callbacks/   Process, thread, image, and registry notifications
Service/            LocalSystem service, live feed, WFP packet broker
Collector/          ETW capture, decoding, symbols, live feed
CorrelationEngine/  Scheduling, module tracking, driver profiling
StorageEngine/      ETL and .titan archive storage
Tools/              TitanCLI and TitanCollector
Tests/              Unit, ABI, replay, TLS, and live smoke tests
Installer/          Driver/service installation and packaging scripts
Platform/Linux/    Portable archive/replay CLI for Linux
Documentation/      Architecture, protocol, security, and validation notes
```

---

## Limitations

- WFP capture observes **new flows** attributed after capture starts. Existing connections need a separate tuple-seeding implementation.
- Live ETW and WFP coverage depend on Windows providers, driver availability, and the privileges of the caller.
- Some driver metrics are sampled or reconstructed; the capability matrix records the provenance and confidence.
- The development package is test-signed. Production use requires a trusted signature and deployment review.
- Protected-process unprotect is undocumented kernel behavior and can trigger PatchGuard.

See [LIMITATIONS.md](LIMITATIONS.md) and the [driver capability matrix](Documentation/DriverCapabilityMatrix.md) before relying on a metric in an investigation.

---

## Documentation

- [Build and run](BUILD.md)
- [Architecture](ARCHITECTURE.md)
- [Driver design](DRIVER_DESIGN.md)
- [Security and deployment](SECURITY.md)
- [Event protocol](EVENT_PROTOCOL.md)
- [Driver profiling guide](Documentation/DriverProfiling.md)
- [Capabilities](CAPABILITIES.md)
- [Limitations](LIMITATIONS.md)
- [Test report](TEST_REPORT.md)
- [Windows setup](Installer/README.md)
