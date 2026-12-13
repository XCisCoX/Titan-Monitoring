# TITAN Windows Setup

Setup installs the dashboard, service, CLI and collector, profiling and replay tools, the workload client, SDK headers, validation executables when built, and the profiling documentation. Use **TITAN Driver Profiling** in the Start menu to open the Drivers tab directly. Documentation is installed under `Documentation`.

## Test-signed edition

`TITAN-Setup-x64-TestSigned.exe` embeds the driver SYS, INF, catalog and public certificate. Enable test-signing in an isolated x64 Windows VM. From an elevated shell **in that VM**:

```powershell
bcdedit.exe /set TESTSIGNING ON
Restart-Computer
```

After restarting the VM, run `TITAN-Setup-x64-TestSigned.exe` and approve the certificate prompt if prompted. Setup checks the active test-signing policy and enrolls only the certificate whose SHA-256 fingerprint is embedded in the installer. It adds that certificate to the Local Machine Trusted Root and Trusted Publishers stores, then runs the Windows driver-package trust checks. It leaves boot settings alone.

After Setup, launch **TITAN Kernel Observatory** from the Start menu. The dashboard runs with your normal Windows permissions and reads system and driver telemetry from the installed service.

The `TITAN-Setup-x64-TestSigned-WFP.exe` variant embeds the WFP-capable driver and matching service. Deploy it in a dedicated test-signed Windows VM. Open **Live packets** for a process and start a new TCP or UDP connection after choosing **Start WFP capture**. The build's `TitanWfpLiveSmoke.exe` runs a controlled local TCP/UDP workload and verifies that the installed WFP path delivered its bytes.

Silent test deployment requires `/S /TRUSTTESTCERT` to enroll a missing certificate. An existing certificate in both stores needs no enrollment. Uninstall leaves the certificate in place, so remove it separately when retiring the VM or restoring the machine's trust policy.

## External signed package edition

`build/TITAN-Setup-x64.exe` installs the dashboard, capture tools, collector service and TitanMonitor driver on x64 Windows 10 version 1903 or later. Run Setup and select the folder containing the signed `TitanMonitor.inf`, `TitanMonitor.sys` and `TitanMonitor.cat`. Setup defaults to the `Driver` folder next to the executable. The current workspace driver is unsigned and will fail preflight.

Windows stages the primitive driver and checks the package against driver-signing policy. Setup registers the LocalSystem collector as an automatic service with a dependency on TitanMonitor. Setup starts both unless Windows requests a restart. In that case the dependency starts with the collector at the next boot. A partial failure rolls back the service and driver where possible. If Windows cannot finish rollback, Setup retains the uninstaller for recovery.

Close the dashboard and other TITAN tools before running Setup over an existing installation. Setup verifies the incoming package, stops TitanService, removes the registered TitanMonitor package from the Driver Store, and installs the supplied package. This applies when reinstalling the same version as well as when upgrading or changing editions. Recordings and user-created files are preserved. If Windows must restart to finish removing the previous package, restart and run the same installer again. If replacement is interrupted after removal, run Setup again to finish installing the new package.

Use **Installed apps** or the installed `Uninstall.exe` to remove both components. Uninstall stops the collector before the driver and leaves existing recordings in the Windows logging directory.

If an older uninstaller reports `Remove the TITAN driver package failed (0x490)`, use `TITAN-Uninstall-Repair-x64.exe`. It asks before updating the installed removal helper and opens the existing uninstaller. The updated helper identifies the installed driver through its registered Driver Store path and package metadata.

```powershell
$setup = Start-Process .\TITAN-Setup-x64.exe -ArgumentList '/S /DRIVERPACKAGE="C:\Packages\Signed-TITAN"' -Wait -PassThru
$setup.ExitCode
```

Exit code 0 indicates completion. Code 3010 indicates a successful install or removal that requires a restart. Code 3017 means replacement paused while Windows finishes removing the old package. Restart and run Setup again. Code 1604 indicates a failed install requiring rollback recovery. Other nonzero codes indicate failure or cancellation.

## Build the embedded-driver edition

Build the Windows executables and stage the package. Run the installer builder with NSIS 3.11 or later.

```powershell
cmake --install build-dashboard --prefix build/package
.\Installer\Build-TitanSetup.ps1 -MakeNsis 'C:\Tools\NSIS\makensis.exe' -DriverPackage 'C:\Packages\Signed-TITAN'
```

Omit `-DriverPackage` to build the edition that displays the signed-package picker. The builder preflights a driver supplied for embedding. The outer Setup executable and the driver catalog have separate signature requirements. Validate install, service start, restart and removal on an isolated Windows VM before deployment.

To package the controlled workload driver for test VMs, build the separate WDK project under `Driver\Tests\Workload`. Pass `-WorkloadDriver` to the test signer and the signed result to the setup builder.

```powershell
$signed = .\Installer\Test-SignTitanDriver.ps1 -UnsignedPackage .\build\wfp-driver-unsigned `
    -OutputDirectory .\build\profiling-test-sign `
    -WorkloadDriver .\build\workload-driver\TitanWorkload.sys
.\Installer\Build-TitanSetup.ps1 -StageDirectory .\build\package -DriverPackage $signed.DriverPackage `
    -TestCertificate $signed.PublicCertificate -WorkloadDriver $signed.WorkloadDriver `
    -OutputFile .\build\TITAN-Setup-x64-DriverProfiling-TestSigned.exe
```

In the test installer, the **Test workload driver files** component places `TitanWorkload.sys` in the `Validation` directory. This fixture has a separate service and is registered manually for controlled testing. See the [driver profiling guide](../Documentation/DriverProfiling.md).

[Microsoft primitive-driver installation](https://learn.microsoft.com/en-us/windows-hardware/drivers/develop/creating-a-primitive-driver) · [Microsoft driver signing requirements](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/pnp-device-installation-signing-requirements--windows-vista-and-later-)

