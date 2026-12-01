# Security and deployment

The optional driver is a telemetry-only component. Access requires a LocalSystem handle and both access bits. The wire protocol has three fixed operations. It exposes no memory read/write, protection changes, code patching, device handles or kernel addresses. Processes with elevated or protected status may still produce observations through supported OS sources. The resulting data has source-specific coverage.

The service captures within the inherited Windows logging tree using a restricted product directory. The supplied installer installs the service executable under Program Files. Trace directories and exported files should be shared with authorized operators because ETW captures system context, image paths and kernel addresses. Network payload capture is outside the current collectors.

The build emits an unsigned kernel image and catalog. Use an appropriately signed package in a dedicated Windows VM, take a VM checkpoint, run Driver Verifier for TitanMonitor, and exercise `TitanDriverProtocolTests --live` as LocalSystem. The live test includes malformed IOCTL inputs and confirms a real process notification. Repeat while stopping and restarting the consumer and unloading the driver. Signatures, loaded-driver behavior, Code Integrity policy and HVCI are separate verification gates. See [TEST_REPORT.md](TEST_REPORT.md).

