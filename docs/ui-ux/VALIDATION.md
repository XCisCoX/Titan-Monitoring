# UI/UX validation report

## Electric-blue identity and process icons — 2026-12-15

The user's supplied Titan artwork replaces the earlier graphite/mint direction: midnight navy, an angular cyan/blue emblem, uppercase wordmark, blue selected navigation, luminous panel edges, cyan/violet/lime/amber resource histories and a chart beside process/collector context on wide windows.

- Release dashboard built in `build-dashboard/bin/TitanDashboard.exe`. The user's existing window was left running.
- **10/10 CTests passed** in `build-dashboard`, including the new `process-icons` regression.
- The icon regression uses a real WARP D3D11 device and verifies executable icon textures for DOS, NT device, DOS namespace and SystemRoot paths. It also checks rejected remote/invalid paths and the Windows stock application fallback.
- `ProcessIcons.cpp` passed a separate `-Wall -Wextra -Werror -fsyntax-only` compilation.
- Runtime review confirmed actual PowerShell, Explorer, Defender, Edge, VMware and Titan icons. Unsupported or iconless images use the Windows application icon; expanded process children retain icons.
- Current README screenshots are copied without visual edits to `Documentation/Images/titan-overview.png` and `titan-processes.png`. The supplied banner is preserved byte-for-byte in `titan-monitor-banner.png`.
- Dark captures cover Overview, Processes, Network, Timeline and Drivers. Isolated dark Compact, light Comfortable and dark Expert appearance profiles passed with clean shutdowns (`evidence/electric-profiles`).
- The chart initially spans the history actually retained and expands up to a minute; watched comparisons preserve the common fixed window. The CPU overview's violet series is explicitly physical-memory usage in percent.
- This presentation pass does not certify high-DPI monitors, screen-reader support or live collector accuracy. Prior keyboard automation could not acquire foreground ownership and remains unverified.

The earlier pass below is retained as historical evidence.

## Instrument identity pass — 2026-12-15

Built `build-full/cmake-portable-Release/bin/TitanDashboard.exe` with the revised graphite/mint and sage/ivory themes, dedicated semibold display font, geometric masthead, larger workspace titles, quieter plots, responsive consumer ranking, and spacious disconnected states. The existing user dashboard window was left running; its executable was not replaced.

- Dashboard Release build passed. Existing repository CTests: **9/9 passed**.
- Actual runtime captures: six dark workspaces at 1440×900, Overview and Network in light appearance at 1280×800, and collapsed Processes at 1024×720. Files use the `instrument` suffix under `screenshots/after`.
- Reviewed Overview, Processes, Network, collapsed navigation, and light Comfortable settings for hierarchy, readable controls and layout. Metric cards have enough room for their readings and do not scroll internally. Small overview windows retain normal page scrolling.
- Isolated appearance profiles passed with clean shutdowns: dark Compact, light Comfortable, dark Expert. Evidence: `evidence/instrument-profiles/interaction-report.json`, including the final binary SHA256.
- Keyboard interaction automation stopped at the harness foreground guard: Windows did not give the test process keyboard focus. No shortcut assertions passed in that run; this is **unverified**, not a keyboard pass. The original failure record is in `evidence/instrument-keyboard/interaction-report.json`.
- Captures show real available local counters and explicit unavailable/collector-disconnected states. This pass did not validate live collector delivery, privileged operations, high-DPI monitors or screen-reader support.

The earlier results below describe the preceding presentation pass.

Status: the shell, overview, process, network, timeline, driver, diagnostics and settings screens have been reviewed on this workstation at 1280×800 in dark and selected light-theme states, with 1440×900 and 1024×720 spot checks. A branded identity pass and a live network reconciliation check were added in the same round. Keyboard-only operation, monitor DPI scaling and assistive-technology exposure remain unverified. A passing build alone does not satisfy this report.

## Evidence rules

- Screenshots must come from the actual running native application and identify executable revision, window size, DPI, theme, density and data source.
- Synthetic/unit-test data stays in tests and must never be shown as live production telemetry.
- A collector connection failure is an error-state test, not a successful live telemetry test.
- Use `Unavailable`, an explicit gap or a measured-state explanation for unsupported data. Zero is valid only when a supported measurement interval establishes zero activity.
- A timing/sample-derived quantity must retain its sampled or estimated description. No causal claim follows solely from coincident timeline events.
- Keep the user's existing installed dashboard and privileged services running unless a separately authorized step requires otherwise.

## Presentation pass: what was executed

Commands run from the repository root on the capture workstation (Windows 11, 96 DPI, MinGW/Ninja portable build):

```powershell
cmake --build build-full/cmake-portable-Release --target TitanDashboard --parallel 4
ctest --test-dir build-full/cmake-portable-Release --output-on-failure
docs\ui-ux\scripts\Capture-Ui.ps1 -Executable .\build-full\cmake-portable-Release\bin\TitanDashboard.exe -Phase after -Width 1280 -Height 800
```

| Check | Result | What it establishes |
| --- | --- | --- |
| Dashboard build | Passed, no compiler diagnostics | The presentation sources compile with the pinned ImGui/ImPlot revisions. |
| `Theme.cpp` strict compile (`-Wall -Wextra -Werror`) | Passed | The shared component translation unit is warning-free on its own. |
| Repository CTests | 9 of 9 passed | Core decode/correlation, profiler, symbols, driver ABI, ETL replay, archive, process network, process actions and native TLS are unaffected. |
| Screenshot set | 9 dark screens + 4 light screens at 1280×800; collapsed navigation, comfortable and expert density variants | Shell, page hierarchy, empty states, tables, charts and both themes render in the real application. |
| Responsive spot checks | 1440×900 and 1024×720 reviewed (not committed) | Cards, tables and page headings adapt without clipped controls. At 1280×800 the Overview consumer list ends just below the fold and scrolls by a few pixels; the Timeline page was sized so its four rows fit at that height. |
| Density and collapse | Comfortable, Compact and Expert profiles; collapsed navigation | `overview-comfortable-1280x800.png`, `overview-expert-1280x800.png`, `processes-collapsed-1280x800.png` show the same components at each density and the icon-only navigation strip. |
| Data honesty | Every captured screen reports `No collector connected`, `Disk Unavailable` or an equivalent explicit state | Unavailable readings are not replaced by zeros; the capture profile never subscribed to the service. |
| Brand identity | Logo resource decoded, window icon embedded, dark and light captures | The header, overview header, command palette, empty panels and status strip draw the same mark; the executable icon is the bundled 32 px variant. |
| Live traffic reconciliation | Controlled 400 MB loopback transfers during a live capture | Per-process transport rates and physical-adapter totals are shown side by side with the loopback share and an explanatory badge; no value is clamped. |

### Live traffic check (controlled workload)

A live Balanced capture was started against the installed `TitanService`, then two 400 MB transfers were served over `127.0.0.1` and downloaded. The resulting Network workspace (`screenshots/after/network-live-1280x800.png`) shows:

- `Received 74.25 MiB/s` / `Sent 74.00 MiB/s` observed transport events over the 5 s window.
- `Physical adapters 0.00 / 0.00 Mbps ≈ 0.00 / 0.00 MiB/s`.
- `Higher than adapters` with "Loopback or tunnelled transfers are visible to transport events only."
- `Loopback share 74.25 MiB/s / 74.00 MiB/s observed`.
- `pwsh.exe` (the downloading client) at 74.25 MiB/s receive and `python.exe` (the serving process) at 74.00 MiB/s send, both resolved by PID even though python started before the capture.

This reproduces exactly the "process faster than the adapter" case and demonstrates that it is a source difference, not a scaling error: a loopback transfer never reaches a physical interface counter. The same run also reported `Lost 4868 ETW events`, which the page labels as loss so the rates are understood as delivered-event lower bounds.

### Comparison chart check

Two live Overview runs exercised the watched-process chart on the network metric (`--metric 3 --watch-pid <pid>`):

- **Internet transfer** (`overview-network-internet-1440x900.png`): an 80 MB download through the physical adapter. The amber adapter series and the cyan watched process series both use the five-second mean and track each other, with the adapter slightly above the process (other traffic plus protocol overhead). Before this change the same data appeared as one-second spikes against a flat five-second line.
- **Loopback transfer** (`overview-network-loopback-1440x900.png`): the watched process exceeds the adapter total because the traffic never reaches a physical interface; the chart labels this case and explains it instead of showing an unexplained inversion.

The live images are captured outside the standard harness because they need the installed service and a controlled workload. They are not listed in `capture-1280x800.json`; the harness manifest covers the reproducible offline set only. `network-live-1280x800.png` is the matching Network-workspace capture from the same procedure.

Each capture uses a fresh isolated `%LOCALAPPDATA%` profile containing only `dark`, `density`, `collapsed`, `inspector` and `page`; the user's own preferences and the single-client service pipe are not touched. The per-screen records, timings and file names are written to `screenshots/after/capture-1280x800.json` and `capture-1280x800-light.json`; the manifest names the executable, revision (`HEAD+working-tree`), window size, theme, density and data mode.

Variants are reproducible with the same script, for example:

```powershell
.\docs\ui-ux\scripts\Capture-Ui.ps1 -Executable .\build-full\cmake-portable-Release\bin\TitanDashboard.exe -Phase after -Screens overview -Density comfortable -Suffix comfortable
.\docs\ui-ux\scripts\Capture-Ui.ps1 -Executable .\build-full\cmake-portable-Release\bin\TitanDashboard.exe -Phase after -Screens processes -Collapsed -Suffix collapsed
.\docs\ui-ux\scripts\Capture-Ui.ps1 -Executable .\build-full\cmake-portable-Release\bin\TitanDashboard.exe -Phase after -Theme light -Screens overview
```

### Defects found and corrected during this pass

- The em dash used for unavailable readings rendered as a replacement glyph because the font atlas only covered Latin-1. `Native.cpp` now builds explicit glyph ranges; the driver overview cards and other unavailable-value cells show `—`. The approximation sign used by the adapter reconciliation was added to the same set.
- The main workspace child acquired a two-pixel scroll range on pages that fit exactly, which drew a full-height scrollbar that scrolled almost nothing. The body now reserves the rounding margin, and the overview chart takes the remaining space instead of a fixed fraction.
- Page titles were drawn after their toolbars on Network and Timeline; capture and record actions now follow the page identity, with the primary action on the heading line.
- Numeric cells in the overview consumer table were left-aligned while the process table right-aligns; both use the single right-aligned numeric helper.
- Transport rows for processes that started before the capture were labeled "Application unavailable"; the Network workspace now resolves those names from the live process snapshot and only falls back to the PID when the process is gone.
- A process could show a higher network rate than the physical adapters with no explanation. The workspace now reports both totals, the loopback share and the reason (see the live traffic check above).
- The overview comparison charts plotted one-second adapter counters against the five-second watched average. The same traffic therefore appeared as spikes against a flat line, which reads as unreliable data. When a comparison is visible the system series now uses the same five-second mean, the caption names each population, and a watched series above the adapter total is labeled (see `screenshots/after/overview-network-internet-1440x900.png` and `overview-network-loopback-1440x900.png`).

### Still unverified

- Keyboard-only operation and visible focus order were not exercised on an interactive desktop; the existing `Smoke-UiInteractions.ps1` foreground check remains the blocker.
- Runtime DPI changes (125 %, 150 %, 200 %) and cross-monitor transitions were not measured; only 96 DPI was captured.
- Screen-reader or UI Automation exposure is not demonstrated.
- Live collector and loss states were produced for the controlled traffic check; stale-snapshot and access-denied states were not produced, and a second dashboard would contend for the single-client pipe.
- No frame-time, CPU or memory comparison is claimed for this pass.

## Automated coverage available before redesign

| Check | Existing mechanism | What it establishes |
| --- | --- | --- |
| Core behavior | `core` CTest | Decode/correlation/encoding and core invariants; not complete UI coverage. |
| Driver profile semantics | `driver-profiler` CTest | Attribution/profile aggregation invariants. |
| Symbols | `symbols` CTest | Symbol helper behavior. |
| Driver ABI | `driver-protocol` CTest, `--abi` | ABI/layout contracts; not live driver installation or runtime validity. |
| Offline replay | `etl-replay` CTest | Known fixture counts and clock behavior. |
| Archive storage | `archive-roundtrip` CTest | Archive export/replay and crash recovery cases. |
| Process network | `process-network` CTest | Rate windows, PID reuse, idle intervals and unavailable-source fallback. |
| Process actions | `process-action` CTest | Existing action behavior; environment may skip unavailable driver/admin fixtures. Preserve its checks and boundaries. |
| Native TLS | `native-tls` CTest | Authenticated record/decryption checks. |
| UI startup | Dashboard `--smoke-ms` | Native initialization/render/shutdown; not live telemetry correctness. |
| UI populated-state checks | `--check-performance`, `--check-watched`, `--check-transfers`, process/driver detail flags | Specific data-dependent readiness only when the corresponding workload and collection path are available. |
| WFP live fixture | `TitanWfpLiveSmoke` | Controlled TCP/UDP capture and stale identity rejection; requires actual service/driver conditions. |

Inherited session evidence: the primary agent reported nine local CTests and an activity startup smoke passing at network-fix commit `4d34890`. The current pass reran the full CTest suite (9/9 passed) and the dashboard target build; a `--smoke-ms 4000` run exited with code 0. Those checks establish that the build and non-UI tests still pass, not that every redesigned screen is correct. Screen correctness is argued separately from the captured images and the limitations listed below.

## Acceptance matrix

| Area | Required exercise | Status |
| --- | --- | --- |
| Shell/navigation | All existing destinations, collapse/expand, native window controls, responsive width | **Verified** at 1280×800 in both themes for all destinations; collapsed strip captured; 1024×720 and 1440×900 spot-checked. Native window controls are OS-managed and unchanged. |
| Global search/commands | Keyboard activation, navigation to supported destination, focus return, Escape | Not exercised: no input injection is available on this desktop. Source routes are unchanged. |
| Overview | Real CPU/memory/disk/network history, direct drilldown, source/units/unavailable descriptions | **Verified** for cards, sparklines, chart, consumer ranking and provenance, and with a live watched-process comparison on the network metric: both series use the five-second window, the population is named, and the over-adapter case is labeled. Disk reports `Unavailable` when no source is connected. |
| Processes | Tree/flat/group behavior, stable PID-generation identity, selection, multi-selection, filtering/sorting, column persistence, harmless copy/export | **Verified** for rendering, grouping, selection visuals, sort indicator and computed rates. Column hide/reorder, copy and export were not executed. |
| Process inspection | Metadata, threads, history, network drilldown, existing contextual actions and confirmations | **Verified** for identity, metrics, history tab and thread table. Contextual actions and confirmations were not executed. |
| Drivers | Existing table, lifecycle, sampled CPU, DPC/ISR, pools/IRP/PMCs when supported, inspector tabs and limitations | **Verified** for the service inventory and inspector overview without ETW samples; sampled values are correctly `Unavailable`. Deep tabs and stop-access flow were not executed. |
| Network | Application/flow aggregation, receive/send labels/units, selected-process identity, packet capture entry | **Verified** with a live capture: application aggregation, resolved PIDs/names, receive/send labels, adapter comparison, loopback share and the higher-than-adapters explanation. Packet capture entry was not exercised. |
| Packets | File import, live preview, TCP analysis, decode/key log, export, cancel/stop, malformed input | Not exercised. |
| Timeline | Shared x-axis, zoom/pan, cursor/range, filters, execution tracks, retained gaps and CSV export | **Verified** with the repository ETL sample: tab, aligned event-density charts, counts and capture badges. Cursor/range interaction and export were not executed. |
| Data states | Initializing, unavailable driver, busy/disconnected pipe, access denied, partial collection, loss, stopped capture, stale view, empty filters | **Partial**: unavailable, empty and historical states verified. Live, partial-loss, stale and access-denied states were not produced. |
| Presentation pause | Freeze visible model while collection continues; resume to latest snapshot without stale pointer access | Not exercised. |
| Keyboard | Navigation, visible focus, tabs, search shortcut, command palette, list selection, context menus, modal Escape | **Blocked/unverified**; see the independent keyboard attempt below. |
| Accessibility | Contrast, readable default text, non-color state labels, tooltips, keyboard equivalents | **Partial**: token contrast was computed previously; status labels are textual, not color-only, and shortcut chips are visible. Runtime focus and assistive-technology exposure are unverified. |
| DPI/layout | At least 100%, 150%, 200%; multiple window sizes; cross-monitor transition if available | **Partial**: 96 DPI only. 1024×720, 1280×800 and 1440×900 window sizes were reviewed. |
| Persistence | Theme, density, navigation and table preferences round trip without breaking existing layouts | **Partial**: the capture profiles load theme, density, collapsed navigation and page correctly. Editing preferences through the UI and table-layout round trip were not exercised. |
| Performance | Paired startup/CPU/memory/frame/scroll metrics and long-run memory checks | Not measured in this pass; see PERFORMANCE.md. |
| Feature preservation | Cross-check every row of FEATURE_MATRIX.md, supported path, retained action and privilege checks | **Partial**: rendered screens retain their controls and deep investigations remain reachable; not every matrix row was executed. |

## Build and reproduction

Use the existing native Release build with the current cached toolchain:

```powershell
cmake --build build-full/cmake-portable-Release --parallel 4
ctest --test-dir build-full/cmake-portable-Release --output-on-failure
```

On a supported MSVC machine, use the repository's existing Visual Studio/WDK build procedure. GitHub's Windows user-mode workflow configures Visual Studio 2022 x64 with dashboard and tests enabled; the full release workflow also builds/test-signs packages. Preserve Linux archive/CLI checks.

Useful existing runtime invocations (choose a distinct test process, and do not assume live-pipe availability):

```powershell
TitanDashboard.exe --activity --smoke-ms 3000
TitanDashboard.exe --open Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl --smoke-ms 3000
TitanDashboard.exe --network-activity --live --smoke-ms 15000
TitanDashboard.exe --drivers --live --smoke-ms 15000
TitanDashboard.exe --live --metric 3 --watch-pid <pid> --smoke-ms 15000
```

`--metric N` selects the Overview metric (0 CPU, 1 memory, 2 disk, 3 network) for automated captures; `--watch-pid` adds a watched series. Both are capture hooks, not new privileges.

The last two are live-path attempts and are not passed merely because their process exits zero. Inspect actual connection state and the relevant readiness checks. For screenshots, use `scripts/Capture-Ui.ps1`; it launches one test instance per screen, activates only that window, captures it, and closes only that process.

`Capture-Ui.ps1` writes an isolated profile per screen so the saved page selects the workspace deterministically and the user's preferences are never read or modified. It accepts `-Theme dark|light`, `-Density comfortable|compact|expert`, `-Collapsed` and `-Suffix <name>`; manifests are separate per theme (`capture-<width>x<height>.json`, `capture-<width>x<height>-light.json`). The window lookup filters on the application window class, so a tooltip or helper window cannot be captured by mistake.

## Environmental constraints and remaining debt

- The active session is not elevated. This limits installing/reloading drivers, stopping privileged services and enabling some ETW sources.
- The installed dashboard may already occupy the single supported live-pipe connection. Multiple concurrent test dashboards cannot all be treated as connected collectors.
- Native UI automation and assistive-technology exposure are not covered by the existing CTest suite. Keyboard and accessibility runtime results must be recorded explicitly.
- Multi-monitor DPI, a 15-minute memory trend and sustained large-data interactions require actual runtime evidence. Keep these unverified if the environment cannot exercise them.
- Capture actual failures and technical error details. Do not silently downgrade an environmental blocker to a passing criterion.
- PrintWindow can return stale or unrelated pixels when a window is occluded. The harness brings its own window to the foreground before capture; a capture that does not show the expected workspace must be discarded and repeated rather than accepted.

## Independent keyboard attempt

`scripts/Smoke-UiInteractions.ps1` was attempted against the integrated redesign binary with a separate child-only `LOCALAPPDATA` profile. The harness verifies that its own process owns the foreground before injecting each chord, releases its own keys and closes only its own test instance. The environment denied foreground activation during startup, so the harness stopped before any key injection. Keyboard navigation is therefore **blocked/unverified**, not passed. The owned test process closed with exit code zero; that only validates its shutdown. Root/source review confirmed shortcut routes and focus labels, but source inspection does not replace keyboard runtime evidence.

Reproduce on an interactive Windows desktop:

```powershell
.\docs\ui-ux\scripts\Smoke-UiInteractions.ps1 -Executable .\build-full\cmake-portable-Release\bin\TitanDashboard.exe
```

Do not bypass the foreground check or send global input to an unrelated application. The optional `-ProfilesOnly` mode captures real light/dark and density settings from isolated profiles without input injection; those images establish preference loading and appearance, not successful keyboard operation or checkbox interaction.
