[CmdletBinding(SupportsShouldProcess)]
param(
    [Parameter(Mandatory)]
    [string] $InfPath,
    [switch] $StartDriver
)

$ErrorActionPreference = 'Stop'
$inf = Get-Item -LiteralPath $InfPath
if ($inf.PSIsContainer -or $inf.Name -ine 'TitanMonitor.inf') {
    throw 'Select TitanMonitor.inf in a signed TITAN driver package.'
}
$catalog = Join-Path $inf.DirectoryName 'TitanMonitor.cat'
$image = Join-Path $inf.DirectoryName 'TitanMonitor.sys'
if (-not (Test-Path -LiteralPath $image -PathType Leaf)) {
    throw 'The package must contain TitanMonitor.sys.'
}
if ((Get-AuthenticodeSignature -FilePath $catalog).Status -ne 'Valid') {
    throw 'The driver catalog must carry a valid, trusted signature.'
}

if ($PSCmdlet.ShouldProcess($inf.FullName, 'Install signed TITAN driver package')) {
    Add-Type -TypeDefinition @'
using System.Runtime.InteropServices;
public static class TitanSetupNative
{
    [DllImport("newdev.dll", EntryPoint = "DiInstallDriverW", SetLastError = true,
        CharSet = CharSet.Unicode, ExactSpelling = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool DiInstallDriver(
        System.IntPtr parent, string inf, uint flags,
        [MarshalAs(UnmanagedType.Bool)] out bool reboot);
}
'@
    $reboot = $false
    if (-not [TitanSetupNative]::DiInstallDriver([IntPtr]::Zero, $inf.FullName, 0, [ref] $reboot)) {
        throw [ComponentModel.Win32Exception]::new(
            [Runtime.InteropServices.Marshal]::GetLastWin32Error())
    }
    if ($reboot) {
        Write-Output 'Windows reported that a reboot is required to finish installing the package.'
    } elseif ($StartDriver) {
        & sc.exe start TitanMonitor
        if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 1056) {
            throw "Starting TitanMonitor failed with SCM error $LASTEXITCODE."
        }
    }
}
