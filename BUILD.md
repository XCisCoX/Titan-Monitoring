# Build and run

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

Open **TITAN Kernel Observatory** from the Start menu using your normal Windows account. The installed collector starts automatically and supplies live data to the dashboard. The dashboard opens on **Performance** and shows a one-minute history of CPU, physical memory, disk throughput and active physical network adapter traffic. When physical-disk counters are unavailable, the disk chart uses completed physical transfers from the service's ETW session and labels the source.

In **Process activity**, turn on **Watch** for up to 12 processes and choose **Show on charts** to compare CPU share and resident memory. Turn off **Show system total** to rescale the chart. **Watched process I/O** charts transfers attributed through their issuing threads or all process read/write I/O from Windows counters. **Watched process network** charts observed send and receive rates for the same process instances. These transfer views use up to the latest five completed seconds of retained data.

**Process activity** also reports CPU, resident memory and combined read/write I/O. **End process** confirms the process creation time and uses the dashboard user's Windows termination permissions. **Network activity** groups observed TCP/UDP transfers by application and endpoint. Hover over the application for the executable path when Windows supplies one. **Drivers** shows observed kernel images and their share of delivered CPU samples, with attributed DPC/ISR time for traces that capture those events. **Trace** opens an overview of related timelines and event counts. **Detailed trace** opens the execution tracks, event stream and connection controls. The light theme is the default.

Click a process row to open its details in the main window. The details view shows CPU, working set, physical reads and writes, disk IOPS, TCP/UDP rates and live threads. Use the row checkboxes, Ctrl-click, Shift-click or **Select all results** to build a batch. Right-click a process row or use **Actions** to end, suspend or resume selected processes. Right-click a thread to suspend or resume it. Click sortable column headers to change the order.

Click a driver to see its sampled CPU share, image-relative hotspots, attributed interrupt time and retained event evidence. **Stop driver** is available for an eligible live driver that maps to one supported Service Control Manager entry and accepts stop requests under the current Windows permissions.

## Packets and TLS

Right-click a live application in **Network activity** or choose **Live packets** in **Process details**. Set a duration and choose **Start WFP capture**. The unelevated dashboard reads WFP TCP and UDP observations through the installed service for one process owned by the active console user. Start a new connection in the target application. The table shows readable snippets, and **Follow newest payload** updates the **Payload text** and **Raw bytes** tabs as traffic arrives. Click a row to hold its details.

WFP ownership comes from ALE flow establishment. The packet rows show bytes at Windows' transport indication offset, along with direction and endpoints. The transport offset begins at payload on inbound indications and at the transport header on outbound indications. The viewer shows up to 4,096 bytes per indication and reports truncated records and queue drops. Existing flows, unclassified activity, and complete link-layer frames are outside this view. The standard Network activity page still shows ETW TCP and UDP metadata. [WFP metadata by layer](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/metadata-fields-at-each-filtering-layer) · [WFP data offsets](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/data-offset-positions)

**Open packet capture** previews local PCAP and PCAPNG files. Select **Decode frame** for a raw frame dump and native TLS analysis. TITAN reassembles captured TCP bytes and authenticates TLS 1.2 and TLS 1.3 AES-GCM records using Windows CNG. Choose **TLS key log** for session secrets exported by a supported application. Decode can also use TLS key-log blocks stored in PCAPNG files. The file must contain the ClientHello, ServerHello and enough continuous TCP bytes to reconstruct the selected record. Live WFP indications stay in memory and provide a separate raw viewer. [TLS 1.3 records](https://www.rfc-editor.org/rfc/rfc9846.html#section-5) · [Windows CNG](https://learn.microsoft.com/en-us/windows/win32/seccng/cng-portal)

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

