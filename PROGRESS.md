# Progress

| Phase | Current implementation |
|---|---|
| 1–3 | Research, protocol, native ETW controller/consumer and replay implemented. Live privilege validation pending |
| 4 | C17 driver and package built. VM integration, minifilter and WFP remain open |
| 5–6 | Active process, thread and image identities and scheduler reconstruction implemented. Ground-truth calibration pending |
| 7–8 | Core disk, file, network and memory event categories and sampled leaf attribution. Full ownership and request lifetimes remain open |
| 9–10 | ETL and SQLite/Zstandard recording, native dashboard and both replay formats built and exercised |
| 11–12 | User instrumentation and bounded duration summaries implemented. Kernel SDK and advanced investigation remain open |
| 13–14 | Native reference workload, offline throughput, protocol ABI and driver package checks completed. Live comparisons and Verifier remain open |
| 15 | Source, VS driver solution, CMake and CI, scripts, sample recording and documentation supplied. Signed installer release remains pending |

Read [ROADMAP.md](ROADMAP.md) for the phase exit gates. [TEST_REPORT.md](TEST_REPORT.md) records the checks that ran.

