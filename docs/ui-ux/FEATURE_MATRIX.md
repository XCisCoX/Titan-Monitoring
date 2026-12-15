# TITAN feature preservation matrix

## How to use this matrix

Baseline: commit `4d34890f2b8c68ff3851244cca18bcf552c57c29`, inspected 2026-12-13. “Implemented” below means verified in existing source, not a new claim of successful runtime validation. Each row is a preservation requirement. The final validation report must identify which routes were exercised, which were checked by source/test, and which remain unverified because of permissions or missing telemetry.

The redesign may change destination names and arrangement. It must keep all supported workflows reachable and preserve existing provenance, unavailable values, confirmations, identity checks and access boundaries. New navigation must not imply unsupported collectors.

## Shell, sessions and navigation

| ID | Baseline feature | Existing source | Preservation/acceptance criterion |
|---|---|---|---|
| S01 | Native x64 desktop window with minimize/maximize/close, resize, DX11 and WARP fallback | `Dashboard/Native.cpp` | Native behavior and graceful rendering failure remain functional. |
| S02 | Performance, Process activity, Network activity, Trace and Drivers navigation | `Dashboard/Dashboard.cpp` | All five major workspaces remain discoverable; aliases such as Overview/Processes/Timeline are allowed. |
| S03 | Dark/light theme switch | `Native.cpp`, `Dashboard.cpp` | Both themes remain usable; Obsidian dark becomes the default and explicit preference persists. |
| S04 | Keyboard navigation and mouse interactions | `Native.cpp`, each workspace | Existing interactions remain; new palette/sidebar are keyboard reachable and Esc does not trigger destructive actions. |
| S05 | Multiple capture/replay sessions, tab selection and closing completed sessions | `Dashboard.cpp::tabs`, `View` | Active session state remains separate from navigation; live sessions cannot be lost through a harmless view switch. |
| S06 | ImGui docking/table layout persistence | `Native.cpp::settings_path`, detailed trace | Existing persistent configuration remains in a user-local path; smoke runs do not overwrite user preferences. |
| S07 | Native open/save dialogs and cancel/error handling | `Native.cpp::choose_file` | ETL/archive, CSV, PCAP/PCAPNG and TLS key-log selectors continue to work. |
| S08 | Live-feed start, stop, errors, service identity verification | `Dashboard.cpp::start_live`, `Collector/LiveFeed.cpp` | Connection status reflects the real source; no new privilege grant or fabricated connected state. |

## Overview and process investigation

| ID | Baseline feature | Existing source | Preservation/acceptance criterion |
|---|---|---|---|
| P01 | System CPU, physical memory, disk and adapter-network summary/history | `Performance.cpp::overview`, `SystemCounters` | Correct units, source/fallback labels, bounded history and missing values remain. |
| P02 | Select metric, show/hide system total, directional disk/network views | `Performance.cpp::overview` | Charts remain interactive and scales reflect selected supported series. |
| P03 | Per-process name/icon, PID, CPU, memory, threads, I/O and network rate | `Performance.cpp::activity`, `DriverProcess.cpp` | Real snapshots drive values; TCP/UDP receive/send fix remains connected to the sampler. |
| P04 | Group subprocesses and expand/collapse grouped rows | `identify_process_groups`, `rebuild_process_groups` | Parent/generation grouping and child visibility remain stable across refresh. |
| P05 | Search by name, browser role or PID and focus an existing PID | `Performance.cpp::activity`, `find_process` | Search stays local, immediate and predictable; empty results are explicit. |
| P06 | Column sorting/resizing and virtualized rows | `Performance.cpp::activity` | Preserve existing columns, clipping and deterministic identity; extend hide/reorder/multi-sort without selection loss. |
| P07 | Checkboxes, Ctrl/Shift multi-selection, select visible, clear selection, group selection | `Performance.cpp` selection helpers | Selection tracks process identity rather than sorted row position. |
| P08 | Watch up to 12 processes/groups; combined charts and new group members | `sample_watches`, `toggle_watch` | Watch cap, lifetime rules, per-group totals and series controls remain. |
| P09 | Process details with executable path, current measurements and history tabs | `draw_process_details`, `draw_process_history` | All existing data remains accessible through inspector/full detail. |
| P10 | Live thread table: TID, description, CPU, kernel/user time, cycles, priority and state | `draw_threads` | Unsupported readings remain unavailable; sort and virtualization survive. |
| P11 | Process-instance network view, endpoints and live-packet route | `NetworkActivity`, `ProcessNetworkScope`, `PacketTarget` | Reused PIDs cannot inherit another process instance's history or capture target. |
| P12 | Existing process/thread action menus, confirmations, elevation and result feedback | `ProcessActions.cpp`, `ExecutionActions.cpp`, action worker in `Performance.cpp` | Keep current implementations and permission/identity checks unchanged; no destructive test against unrelated processes. |
| P13 | Browser subprocess roles from bounded background discovery | `sample_browser_roles` | Preserve background execution and existing role labels; unknown roles remain unknown. |
| P14 | Presentation pause added by redesign | Presentation adapter | Pauses the displayed snapshot only; collection continues and paused state is unmistakable. |

## Network and packets

| ID | Baseline feature | Existing source | Preservation/acceptance criterion |
|---|---|---|---|
| N01 | TCP/UDP application aggregation, endpoints, protocol, receive/send and search | `NetworkActivity.cpp` | Same retained-event coverage and identity filtering; no claim of driver-owned traffic. |
| N02 | Application tree expansion, sortable rate table and timeline | `NetworkActivity.cpp` | Group and flow rows remain reachable; explicit units/interval and partial-data state persist. |
| N03 | Live process-scoped WFP capture with configurable duration and stop | `PacketInspector.cpp`, `WfpCapture.cpp` | Same broker and limits; visibility/identity restrictions remain enforced. |
| N04 | Packet time, protocol, direction, endpoints, indicated/captured bytes and payload preview | `PacketInspector.cpp::table` | Keep truncation/copy/drop evidence distinct from a full packet observation. |
| N05 | Follow newest payload, transport-control filtering, manual selection | `PacketInspector.cpp` | Following and held selection remain explicit and stable during new arrivals. |
| N06 | Payload text, raw bytes and live TCP/TLS tabs | `PacketInspector.cpp` | Byte bounds, selected-packet identity and authenticated-output requirements survive. |
| N07 | Classic PCAP/PCAPNG import, bounded preview, frame decode and packet export | `PacketFile.cpp`, `PacketDecode.cpp`, `PacketInspector.cpp` | Real files open without a live driver; malformed/limited imports explain their status. |
| N08 | Supplied TLS key log or embedded secrets; TLS 1.2/1.3 AES-GCM analysis | `TlsCrypto.cpp`, `TlsRecords.cpp`, `PacketTcp.cpp` | No decrypted output without authentication; unsupported protocols remain labeled. |
| N09 | Key-log guidance dialog and copyable browser commands | `PacketInspector.cpp` | Existing isolated profile guidance remains accessible; no automatic trust-policy changes. |

## Timeline, recordings and exports

| ID | Baseline feature | Existing source | Preservation/acceptance criterion |
|---|---|---|---|
| T01 | Native ETL and compressed `.titan` archive replay | `Session.cpp`, `StorageEngine/Archive.cpp` | Preserve offline use and schema support; report parse/error/completion honestly. |
| T02 | Overview timelines with recent-minute versus full range | `TraceOverview.cpp`, `Dashboard.cpp` | Retained limits and live/historical distinction remain. |
| T03 | Detailed trace docks: controls, timeline, event stream, selected event and health | `Dashboard.cpp` | Every original panel remains accessible and resizable. |
| T04 | Shared time axis, fit, zoom, range selection, cursor and hover inspection | `Dashboard.cpp::track`, execution plots | Synchronization remains; gaps/loss do not become interpolated certainty. |
| T05 | CPU/thread execution lanes, group-by-thread and ready/running evidence | `Dashboard.cpp::execution` | Preserve reconstructed-versus-observed interpretation and generation keys. |
| T06 | PID/event-name filters, enabled tracks and selected-range filtering | `View::filter`, trace controls | Filtering remains reversible and does not change collection semantics. |
| T07 | Freeze/resume view independently of stop/cancel capture/import | `View::frozen`, capture controls | Collection and presentation controls remain distinct. |
| T08 | Event detail, raw timestamps, stack evidence and find-current-PID route | `Dashboard.cpp` detail panels | Retain technical data and explain unmatched/ambiguous stacks. |
| T09 | Filtered event CSV export with safe text formatting | `Dashboard.cpp::write_csv` | Exports reflect the displayed supported filter scope; preserve escaping. |
| T10 | Collector-health view: clocks, event counts/loss/retention, service data | `Dashboard.cpp`, `MonitoringHealth` | Display only available counters and keep technical diagnostic details. |

## Driver workspace

| ID | Baseline feature | Existing source | Preservation/acceptance criterion |
|---|---|---|---|
| D01 | Live/recorded image inventory and running SCM-service fallback | `Dashboard.cpp::drivers`, `running_driver_services` | Inventory source and absent sample state remain explicit. |
| D02 | 15-column hideable/reorderable/sortable driver table with clipping | `Dashboard.cpp::drivers` | Preserve metrics/path/status and missing values; cache derived rows when inputs are unchanged. |
| D03 | Loaded-only/search, Ctrl-selection, comparison mode and up to 32 selected images | `Dashboard.cpp::drivers` | Stable path/image selection and eligible comparisons remain available. |
| D04 | Lightweight/Balanced/Deep/Custom profiling, collector toggles, stacks, pools, IRP, buffers/refresh | `driver_capture_controls` | Preserve supported controls and privileged start errors; changing UI does not broaden collection. |
| D05 | Local profiling start/stop, native ETL recording and boot ETL replay | `Dashboard.cpp` | Existing supported routes remain discoverable; boot capture is not invented. |
| D06 | Overview: sampled CPU, interval/time, history, image and coverage | `DriverProfileView.cpp::overview` | Sampling and denominator qualifications remain near values. |
| D07 | CPU: exclusive/inclusive samples, estimated time/distributions and processor breakdown | `DriverProfileView.cpp::cpu` | Preserve sample/estimate language and exclude unavailable conversions. |
| D08 | Memory: observed pool allocations, outstanding/peak, tags and event evidence | `DriverProfileView.cpp::memory` | Do not relabel observed pool totals as residency or complete ownership. |
| D09 | I/O: observed dispatch/call-return, major functions and timing | `DriverProfileView.cpp::io` | Preserve completion/status/throughput limitations. |
| D10 | Network and Storage context tabs | `network_context`, `storage_context` | Clearly identify these as system context, not per-driver accounting. |
| D11 | DPC/ISR routines, counts, elapsed distributions and processor observations | `interrupt_details` | Keep elapsed-versus-exclusive/queue-latency distinctions. |
| D12 | Sampled thread identities and limitations | Driver Threads tab | Retain TID reuse caveat and unsupported wait/lock ownership state. |
| D13 | Functions/hotspots, local symbol resolution and sortable site evidence | `DriverProfileView::functions`, symbol engine | Background resolution remains; matching local image requirements and failures are visible. |
| D14 | Call stacks, top-down/bottom-up and flame-graph representation | `DriverProfileView.cpp::stacks` | Preserve sampled/correlated interpretation and bounded display. |
| D15 | Driver timeline search, time/duration filters, pause, bookmarks and CSV | `DriverProfileView::timeline` | Preserve in-memory bookmark cap, selected image scope and export. |
| D16 | Driver information: path, PE metadata, version, architecture, trust/hash, imports/exports/PDB | `DriverIdentity.cpp`, `DriverProfileView::identity` | Retain async work and distinguish current local file from recorded/loaded image. |
| D17 | Anomaly evidence and eligible comparison deltas | `anomalies`, driver comparison | Do not turn limited heuristic findings into causal conclusions. |
| D18 | Hardware-source discovery and observed PMU samples | Driver Hardware tab | Discovery is not equivalent to supported live programming or accurate derived PMU ratios. |
| D19 | Devices/dependencies, SCM configuration and minifilter metadata where supported | Driver metadata/details | Keep supported service facts; unsupported device stack associations remain unavailable. |
| D20 | Existing driver-service stop eligibility, confirmation and elevation route | `DriverDetails.cpp` | Leave SCM/action implementation and checks unchanged. |

## External compatibility and validation

| ID | Baseline feature | Existing source | Preservation/acceptance criterion |
|---|---|---|---|
| X01 | Existing dashboard command-line entry/smoke routes | `wWinMain` | Keep documented `--activity`, `--drivers`, `--inspect-*`, replay, packet and validation switches working. |
| X02 | CLI capture/replay/filter, JSON/CSV/Perfetto and archives | `Tools/Capture.cpp` | Remain unchanged by presentation work; existing regression tests pass. |
| X03 | Linux archive/replay CLI and Debian package | `Platform/Linux`, release workflow | Keep Windows-only UI changes behind existing platform guard. |
| X04 | Instrumentation SDK and benchmark/workload tools | `SDK`, `Benchmarks` | Public headers and existing fixture behavior remain unchanged. |
| X05 | User-mode CMake tests, installer staging and complete package | CMake, `Build-Full.ps1`, NSIS | Build/test/stage succeeds; new UI files/resources included without dropping existing executables. |
| X06 | Driver/service contracts, security mechanisms and data semantics | `Shared`, `Driver`, `Collector`, `Service` | No redesign-driven change; source-diff review verifies scope. |
| X07 | Runtime, screenshots, DPI, keyboard and performance acceptance | Final validation artifacts | Mark passed only with direct evidence; document reproduction steps and genuine environmental blockers. |

## Required acceptance states

Test each major route with real available data or an explicit unavailable state. Include initialization, empty results, stopped capture, disconnected collector, permission failure, dropped/partial data, stale snapshots and paused presentation. Development fixtures may be used for deterministic tests but must not be inserted into production screens as live measurements.

The implemented-source inventory above is intentionally more detailed than the navigation. New shell categories may consolidate routes, but they must not remove them. Final validation should refer to these IDs, screenshots and command results rather than replacing the matrix with a blanket “all features preserved” claim.
