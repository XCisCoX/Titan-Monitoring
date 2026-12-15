# Titan design system

Status: semantic theme and shared helper implementation completed; workspace integration and runtime validation are tracked separately in the validation report. Specifications below are not claims that every product-level criterion has passed.

## Product and implementation principles

TITAN is a native engineering workstation. Its principal task is to help a user move from a resource symptom to an entity, an interval, the supporting observations, and an exportable explanation. The interface must distinguish what was observed from what can be inferred.

The implementation remains C++23, Win32, Direct3D 11, Dear ImGui and ImPlot. Semantic presentation helpers sit above the current snapshot models. Existing collectors, driver protocols, IOCTLs, privilege boundaries and data semantics remain outside the design system.

No additional UI framework, remote fonts, web runtime, icon font dependency, decorative animation or fabricated telemetry is required.

## Brand identity

The user's supplied Titan Monitor reference establishes the direction: midnight navy, electric blue edges, a faceted angular T, uppercase metallic-white branding, luminous charts and saturated blue navigation. The restrained graphite/mint treatment is superseded.

The native application translates the dashboard pictured in that reference into working controls and real measurements. The shell uses an uppercase TITAN / MONITOR wordmark with a vector emblem. Faceted geometry renders crisply at each DPI without generating or loading artwork in the render loop. The original packaged logo texture and native application icon remain available.

| Surface | Treatment |
| --- | --- |
| Masthead | Faceted cyan/blue T, uppercase white wordmark, blue observability descriptor, illuminated lower edge |
| Navigation | Midnight surface, blue gradient selected row, white selected icon/label, cyan edge and keyboard hints |
| Canvas | Navy gradient with a faint technical grid |
| Metric cards | Tinted panel gradients, fine illuminated edges, large readings and saturated, softly glowing real-history sparklines |
| Overview | Four metric cards; wide layouts place the CPU/memory chart beside top processes and collector state |
| Charts | Cyan CPU, violet memory, lime storage, amber network; fine blue grid and explicit legends |
| Actions | Royal-blue gradient primary actions, white labels and cyan border; outlined secondary actions |
| Status | Only actual collector state implies live collection. Local system counters remain independent. |

All chart traces represent retained measurements. Glows repeat the same measured path with a translucent wider stroke. The CPU overview may overlay physical memory as a labeled percentage of physical capacity; a watched-process comparison retains its original CPU-only semantics. The default chart initially spans the interval actually retained and expands up to 60 seconds; its relative-time axis states that interval. Watched comparisons keep the shared fixed 60-second window. Missing data remains a gap or an explicit unavailable state. There are no decorative readings or simulated telemetry.

## Existing presentation findings

The initial source inspection found a usable foundation: native resize controls; hardware D3D11 with WARP fallback; keyboard navigation enabled in ImGui; persistent table/docking settings; stable process identities; clipping in process, driver, packet and event tables; background collection; NaN for several unavailable numeric readings; bounded trace/history buffers; detailed supported driver investigation tabs.

The initial presentation lacks a unified workspace shell. Five horizontal destination buttons compete with session and theme controls. Default light style is hard-coded at initialization. Color constants are duplicated across screens. Main headings range from 1.45 to 1.65 times body text. Large fixed chart heights and fixed input widths do not adapt to the desktop workspace. Dense technical views and ordinary forms use unrelated padding. Typography loads only Segoe UI. Window DPI changes resize the native window without rebuilding presentation metrics or the font atlas. Network and process tables provide different sorting/search patterns. Driver investigation contains many supported capabilities that need organization, not removal.

## Semantic palette

Colors below are semantic roles. Components select roles; workspace code must not introduce its own UI chrome colors. Chart series use a separate semantic sequence.

| Role | Dark | Light | Use |
| --- | --- | --- | --- |
| background | `#030A15` | `#EAF1FC` | Application canvas and sidebar |
| surface | `#071323` | `#F8FBFF` | Main panels and normal content |
| elevated | `#102945` | `#E0EBFA` | Popups, inspector, selected control surface |
| border | `#1B3B60` | `#B7CDE8` | Purposeful separation and inputs |
| text | `#EFF7FF` | `#132A48` | Essential labels and values |
| secondary | `#ABC1DA` | `#435F82` | Context, units, provenance |
| muted | `#8FA8C5` | `#526D90` | Secondary small text and inactive labels |
| accent | `#29BDFF` | `#075AC5` | Selection, focus, active navigation |
| success | `#5BE785` | `#15733F` | Successful supported operation |
| warning | `#FFB83E` | `#8C5600` | Partial/stale data, actionable warning |
| critical | `#FF738D` | `#B72C49` | Failure and destructive action context |
| informational | `#6ACDFF` | `#075AC5` | Neutral information |

Computed sRGB contrast for opaque palette pairs:

| Theme and role | On surface | On elevated |
| --- | ---: | ---: |
| Dark primary | 17.24:1 | 13.63:1 |
| Dark secondary | 10.10:1 | 7.98:1 |
| Dark muted | 7.61:1 | 6.02:1 |
| Light primary | 13.93:1 | 12.00:1 |
| Light secondary | 6.33:1 | 5.45:1 |
| Light muted | 5.12:1 | 4.41:1 |

These calculations do not certify every composited state, disabled control, chart or image. Runtime validation is tracked separately.

Reserve the strongest blue fill for the selected navigation row and primary actions. Tables and charts use quieter navy surfaces so the colored measurements stay distinct. Every status includes a word such as Live, Disconnected, Stale or Partial.

### Chart semantics

CPU: cyan; memory: violet; storage: lime; network: amber; error/loss: rose. Individual chart legends identify receive/send series. A secondary series uses a distinct labeled color and may use a marker or different line treatment. User-selected watch series must retain stable series colors across resorting. Never infer severity from an arbitrary resource percentage without a supported threshold.

## Typography

Use installed Segoe UI for body text, Segoe UI Semibold (`seguisb.ttf`) rasterized at 32 logical px for display text, and a packaged ImGui fallback, avoiding network font dependencies. Prefer Segoe UI Variable when the installed file and font loader support it. Use Consolas for copyable identifiers, addresses, exact counters and hexadecimal payloads; its tabular digits keep numeric cells stable. Font loading stays in native initialization and DPI changes; it does not happen inside rendering loops.

The atlas must also carry the punctuation the interface actually prints. ImGui's default range stops at Latin-1, so an em dash used for an unavailable reading, a middle dot between facts, or an arrow renders as a replacement glyph. `Native.cpp` builds its ranges from the default set plus the specific characters in use; adding a new symbol to UI copy means adding it there as well.

| Role | Logical size | Treatment |
| --- | --- | --- |
| Wordmark | 26 | Uppercase spaced TITAN with MONITOR beneath and a faceted emblem |
| Workspace title | 30–32 | Dedicated semibold display font, one per workspace |
| Section heading | 18 | Semibold, short descriptive label |
| Metric reading | 25–30 | Semibold; adapts to card width |
| Body and table labels | 14–16 | Regular, density dependent |
| Technical values | 14–16 | Monospace/tabular where practical |
| Supporting text | 13–14 | Readable at 100% scale |

Avoid scaled window-wide headings that also alter row geometry. A reusable heading helper owns the hierarchy and restores any pushed font state.

## Spacing, density and sizing

All sizes below are logical pixels and multiply by the current window DPI scale exactly once. Spacing steps: 4, 8, 12, 16, 24, 32, 48. Controls use a radius of 5; panels use 6 and popups use 10. Table cells use restrained horizontal separation rather than borders on every edge.

| Property | Comfortable | Compact | Expert |
| --- | --- | --- | --- |
| Body size | 16 | 15 | 14 |
| Frame padding X/Y | 10/6 | 8/4 | 6/3 |
| Cell padding X/Y | 10/5 | 8/3 | 6/2 |
| Item spacing X/Y | 8/8 | 8/6 | 6/4 |
| Panel padding | 16 | 12 | 8 |

The same components and data models serve all densities. Expert mode exposes existing technical columns without changing measurement meaning. Row height derives from font and cell padding. Minimum readable text size is not reduced to fit extra content. Navigation may collapse to a narrow strip at constrained widths; labels remain available by tooltip and keyboard focus.

## Application shell

Retain the native titlebar and system controls for correct resizing, window snapping, accessibility and system behavior. The content header contains the Titan identity, observability descriptor, collector status, search and command palette access. It should not simulate nonclient window controls. The header is separated from content by a one-pixel rule; its search field carries a `Ctrl F` hint in the placeholder, and the command palette button is paired with an inline `Ctrl K` chip so the shortcut is discoverable without a tooltip. When the full toolbar cannot fit, the search field and chip drop first and the Commands button remains.

Left navigation exposes only supported workspaces: Overview, Processes, Network, Timeline and Kernel Drivers. CPU, memory, storage, process detail, packets and driver analysis remain supported sub-workspaces or direct shortcuts. Diagnostics and Settings are real panels backed by existing data and preferences. Do not add empty Reports or unsupported destinations.

Use one small geometric line-icon family drawn with ImGui primitives. Icons supplement text. Sidebar selection has a cyan rail, a saturated blue gradient and white type; hover, pressed and focus remain distinguishable and brighten both icon and label. The navigation caption row owns the collapse control: a chevron toggle replaces a full-width button, and the collapsed strip centers the same control. Metric jump links appear under a separate caption with a trailing chevron and an accent hover state. Use keyboard shortcuts with discoverable hints.

Each workspace opens with a compact heading, one line of provenance, and at most one primary action placed on the title line at the right edge. That action is the page's main verb (start capture, open recording, connect). Secondary and destructive controls live in a toolbar row below the identity block, never above the page title. Investigation pages order identity, provenance, toolbar, content; the entity name is the heading and its PID/path follow in monospace or supporting text.

The main work area owns scroll and panel boundaries. Existing trace docking, tabs and investigation actions remain reachable. A supported entity selection can open a right inspector without obscuring its table. Inspector width is resizable, bounded by the window, and remembered. On constrained widths, an existing full investigation view is preferable to unreadable side-by-side content.

The status bar displays only available state: live/offline/failed/stopped, event count, collection loss, existing refresh interval and measured freshness. Measured monitoring overhead may appear only when supplied in `Snapshot::monitoring`. A UI frame rate must be labeled as UI rendering, not collection frequency.

## Reusable component contract

The shared implementation lives under `titan::dashboard::ui` in `Dashboard/Theme.hpp` and `Dashboard/Theme.cpp`.

| Component/API | Responsibility |
| --- | --- |
| `Palette` / `colors()` | Semantic color values for the active theme |
| `Density` / density metrics | One density setting shared by all screens |
| `apply_theme(scale, dark, density)` | Reset the base style, apply tokens, scale once, configure ImPlot |
| `section_heading(title, detail, action, action_tooltip)` | Compact page/section heading; returns a click on the optional right-aligned primary action and moves that action below the description when the label cannot fit |
| `badge(label, tone)` | Labeled status with semantic color and no data fabrication |
| `empty_state(title, detail, spacious)` | Bordered surface panel with a neutral information mark, a reason and recovery context, sized from wrapped text metrics |
| `keycap(label)` | Inline keyboard-hint chip sized to the current frame height; pairs with a `SameLine()` button |
| `align_right(width)` | Places the next item so it ends at the right edge of the content area |
| `set_brand_texture` / `brand_mark` | Packaged texture registration and inline vector emblem drawing |
| `emblem(position, size, alpha)` | Faceted angular Titan mark, drawn directly with native geometry |
| `canvas_skin(start, end)` | Navy depth and faint technical grid |
| `panel_skin(start, end, accent, selected)` | Tinted panel, illuminated edge and optional selection glow |
| `brand_glow(center, radius, strength)` | Restrained radial brand wash behind identity surfaces |
| `brand_high()` / `brand_low()` | Brand gradient endpoints for rails, rules and primary chips |
| `pulse()` | Breathing value in [0,1] for live indicators; presentation only |
| `action_chip(label, primary)` | Rounded action chip; the primary variant uses a blue gradient and white type |
| `live_dot(color, animated)` | Status dot with an optional expanding ring |
| `badge(label, tone, live)` | Labeled status; `live` adds the breathing ring around its dot |
| Toolbars and button styles | Clear primary/read-only/destructive action hierarchy |
| Panel / inspector wrappers | Consistent padding, boundaries and restore semantics |
| `set_fonts(normal, mono, display)` / `monospace()` | Native-owned font registration and fallbacks |
| `display_text(label, logical_size)` | Dedicated semibold display face without changing body geometry |
| `page_heading(title, detail, action, tooltip)` | Larger workspace identity and primary action |

Numeric table cells align to the right through one helper so headers and heat tints stay stable. When a dashboard section needs a fixed amount of vertical space below a chart, the chart takes the remainder rather than a fraction of it; this keeps a page from acquiring a one-pixel scroll range.

Theme changes must not clear current collection, selection, filters or investigative state. Density/theme settings persist separately from recorded telemetry. Helpers must balance every ImGui push/pop and begin/end, including collapsed panels and early returns.

## Interaction states

| State | Visible presentation | Meaning |
| --- | --- | --- |
| Default | Surface, normal text | Ready for input |
| Hovered | Raised/accent-tinted surface | Pointer target |
| Focused | Visible accent outline/ImGui navigation cursor | Keyboard target |
| Pressed | Stronger tinted surface | Action currently held |
| Selected | Accent rail/tint plus stable selection | Chosen entity or workspace |
| Disabled | Muted text and reduced emphasis, explanatory tooltip | Action currently unavailable |
| Loading | Explicit Waiting/Loading text | No completed reading yet |
| Unavailable | Em dash or Unavailable with reason | Reading is absent, not zero |
| Stale | Stale label, measured age where available | Last successful sample retained |
| Error | Failure label, recovery action, expandable details | Operation failed |
| Partial | Warning plus loss/coverage context | Measurements may omit events |

Pausing presentation retains collection and is always labeled Pause view/Resume view. Stop capture remains a separate operation. Existing confirmations and privilege checks remain intact. Global search never triggers an action merely because a result is highlighted.

## Workspace specifications

### Overview

Use a compact metric strip with CPU, memory, disk and adapter network summaries supported by existing providers. Each summary states unit and source and opens the corresponding detailed chart. Sparklines carry actual bounded history, with gaps for NaN. Do not add kernel/user CPU breakdown or latency if the existing metric does not supply it. Preserve watched process overlays and history controls.

When a watched process is overlaid, the two series must be comparable. The watched value is a five-second transport or I/O average; the system value is a one-second counter. The chart therefore averages the system series over the same five seconds, names both populations in the caption, and labels a watched series that exceeds the adapter total (loopback or tunnelled traffic) instead of leaving an unexplained inversion.

### Processes

The toolbar groups search, tree/flat choice, Pause view, columns and relevant actions. Maintain stable identity as PID plus creation timestamp. Existing multi-selection, grouping, watched histories and process/thread actions remain reachable. Table columns are reorderable, hideable, resizable and persistent. Numeric cells align to the right. Fixed-height clipped rows must retain selection when values change. Copy/export should reflect the current selected supported data, not invented metadata. Read-only inspection does not need confirmation.

### Kernel drivers

Preserve the module table, profile history, signatures and service identity. Group supported inspector tabs into overview, performance, memory, I/O, timeline, metadata and measurement details while retaining existing functions, stacks, threads, DPC/ISR, hardware and dependency investigations. CPU values remain sampled unless a provider supplies direct accounting. Pool tags and global network/storage context are explicitly labeled and never misrepresented as per-driver ownership.

### Network and packets

Preserve per-process traffic and endpoint grouping. Receive and send labels accompany colors. Rate windows and TCP/UDP provenance are visible. Packet inspection remains a contextual investigation with real captured frames, filters, supported file import/export, raw bytes and existing user-supplied TLS key-log handling. No production fixture or fabricated packet populates an empty screen.

### Timeline

Preserve trace session tabs, range selection, cursor inspection, event filtering, execution lanes, stack evidence and supported CSV export. Related plots share an explicit time domain and units. Trace loss is a visible warning with no invented precise loss interval. Frozen views remain distinct from stopped collection.

## Persistence and accessibility

Keep ImGui native table/window settings. Persist application preferences for theme, density, navigation and inspector width without modifying recordings. Keyboard focus follows normal ImGui navigation. Command palette uses Ctrl+K; Escape closes transient search/inspectors before leaving an investigation; shortcuts must not run while typing in fields. Tooltips supplement labels and never hold the only critical explanation.

Required validation: actual 100%, 125%, 150% and 200% window DPI or explicitly documented unverified scales; small desktop and large desktop sizes; keyboard-only navigation; light/dark text and focus contrast; long executable paths; large IDs; missing/failed/partial capture; at least one live and one offline workflow. A successful build alone does not satisfy this validation.

## Engineering acceptance

No collector, driver or ABI changes are required for these presentation contracts. No UI thread I/O, signature verification, archive scan or expensive symbol resolution is introduced. Existing bounded histories and clipping remain. Visual updates may be paused independently of collection. Workspaces cache filtering/sorting by snapshot and user input where practical. Chart series remain bounded and retain significant peaks. Performance claims require equivalent measured workloads before and after the redesign.

## Theme implementation checks

`Theme.cpp` compiles with the existing MinGW toolchain using `-std=c++23 -Wall -Wextra -Werror`. An earlier isolated ImGui/ImPlot context review exercised both themes and all three density settings at 100% and 200% logical DPI: repeated theme/DPI changes did not compound padding, style colors stayed finite and within range, the two semantic plot colormaps were reused, headings restored the current font size, badges/empty states restored ImGui stacks through a complete frame, and invalid DPI input fell back to 100%. That context review predates the heading-action and empty-state revisions; the current helpers are exercised through the whole application instead (see the validation report).

Exact workspace-relative compile/check command used for the current sources:

```powershell
g++.exe -std=c++23 -Wall -Wextra -Werror -I . -I build-full/cmake-portable-Release/_deps/titan_imgui-src -I build-full/cmake-portable-Release/_deps/titan_implot-src -c Dashboard/Theme.cpp -o build-full/cmake-portable-Release/Theme-review.obj
```

The isolated context-review executable is an ignored build artifact, not a production screen or telemetry fixture.

This does not replace desktop screenshot review or monitor DPI testing. Live workspace integration, font glyph coverage and appearance are covered by the 1280×800 screenshots in `screenshots/after`, including four light-theme variants. Updated muted text has computed contrast of about 5.07:1 on the dark elevated surface and 4.53:1 on the light elevated surface.
