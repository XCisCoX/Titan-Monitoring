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

The dashboard opens on **Performance**. It shows a one-minute history of CPU utilization, physical memory, disk throughput and active physical network adapter traffic. When Windows physical-disk counters are unavailable, the disk chart uses completed physical transfers from the active Balanced or Deep ETW capture and labels the source.

In **Process activity**, turn on **Watch** for up to 12 processes and choose **Show on charts** to compare CPU share and resident memory. Turn off **Show system total** to rescale the chart. **Watched process I/O** charts transfers attributed through their issuing threads or all process read/write I/O from Windows counters. **Watched process network** charts observed send and receive rates for the same process instances. The two ETW views require a live Balanced or Deep capture and use up to the latest five completed seconds of retained data.

**Process activity** also reports CPU, resident memory and combined read/write I/O. **End process** confirms the process creation time and uses Windows termination permissions. **Network activity** groups delivered TCP/UDP bytes by application and endpoint. **Drivers** shows observed kernel images, their share of all delivered CPU samples, and attributed DPC/ISR time when available. **Trace** opens an overview of related timelines and event counts. **Detailed trace** opens the execution tracks, event stream, and capture controls. The light theme is the default.

```powershell
$bin = '.\build-dashboard\bin'
& "$bin\TitanDashboard.exe"
& "$bin\TitanCLI.exe" --input Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl
& "$bin\TitanCLI.exe" --mode balanced --stacks --sdk --seconds 20 --record capture.etl
& "$bin\TitanCLI.exe" --input capture.etl --archive capture.titan --max-mb 256 --circular
& "$bin\TitanCLI.exe" --archive-input capture.titan --stats --format json > events.json
& "$bin\TitanCLI.exe" --input capture.etl --format perfetto > timeline.json
```

Replay is unprivileged. Live system capture requires permission to control system ETW sessions. Capture errors report Windows status codes. The `--sdk` flag enables TITAN's user provider. Use `--user-only --provider '{GUID}'` for a user-provider logger. `--process REGEX`, `--exclude-process REGEX`, `--pid` and `--exclude-pid` filter presentation. Capture and archive retain the system context used for correlation. Process name filters evaluate observed lifecycle image names and work for newly observed generations. Use `--reorder-ms N` to opt in to bounded reordering. On offline CLI replay, `--symbol-dir DIRECTORY` looks for matching PE images and PDBs in a local directory. The CSV and JSON identify export-derived names separately from PDB names. File paths and trace contents can contain sensitive system metadata.

## Driver and service

For combined setup and driver deployment, see [TITAN Windows Setup](Installer/README.md).

Open `TITAN.sln` in Visual Studio with the x64 WDK and build `Release|x64`, or run `msbuild TITAN.sln /p:Configuration=Release /p:Platform=x64` from its developer shell. The driver requires a trusted package signature for deployment. Use an isolated test VM for driver validation.

`Installer/Install-TitanService.ps1 -ServiceExecutable <path>` registers the service from a Program Files location after copying the trusted executable. Add `-StartService` to start it explicitly. It rotates recordings under `%SystemRoot%\System32\LogFiles\Titan`. The user-mode installer works without the driver. Driver installation is separate through `Install-TitanDriver.ps1 -InfPath <signed-package-inf>`. Neither script is invoked by building or running replay tests.

