# TITAN engineering roadmap

The Windows 10 and Windows 11 x64 release is gated by working capture, bounded resource usage, documented coverage, and independent validation. Implementation evidence belongs in [PROGRESS.md](PROGRESS.md), supported sources and quality in [CAPABILITIES.md](CAPABILITIES.md), and commands and results in [TEST_REPORT.md](TEST_REPORT.md). A phase closes when its build, unit and integration checks, and measurement evidence have been recorded for the environment required by the gate.

## Ownership and the initial integration

The core engineering owner integrates the protocol, collector, CLI, analysis, persistence, SDK, benchmarks, and build. The driver owner controls the WDK project, kernel interface implementation, INF, and driver-specific release gates. The dashboard owner controls the Win32 renderer, interaction and view model. The research owner controls research references and phase exit criteria.

The shared event contract defines types, units, version handling, raw clocks, identity and explicit loss. Kernel wire records and normalized analysis events may evolve separately. Each consumer verifies the version and bounds at its boundary. The kernel interface transfers bounded passive observations. The analysis layer supplies measurement evidence and quality to exporters and desktop views. A user-mode capture or offline import can be tested independently from the optional driver. The installation workflow never loads work-in-progress kernel code on the host as part of a build or test.

## Phases and exit evidence

| Phase | Deliverable | Exit evidence |
|---|---|---|
| 1. Research | [Research](RESEARCH.md), architecture, roadmap and machine inventory. | Document decision rationale, minimum Windows build constraints by feature, third-party notices and reproducible build recipe. |
| 2. Shared model | Versioned kernel and user-mode contracts, explicit loss/quality records, bounded readers, source clock metadata. | C/C++ ABI conformance, endian/width checks, malformed/truncated data, round trip and compatibility tests. |
| 3. Native ETW | Owned sessions, profile controls, real-time consumption, diagnostics, raw ETL retention, replay with known clock domain. | Live Windows captures and ETL round trips with known activity, simultaneous trace ownership checks, runtime capability results, and forced-loss reporting. |
| 4. Driver | Callback lifecycle, bounded event queues, ACL-restricted interface, protocol negotiation, health reporting, optional minifilter and WFP components. | WDK build, INF validation, ACL and fuzz tests, failing initialization and unload, and VM tests for each optional component. |
| 5. Identity | Time-scoped process, thread, service and module mapping, path/name/regex/instance/provider and tree filtering. | PID/TID reuse, rundown, stale service IDs, ambiguous shared-service attribution, module unload/reload and range reuse tests. |
| 6. Scheduling and CPU | Per-CPU intervals, process/thread utilization, state, waits, ready latency, migrations, independent user/kernel counters and DPC/ISR analysis. | Crafted boundary and loss cases, groups and supported hotplug, real workload comparisons with WPA and CPU counters. |
| 7. Memory, I/O, network | Process snapshots and faults, file and disk operation metrics, supported registry and network transport observations. | Bounded tests of reserved versus committed memory, I/O sizes/latencies at both layers, and IPv4/IPv6 send/receive workloads. Report ambiguity and duplicated-source handling. |
| 8. Driver attribution | Module ranges, symbols, sampled call trees, DPC/ISR routine mapping, pool activity and confidence. | Controlled function/workers and pool allocations, shared tags, symbols absent and stale, and matched observations compared with WPA. |
| 9. Storage and replay | Bounded data pipeline, chunked/checksummed recordings, SQLite indexes, retention and crash recovery. | Live and replay agreement, cut-off writes, corrupt chunks, index repair, retention with open viewers and long capture memory budgets. |
| 10. Native dashboard | Dockable Win32/DX11 view, live/historical tracks, linked cursor and range, target selection, events and symbols, comparisons and exports. | Desktop smoke and interaction tests with a representative long trace, event drill-down agreement, and measured frame/render-thread latency. |
| 11. Instrumentation | Separate user and kernel SDKs for scoped and asynchronous spans, counters, events, and annotations. | Enabled/disabled build checks, nested/concurrent span pairing, benchmark timestamp error, and kernel IRQL/residency validation in VM. |
| 12. Correlation and statistics | Confirmed and inferred edges, distribution aggregation, outlier navigation, evidence-backed findings. | Known joined and deliberately ambiguous cases, independently calculated percentiles and histograms, loss-aware rule behavior and source event references. |
| 13. Benchmarking | Controlled user and kernel workloads, repeatable capture profiles and accuracy reports. | Ground truth, WPA/WPR/System Informer or counter comparisons, latency, throughput, completeness and CPU/memory estimates with environment and repeated runs. |
| 14. Stability and security | Driver static checks, fuzz and failure tests, signing/HVCI and Verifier in a dedicated VM. | Record signing mode and VM configuration, run low-resource and lifetime/race scenarios, show verifier results and retained diagnostic logs. |
| 15. Packaging | Install/remove flows, CI, signed package path, example sessions, build and operating documentation. | Clean Windows install, upgrade, removal, restricted-device access and ETW-only workflow. Verify archive contents and licenses. |

Build and run Windows user-mode tests throughout. Reserve driver registration, load, instrumentation and stress for a dedicated Windows VM. Keep features with unavailable data explicitly marked in export and the dashboard. Treat throughput, frame rate, resource budgets and event loss as benchmark results with workload and environment metadata.
