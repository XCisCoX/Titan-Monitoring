<p align="center">
  <img src="Documentation/Images/titan-monitor-banner.png" alt="Titan Monitor — a blue-armored Titan overlooking a system observability dashboard" width="100%">
</p>

<h1 align="center">TITAN MONITOR</h1>

<p align="center"><strong>See the load. Find the process. Follow the evidence.</strong></p>

<p align="center">
  Native Windows system observability, from live resource usage to kernel events.<br>
  A native Linux desktop, collector service and portable report analysis.
</p>

<p align="center">
  <a href="https://github.com/XCisCoX/Titan-Monitoring/releases/latest"><img src="https://img.shields.io/github/v/release/XCisCoX/Titan-Monitoring?style=flat-square&color=168cff&label=latest%20release" alt="Latest release"></a>
  <a href="https://github.com/XCisCoX/Titan-Monitoring/actions/workflows/windows.yml"><img src="https://github.com/XCisCoX/Titan-Monitoring/actions/workflows/windows.yml/badge.svg" alt="Windows build"></a>
  <a href="https://github.com/XCisCoX/Titan-Monitoring/actions/workflows/linux.yml"><img src="https://github.com/XCisCoX/Titan-Monitoring/actions/workflows/linux.yml/badge.svg" alt="Linux build"></a>
  <img src="https://img.shields.io/badge/C%2B%2B-23-29bdff?style=flat-square" alt="C++23">
</p>

<p align="center">
  <a href="https://github.com/XCisCoX/Titan-Monitoring/releases/latest"><strong>Download the latest release</strong></a>
  &nbsp; · &nbsp; <a href="#inside-titan">See the app</a>
  &nbsp; · &nbsp; <a href="#quick-start">Get started</a>
  &nbsp; · &nbsp; <a href="BUILD.md">Build from source</a>
  &nbsp; · &nbsp; <a href="https://github.com/XCisCoX/Titan-Monitoring/issues">Report an issue</a>
</p>

---

## From a CPU spike to the process behind it

A system slows down. Memory climbs. A process starts talking to an unfamiliar endpoint. A driver appears in the hot path.

**Titan Monitor brings those investigations into one workspace.** Watch CPU, memory, disk and network activity, identify the applications involved, and move into process details, driver samples, packets or a recorded timeline. Keep the evidence in ETL or `.titan` archives and return to it later.

The desktops use **C++23, Dear ImGui and ImPlot**, with Win32/Direct3D 11 on Windows and SDL2 on Linux. Shared Titan styling, bounded histories and background collection keep the interface focused on the work. Both packages include a desktop, Report Viewer, collector service and CLI.

## What you can investigate

| Workspace | What it gives you |
| --- | --- |
| **Overview** | Live CPU, physical memory, disk and adapter throughput; colored history charts; top resource consumers; collector state. |
| **Processes** | Application icons, subprocess groups, sortable resource readings, search, multi-selection, watches, process details and per-thread CPU. |
| **Network** | Observed TCP/UDP transfers grouped by application and endpoint, receive/send rates and a path into process-scoped packet inspection. |
| **Kernel drivers** | Observed kernel images, sampled CPU attribution, image-relative hotspots and DPC/ISR evidence where the trace provides it. |
| **Live timeline** | ETW sessions and recorded investigations, event density, execution tracks, filters, event details, stacks and collection-loss information. |
| **Packet inspection** | Live WFP observations and local PCAP/PCAPNG analysis, endpoints, payload text, raw bytes and supported TCP/TLS record inspection. |
| **Recordings and export** | Native ETL, compressed `.titan` archives, and CLI export to JSON, CSV and Perfetto. |
| **Workspace controls** | Dark and light appearance, three information densities, collapsible navigation, resizable tables and a keyboard command palette. |

## Inside Titan

### The whole machine at a glance

![Titan Monitor overview with cyan CPU and violet memory charts, resource cards and top processes](Documentation/Images/titan-overview.png)

### Recognize the application. Then investigate it.

![Titan Monitor process workspace with executable icons, subprocess groups and resource readings](Documentation/Images/titan-processes.png)

*These are actual Windows captures of the current development UI. The banner is product artwork. Packaged releases reflect their tagged source version.*

## Download

**[Get Titan Monitor from GitHub Releases →](https://github.com/XCisCoX/Titan-Monitoring/releases/latest)**

| Platform | Choose this asset | Available experience |
| --- | --- | --- |
| **Windows x64** | `TitanMonitor-Setup-x64-…-TestSigned.exe` | Desktop dashboard, collector service, CLI and test-signed kernel driver. |
| **Linux x64 / Debian or Ubuntu** | `titan-monitor_…_amd64.deb` | Native desktop, Report Viewer, systemd collector, `.titan` recording and CLI. |
| **Build it yourself** | [Source and build guide](BUILD.md) | Build the Windows or Linux desktop and collectors with CMake. |

**Windows development packages use a test-signed driver.** Follow the [Windows setup guide](Installer/README.md) in an isolated test VM for driver-backed monitoring. Offline recording analysis works without installing the collector or kernel driver.

## Quick start

### Windows desktop

1. Download the Windows setup asset from [Releases](https://github.com/XCisCoX/Titan-Monitoring/releases/latest).
2. Follow the [setup guide](Installer/README.md) to install the dashboard and the components needed for your workflow. Installing the service and driver requires administrator rights.
3. Launch Titan Monitor and open **Overview** for system counters, **Processes** for applications, or **Live timeline** to open a recording.

**Your first investigation:**

1. Find a resource spike in **Overview**.
2. Open **Processes**, sort by CPU or memory, and expand the application's subprocess group.
3. Open its details or add it to a **Watch** to compare its history with system activity.
4. Use **Network** to inspect observed endpoints, or open **Live packets** for a bounded capture of new connections from that process.
5. Save a recording when you need to investigate the same interval again.

To try recorded analysis from a source build:

```powershell
.\build-vs\bin\Release\TitanDashboard.exe --open Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl
```

### Linux desktop

Install the full Debian package and launch the desktop:

```bash
sudo apt install ./titan-monitor_*_amd64.deb
TitanDashboard
systemctl status titan-monitor.service
TitanReportViewer --open capture.titan
TitanMonitorCLI --archive-input capture.titan --stats
```

The package enables the collector and installs application-menu launchers. Linux collects resource usage, processes, threads, disk rates, socket inventories and loaded modules through existing kernel interfaces; no extra kernel driver is needed. Full packet bytes are optional and require service authorization. See the [Linux installation and source guide](Installer/Linux/README.md) for permissions and coverage.

![Titan Monitor running in Debian under QEMU](docs/ui-ux/screenshots/after/linux-qemu-timeline.png)

## Follow the evidence

### Watch a process across resources

Add a process or subprocess group to a watch, then compare CPU, memory, I/O or observed network activity. Watches retain process-instance identity, and group watches can include children that start while the group is running.

### Go below the process list

Open a process investigation for thread readings and resource history. Move into the driver workspace for sampled execution attribution, or open the timeline for the events and stacks supporting an investigation.

### Inspect network activity in context

Start a live capture to populate application traffic. A process-scoped WFP capture observes **new flows established after capture starts** and exposes payload text and raw bytes where available. Packet inspection also opens saved PCAP/PCAPNG files. Supported TLS inspection uses session secrets supplied by the application.

Read the [packet and TLS guide](BUILD.md#packets-and-tls) for source requirements, supported ciphers and capture limits.

### Keep a recording you can revisit

Native ETL preserves trace evidence. The `.titan` format adds bounded compressed records and SQLite indexes for retained investigations. Use the CLI to inspect or export a capture:

```powershell
# Inspect the bundled ETL sample.
.\build-vs\bin\Release\TitanCLI.exe --input Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl --stats

# Create a bounded compressed archive from an ETL recording.
.\build-vs\bin\Release\TitanCLI.exe --input capture.etl --archive capture.titan --max-mb 256 --circular

# Export a recording for a Perfetto investigation.
.\build-vs\bin\Release\TitanCLI.exe --input capture.etl --format perfetto > timeline.json
```

## Built to explain its readings

Useful monitoring needs context as well as numbers.

- **Source visibility.** System counters, driver snapshots, ETW events and WFP observations have different coverage. Titan labels unavailable readings and reports collection loss.
- **Stable identity.** Process investigations and actions use creation time alongside the PID to distinguish process instances.
- **Clear measurement boundaries.** Driver CPU attribution is sampled. Physical-adapter counters and process transport activity can differ, especially for loopback or tunnelled traffic.
- **Visible capture limits.** Packet views report drops and truncation. Missing observations remain unavailable or appear as gaps.

See the [capability matrix](Documentation/DriverCapabilityMatrix.md), [limitations](LIMITATIONS.md) and [security notes](SECURITY.md) for the details behind each workflow. Process-control operations require appropriate permissions; experimental protected-process changes can affect system stability.

## Build from source

### Windows

Use an x64 C++23 toolchain, CMake 3.25+ and Visual Studio 2022 with the C++ workload:

```powershell
git clone https://github.com/XCisCoX/Titan-Monitoring.git
cd Titan-Monitoring
cmake -S . -B build-vs -G "Visual Studio 17 2022" -A x64
cmake --build build-vs --config Release --parallel
ctest --test-dir build-vs -C Release --output-on-failure
.\build-vs\bin\Release\TitanDashboard.exe
```

The complete installer build also needs the Windows Driver Kit, signing tools and NSIS:

```powershell
.\Build-Full.ps1
```

Build outputs and installer paths are recorded in `build-full/latest.json`. For portable toolchains, individual components and deployment instructions, see [BUILD.md](BUILD.md).

### Linux

Install the desktop development dependencies, then build:

```bash
git clone https://github.com/XCisCoX/Titan-Monitoring.git
cd Titan-Monitoring
sudo apt install build-essential cmake ninja-build pkg-config libsdl2-dev libsdl2-image-dev libsqlite3-dev dpkg-dev fonts-dejavu-core xvfb xauth
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux --parallel
ctest --test-dir build-linux --output-on-failure
./build-linux/bin/TitanDashboard
bash Installer/Linux/make-deb.sh build-linux/bin 0.2.0 build-linux/titan-monitor_0.2.0_amd64.deb
```

The build fetches pinned Dear ImGui, ImPlot and Zstandard sources. Linux uses native SDL2 windows and rendering, including a software-renderer fallback.

## Keyboard shortcuts

| Shortcut | Action |
| --- | --- |
| `Ctrl+K` | Open the command palette. |
| `Ctrl+F` | Search processes. |
| `Ctrl+O` | Open a recording. |
| `Ctrl+1` through `Ctrl+5` | Switch between primary workspaces. |
| `Tab` / `Shift+Tab` | Move between controls. |
| `Enter` / `Space` | Activate the focused control. |

## Under the hood

```text
Windows dashboard · Win32 / Direct3D 11 / ImGui / ImPlot
    ├── System counters and driver-backed process snapshots
    ├── Collector service → ETW events and WFP observations
    └── Recorded investigations → ETL / .titan archives

Shared archive core · SQLite indexes / Zstandard compression
    ├── Windows capture and export tools
    └── Linux desktop / procfs and packet collector / Report Viewer / CLI
```

| Code | Responsibility |
| --- | --- |
| [`Dashboard/`](Dashboard/) | Desktop UI, charts, process investigations, driver views and packet inspection. |
| [`Driver/`](Driver/) | Windows kernel telemetry, snapshots and privileged control paths. |
| [`Service/`](Service/) | Collector lifetime, live feed and packet broker. |
| [`Collector/`](Collector/) | ETW capture, decoding and symbol support. |
| [`CorrelationEngine/`](CorrelationEngine/) | Scheduling, module tracking and driver attribution. |
| [`StorageEngine/`](StorageEngine/) | Compressed archives and indexes. |
| [`Platform/Linux/`](Platform/Linux/) | Linux desktop, procfs collector, authenticated service protocol, recording and replay. |
| [`Tests/`](Tests/) | Core, protocol, replay, process, icon and TLS regression checks. |

## Documentation

| Start here | Go deeper |
| --- | --- |
| [Build and run](BUILD.md) | [Architecture](ARCHITECTURE.md) |
| [Windows setup](Installer/README.md) | [Driver design](DRIVER_DESIGN.md) |
| [Driver profiling](Documentation/DriverProfiling.md) | [Event protocol](EVENT_PROTOCOL.md) |
| [Capabilities](CAPABILITIES.md) | [Driver capability matrix](Documentation/DriverCapabilityMatrix.md) |
| [Known limitations](LIMITATIONS.md) | [Security and deployment](SECURITY.md) |
| [Validation results](TEST_REPORT.md) | [Performance notes](PERFORMANCE.md) |

## Help shape Titan

Found a useful workflow, a missing metric or a rough edge in the interface? [Open an issue](https://github.com/XCisCoX/Titan-Monitoring/issues) with your Windows version, build, data source and the steps to reproduce it. Screenshots and short recordings help make UI reports actionable.

For pull requests, describe the resulting behavior and include the relevant build or test results. UI changes benefit from actual application screenshots; collector and driver changes benefit from explicit source and coverage information.

<p align="center"><strong>If Titan helps you solve a difficult performance problem, give the project a star and share what you found.</strong></p>
