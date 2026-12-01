# Security and deployment

The optional driver is a telemetry-only component. Access requires a LocalSystem handle and both access bits. The wire protocol has three fixed operations. It exposes no memory read/write, protection changes, code patching, device handles or kernel addresses. Processes with elevated or protected status may still produce observations through supported OS sources. The resulting data has source-specific coverage.

The service captures within the inherited Windows logging tree using a restricted product directory. The supplied installer installs the service executable under Program Files. Trace directories and exported files should be shared with authorized operators because ETW captures system context, image paths and kernel addresses. Network payload capture is outside the current collectors.

The build emits an unsigned kernel image and catalog. Use an appropriately signed package in a dedicated Windows VM, take a VM checkpoint, run Driver Verifier for TitanMonitor, and exercise `TitanDriverProtocolTests --live` as LocalSystem. The live test includes malformed IOCTL inputs and confirms a real process notification. Repeat while stopping and restarting the consumer and unloading the driver. Signatures, loaded-driver behavior, Code Integrity policy and HVCI are separate verification gates. See [TEST_REPORT.md](TEST_REPORT.md).

The live named pipe grants read access to the active console logon SID, accepts one dashboard connection and rejects remote clients. The dashboard verifies the server PID against the running TITAN service before reading. The service keeps raw addresses and stacks in the protected capture and sends opaque image IDs, resolved module names and validated image-relative offsets. The feed carries no commands. Process, thread and driver actions use the dashboard user's existing Windows permissions.

Suspension uses Windows thread handles and creation times to verify the target. TITAN tracks the suspend increments it issued and releases them on clean dashboard shutdown. Process suspension operates over a bounded series of thread snapshots. Windows suspend counts are shared, and abrupt dashboard termination can leave threads suspended.

Driver stop uses Service Control Manager and confirmation in a live driver view. TITAN requires a uniquely identified image and manual-start kernel driver service, checks for stop support and uses the current token's service rights. Windows controls the unload decision and enforces dependencies.

Raw packet capture is separate from the service feed. The dashboard opens an installed Npcap adapter only on explicit request and verifies that the target process belongs to the dashboard user. It rejects ambiguous ownership rows and caps retention by time and file size. The temporary capture is written under the user's local app data and removed on clean close. Exported PCAPs and files left after an unexpected exit can contain sensitive bytes.

TLS analysis runs in TITAN and reads a selected session key log or an embedded PCAPNG TLS secrets block. Windows CNG authenticates each record before TITAN exposes plaintext. The inspector bounds file scans, TCP reassembly, key-log size and preview output. Session keys and decrypted output stay in memory during analysis. PCAP export writes captured bytes and does not add session keys. The inspector uses no Windows certificate trust changes.

