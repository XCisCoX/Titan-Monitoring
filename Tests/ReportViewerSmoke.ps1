param([Parameter(Mandatory)][string]$Viewer, [Parameter(Mandatory)][string]$Fixture)
$ErrorActionPreference = 'Stop'
$hash = [Security.Cryptography.SHA256]::Create()
$before = [Convert]::ToBase64String($hash.ComputeHash([IO.File]::ReadAllBytes($Fixture)))
$profile = Join-Path ([IO.Path]::GetTempPath()) ('titan-report-smoke-' + [guid]::NewGuid().ToString('N'))
[void](New-Item -ItemType Directory -Path $profile)
$oldProfile = $env:LOCALAPPDATA
try {
    $env:LOCALAPPDATA = $profile
    foreach ($mode in @('--activity --inspect-pid 7001 --check-process-detail', '--network-activity', '--drivers', '--trace-overview', '--diagnostics', '--settings')) {
        $metrics = Join-Path $profile ('frames-' + [guid]::NewGuid().ToString('N') + '.json')
        $arguments = '--open "' + $Fixture + '" --smoke-ms 2000 --check-report-viewer --check-performance --ui-metrics "' + $metrics + '" ' + $mode
        $process = Start-Process -FilePath $Viewer -ArgumentList $arguments -WindowStyle Hidden -PassThru
        if (-not $process.WaitForExit(20000)) { $process.Kill(); throw "Viewer timed out: $mode" }
        if ($process.ExitCode -ne 0) {
            if (Test-Path -LiteralPath $metrics) { Get-Content -LiteralPath $metrics -Raw | Write-Output }
            throw "Viewer failed: $mode (exit $($process.ExitCode))"
        }
        $process.Dispose()
        $frames = Get-Content -LiteralPath $metrics -Raw | ConvertFrom-Json
        if ($frames.rendered_frames -lt 2) { throw "Viewer stopped rendering while hidden: $mode" }
        Write-Output ('Viewer workspace {0}: {1} frames' -f $mode, $frames.rendered_frames)
    }
    foreach ($blocked in @('--live', '--capture-options', '--record-capture "unused.titan" 1', '--end-process-admin 1 1', '--stop-driver-service unused unused', '--inspect-wfp-pid 7001')) {
        $process = Start-Process -FilePath $Viewer -ArgumentList $blocked -WindowStyle Hidden -PassThru
        if (-not $process.WaitForExit(10000)) { $process.Kill(); throw "Viewer did not reject $blocked" }
        if ($process.ExitCode -ne 50) { throw "Viewer accepted live controls: $blocked" }
        $process.Dispose()
    }
    if ([Convert]::ToBase64String($hash.ComputeHash([IO.File]::ReadAllBytes($Fixture))) -ne $before) { throw 'Viewer changed its source report' }
    Write-Output 'All viewer workspaces passed; live controls rejected; source report unchanged.'
} finally {
    $env:LOCALAPPDATA = $oldProfile
    $hash.Dispose()
    $resolvedProfile = [IO.Path]::GetFullPath($profile)
    $expectedRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\') + '\'
    if (-not $resolvedProfile.StartsWith($expectedRoot, [StringComparison]::OrdinalIgnoreCase) -or
        [IO.Path]::GetFileName($resolvedProfile) -notmatch '^titan-report-smoke-[0-9a-f]{32}$') { throw 'Unexpected viewer test profile' }
    Remove-Item -LiteralPath $resolvedProfile -Recurse -Force
}
