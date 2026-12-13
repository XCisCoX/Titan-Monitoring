# Build and run

## Full test-signed build

Run the root script from PowerShell on x64 Windows:

```powershell
.\Build-Full.ps1 -CleanUnused
```

The script builds the dashboard, service, CLI, collector, benchmarks and validation tools; runs CTest;
builds the monitor and workload drivers; creates a test certificate in `CurrentUser\My`; signs the
drivers, catalog and installer; and packages the embedded-driver installer. It uses the existing
installer helpers. No installation or boot-policy changes run as part of the build.

Results are under `build-full/releases/<run-id>/`, with paths, certificate thumbprint and installer
SHA-256 recorded in `build-full/latest.json`. The certificate's private key remains nonexportable
in the current user's certificate store. Repeated builds create separate test certificates.

Toolchain selection is automatic: Visual Studio 2022/MSBuild with the x64 WDK when available, or
MinGW/Ninja for user mode and the workspace's portable MSVC/SDK/WDK under `build/wfp-toolchain`
for the drivers. Use `-Toolchain VisualStudio` or `-Toolchain Portable` to select explicitly.
Both paths require CMake, CTest, Git, NSIS, SignTool, Inf2Cat and the Windows PKI module.
`-MSBuild`, `-MakeNsis`, `-SignTool`, `-Inf2Cat` and `-PortableToolchain` accept explicit paths.
The script also discovers signing and NSIS tools already present under `build`.

`-CleanUnused` runs only after a successful installer build. It removes earlier successful runs
created by this script and recognized legacy CMake caches/package stages. It checks paths and
tracked files, rejects reparse points, and preserves directories containing recordings or private
key files. The unchanged bundled replay fixture is eligible for cleanup. Toolchains, legacy
signing directories, and unrecognized scratch folders remain in place. Omit the switch to keep
all old builds; use `-WhatIf` to preview the operation without building or deleting anything.
Driver deployment and live validation still need a separate test Windows VM as described in
[TITAN Windows Setup](Installer/README.md).

## User mode

The supported build configuration targets x64 Windows 10 and 11. Use a recent C++23 compiler, CMake 3.25 or newer and either Visual Studio 2022 or Ninja. The default build downloads hash-pinned sources for Dear ImGui, ImPlot and Zstandard. System SQLite is loaded from `System32`.

The staged distribution includes the dashboard, capture tools and offline fixture under `bin` and `Documentation/Samples`.

```powershell
cmake -S . -B build-vs -G "Visual Studio 17 2022" -A x64
cmake --build build-vs --config Release --parallel
ctest --test-dir build-vs -C Release --output-on-failure
cmake --install build-vs --config Release --prefix build/package
```

For MinGW-w64 use `cmake -S . -B build-dashboard -G Ninja -DCMAKE_BUILD_TYPE=Release`. Some portable CMake distributions need `-DCMAKE_TLS_CAINFO=<path-to-CA-bundle>` for GitHub downloads. Pass `-DTITAN_BUILD_DASHBOARD=OFF` for a console build. GCC runtime libraries are statically linked in the MinGW distribution.

## Capture and replay

See the [driver profiling guide](Documentation/DriverProfiling.md) for local and service-backed profiling, symbols, boot ETL, JSON/CSV comparison and the optional workload fixture. Once Setup has installed the components, the **TITAN Driver Profiling** Start menu shortcut opens the Drivers tab.

Open **TITAN Kernel Observatory** from the Start menu using your normal Windows account. The installed collector starts automatically and supplies live data to the dashboard. The dashboard opens on **Performance** and shows a one-minute history of CPU, physical memory, disk throughput and active physical network adapter traffic. When physical-disk counters are unavailable, the disk chart uses completed physical transfers from the service's ETW session and labels the source.

In **Process activity**, turn on **Watch** for up to 12 processes and choose **Show on charts**. Watched processes appear on the **Processor**, **Memory**, **Disk**, and **Network** charts. Turn off **Show system total** to rescale the chart. In **Disk** and **Network**, use the dropdown to choose combined traffic or a direction. **Disk** also offers **All process I/O** from Windows counters. Observed process transfer rates use up to five completed seconds of retained trace data.

**Process activity** reports CPU, resident memory, combined read/write I/O and network throughput. Hover over a **Network** cell to see the receive and send rates. **End process** confirms the process creation time and uses the dashboard user's Windows termination permissions. **Network activity** groups observed TCP/UDP transfers by application and endpoint. Hover over the application for the executable path when Windows supplies one. **Drivers** shows observed kernel images and their share of delivered CPU samples, with attributed DPC/ISR time for traces that capture those events. **Trace** opens an overview of related timelines and event counts. **Detailed trace** opens the execution tracks, event stream and connection controls. The light theme is the default.

**Group subprocesses** shows a summary for each related set of running processes. Click the chevron to see each PID and its readings. Click the group name or checkbox to select all current members, including collapsed or filtered children. Right-click the group for **Watch group** or **End group**. Group watches show one combined series and include new members while the root is running. Ending a group asks for confirmation before sending end requests to the listed processes.

For a single process, **End as administrator** requests Windows elevation after confirmation. TITAN rechecks the PID and creation time before sending the end request. The result distinguishes process protection and critical status from access denied. [Windows process access rights](https://learn.microsoft.com/en-us/windows/win32/procthread/process-security-and-access-rights)

Chromium browsers can show roles such as **Utility: Network Service** and **GPU Process**. Click a process row to select it and double-click to open its details. Choose **Network** to see endpoints and traffic rates for that process instance. Use the row checkboxes, Ctrl-click, Shift-click or **Select visible processes** to build a batch. Right-click a process row for **Watch**, **Network**, **Live packets**, and process actions. Use **Actions** to end, suspend or resume selected processes. Right-click a thread to suspend or resume it. Click sortable column headers to change the order.

Click a driver to see its sampled CPU share, image-relative hotspots, attributed interrupt time and retained event evidence. Right-click a live driver and choose **Unload driver** to check eligibility. TITAN uses Service Control Manager to stop eligible driver services with the current Windows permissions.

## Packets and TLS

Right-click a live application in **Network activity** or choose **Live packets** in **Process details**. Set a duration and choose **Start WFP capture**. The unelevated dashboard reads WFP TCP and UDP observations through the installed service for one process owned by the active console user. Start a new connection in the target application. The table shows readable snippets, and **Follow newest payload** updates the **Payload text** and **Raw bytes** tabs as traffic arrives. Click a row to hold its details.

WFP ownership comes from ALE flow establishment. Packet rows include direction, endpoints and up to 4,096 bytes per indication. The updated driver includes inbound TCP headers when Windows supplies them, allowing TITAN to reassemble both sides of the TLS connection. The viewer reports truncated records and queue drops. Existing flows, unclassified activity, and complete link-layer frames are outside this view. The standard Network activity page still shows ETW TCP and UDP metadata. [WFP metadata by layer](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/metadata-fields-at-each-filtering-layer) · [WFP data offsets](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/data-offset-positions)

In Packet inspection, click **How do I get a key log?** for copyable setups for Edge, Chrome, Firefox, Brave and Vivaldi. Each opens a separate browser profile and prints the path to its key log. A supported app creates the file when it makes a new TLS connection with key logging enabled. Start WFP capture before opening that connection. Select a TCP payload row, open its **TLS** tab, choose the application's key log and click **Decrypt selected packet**. Live observations stay in memory.

**Open packet capture** previews local PCAP and PCAPNG files. Select **Decode frame** for a raw frame dump and TLS analysis using an application key log or an embedded PCAPNG TLS secrets block. Both modes need the ClientHello, ServerHello and continuous TCP bytes through the selected record. TITAN authenticates TLS 1.2 and TLS 1.3 AES-GCM records using Windows CNG. [TLS 1.3 records](https://www.rfc-editor.org/rfc/rfc9846.html#section-5) · [Windows CNG](https://learn.microsoft.com/en-us/windows/win32/seccng/cng-portal)

The native decoder covers AES-128-GCM and AES-256-GCM over TCP. TLS 1.3 early data, other cipher families, QUIC and DTLS are outside this decoder's coverage. TITAN displays authenticated plaintext bytes in the selected frame's TLS records. A root certificate cannot unlock a previously captured TLS session.

```powershell
$bin = '.\build-dashboard\bin'
& "$bin\TitanDashboard.exe"
& "$bin\TitanCLI.exe" --input Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl
& "$bin\TitanCLI.exe" --mode balanced --stacks --sdk --seconds 20 --record capture.etl
& "$bin\TitanCLI.exe" --input capture.etl --archive capture.titan --max-mb 256 --circular
& "$bin\TitanCLI.exe" --archive-input capture.titan --stats --format json > events.json
& "$bin\TitanCLI.exe" --input capture.etl --format perfetto > timeline.json
```

Dashboard replay and the service feed are unprivileged. Starting a separate ETW capture through the CLI requires Windows permission to control the requested logger. Capture errors report Windows status codes. The `--sdk` flag enables TITAN's user provider. Use `--user-only --provider '{GUID}'` for a user-provider logger. `--process REGEX`, `--exclude-process REGEX`, `--pid` and `--exclude-pid` filter presentation. Capture and archive retain the system context used for correlation. Process name filters evaluate observed lifecycle image names and work for newly observed generations. Use `--reorder-ms N` to opt in to bounded reordering. On offline CLI replay, `--symbol-dir DIRECTORY` looks for matching PE images and PDBs in a local directory. The CSV and JSON identify export-derived names separately from PDB names. File paths and trace contents can contain sensitive system metadata.

## Driver and service

For combined setup and driver deployment, see [TITAN Windows Setup](Installer/README.md).

Open `TITAN.sln` in Visual Studio with the x64 WDK and build `Release|x64`, or run `msbuild TITAN.sln /p:Configuration=Release /p:Platform=x64` from its developer shell. The driver requires a trusted package signature for deployment. Use an isolated test VM for driver validation.

`Installer/Install-TitanService.ps1 -ServiceExecutable <path>` registers the service from a Program Files location after copying the trusted executable. Add `-StartService` to start it explicitly. It rotates recordings under `%SystemRoot%\System32\LogFiles\Titan`. The user-mode installer works without the driver. Driver installation is separate through `Install-TitanDriver.ps1 -InfPath <signed-package-inf>`. Neither script is invoked by building or running replay tests.

