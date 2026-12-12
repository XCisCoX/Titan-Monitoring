# Limitations

This build is an engineering implementation with open release gates. Live system tracing and driver runtime must be validated on a privileged Windows VM. Feature availability below describes implemented behavior and does not imply coverage across all Windows builds or workloads.

- **Scheduling** reconstructs closed intervals when the CPU owner and old TID agree. DPC/ISR time can fall inside those intervals. The tool does not derive a user/kernel split from switch events. Legacy CPU numbers are omitted when group attribution is ambiguous. The optional CLI reorder window can still deliver late records when they arrive outside the window or exceed the queue bound.
- **Targets** support post-capture PID, process-name regex and UI detail filters, plus provider GUID enablement. Service resolution, process trees, executable path rules and advanced target composition remain open.
- **Module attribution** uses observed loaded ranges and sampling sites. Offline DbgHelp resolution needs a matching local image. Module and function views count samples and matched stacks. Complete cross-image function trees and automatic remote symbol retrieval remain open.
- **Memory** includes ETW faults, virtual allocations, correlated kernel pool records and service memory counters. Pool attribution needs usable allocation stacks. Physical residency, locked pages, MDLs and pre-capture allocations remain outside per-driver totals.
- **File and transport** expose available ETW metadata. Full request-completion correlation, path generations, queue-depth statistics, driver ownership and packet-level telemetry require additional providers and schemas.
- **Kernel** callback collection includes lifecycle and optional registry observations. The test-signed WFP build observes IPv4 and IPv6 TCP and UDP transport indications for newly attributed flows. Loopback delivery has been verified in a VMware guest for the earlier driver. The new snapshot, controlled workload driver, minifilter and NDIS profiling coverage and WFP unload and stress validation have separate release gates.
- **Metrics and presentation** include bounded distribution summaries, event counts, sample attribution and retained execution tracks. CLI findings flag selected observed losses, gaps and long durations. The dashboard evicts older detailed rows and aggregates long time ranges. Full timeline indexing in the UI, broader investigation rules, comparisons and large-trace symbol navigation remain open.
- **Recording** native ETL and indexed normalized archives use separate retention mechanisms. The archive budget limits compressed payload bytes. SQLite pages and rollback journals add physical overhead. In-process capture/export is synchronous with the receiver, so a slow output can increase live ETW loss.

Refer to the [driver capability matrix](Documentation/DriverCapabilityMatrix.md) for metric-specific qualifications.

