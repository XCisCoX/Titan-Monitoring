[CmdletBinding()]
param(
    [string] $StageDirectory = (Join-Path $PSScriptRoot '..\build\package'),
    [string] $OutputFile = (Join-Path $PSScriptRoot '..\build\TITAN-Setup-x64.exe'),
    [string] $MakeNsis = 'makensis.exe',
    [string] $DriverPackage,
    [string] $TestCertificate,
    [string] $WorkloadDriver,
    [string] $Version = '0.2.0'
)

$ErrorActionPreference = 'Stop'
# Windows PowerShell 5.1 does not load System.Security by default; SignedCms
# lives there and is used to embed the test certificate in the installer.
try { Add-Type -AssemblyName System.Security -ErrorAction Stop } catch { }
$stage = (Resolve-Path -LiteralPath $StageDirectory).Path
$output = [IO.Path]::GetFullPath($OutputFile)
$compiler = (Get-Command $MakeNsis -CommandType Application).Source

foreach ($name in @('TitanDashboard', 'TitanReportViewer', 'TitanService', 'TitanCollector', 'TitanCLI', 'TitanBenchmark', 'TitanDriverSetup', 'TitanDriverWorkload')) {
    if (-not (Test-Path -LiteralPath (Join-Path $stage "bin\$name.exe") -PathType Leaf)) {
        throw "The staged package is missing bin\$name.exe. Build TITAN and run cmake --install first."
    }
}
foreach ($relative in @('Documentation\DriverProfiling.md','Documentation\DriverCapabilityMatrix.md',
                        'Benchmarks\DriverReplay.ps1','include\titan\TitanDriver.h')) {
    if (-not (Test-Path -LiteralPath (Join-Path $stage $relative) -PathType Leaf)) {
        throw "The staged package is missing $relative. Run cmake --install with the current build."
    }
}

# Generate matched extraction/removal lists so user-created files are preserved.
function Escape-Nsis([string] $value) {
    if ($value -match '[\r\n"]') { throw 'NSIS paths cannot contain quotes or line breaks.' }
    return $value.Replace('$', '$$')
}

$install = [Collections.Generic.List[string]]::new()
$remove = [Collections.Generic.List[string]]::new()
$check = [Collections.Generic.List[string]]::new()
$directories = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
foreach ($subdir in @('bin', 'Documentation', 'licenses', 'include', 'Installer', 'Benchmarks', 'Validation')) {
    $payload = Join-Path $stage $subdir
    if (-not (Test-Path -LiteralPath $payload -PathType Container)) { continue }
    foreach ($item in (Get-ChildItem -LiteralPath $payload -File -Recurse | Sort-Object FullName)) {
        $relative = $item.FullName.Substring($stage.Length + 1)
        if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw "Payload is a reparse point: $relative" }
        $folder = Split-Path $relative -Parent
        $check.Add(('  !insertmacro CheckDestination "$INSTDIR\{0}" 0' -f (Escape-Nsis $relative)))
        $install.Add(('  SetOutPath "$INSTDIR\{0}"' -f (Escape-Nsis $folder)))
        $install.Add(('  File "{0}"' -f (Escape-Nsis $item.FullName)))
        $install.Add('  IfErrors copy_failed')
        $remove.Add(('  Delete /REBOOTOK "$INSTDIR\{0}"' -f (Escape-Nsis $relative)))
        while ($folder) {
            [void]$directories.Add($folder)
            $folder = Split-Path $folder -Parent
        }
    }
}
foreach ($folder in ($directories | Sort-Object Length -Descending)) {
    $remove.Add(('  RMDir /REBOOTOK "$INSTDIR\{0}"' -f (Escape-Nsis $folder)))
}
$checkDirectories = foreach ($folder in ($directories | Sort-Object Length)) {
    '  !insertmacro CheckDestination "$INSTDIR\{0}" 0x10' -f (Escape-Nsis $folder)
}
if ($Version -notmatch '^[0-9]+\.[0-9]+\.[0-9]+$') {
    throw "Installer version must be numeric dot-separated, for example 0.2.17. Got: $Version"
}
$definitions = @('!define TITAN_SETUP_HELPER "{0}"' -f (Escape-Nsis (Join-Path $stage 'bin\TitanDriverSetup.exe')),
                 '!define TITAN_VERSION "{0}"' -f (Escape-Nsis $Version))
if ($TestCertificate -and -not $DriverPackage) { throw 'A test certificate requires an embedded driver package.' }
if ($WorkloadDriver -and -not $TestCertificate) { throw 'The workload fixture requires the test-signed installer edition.' }
if ($DriverPackage) {
    $driver = (Resolve-Path -LiteralPath $DriverPackage).Path
    $preflight = 'verify'
    if ($TestCertificate) {
        $certFile = (Resolve-Path -LiteralPath $TestCertificate).Path
        $cert = [Security.Cryptography.X509Certificates.X509Certificate2]::new($certFile)
        try {
            $untrustedRoot = [ComponentModel.Win32Exception]::new(-2146762487).Message
            $signedFiles = @((Join-Path $driver 'TitanMonitor.sys'), (Join-Path $driver 'TitanMonitor.cat'))
            if ($WorkloadDriver) {
                $workload = Get-Item -LiteralPath $WorkloadDriver
                if ($workload.PSIsContainer -or $workload.Name -ine 'TitanWorkload.sys' -or
                    ($workload.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                    throw 'Select the regular test-signed TitanWorkload.sys fixture.'
                }
                $signedFiles += $workload.FullName
                $definitions += ('!define TITAN_WORKLOAD_DRIVER "{0}"' -f (Escape-Nsis $workload.FullName))
            }
            foreach ($file in $signedFiles) {
                $signature = Get-AuthenticodeSignature -LiteralPath $file
                if ($signature.SignerCertificate.Thumbprint -ne $cert.Thumbprint -or
                    ($signature.Status -ne 'Valid' -and $signature.StatusMessage -ne $untrustedRoot)) {
                    throw "$file failed signature verification with the selected test certificate."
                }
            }
            $cms = [Security.Cryptography.Pkcs.SignedCms]::new()
            $cms.Decode([IO.File]::ReadAllBytes((Join-Path $driver 'TitanMonitor.cat')))
            $cms.CheckSignature($true)
        } finally {
            $cert.Dispose()
        }
        $definitions += ('!define TITAN_TEST_CERT "{0}"' -f (Escape-Nsis $certFile))
        $definitions += ('!define TITAN_TEST_CERT_SHA256 "{0}"' -f (Get-FileHash -LiteralPath $certFile -Algorithm SHA256).Hash)
        $preflight = 'verify-test'
    }
    & (Join-Path $stage 'bin\TitanDriverSetup.exe') $preflight $driver
    if ($LASTEXITCODE -ne 0) { throw 'The signed driver package failed preflight.' }
    $definitions += ('!define TITAN_EMBED_DRIVER "{0}"' -f (Escape-Nsis $driver))
}

$parent = Split-Path $output -Parent
New-Item -ItemType Directory -Force -Path $parent | Out-Null
$include = Join-Path $parent ("TitanPayload-{0}.nsh" -f [Guid]::NewGuid().ToString('N'))
try {
    @($definitions; '!macro CheckPayload'; $checkDirectories; $check; '!macroend';
        '!macro InstallPayload'; $install; '!macroend'; '!macro RemovePayload'; $remove; '!macroend') |
        Set-Content -LiteralPath $include -Encoding utf8
    & $compiler "/DOUTPUT=$output" "/DPAYLOAD=$include" (Join-Path $PSScriptRoot 'TitanSetup.nsi')
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $output -PathType Leaf)) {
        throw "NSIS failed to build the installer ($LASTEXITCODE)."
    }
    Get-Item -LiteralPath $output
} finally {
    if (Test-Path -LiteralPath $include) { Remove-Item -LiteralPath $include }
}

