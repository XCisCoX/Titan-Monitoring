# TitanMonitor.sys

TitanMonitor is a demand-start WDM driver for x64. It registers process, thread and image callbacks through supported Ps interfaces. Process creates carry the OS-supplied image name and creation status as observed by the callback. Image events carry name and size with a kernel-image flag. These notifications do not include an unload callback. The OS may omit a name. The driver does not collect image bases.

Registry observation is available when a properly assigned `RegistryAltitude` string is provisioned on the service key and `CmRegisterCallbackEx` succeeds. The callback records selected post-operation classes, context IDs and status. It captures no keys, value names or value data. TitanService defaults to lifecycle masks.

Buffers are allocated from non-executable nonpaged pool at load. Up to 256 cache-aligned shards hold 64 fixed records each. Each callback uses a try-once interlocked gate and immediately discards on contention or capacity pressure. An epoch stored with capture state separates consumer lifetimes. Reading is synchronous, batched and round-robin. QPC, CPU index, group, processor and monotonically assigned sequence are stored. Shard delivery order need not match sequence order. Queue utilization is an instantaneous approximate sum, and loss counters identify full queues, contention and session discard separately.

The control device is created with `IoCreateDeviceSecure`, `FILE_DEVICE_SECURE_OPEN`, a dedicated security class and LocalSystem-only access. The read and configure path validates the owning file object, both access bits, exact request size, supported revision, output size and bounded counts. It supports a single consumer. Cleanup disables capture and advances the epoch. Unload removes the symbolic link and callback sources, drains rundown protection, then releases the device and pool.

File, network, driver unload and pool activity currently come from applicable ETW sources or remain unavailable. A file-system minifilter and WFP/NDIS driver components are planned independent sources with their own runtime and attribution contracts.

