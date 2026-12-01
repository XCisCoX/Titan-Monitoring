[CmdletBinding(SupportsShouldProcess)]
param()
$ErrorActionPreference = 'Stop'
$service = Get-Service -Name TitanService -ErrorAction SilentlyContinue
if ($null -eq $service) { return }
if ($PSCmdlet.ShouldProcess('TitanService', 'Stop and remove the TITAN service registration')) {
    if ($service.Status -ne 'Stopped') { Stop-Service -Name TitanService }
    $service.Dispose()
    & sc.exe delete TitanService
    if ($LASTEXITCODE -ne 0) { throw "Service removal failed with SCM error $LASTEXITCODE." }
}

