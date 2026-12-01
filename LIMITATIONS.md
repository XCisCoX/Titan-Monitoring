# Limitations

This build is an engineering implementation with open release gates. Live system tracing and driver runtime must be validated on a privileged Windows VM. Feature availability below describes implemented behavior and does not imply coverage across all Windows builds or workloads.

- **Scheduling** reconstructs closed intervals when the CPU owner and old TID agree. DPC/ISR time can fall inside those intervals. The tool does not derive a user/kernel split from switch events. Legacy CPU numbers are omitted when group attribution is ambiguous. The optional CLI reorder window can still deliver late records when they arrive outside the window or exceed the queue bound.
- **Targets** support post-capture PID, process-name regex and UI detail filters, plus provider GUID enablement. Service resolution, process trees, executable path rules and advanced target composition remain open.
- **Module attribution** uses observed loaded ranges and sampling sites. Offline CLI DbgHelp resolution needs a matching image in an explicit local directory. Wider symbol workflows, function/module inclusive costs, flame graphs and call trees are pending. The module summary represents leaf sample counts.
- **Memory** includes observed ETW fault and virtual allocation categories plus service memory counters. Full per-process time series, hardware PMCs, kernel pool outstanding allocations, tagging and leak analysis remain open.
- **File and transport** expose available ETW metadata. Full request-completion correlation, path generations, queue-depth statistics, driver ownership and packet-level telemetry require additional providers and schemas.
- **Kernel** callback collection includes lifecycle and optional registry observations. Minifilter, WFP, NDIS, controlled test driver and kernel SDK remain open. No signed release or host installation was performed.
- **Metrics and presentation** include bounded distribution summaries, event counts, sample attribution and retained execution tracks. CLI findings flag selected observed losses, gaps and long durations. The dashboard evicts older detailed rows and aggregates long time ranges. Full timeline indexing in the UI, broader investigation rules, comparisons and large-trace symbol navigation remain open.
- **Recording** native ETL and indexed normalized archives use separate retention mechanisms. The archive budget limits compressed payload bytes. SQLite pages and rollback journals add physical overhead. In-process capture/export is synchronous with the receiver, so a slow output can increase live ETW loss.

