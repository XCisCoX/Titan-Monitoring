# TitanMonitor.sys

TitanMonitor is a demand-start WDM driver for x64. It registers process, thread and image callbacks through supported Ps interfaces. Process creates carry the OS-supplied image name and creation status as observed by the callback. Image events carry name and size with a kernel-image flag. These notifications do not include an unload callback. The OS may omit a name. The driver does not collect image bases.

Registry observation is available when a properly assigned `RegistryAltitude` string is provisioned on the service key and `CmRegisterCallbackEx` succeeds. The callback records selected post-operation classes, context IDs and status. It captures no keys, value names or value data. TitanService defaults to lifecycle masks.

Buffers are allocated from non-executable nonpaged pool at load. Up to 256 cache-aligned shards hold 64 fixed records each. Each callback uses a try-once interlocked gate and immediately discards on contention or capacity pressure. An epoch stored with capture state separates consumer lifetimes. Reading is synchronous, batched and round-robin. QPC, CPU index, group, processor and monotonically assigned sequence are stored. Shard delivery order need not match sequence order. Queue utilization is an instantaneous approximate sum, and loss counters identify full queues, contention and session discard separately.

The control device is created with `IoCreateDeviceSecure`, `FILE_DEVICE_SECURE_OPEN`, a dedicated security class and LocalSystem-only access. The read and configure path validates the owning file object, both access bits, exact request size, supported revision, output size and bounded counts. It supports a single consumer. Cleanup disables capture and advances the epoch. Unload removes the symbolic link and callback sources, drains rundown protection, then releases the device and pool.

File I/O, network metadata, driver unload and pool activity can come from applicable ETW sources. A file-system minifilter and an NDIS observer remain open.

## Live WFP transport observations

The x64 driver registers dynamic inspection callouts for IPv4 and IPv6 ALE flow establishment, endpoint closure, TCP stream-packet, and UDP datagram-data layers. It returns `FWP_ACTION_CONTINUE` when Windows allows the callout to set an action. It lets Windows retain its offload behavior. Driver lifecycle collection remains available if WFP registration fails. [WFP inspection actions](https://learn.microsoft.com/en-us/windows/win32/api/fwpstypes/ns-fwpstypes-fwps_action0) · [WFP metadata by layer](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/metadata-fields-at-each-filtering-layer)

The separate `TitanPackets` device admits one LocalSystem consumer. Configuration checks the process creation time and references the process. The selected generation and corresponding ALE records determine ownership. Packet callouts match the WFP flow and transport endpoint handles plus the complete endpoint tuple. Endpoint closure invalidates associated entries. Traffic without sufficient attribution stays outside the feed.

The driver uses a bounded flow table, a preallocated 128-record ring and try-once gates in the data path. It copies at most 4,096 bytes per buffer and examines up to eight buffers per indication. Each record includes original QPC, endpoints, direction, indicated length, captured length and copy status. Inbound indications begin at transport payload and outbound indications begin at the transport header. The loss counter reports observation pressure and correlation contention. It does not estimate packets lost on the network. [WFP data offsets](https://learn.microsoft.com/en-us/windows-hardware/drivers/network/data-offset-positions)

