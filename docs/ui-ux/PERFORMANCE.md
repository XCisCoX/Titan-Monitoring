# UI performance investigation

Status: repository inspection and initial short baseline runs complete; redesigned runtime comparison pending. No improvement claim is made by this document until paired measurements are recorded below.

## Measurement boundaries

TITAN has independent collection, model publication and presentation schedules. A frame-rate change must not change ETW providers, sampling frequency, driver IOCTLs, collector privileges, retained-event semantics or recording output. CPU, memory and elapsed-time measurements must identify which executable and which workload were measured.

The installed dashboard may already own the service's single live-pipe connection. Leave that instance running. Use an isolated baseline executable and offline fixtures for paired UI measurements; live measurements require a deliberately available pipe and must be marked unverified when unavailable.

## Existing implementation

| Area | Inspected behavior | Implication |
| --- | --- | --- |
| Native rendering | Direct3D 11 flip-discard swap chain; hardware with WARP fallback; `Present(1, 0)` | VSync limits visible presentation; actual frame construction time has no current export. |
| Minimized window | `WM_SIZE` sets a flag; render loop waits for messages in 50 ms slices | No minimized rendering; collection workers continue. |
| Occluded window | Occlusion is noticed after constructing and submitting a full frame; loop then waits 50 ms | Fully covered windows still rebuild and submit UI at about 20 Hz. |
| Inactive window | No distinct presentation schedule | Unfocused but visible UI constructs frames at display refresh. |
| DPI changes | Window bounds react to `WM_DPICHANGED`; font/style scale initialized at startup | Moving between DPI scales can leave font and component geometry mismatched. |
| Process sampling | Worker thread with approximately one-second schedule and atomic immutable snapshot publication | Collection and presentation are separated. Preserve that separation. |
| Process history | At most 61 history points and 12 watched targets | Bounded local chart work. |
| Session publication | Worker publishes at default 500 ms interval; retained rows copied and time-sorted | Bounded work but data-rate-sensitive copying and sorting; avoid changing collection semantics for a UI task. |
| Trace retention | 16,384 displayed rows; names clipped at 768 bytes and stacks at 256 frames | Event table virtualization is necessary even though storage is bounded. |
| Timeline buckets | Up to 2,048 buckets before hierarchical merge | Bucket counts remain additive; this is count aggregation rather than peak-preserving time-series downsampling. |
| Network/process-disk records | At most 8,192 records per retained stream, approximately 60 seconds | Rates must use the actual retained interval and report loss/partial coverage. |
| Process table | `ImGuiListClipper`; sort/filter/group model rebuilt only for new snapshot or interaction; IDs include PID + creation time | Existing strengths to preserve; identity must not be reduced to row number. |
| Process row list | Flattened grouping/visible row vectors reconstructed every render | Additional caching can avoid repeated O(process count) work between snapshots, provided expansion invalidates correctly. |
| Driver table | Clipped rendering, but all candidate pointer rows filtered/sorted every frame | Cache ordering by immutable inventory/snapshot plus filter/sort changes. |
| Thread table | Clipped rendering, but pointer vector sorted every frame | Cache on thread snapshot, sort settings and selected process identity. |
| Network table | Snapshot-level aggregation cached; per-frame sort/lowercase/filter; limits of 256 applications and 64 expanded flows | Dense traffic remains CPU-intensive and silently capped. Any virtualization must preserve expansion and identity. |
| Timeline maps | `View::sync()` rebuilds execution maps on new snapshots, including inactive sessions | Consider lazy presentation indexes for the visible investigation rather than changing the collector. |
| Icons, signatures, symbols | Worker/future based in relevant views | Preserve background work; avoid synchronous signature or symbol queries during row rendering. |
| Packet inspector | Capture/import/decode use cancellable workers; packet rows clipped | Preserve cancellation and retention limits. |

Source inspection: `Dashboard/Native.cpp`, `Performance.cpp`, `Session.cpp`, `Session.hpp`, `Dashboard.cpp`, `NetworkActivity.cpp`, `ProcessIcons.cpp`, `DriverDetails.cpp`, `DriverProfileView.cpp`, and `PacketInspector.cpp`.

## Paired benchmark protocol

1. Copy the pre-redesign Release dashboard and required runtime files to an isolated build-output directory before rebuilding. Record the full git SHA, compiler, optimization configuration and binary SHA-256.
2. Record Windows build, CPU/logical processor count, GPU/renderer, monitor refresh, DPI, window client size, theme and density. Use the same values for both executables.
3. Use a fixed supported offline replay input for the investigation workload and a no-input/no-collector run for idle UI work. Do not compare a disconnected baseline with a connected redesigned session.
4. Warm up for 10 seconds, then sample at one-second intervals for at least 30 seconds. Repeat each case three times in alternating order. Long-run memory checks require at least 15 minutes under the same retained-event workload.
5. Read each process's cumulative `TotalProcessorTime`, `WorkingSet64`, `PrivateMemorySize64`, handle count and thread count. Compute normalized CPU as `100 * delta_cpu_seconds / (wall_seconds * logical_processor_count)`. Retain raw samples, not only summaries.
6. Measure startup from process creation to the first visible main window separately from first meaningful telemetry. A missing driver or unavailable collector must not count as a successful telemetry-ready event.
7. Measure frame construction/submission duration and frame spacing separately. VSync wait is part of frame spacing, not CPU construction time. Report sample count and p50/p95/p99; do not infer 60 FPS from startup success.
8. Run active, unfocused-visible, fully occluded and minimized cases. Confirm session/model publication continues during presentation throttling and that restoring the window renders fresh data.
9. Exercise scrolling/filtering/sorting on the same recorded dataset. Record the number of retained rows, visible rows, chart points and expanded entities.
10. Preserve raw CSV/JSON evidence under `docs/ui-ux/evidence/`; record any environmental interference. Never label an uncontrolled exploratory reading as a paired performance comparison.

## Results

Initial short runs used the isolated baseline copy of `4d34890`, SHA-256 `11CD8EA768BF2F788EBA370935924A898F52A6FB4203C6795B0DCDB7051835D0`, Windows 10 build 19045, two logical processors, a 1280 × 720 outer window and 96 DPI. Each requested 12-second smoke run used a two-second warmup and retained nine one-second samples. Overview used local counters with no service feed; trace used the repository's 19-event ETL fixture. These small, short workloads do not establish large-data or live-monitoring performance.

| Baseline case | Launch to native window | Mean working set | Mean private bytes | Exit |
| --- | ---: | ---: | ---: | ---: |
| Overview, hidden | 73.3 ms | 33.17 MiB | 13.75 MiB | 0 |
| Trace fixture, hidden | 85.1 ms | 33.09 MiB | 14.69 MiB | 0 |
| Overview, visible | 60.2 ms | 32.96 MiB | 14.11 MiB | 0 |

Post-warmup CPU deltas were zero at process-timer resolution in these runs, including verification against direct Win32 `GetProcessTimes`. This is a measurement limitation for the short workload; it is not evidence that monitoring or rendering has no CPU cost. Visibility is recorded separately from foreground activation and occlusion, so the visible run is not described as an active-interaction benchmark. Raw samples are in `evidence/baseline-*.json` and the repeatable harness is `scripts/Measure-Ui.ps1`.

| Metric | Baseline | Redesigned | Validation |
| --- | --- | --- | --- |
| Launch to visible window | Pending | Pending | Unverified |
| Idle normalized CPU | Pending | Pending | Unverified |
| Offline investigation normalized CPU | Pending | Pending | Unverified |
| Active live monitoring normalized CPU | Pending | Pending | Unverified; collector pipe may be occupied |
| Working set / private bytes | Pending | Pending | Unverified |
| Frame construction p50/p95/p99 | No instrumentation yet | Pending | Unverified |
| Scrolling/filtering response | Pending | Pending | Unverified |
| Minimized / occluded CPU | Pending | Pending | Unverified |
| Fifteen-minute memory trend | Pending | Pending | Unverified |

Final budgets will be established from the paired baseline. The interaction objective is a 16.7 ms frame budget at 60 Hz where supported; this is a target, not a measured result.

## Safe presentation changes proposed

- Skip frame construction while DXGI confirms full occlusion, using presentation-test calls until visibility returns.
- Use a lower presentation rate when inactive, with input messages waking the loop promptly. Keep collection workers independent.
- Apply DPI changes to typography and component geometry from semantic base tokens rather than repeatedly multiplying an already-scaled style.
- Cache immutable view ordering and filtering until input data or filter/sort/expansion settings change.
- Retain clipping, fixed retention limits, cancellable tasks and missing-sample gaps.
- Add explicitly requested diagnostic frame metrics rather than continuously logging every frame in production.

These are source-inspection hypotheses. Any claimed benefit requires measurements after implementation.

## Native presentation implementation

`Native.cpp` now uses semantic theme tokens, DPI-aware Segoe UI and Consolas fonts, and presentation scheduling that does not alter collector workers. Hidden windows render one initialization frame and then wait for messages. Minimized windows wait without constructing UI. Occluded swap chains are checked with `DXGI_PRESENT_TEST` before constructing further frames. Inactive windows have a 66 ms presentation cadence, interrupted promptly by keyboard/mouse/activation input. Active windows remain synchronized through `Present(1, 0)`.

The optional `--ui-metrics <path>` integration emits a JSON report containing startup-to-first-render time, total rendered-frame count, state counters and up to 4,096 retained frame-build/spacing samples with p50/p95/p99. Build timing is wall-clock UI construction/submission time **before** `Present`; it excludes VSync waiting and must not be described as CPU time. The read-only status accessor reports the latest measured frame rather than fabricated frame-rate targets. No report is written unless requested.

Native source was independently compiled against the cached MinGW/ImGui/ImPlot headers after this change. Full integrated application runtime validation remains pending.
