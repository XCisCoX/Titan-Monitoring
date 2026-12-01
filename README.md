# TITAN Kernel Observatory

TITAN is a native Windows x64 observability project. Its user-mode build includes a Direct3D 11 dashboard, a live ETW and replay CLI, compressed recording, a Windows service, and an instrumentation benchmark. The optional WDM driver builds separately with the WDK.

To try replay, open `Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl` in TitanDashboard or run:

```powershell
.\build-dashboard\bin\TitanCLI.exe --input Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl --stats
```

[Build and usage](BUILD.md) · [Capabilities](CAPABILITIES.md) · [Validation](TEST_REPORT.md) · [Roadmap](ROADMAP.md)

