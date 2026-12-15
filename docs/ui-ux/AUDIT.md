# TITAN UI/UX repository audit

## Scope and evidence

This document records the pre-redesign source baseline at commit `4d34890f2b8c68ff3851244cca18bcf552c57c29` on branch `bk`, inspected on 2026-12-13. The repository has 140 tracked paths. Investigation covered every tracked subsystem and the application entry points, primary presentation implementations, interfaces, build definitions, tests, and existing product documentation.

This is a source audit. A feature being implemented in source is distinct from its successful execution on this host. Final runtime screenshots, benchmark results, and acceptance checks must be taken from the validation evidence accompanying the redesign. Unavailable privileged or data-dependent checks must remain marked unverified.

The immediately preceding network fix connected the already existing live ETW rate calculation to the process sampler. That fix is part of the baseline and must survive the redesign. The workspace also contains an unrelated pre-existing deletion of `refrence/PPLKiller`; this audit does not change it.

No applicable `AGENTS.md` was found in the repository investigation. No framework migration is necessary.

## Technology and deployment

| Area | Actual implementation | Consequence for the redesign |
|---|---|---|
| Desktop UI | Native C++23, Win32 window, Dear ImGui, ImPlot | Build reusable immediate-mode presentation components; retain the native executable. |
| Rendering | Direct3D 11, flip-discard swap chain, vsync; hardware device with WARP fallback | Preserve GPU fallback, resize handling, shutdown order, and device ownership. |
| Fonts | Segoe UI from the Windows Fonts directory, with built-in ImGui fallback | Native fonts need no new dependency; technical text needs a separate monospace role. |
| Build | CMake 3.25+, Visual Studio 2022/MSVC or MinGW/Ninja; C17 for driver code | Keep both supported user-mode build configurations. |
| UI dependencies | Hash-pinned ImGui and ImPlot archives in `Dashboard/CMakeLists.txt` | Work against the pinned APIs, not assumptions from another ImGui version. |
| Archive storage | SQLite loaded through the platform wrapper; static Zstandard 1.5.7 | Preserve `.titan` replay, retention, and schema compatibility. |
| Windows service | Native `TitanService`, SCM-managed, LocalSystem collector | Presentation must consume existing data and errors rather than grant new privileges. |
| Driver | Optional x64 WDK package, fixed buffered IOCTL structures | No IOCTL, ABI, security descriptor, callback, or packet-path change is needed for UI work. |
| Distribution | NSIS test-signed Windows installer, native Linux archive/replay CLI Debian package | Preserve installer contents, executable names, and Linux platform guards. |

Windows 10/11 x64 is the desktop deployment environment. Linux builds a headless archive/replay CLI, not an alternative graphical interface. The root CMake platform guard deliberately excludes Windows collectors, service, dashboard, and driver there.

## Repository map

| Paths | Responsibility |
|---|---|
| `Dashboard/Dashboard.cpp` | `wWinMain`, top-level navigation, session management, trace controls, driver inventory, driver selection, detailed trace docks, exports and smoke checks. |
| `Dashboard/Native.cpp`, `Native.hpp` | Win32/DX11 lifetime, native file dialogs and elevation bridge, theme, font setup, DPI handling, renderer loop and local settings location. |
| `Dashboard/Performance.cpp` | System counters, process list/tree, browser roles, sorting/selection, watched histories, process/thread inspection and existing action presentation. |
| `Dashboard/Session.cpp`, `Session.hpp` | Capture/import worker, immutable snapshot publication, retained event/transfer buffers, profiling/correlation integration. |
| `Dashboard/NetworkActivity.cpp` | Application/endpoint aggregation, per-process scope, receive/send rate table and graph. |
| `Dashboard/DriverDetails.cpp`, `DriverProfileView.cpp`, `DriverIdentity.cpp` | Driver inspection, metadata and trust queries, sampled execution, pool/IRP/interrupt views, timeline/bookmarks, symbols and comparisons. |
| `Dashboard/PacketInspector.cpp`, `Packet*.cpp`, `Tls*.cpp`, `WfpCapture.cpp` | Live process-scoped packet capture, file import, packet interpretation, bounded TCP reassembly and authenticated TLS analysis. |
| `Dashboard/ProcessIcons.cpp`, `ProcessActions.cpp`, `ExecutionActions.cpp`, `DriverProcess.cpp` | Cached process resources, existing action policies, and user-mode driver query/action adapters. |
| `Collector/ETW/*`, `Collector/Trace.hpp` | Trace control, record decoding, clock and source metadata, hardware-source discovery. |
| `Collector/LiveFeed.*`, `Service/LivePipe.*` | Bounded service-feed framing, server verification, local session ACL and delivery/drop counters. |
| `Service/Main.cpp`, `PacketBroker.*` | Service lifetime, capture/recording and privileged packet broker. |
| `CorrelationEngine/*`, `MetricsEngine/*` | Process/module lifetimes, scheduler reconstruction, driver metric aggregation and distribution summaries. |
| `Shared/TitanDriver.h`, `Shared/TitanPacket.h`, `Driver/*` | Fixed driver contracts and implementation. Out of redesign scope. |
| `StorageEngine/*`, `Tools/Capture.cpp`, `Platform/Linux/*`, `SDK/*` | Archives, capture/replay/export CLIs and instrumentation API. Preserve unchanged. |
| `Installer/*`, `Build-Full.ps1`, `.github/workflows/*` | Staging, signing, packaging, Windows/Linux build/test and release publication. |
| `Tests/*`, `Benchmarks/*` | Unit/integration fixtures, archive round-trip/crash checks, controlled workload and replay benchmark. |

## Rendering, state, and threading

The desktop enters at `wWinMain` in `Dashboard.cpp`. `run_native` creates the Win32 window, D3D device, ImGui and ImPlot contexts, and calls the dashboard frame function. Native maximize/minimize/close controls remain OS-managed. `Present(1, 0)` requests vsync. Rendering waits on messages while minimized and after an occluded present rather than drawing continuously at full rate.

`Dashboard` owns the current destination, active session, packet inspector, performance view and driver selection. Each `View` owns a `Session`, a shared immutable snapshot and UI-only filtering, range, cursor, selection and freeze state. `View::sync` rebuilds derived timeline indexes only when its shared snapshot changes. Freezing a trace view prevents presentation synchronization; it does not stop the collection worker. This distinction must remain explicit in the redesigned UI.

Each `Session` runs a cancellable `std::jthread`. It consumes either the service feed, a native ETL source or a normalized archive. The worker performs decoding/correlation and publishes `std::shared_ptr<const Snapshot>` atomically. Default publication spacing is 500 ms, configurable through the existing driver profiling UI. The UI never needs to mutate these objects.

`Performance::Impl` has an independent cancellable sampler, publishing its own immutable snapshots about once per second. It gathers system counters, process snapshots and watched/detail histories. Browser-role discovery, driver service enumeration, local image metadata, symbols, and packet decoding use existing asynchronous jobs where implemented. The action worker is independent of collection; its policy and privilege checks must remain untouched.

Important existing bounds:

- 16,384 retained detailed trace rows; long labels and retained stack frames are capped.
- At most 2,048 timeline buckets, merged as the trace span grows.
- 8,192 retained network points and 8,192 process-disk points, with recorded retention cutoffs.
- Approximately 61 one-second system/process history points.
- Up to 12 watched process/group series.
- 4,096 packet preview rows, 512-byte previews, bounded file scanning and TCP/TLS state.
- Driver history/distribution views use bounded recent windows; their interpretation depends on capture coverage.

Existing table virtualization uses `ImGuiListClipper` in the process, driver, event, thread, packet and several detail tables. Preserve it when adding richer row presentation.

## Data provenance and boundaries

| Measurement | Existing source | Required interpretation |
|---|---|---|
| System CPU and physical-disk throughput | Windows performance counters, with existing ETW disk fallback | Counter source and fallback source have different coverage; retain the source explanation. |
| Physical memory | Windows system memory API | Physical use is not per-driver resident memory or total committed memory. |
| System network throughput | Physical network interface octet counters | Adapter traffic is distinct from retained TCP/UDP event totals. |
| Process CPU/memory/threads/I/O | Existing query snapshots and Windows process-counter paths | Preserve identity/generation checks and distinguish all process I/O from physical disk transfers. |
| Process network | Live ETW TCP/UDP byte records, with existing driver-counter fallback | Observed delivered traffic over a bounded interval; loss/retention affects coverage. |
| Driver CPU and functions | Exclusive instruction-pointer samples and matched stacks | Sampled estimates, requiring interval and processor coverage; sample share is not exact CPU time. |
| Driver memory | Observed stack-attributed pool allocation/free records | Correlated observed ownership; not physical residency, locked bytes, or pre-capture allocations. |
| DPC/ISR | Available routine interval events and image attribution | Observed elapsed intervals can include preemption; not queue latency or exclusive CPU time. |
| Driver I/O | Available dispatch/call-return records | Correlated dispatch evidence; not full request completion, status, queue depth, or per-driver transfer throughput. |
| Driver Network/Storage tabs | System TCP/UDP and storage context | Context only. Never label these as driver-owned traffic. |
| Driver identity/signature | Matching local PE, SCM and Windows trust APIs | Current local file metadata differs from proof of loaded-image signing policy. |
| Health | Measured service CPU/memory, event delivery rates, queue and feed drops | Do not invent application/driver overhead when it is not measured. |
| Packet payload/TLS | Existing process-scoped WFP broker or local capture and supplied session secrets | Preserve truncation/drop flags, authenticated-record requirements and process visibility limits. |

Missing numeric values are represented in many views by `std::optional` or nonfinite floating-point values. These must stay visibly unavailable; no presentation adapter may turn them into zero. A valid sampled interval with no observed activity can legitimately show zero. A connection error, stale source, unsupported field or missing denominator cannot.

The existing service feed verifies the server PID against SCM, uses a local session-specific pipe, rejects remote clients, and supplies redacted/opaque address representations. Process/thread actions and driver service stop have existing confirmations, identity validation and Windows access requirements. Preserve their current implementations and call paths. This redesign does not modify or validate privileged backend behavior merely by restyling it.

## Existing user-facing surface

The major destinations are currently five horizontally arranged buttons: Performance, Process activity, Network activity, Trace, and Drivers. Additional workflows include process/thread detail, driver detail, packet inspection, multiple recording sessions, custom local profiling, capture controls, filtered CSV exports and native file dialogs. Full preservation criteria are in [FEATURE_MATRIX.md](FEATURE_MATRIX.md).

Driver inspection is substantially deeper than its initial inventory table. Existing tabs include Overview, CPU, Memory, I/O, Network, Storage, DPC and ISR, Threads, Functions, Call stacks, Timeline, Driver information, Anomalies, Hardware, and Devices and dependencies. Unsupported subsections intentionally explain their limits. The redesign must preserve the evidence-rich views rather than replace them with summary cards.

## UX and accessibility findings

| Finding | Evidence | Proposed presentation solution |
|---|---|---|
| Navigation competes with the content and becomes crowded | Five top buttons, product mark and theme switch share one horizontal line | Compact persistent sidebar and workspace header, with narrow-width collapse. |
| Styling is distributed and inconsistent | Native theme plus independent inline colors, font scales and padding in workspaces | Shared semantic tokens and reusable headings, toolbars, empty states, badges, metric summaries and table defaults. |
| Light theme is the baseline default | `set_theme(window, false)` and `dark_{}` | Default Obsidian dark appearance; persist explicit theme preference. |
| Large headings consume vertical space | Several workspaces use 1.65x font scaling | Compact hierarchy with clear screen title, subtitle/provenance and toolbar. |
| Process table lacks full column customization | Process flags omit hide/reorder, unlike the driver table | Add native table hide/reorder/multi-sort configuration while preserving stable row IDs and selection. |
| Process investigation navigates away from the list | Detail mode returns before the process table is rendered | Optional resizable inspector with full-detail access, preserving all existing actions and subviews. |
| Presentation pause is inconsistent | Trace freeze and driver-timeline pause exist; process table has no equivalent | Explicit view pause retaining the immutable snapshot while collection continues. |
| No unified command palette/global search | Current search boxes are local to each workspace | Keyboard-accessible command palette dispatching only real navigation and supported actions; local filters remain available. |
| Collector state is easy to miss | Health/errors live in particular capture/driver panels | Global measured connection/refresh/loss status and contextual actionable diagnostics. |
| Measurement classification is scattered | Some driver tabs explain estimates and limits in paragraphs | Reusable source/classification labels near values and charts, retaining detailed explanations. |
| Technical and prose text share one font | Only Segoe UI/default font configuration | Separate technical monospace role; numeric alignment and explicit units. |
| DPI updates are incomplete | `WM_DPICHANGED` applies window rectangle; font setup happens only at creation | Reapply semantic metrics/font scaling on DPI change; test rather than claim cross-monitor support from compilation. |
| Keyboard infrastructure exists but discovery is weak | ImGui keyboard navigation enabled, few global shortcuts | Visible focus treatment, command shortcuts, predictable Esc/back behavior and accessible labels/tooltips. |
| Settings persistence is partial | ImGui ini stored in `%LOCALAPPDATA%/TitanObservatory/dashboard.ini`; density/theme/workspace state is not unified | Reuse the native local settings location for presentation preferences, without persisting session secrets. |
| Broad screen-reader support is not demonstrated | Immediate-mode rendering lacks an audited UI Automation bridge | Document this limitation; do not claim screen-reader accessibility without dedicated work and testing. |

## Performance findings and proposed budgets

Existing strengths include bounded histories, snapshot exchange, worker-side aggregation, virtualized tables, driver metadata/symbol jobs, vsync, and minimized/occluded waits. These should be retained.

Source-level optimization candidates, not measured performance claims:

1. The driver inventory rebuilds, filters and sorts a temporary pointer vector every rendered frame. Cache derived rows using snapshot identity, service inventory revision, filter and sort configuration.
2. Process groups are cached per snapshot/filter/sort, but the flattened visible rows and per-frame UI formatting still repeat. Avoid expanding the work when adding inspector metadata.
3. Network aggregation refreshes per snapshot, but search/filter/sort rendering should be measured with dense retained flows.
4. `Session::snapshot` copies and sorts bounded detailed rows and copies driver reports on publication. This is worker work; do not move it to the UI thread or increase publication rates without measuring cost.
5. Local metadata, trust and symbol resolution may be slow. Preserve background execution and cancel/ignore results for obsolete selections.
6. Avoid per-frame disk writes for settings and per-frame font or style reconstruction. Apply preferences only when they change.
7. Timeline rendering and call-stack traversal need bounded displayed ranges. Preserve significant peaks and missing-data gaps when reducing samples.

Establish budgets from measurements of the same executable/toolchain, window size, capture mode, workload and host. A 60 FPS interaction target corresponds to a 16.7 ms frame budget where supported, but no achieved frame rate or CPU improvement is asserted here. Startup, steady idle, monitoring, minimized rendering, memory, scroll/frame responsiveness, dense datasets and a sustained run all need before/after evidence. Historical numbers in `PERFORMANCE.md` describe earlier offline workloads, not a fresh redesign baseline.

## Build, tests, and runtime validation plan

The existing local portable build is `build-full/cmake-portable-Release`. The primary agent built the network-fix baseline, ran all nine CTest checks successfully, and observed a dashboard startup smoke exit of zero before this redesign began. These are baseline observations, not proof of redesigned UI acceptance.

Reproduce the existing user-mode baseline:

```powershell
cmake --build build-full/cmake-portable-Release --parallel 4
ctest --test-dir build-full/cmake-portable-Release --output-on-failure
```

Alternative supported configuration:

```powershell
cmake -S . -B build-ui-vs -G "Visual Studio 17 2022" -A x64 -DTITAN_BUILD_DASHBOARD=ON -DBUILD_TESTING=ON
cmake --build build-ui-vs --config Release --parallel 4
ctest --test-dir build-ui-vs -C Release --output-on-failure
```

Automated coverage includes core statistics/correlation and live-feed framing/redaction, driver profiler, symbols, protocol ABI, real 19-record ETL replay, archive round-trip/crash recovery, process network-rate edge cases, process-action fixtures and native TLS vectors. `TitanWfpLiveSmoke` is an explicit live fixture, not an ordinary automatic CI test. Existing smoke options cover performance, process details/transfers, driver details, packet import/decryption, and live packet payloads.

Screenshots must be actual runtime images, with their executable, viewport, DPI, theme, capture state and evidence timestamp recorded. Capture baseline and after images for overview, process table, process detail, network, trace overview, detailed trace, driver inventory, driver detail and packet inspection. Include unavailable-data states where the host cannot supply a source. Avoid recording unrelated desktop content.

The current host has an installed running TITAN service and an existing dashboard. The service feed is deliberately a single-client local pipe; a second dashboard may fail to connect while the first holds it. Do not silently stop the user's dashboard, restart collectors, change signing policy or reinstall a driver merely to obtain a screenshot. Offline fixture replay and isolated smoke windows can verify UI behavior; live acceptance must distinguish this connection limitation.

The full release workflow builds/tests Windows and Linux, creates the Windows test-signed package, uploads artifacts, then publishes through `gh release create --repo`. The prior release-publishing failure has already been corrected at the baseline. A graphical UI change must not alter driver signing or installer trust policy.

## Documentation discrepancies and remaining constraints

- Some existing capability/security/limitations documents describe older telemetry-only contracts and release gates, whereas current source includes newer query/control endpoints and later UI capabilities. Treat source interfaces as the preservation baseline; do not copy older claims into new product text.
- Existing `TEST_REPORT.md` contains successful earlier live runs and also historical open CI gates. Neither is sufficient evidence that the present UI redesign has passed those gates.
- Per-driver resident memory, complete device stacks, per-driver network/storage throughput, lock ownership, exact sampled CPU timing and broad PMU ratios are not supported merely because a suitable tab exists.
- A dark palette and keyboard navigation alone do not prove contrast, high-DPI, screen-reader or reduced-motion acceptance. Record each validation result separately.
- Performance targets need observed measurements; avoid deriving product claims from a successful compile or short smoke run.

## Redesign architecture decision

Retain the native stack and immutable data model. Build a centralized Obsidian presentation layer with semantic color/spacing/typography/density roles, a unified application shell and shared status/toolbar/inspector components. Reorganize existing workspaces without removing deep investigations. Add only navigation destinations backed by real functionality. Keep collection, driver contracts, action policies and public tools unchanged. Record actual acceptance results in the final validation report rather than changing baseline findings into unverified success claims.
