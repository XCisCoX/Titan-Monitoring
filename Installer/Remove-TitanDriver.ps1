[CmdletBinding(SupportsShouldProcess)]
param(
    [Parameter(Mandatory)]
    [ValidatePattern('^oem[0-9]+\.inf$')]
    [string] $PublishedInfName
)

$ErrorActionPreference = 'Stop'
$installed = Get-WindowsDriver -Online -Driver $PublishedInfName
if (-not $installed -or [IO.Path]::GetFileName($installed.OriginalFileName) -ine 'TitanMonitor.inf') {
    throw 'The specified published INF must identify the installed TitanMonitor.inf package.'
}

if ($PSCmdlet.ShouldProcess($PublishedInfName, 'Stop TitanMonitor and uninstall its driver package')) {
    & sc.exe stop TitanMonitor
    if ($LASTEXITCODE -ne 0 -and $LASTEXITCODE -ne 1060 -and $LASTEXITCODE -ne 1062) {
        throw "Stopping TitanMonitor failed with SCM error $LASTEXITCODE."
    }
    & pnputil.exe /delete-driver $PublishedInfName /uninstall
    if ($LASTEXITCODE -eq 3010) {
        Write-Output 'Windows reported that a reboot is required to finish uninstalling the package.'
    } elseif ($LASTEXITCODE -ne 0) {
        throw "Removing the driver package failed with exit code $LASTEXITCODE."
    }
}
