# Architecture

The C++23 ETW library owns each trace controller and consumer handle. It can start a named system logger, consume a user-provider session, or open an ETL. It invokes a caller-owned sink on the trace thread. Known classic event schemas use versioned decoding. Unknown schemas retain their provider, descriptor, header identities and raw timestamp. The callback catches exceptions at the native boundary and returns an explicit failure.

The C++ correlation engine consumes system context before CLI display filters. It tracks active processes and threads by ID and observed start, image mappings by target and base, scheduler owner by ETW processor index, and SDK spans by ETW activity GUID. It emits closed scheduler intervals, ready deltas, paired wall-clock spans and leaf instruction module matches. Default delivery follows ETW order. An optional reorder window uses normalized time and caps pending records at 8,192. Late input, late output and capacity pressure have separate counters. Time inversion, owner mismatch, ambiguous CPU numbering and reuse are handled conservatively.

The dashboard uses a native Win32 window and Direct3D 11, with software WARP fallback. ImGui and ImPlot render dockable panels on the UI thread. Workers stream real events through bounded row retention and time buckets and publish immutable snapshots. Counts summarize the consumed stream, and detailed event and execution tracks use retained rows. Selection, timeline axes and status belong to a session.

The service runs an ETW system logger with a fixed identity and a rolling ETL in the Windows Logs directory. It samples its own CPU and working set through documented APIs. When installed and available, the optional driver exposes connection-local capture over batched IOCTLs. The service forwards records from a separate ETW provider, retaining the original driver QPC and keeping forwarding time distinct from collection time.

The storage library leaves native ETL as the interchange and full-fidelity source. Its `.titan` archive uses the Windows system SQLite library and independent Zstandard-compressed chunks of normalized records. Metadata includes clocks, quality counters, completeness and retention evictions. Replay uses the same event model and correlation path as ETL. Both live capture and ETL import can produce a compressed archive through the CLI.

Read [EVENT_PROTOCOL.md](EVENT_PROTOCOL.md), [DRIVER_DESIGN.md](DRIVER_DESIGN.md) and [RESEARCH.md](RESEARCH.md) for wire formats, OS contracts and tradeoffs.

