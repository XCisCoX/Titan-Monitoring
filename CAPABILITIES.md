# Capabilities

The [driver capability matrix](Documentation/DriverCapabilityMatrix.md) records the current profiling metrics, source requirements, accuracy classifications and validation status. The [driver profiling guide](Documentation/DriverProfiling.md) covers the Drivers tab, capture modes, recording, comparison, boot import and the controlled workload fixture.

| Area | Implemented | Validation or scope |
|---|---|---|
| ETW clocks and replay | Raw QPC and system-time ETL, native report of frequency, out-of-order count, loss, clock origin and incomplete files | Microsoft QPC ETL replay tested |
| Live ETW | Lightweight, balanced and deep presets, optional stack capture, provider GUID enablement, ETL size and circular options | Local controller returned Windows access denied |
| Scheduler | Context switch and ready decoding, processor-indexed lanes, active generations, owner mismatch gaps, ready delay | Unit cases exercised. Live comparison with WPA is pending |
| Module CPU | Leaf sample address against lifetime-bounded mapped range, optional counts and local DbgHelp symbols, unknown attribution | Offline sample fixture and DbgHelp export tested. Counts are sampled |
| I/O and network | Disk transfer records, logical file records and request sizes, TCP/UDP metadata and endpoints when schema provides them | Offline trace smoke covered selected records |
| UI | Docking, multiple sessions, bounded charts and virtualized rows, time selection, timeline, detail, stacks, retention and CSV | ETL and compressed archive dashboard smoke passed |
| Storage | Native ETL plus bounded Zstandard blocks, SQLite indexes, archive round-trip and logical circular budget | 418,366 input records round-tripped. Circular evictions reconciled |
| SDK | User-mode scoped elapsed measurements, manual GUID spans, counters and events, compile-time disablement | Decoder and benchmark tested. Live provider session requires privileges |
| Driver | Process, thread, image and optional registry callbacks. QPC, queue health and loss counters. LocalSystem-only channel | C17 build and INF/catalog checks passed. Signed VM runtime validation is pending |
| Service | SCM lifetime, rotating ETL, collector health and optional driver forwarding | Build verified. Installation and restart remain VM tests |

Classifications are shown on exported and retained records. A context-switch record is observed directly, and a running interval derived from two records is reconstructed. Module sample counts are sampled. A missing duration or identity is unavailable.

