# TITAN Kernel Observatory

TITAN is a native Windows x64 dashboard for investigating process, driver, and network activity. It combines live performance charts, process-scoped packet inspection through Windows Filtering Platform (WFP), and ETW trace analysis in one desktop application.

![TITAN displaying live TCP and UDP observations, endpoint pairs, capture counts, and the selected TCP payload](Documentation/Images/titan-wfp-live.png)

*Live WFP capture of a controlled TCP and UDP loopback workload. The lower pane shows the selected TCP payload in plain text.*

## What you can inspect

| View | What it shows |
| --- | --- |
| **Performance** | System CPU, memory, disk, and network activity. Watch multiple processes to compare their usage over time. |
| **Process activity** | Per-process CPU, working set, physical reads and writes, IOPS, TCP and UDP transfer rates, and thread details. Process and thread actions use your Windows permissions. |
| **Network activity** | TCP and UDP activity grouped by application and endpoint. Open **Live packets** to inspect observed payload text or raw bytes for a selected process. |
| **Drivers** | Observed kernel modules, sampled CPU share, image-relative hotspots, and attributed DPC and ISR time where available. |
| **Trace** | Live ETW events and recorded sessions with execution tracks, event details, loss indicators, and export. |

## Start a live WFP capture

1. Install the matching TITAN dashboard, service, and WFP-capable driver on Windows 10 version 1903 or later, or Windows 11 x64. Setup requires administrator rights. Use an isolated test-signing VM for the test-signed build. [Windows setup guide](Installer/README.md)
2. Open **TITAN Kernel Observatory** from the Start menu using your normal Windows account.
3. Go to **Process activity**, select the application, and open **Live packets**. You can also right-click an application in **Network activity**.
4. Choose **Start WFP capture**, then open a **new TCP or UDP connection** in that application.
5. Use **Follow newest payload** to watch the latest bytes, or select a row to hold its details. Switch between **Payload text** and **Raw bytes**.

The WFP view reports transport observations from newly attributed flows, including IPv4 and IPv6. It shows captured lengths, truncation, and dropped observations. Live HTTPS bytes remain encrypted. For saved PCAP or PCAPNG files, TITAN can reassemble TCP and decode authenticated TLS 1.2 and 1.3 AES-GCM records when the handshake and matching session secrets are available. [Capture and TLS details](BUILD.md#packets-and-tls)

## Build and try offline replay

You can open the bundled ETL sample with the user-mode build or the CLI. This workflow requires no service installation or elevation.

```powershell
cmake -S . -B build-vs -G "Visual Studio 17 2022" -A x64
cmake --build build-vs --config Release --parallel
ctest --test-dir build-vs -C Release --output-on-failure

.\build-vs\bin\Release\TitanDashboard.exe --open Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl
.\build-vs\bin\Release\TitanCLI.exe --input Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl --stats
```

Build `TitanMonitor.sys` separately from `TITAN.sln` using Visual Studio and the Windows Driver Kit. See the [build guide](BUILD.md) for prerequisites, alternate generators, and recording commands.

## Engineering notes

IPv4 and IPv6 TCP and UDP payload delivery were verified in a Windows VMware guest. The test report records the commands and coverage that have been validated.

[Architecture](ARCHITECTURE.md) · [Driver design](DRIVER_DESIGN.md) · [Security](SECURITY.md) · [Limitations](LIMITATIONS.md) · [Test report](TEST_REPORT.md)
