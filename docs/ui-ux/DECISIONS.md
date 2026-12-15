# UI architecture and product decisions

## 1. Keep the existing native rendering stack

Use the existing C++23, Win32, Direct3D 11, Dear ImGui and ImPlot architecture. It already provides GPU rendering, native input, tables, clipping, docking and plotting without a browser runtime. Presentation code consumes existing snapshots and service interfaces. Driver ABI, collector behavior and privilege boundaries are not part of this redesign.

## 2. Separate semantic design from workspaces

`Dashboard/Theme.hpp` and `Theme.cpp` own semantic colors, density geometry, DPI scale, chart styling and small shared components. Workspaces choose semantic roles rather than inventing independent chrome colors. The native host owns font files, the font atlas and platform lifecycle; Theme stores only the registered normal and monospace font pointers.

Applying a theme starts from a fresh logical-pixel style and scales exactly once. Density changes preserve the same data and controls. The 16-logical-pixel native font is scaled to 16, 15 or 14 logical pixels for Comfortable, Compact or Expert presentation. The default is Compact and dark Obsidian.

## 3. Preserve native window controls

Keep the real Win32 titlebar and system behavior. The application header communicates workspace and collector context inside the client area. Custom-drawn minimize/maximize/close controls would add accessibility, hit-testing, DPI and window-management complexity without helping investigation.

## 4. Organize driver investigation by task

The previous driver inspector exposed 15 top-level horizontal tabs. That organization was difficult to scan, especially in the new optional right inspector. The redesign preserves all investigations while grouping related tasks. A normal keyboard-navigable section selector fits a narrow inspector; tabs remain within sections that have multiple related views.

| Original investigation | New location |
| --- | --- |
| Overview | Overview |
| CPU | Performance → CPU |
| DPC and ISR | Performance → DPC and ISR |
| Functions | Performance → Functions |
| Call stacks | Performance → Call stacks |
| Threads | Performance → Threads |
| Hardware | Performance → Hardware |
| Memory | Memory |
| I/O | I/O → IRP dispatch |
| Network | I/O → Network context |
| Storage | I/O → Storage context |
| Timeline | Timeline |
| Driver information | Metadata → Information |
| Devices and dependencies | Metadata → Dependencies |
| Anomalies | Measurement details → Threshold findings |

Selection of an investigation section is associated with the existing per-driver ImGui identity. No analysis section is removed. Existing local identity/symbol jobs, bookmark/export operations and driver service controls retain their original logic.

## 5. Make provenance visible without adding measurements

Driver CPU capacity remains a sampled estimate. Pool ownership remains inferred from observed allocation stacks. DPC/ISR time remains attributed ETW routine elapsed time. IRP dispatch call/return wall time is not presented as request completion time. Network and storage views remain explicitly labeled as system context; no per-driver ownership is invented.

The Measurement details section gathers these limitations into one readable source table and retains the existing configurable threshold findings. Per-section badges reinforce the source while the displayed numeric values continue to come from the original models. Missing values use an em dash or an explicit unavailable state.

## 6. Preserve control boundaries during presentation work

Driver details retain the original path canonicalization, service matching, access checks, asynchronous verification, confirmation and stop logic. The presentation changes add a harmless copy-image-path action and shared headings. Metadata and sampled-RVA context menus copy only values already visible to the user. No new privileged operation, driver command or collection capability is introduced.

## 7. Bound and scale investigation presentation

Driver charts use semantic series, explicit units and DPI-scaled geometry. Tables use resizable, reorderable and hideable columns. Scroll areas use the available workspace height within bounds. The existing sampled stack flame graph retains its 16-level display bound, uses stable theme colors and contrasts text for both light and dark themes. Pausing the driver event timeline is labeled Pause view to distinguish presentation from collection.

## 8. One primary action per page, on the heading line

Every workspace starts with a compact heading, one provenance line, and at most one primary action placed at the right edge of the title line. The action is the page's main verb: start a live capture, open a recording, connect to the collector. Secondary and privileged controls move to a toolbar row below the identity block. This fixes the earlier ordering where Network and Timeline drew their buttons above their own titles, and where driver investigation opened with a Back button before naming the driver. Investigation pages now order identity, provenance, toolbar, content.

`ui::section_heading` owns this behavior: it measures the label, keeps the action on the title line only while it fits, and otherwise places it below the description so the control is never dropped. The return value is whether that action was pressed, which keeps workspace code from comparing strings to detect a click.

## 9. Navigation chrome belongs to the caption row

The workspace caption row carries the collapse control as a chevron toggle instead of a full-width "Collapse" button. The selected destination is marked by a two-pixel accent rail and the shared header surface; hover and keyboard focus brighten both icon and label. Metric jump links sit under their own caption with a trailing chevron. Collapsed navigation keeps the same toggle, centered, and the item order unchanged.

## 10. Glyph coverage is part of the theme contract

An em dash marks an unavailable reading. If the atlas does not contain it, the UI prints a replacement glyph that reads as a defect rather than a state. `Native.cpp` therefore builds explicit ranges (default Latin plus the punctuation actually used) at font creation, and every DPI-driven atlas rebuild reuses them. Adding a symbol to interface copy means adding it to the range list; the design system documents this.

## 11. Capture evidence uses an isolated profile

`Capture-Ui.ps1` writes a fresh `%LOCALAPPDATA%` profile per screen containing only theme, density, collapsed state, inspector width and starting page, then launches one test instance, activates only that window and closes only that process. This selects the workspace deterministically without adding a product CLI switch for QA, avoids reading or rewriting the user's preferences, and keeps the single-client service pipe untouched. Manifests are separate per theme and record executable, revision, size, theme, density and data mode.

## 12. The logo is part of the executable

The supplied TITAN mark is packaged as `Dashboard/assets/titan-logo.png`, embedded as an `RCDATA` resource, decoded once with WIC into a mip-mapped D3D11 texture and registered with the theme. The window and taskbar icon is generated from the same artwork with per-size variants: 16/24/32 use a simplified high-contrast "T in a triangle" because the full glossy image is unreadable at those sizes, and 48 and above use the logo itself. The header, overview header, empty-state panels, command palette and status strip all draw the same texture, so identity cannot drift between screens. Decoding failure falls back to a primitive triangle rather than an empty box.

Brand gradient tokens are added to the semantic palette and used only for identity surfaces: the header rule, the navigation rail, selected metric cards and the primary action chip. Measurement colours remain unchanged, so brand treatment never implies a value, threshold or severity.

## 13. Transport events and adapter counters are different measurements

A process can legitimately report more traffic than the physical adapters: transport events are delivered for loopback and tunnelled transfers that interface octet counters never see, and each local endpoint reports its own direction. The workspace therefore stops implying that one total is a share of the other:

- `NetworkPoint` carries a loopback flag derived from its endpoints.
- The Network workspace shows the observed transport totals, the physical-adapter totals converted to the same unit in the same place, and the loopback share.
- When observed transport exceeds the adapter total by a margin, a plain-language badge explains that loopback or tunnelled transfers are visible to transport events only.
- Process network rows resolve their name from the live process snapshot when the transport event itself did not carry one, so a pre-existing process is not shown as "Application unavailable".
- The process-table tooltip states the 5 s transport window and that the two totals are not subsets.

No value is clamped or fabricated. A difference that has an environmental explanation is labeled; a real loss is still reported as loss.

Comparison charts also use matched windows. The watched series is a five-second transport or disk average; the system series is a one-second counter. Plotted raw, identical traffic appears as spikes against a flat line, which reads as bad data even when both measurements are correct. When a comparison is visible the system series is averaged over the same five seconds, the caption names each population, and a watched series above the adapter total is labeled with the reason instead of being left as an unexplained inversion.

## Validation scope

Theme implementation has passed independent strict compilation and ImGui/ImPlot context checks. Whole-application runtime, actual screenshot review, feature preservation and performance measurements are recorded in the project validation report. This document records decisions and source ownership; it does not imply that unmeasured runtime criteria passed.
