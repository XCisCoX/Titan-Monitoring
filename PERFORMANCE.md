# Performance measurements

The local test host ran Windows 10 22H2 build 19045.7548. User-mode measurements used the CMake Release build with GCC 16.2.0 and MinGW-w64 x64.

| Check | Observation |
|---|---|
| Offline summary of the Microsoft PerfView SimpleAllocator trace | 418,366 delivered records in 0.77–1.05 seconds wall time across local smoke runs, about 400,000–544,000 records/s |
| Leaf instruction module attribution on the same trace | 5,069 of 5,496 CPU sample records matched an observed module range |
| Normalized archive | 6,823,936-byte SQLite file from the 15,868,175-byte input ETL. 418,366 records replayed |
| Circular budget exercise | With 2 MiB of compressed payload budget, 83,632 retained and 334,734 evicted. The 2,162,688-byte SQLite file includes database page overhead |
| Bounded reorder exercise | The 5 ms window hit the 8,192-entry capacity during dense fixture bursts and reported 168,635 early releases. All 418,366 records were delivered |
| Native workload | Four CPU workers and 16,777,216 bytes written and read. One measured workload run took 2.052 seconds |

To reproduce the offline measurement, download and extract the [Microsoft PerfView SimpleAllocator test trace](https://github.com/microsoft/perfview/blob/80dad7990243ce6b84d9a317e943c518032655cc/src/TraceEvent/TraceEvent.Tests/inputs/AutomatedAnalysis/SimpleAllocator-dotnet6.etl.zip) and time `TitanCLI --input SimpleAllocator-dotnet6.etl`. This is a local offline decode and correlation measurement with console output disabled except for the summary. It includes process startup. It supplies no sustained live throughput or live overhead guarantee.

WPA/WPR ground-truth comparisons, live telemetry completeness, monitor CPU overhead, dashboard frame rate, high-IRQL overhead and maximum sustained throughput require a controlled capture environment and remain unmeasured.

## Driver profiling replay benchmark

The Windows 10 22H2 x64 test host exposed two logical processors. Five alternating pairs replayed the same 418,366-record ETL, following one cache warmup. The input was 15,868,175 bytes with SHA-256 `5876415dbc49e6b86bd96906e77a2237deced01a8841684644f3bd303a1cf812`.

| Replay configuration | Median wall time | Median process CPU time |
|---|---:|---:|
| Baseline trace summary | 927.07 ms | 468.75 ms |
| Driver profile JSON | 893.51 ms | 484.38 ms |

The profile emitted 201,834 characters of JSON per run. CPU time differed by approximately one scheduler accounting tick at the median. Wall and CPU ranges overlapped. Reproduce the alternating runs with `Benchmarks\DriverReplay.ps1 -Collector <TitanCLI.exe> -Trace <source.etl>`. The clean-system live Lightweight overhead target remains unverified. The local token returned Windows status 5 when starting a system logger.

