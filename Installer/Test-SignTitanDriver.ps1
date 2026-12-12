[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $UnsignedPackage,
    [Parameter(Mandatory)] [string] $OutputDirectory,
    [string] $WorkloadDriver,
    [string] $SignTool = 'signtool.exe',
    [string] $Inf2Cat = 'Inf2Cat.exe'
)
$ErrorActionPreference = 'Stop'
$source = (Resolve-Path -LiteralPath $UnsignedPackage).Path
$out = [IO.Path]::GetFullPath($OutputDirectory)
if (Test-Path -LiteralPath $out) { throw 'Choose a new test-signing output directory.' }
$sign = (Get-Command $SignTool -CommandType Application).Source
$catalog = (Get-Command $Inf2Cat -CommandType Application).Source
New-Item -ItemType Directory -Path $out | Out-Null
$payload = New-Item -ItemType Directory -Path (Join-Path $out 'Driver')
foreach ($name in @('TitanMonitor.inf', 'TitanMonitor.sys')) {
    Copy-Item -LiteralPath (Join-Path $source $name) -Destination $payload.FullName
}

$options = @{
    Subject = 'CN=TITAN Kernel Observatory Driver Test'
    Type = 'CodeSigningCert'
    CertStoreLocation = 'Cert:\CurrentUser\My'
    KeyExportPolicy = 'NonExportable'
    KeyAlgorithm = 'RSA'
    KeyLength = 3072
    HashAlgorithm = 'SHA256'
    NotAfter = (Get-Date).AddYears(2)
}
$certificate = New-SelfSignedCertificate @options
$public = Join-Path $out 'TitanDriverTest.cer'
Export-Certificate -Cert $certificate -FilePath $public | Out-Null

& $sign sign /v /fd SHA256 /s My /sha1 $certificate.Thumbprint (Join-Path $payload.FullName 'TitanMonitor.sys')
if ($LASTEXITCODE -ne 0) { throw "Embedding the driver test signature failed ($LASTEXITCODE)." }

& $catalog "/driver:$($payload.FullName)" /os:10_19H1_X64,10_VB_X64,10_CO_X64,10_NI_X64,10_GE_X64 /uselocaltime
if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed ($LASTEXITCODE)." }

& $sign sign /v /fd SHA256 /s My /sha1 $certificate.Thumbprint (Join-Path $payload.FullName 'TitanMonitor.cat')
if ($LASTEXITCODE -ne 0) { throw "Signing the catalog failed ($LASTEXITCODE)." }

$signedWorkload = $null
if ($WorkloadDriver) {
    $workload = Get-Item -LiteralPath $WorkloadDriver
    if ($workload.PSIsContainer -or $workload.Name -ine 'TitanWorkload.sys') {
        throw 'Select the WDK-built TitanWorkload.sys fixture.'
    }
    $fixture = New-Item -ItemType Directory -Path (Join-Path $out 'Workload')
    $signedWorkload = Join-Path $fixture.FullName 'TitanWorkload.sys'
    Copy-Item -LiteralPath $workload.FullName -Destination $signedWorkload
    & $sign sign /v /fd SHA256 /s My /sha1 $certificate.Thumbprint $signedWorkload
    if ($LASTEXITCODE -ne 0) { throw "Signing the workload fixture failed ($LASTEXITCODE)." }
}

[pscustomobject]@{
    DriverPackage = $payload.FullName
    PublicCertificate = $public
    WorkloadDriver = $signedWorkload
    Thumbprint = $certificate.Thumbprint
    Expires = $certificate.NotAfter
}

