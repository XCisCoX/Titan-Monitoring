#requires -Version 5.1
<#
.SYNOPSIS
Build, test, test-sign and package TITAN for x64 Windows.
.EXAMPLE
.\Build-Full.ps1 -CleanUnused
.EXAMPLE
.\Build-Full.ps1 -CleanUnused -WhatIf
#>
[CmdletBinding(SupportsShouldProcess)]
param(
    [ValidateSet('Release', 'Debug')] [string] $Configuration = 'Release',
    [ValidateSet('Auto', 'VisualStudio', 'Portable')] [string] $Toolchain = 'Auto',
    [ValidateRange(1, 128)] [int] $Jobs = 4,
    [string] $Version = '0.2.0',
    [string] $MSBuild = 'msbuild.exe',
    [string] $MakeNsis = 'makensis.exe',
    [string] $SignTool = 'signtool.exe',
    [string] $Inf2Cat = 'Inf2Cat.exe',
    [string] $PortableToolchain = (Join-Path $PSScriptRoot 'build\wfp-toolchain'),
    [switch] $CleanUnused
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
$repo = [IO.Path]::GetFullPath($PSScriptRoot)
$outputRoot = Join-Path $repo 'build-full'
$buildLog = Join-Path $outputRoot 'build-command.log'

function Assert-WorkspacePath([string] $Path) {
    $full = [IO.Path]::GetFullPath($Path)
    if (-not $full.StartsWith($repo + '\', [StringComparison]::OrdinalIgnoreCase)) {
        throw "Output path is outside the project: $full"
    }
    $cursor = $full
    while ($cursor -and $cursor -ne $repo) {
        if (Test-Path -LiteralPath $cursor) {
            if ((Get-Item -LiteralPath $cursor -Force).Attributes -band [IO.FileAttributes]::ReparsePoint) {
                throw "Output path contains a reparse point: $cursor"
            }
        }
        $cursor = Split-Path $cursor -Parent
    }
    return $full
}

function Remove-BuildDirectory {
    [CmdletBinding(SupportsShouldProcess)]
    param([string] $Path)
    $full = Assert-WorkspacePath $Path
    if (-not (Test-Path -LiteralPath $full -PathType Container)) { return }
    $items = @(Get-ChildItem -LiteralPath $full -Recurse -Force)
    if (@($items | Where-Object { $_.Attributes -band [IO.FileAttributes]::ReparsePoint }).Count) {
        throw "Cleanup refused a directory containing reparse points: $full"
    }
    $protectedFiles = @($items | Where-Object {
        if ($_.PSIsContainer -or $_.Extension -notin @('.etl', '.titan', '.pfx', '.p12', '.key', '.pem')) { return $false }
        # A staged copy of the repository's replay fixture is generated payload.
        $relativeFile = $_.FullName.Substring($full.Length + 1)
        if ($relativeFile -eq 'Documentation\Samples\PerfView-SelfDescribingSingleEvent.etl') {
            $fixture = Join-Path $repo $relativeFile
            if ((Test-Path -LiteralPath $fixture -PathType Leaf) -and
                (Get-FileHash -LiteralPath $_.FullName).Hash -eq (Get-FileHash -LiteralPath $fixture).Hash) {
                return $false
            }
        }
        return $true
    })
    if ($protectedFiles.Count) {
        Write-Warning "Preserving directory containing recordings or private-key files: $full"
        return
    }
    $relative = $full.Substring($repo.Length + 1).Replace('\', '/')
    $tracked = @(& git -C $repo ls-files -- $relative)
    if ($LASTEXITCODE -ne 0 -or $tracked.Count) { throw "Cleanup refused tracked or unverifiable files: $full" }
    if ($PSCmdlet.ShouldProcess($full, 'Remove verified build output')) {
        Remove-Item -LiteralPath $full -Recurse -Force
    }
}

function Find-Application([string] $Name, [string[]] $Fallback = @(), [switch] $Optional) {
    $command = Get-Command $Name -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) { return $command.Source }
    foreach ($candidate in $Fallback) {
        if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
    if (-not $Optional) { throw "Required tool not found: $Name. Install it or supply its explicit path." }
}

function Invoke-Checked([string] $Executable, [string[]] $Arguments) {
    New-Item -ItemType Directory -Force -Path $outputRoot | Out-Null
    $writer = [IO.StreamWriter]::new($buildLog, $true, [Text.UTF8Encoding]::new($false))
    $previousPreference = $ErrorActionPreference
    try {
        $writer.WriteLine("`n>>> $Executable $($Arguments -join ' ')")
        $writer.AutoFlush = $true
        # Windows PowerShell otherwise turns native stderr into a terminating
        # exception before we can record the command's actual exit status.
        $ErrorActionPreference = 'Continue'
        & $Executable @Arguments 2>&1 | ForEach-Object {
            $writer.WriteLine($_.ToString())
            Write-Host $_
        }
        $nativeExitCode = $LASTEXITCODE
    } finally {
        $ErrorActionPreference = $previousPreference
        $writer.Dispose()
    }
    if ($nativeExitCode -ne 0) {
        "`nFAILED with exit code $nativeExitCode" | Add-Content -LiteralPath $buildLog -Encoding UTF8
        throw "$Executable failed with exit code $nativeExitCode."
    }
}

if (-not $PSCmdlet.ShouldProcess($repo, "Build and test TITAN, test-sign both drivers, generate installer (cleanup: $CleanUnused)")) {
    return
}

New-Item -ItemType Directory -Force -Path $outputRoot | Out-Null
Set-Content -LiteralPath $buildLog -Value '' -Encoding UTF8

# Resolve prerequisites before compiling or creating signing certificates.
$cmake = Find-Application 'cmake.exe'
$ctest = Find-Application 'ctest.exe'
$null = Find-Application 'git.exe'
$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
$msbuildFallback = @()
if (Test-Path -LiteralPath $vswhere) {
    $msbuildFallback = @(& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -find 'MSBuild\**\Bin\MSBuild.exe')
}
$msbuildPath = Find-Application $MSBuild -Fallback $msbuildFallback -Optional
if ($Toolchain -eq 'Auto') {
    if ($msbuildPath) { $Toolchain = 'VisualStudio' } else { $Toolchain = 'Portable' }
}
$sdkBin = Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin'
$signFallback = @(Join-Path $repo 'build\signing-tools\c\bin\10.0.26100.0\x64\signtool.exe')
$catFallback = @(Join-Path $repo 'build\signing-tools\c\bin\10.0.26100.0\x86\Inf2Cat.exe')
if (Test-Path -LiteralPath $sdkBin) {
    foreach ($sdkVersion in (Get-ChildItem -LiteralPath $sdkBin -Directory | Sort-Object Name -Descending)) {
        $signFallback += Join-Path $sdkVersion.FullName 'x64\signtool.exe'
        $catFallback += Join-Path $sdkVersion.FullName 'x86\Inf2Cat.exe'
    }
}
$signPath = Find-Application $SignTool -Fallback $signFallback
$catPath = Find-Application $Inf2Cat -Fallback $catFallback
$nsisPath = Find-Application $MakeNsis -Fallback @(
    (Join-Path ${env:ProgramFiles(x86)} 'NSIS\makensis.exe'),
    (Join-Path $repo 'build\nsis-tools\nsis-3.11\makensis.exe'))
if (-not (Get-Command New-SelfSignedCertificate -ErrorAction SilentlyContinue)) {
    throw 'The Windows PKI module (New-SelfSignedCertificate) is required for test signing.'
}

$configure = @('-S', $repo, '-DTITAN_BUILD_DASHBOARD=ON', '-DBUILD_TESTING=ON', "-DTITAN_VERSION=$Version")
if ($Toolchain -eq 'VisualStudio') {
    if (-not $msbuildPath) { throw 'MSBuild with the C++ toolset and WDK is required.' }
    $build = Assert-WorkspacePath (Join-Path $outputRoot "cmake-vs-$Configuration")
    $configure += @('-G', 'Visual Studio 17 2022', '-A', 'x64')
} else {
    $null = Find-Application 'ninja.exe'
    $gcc = Find-Application 'gcc.exe'
    $gxx = Find-Application 'g++.exe'
    $build = Assert-WorkspacePath (Join-Path $outputRoot "cmake-portable-$Configuration")
    # FetchContent writes cache paths into generated CMake source. Use forward
    # slashes so Windows sequences such as \Users cannot become CMake escapes.
    $configure += @('-G', 'Ninja', "-DCMAKE_BUILD_TYPE=$Configuration",
        "-DCMAKE_C_COMPILER:FILEPATH=$($gcc.Replace('\', '/'))",
        "-DCMAKE_CXX_COMPILER:FILEPATH=$($gxx.Replace('\', '/'))")
    $caBundle = Join-Path (Split-Path $gcc -Parent) 'curl-ca-bundle.crt'
    if (Test-Path -LiteralPath $caBundle) { $configure += "-DCMAKE_TLS_CAINFO:FILEPATH=$($caBundle.Replace('\', '/'))" }
    $portable = (Resolve-Path -LiteralPath $PortableToolchain).Path
    $vc = @(Get-ChildItem -Path (Join-Path $portable 'msvc\Contents\VC\Tools\MSVC\*') -Directory | Sort-Object Name -Descending)[0].FullName
    $wdk = Join-Path $portable 'wdk\c'
    $sdk = Join-Path $portable 'sdk\c'
    $kitVersion = @(Get-ChildItem -LiteralPath (Join-Path $wdk 'Include') -Directory | Sort-Object Name -Descending)[0].Name
    $cl = Find-Application (Join-Path $vc 'bin\Hostx64\x64\cl.exe')
    $link = Find-Application (Join-Path $vc 'bin\Hostx64\x64\link.exe')
    foreach ($required in @("$sdk\Include\$kitVersion\shared", "$wdk\Lib\$kitVersion\km\x64")) {
        if (-not (Test-Path -LiteralPath $required)) { throw "Portable SDK/WDK component missing: $required" }
    }
}

$runId = '{0}-{1}' -f (Get-Date -Format 'yyyyMMdd-HHmmss'), [Guid]::NewGuid().ToString('N').Substring(0, 8)
$run = Assert-WorkspacePath (Join-Path $outputRoot "releases\$runId")
$stage = Join-Path $run 'package'
$driver = Join-Path $run 'unsigned\monitor'
$workload = Join-Path $run 'unsigned\workload'
foreach ($directory in @($build, $stage, $driver, $workload)) {
    $null = Assert-WorkspacePath $directory
    New-Item -ItemType Directory -Force -Path $directory | Out-Null
}

Write-Host 'Building dashboard, service, tools and validation executables...'
Invoke-Checked $cmake ($configure + @('-B', $build))
Invoke-Checked $cmake @('--build', $build, '--config', $Configuration, '--parallel', "$Jobs")
Invoke-Checked $ctest @('--test-dir', $build, '-C', $Configuration, '--output-on-failure', '--no-tests=error')
Invoke-Checked $cmake @('--install', $build, '--config', $Configuration, '--prefix', $stage)

Write-Host 'Building x64 monitor and workload drivers...'
if ($Toolchain -eq 'VisualStudio') {
    foreach ($entry in @(
        @{ Project = 'Driver\TitanMonitor.vcxproj'; Directory = $driver; Config = $Configuration },
        @{ Project = 'Driver\Tests\Workload\TitanWorkload.vcxproj'; Directory = $workload; Config = 'Release' })) {
        $outDir = $entry.Directory + '\'
        Invoke-Checked $msbuildPath @((Join-Path $repo $entry.Project), '/t:Rebuild', "/m:$Jobs",
            "/p:Configuration=$($entry.Config)", '/p:Platform=x64', '/p:SignMode=Off',
            "/p:OutDir=$outDir", "/p:IntDir=$($outDir)obj\")
    }
} else {
    $includes = @("$wdk\Include\$kitVersion\km", "$wdk\Include\$kitVersion\km\crt",
        "$sdk\Include\$kitVersion\shared", "$sdk\Include\$kitVersion\um",
        "$sdk\Include\$kitVersion\ucrt", "$vc\include", "$repo\Driver\Core", "$repo\Shared")
    $compileOptions = @('/nologo', '/c', '/TC', '/std:c17', '/W4', '/WX', '/kernel', '/GS', '/Zp8', '/Oi',
        '/D_AMD64_', '/DAMD64', '/D_WIN64', '/D_WIN32_WINNT=0x0A00', '/DWINVER=0x0A00', '/DNTDDI_VERSION=0x0A000007')
    if ($Configuration -eq 'Debug') { $compileOptions += @('/Od', '/Zi', '/DDBG=1') } else { $compileOptions += '/O2' }
    foreach ($include in $includes) { $compileOptions += "/I$include" }
    foreach ($entry in @(
        @{ Name = 'TitanMonitor'; Directory = $driver; Sources = @('Driver\Core\TitanMonitor.c', 'Driver\Core\TitanProtection.c', 'Driver\Core\TitanProcess.c', 'Driver\Core\TitanPacket.c', 'Driver\Callbacks\Callbacks.c', 'Driver\EventBuffers\Buffers.c') },
        @{ Name = 'TitanWorkload'; Directory = $workload; Sources = @('Driver\Tests\Workload\Workload.c') })) {
        $objects = @()
        foreach ($source in $entry.Sources) {
            $object = Join-Path $entry.Directory ([IO.Path]::GetFileNameWithoutExtension($source) + '.obj')
            Invoke-Checked $cl ($compileOptions + @("/Fo$object", "/Fd$($entry.Directory)\compile.pdb", (Join-Path $repo $source)))
            $objects += $object
        }
        Invoke-Checked $link (@('/nologo', '/driver', '/kernel', '/subsystem:native', '/machine:x64',
            '/entry:GsDriverEntry', '/nodefaultlib', '/integritycheck', '/opt:ref', '/opt:icf',
            "/out:$($entry.Directory)\$($entry.Name).sys", "/libpath:$wdk\Lib\$kitVersion\km\x64") +
            $objects + @('ntoskrnl.lib', 'hal.lib', 'Wdmsec.lib', 'BufferOverflowK.lib', 'Fwpkclnt.lib',
                'Ndis.lib', 'Netio.lib', 'Wmilib.lib', 'aux_klib.lib'))
    }
}
Copy-Item -LiteralPath (Join-Path $repo 'Driver\TitanMonitor.inf') -Destination $driver -Force

Write-Host 'Test-signing drivers and generating the installer...'
$signed = & (Join-Path $repo 'Installer\Test-SignTitanDriver.ps1') -UnsignedPackage $driver `
    -OutputDirectory (Join-Path $run 'signed') -WorkloadDriver (Join-Path $workload 'TitanWorkload.sys') `
    -SignTool $signPath -Inf2Cat $catPath | ForEach-Object {
        if ($_.PSObject.Properties['DriverPackage']) { $_ } else { Write-Host $_ }
    }
if (-not $signed -or -not $signed.DriverPackage) { throw 'Test signing did not return package metadata.' }
$installer = Join-Path $run 'TITAN-Setup-x64-TestSigned.exe'
& (Join-Path $repo 'Installer\Build-TitanSetup.ps1') -StageDirectory $stage -OutputFile $installer `
    -MakeNsis $nsisPath -DriverPackage $signed.DriverPackage -TestCertificate $signed.PublicCertificate `
    -WorkloadDriver $signed.WorkloadDriver -Version $Version | Out-Host
Invoke-Checked $signPath @('sign', '/v', '/fd', 'SHA256', '/s', 'My', '/sha1', $signed.Thumbprint, $installer)
$manifest = [ordered]@{
    RunDirectory = $run; Installer = $installer; Version = $Version; Configuration = $Configuration; Toolchain = $Toolchain
    DriverPackage = $signed.DriverPackage; PublicCertificate = $signed.PublicCertificate
    CertificateThumbprint = $signed.Thumbprint; SHA256 = (Get-FileHash -LiteralPath $installer -Algorithm SHA256).Hash
}
$manifest | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $run 'build-result.json') -Encoding UTF8
Copy-Item -LiteralPath (Join-Path $run 'build-result.json') -Destination (Join-Path $outputRoot 'latest.json') -Force

if ($CleanUnused) {
    # Only successful previous runs and recognized legacy caches/stages are eligible.
    foreach ($old in (Get-ChildItem -LiteralPath (Join-Path $outputRoot 'releases') -Directory)) {
        if ($old.FullName -ne $run -and (Test-Path -LiteralPath (Join-Path $old.FullName 'build-result.json'))) {
            Remove-BuildDirectory $old.FullName
        }
    }
    foreach ($relative in @('build-dashboard', 'build\profiling-release')) {
        $candidate = Assert-WorkspacePath (Join-Path $repo $relative)
        $cache = Join-Path $candidate 'CMakeCache.txt'
        if (Test-Path -LiteralPath $cache) {
            $home = @(Get-Content -LiteralPath $cache | Where-Object { $_ -like 'CMAKE_HOME_DIRECTORY:INTERNAL=*' })
            if ($home.Count -eq 1 -and [IO.Path]::GetFullPath($home[0].Split('=', 2)[1]) -eq $repo) {
                Remove-BuildDirectory $candidate
            }
        }
    }
    foreach ($name in @('package', 'package-driver-profiling', 'package-driver-update', 'package-driver-ux', 'package-process-control', 'package-workload-stop')) {
        $candidate = Assert-WorkspacePath (Join-Path $repo "build\$name")
        if ((Test-Path -LiteralPath (Join-Path $candidate 'bin\TitanDashboard.exe')) -and
            (Test-Path -LiteralPath (Join-Path $candidate 'Installer\README.md'))) {
            Remove-BuildDirectory $candidate
        }
    }
}
Write-Host "Installer ready: $installer"
[pscustomobject]$manifest
