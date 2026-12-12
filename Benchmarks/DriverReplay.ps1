[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Collector,
    [Parameter(Mandatory)][string]$Trace,
    [ValidateRange(1, 25)][int]$Iterations = 5
)

$ErrorActionPreference = 'Stop'
$collectorPath = (Resolve-Path -LiteralPath $Collector).ProviderPath
$tracePath = (Resolve-Path -LiteralPath $Trace).ProviderPath

function Measure-DriverReplay {
    param([bool]$Profile)
    $start = [System.Diagnostics.ProcessStartInfo]::new()
    $start.FileName = $collectorPath
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.RedirectStandardOutput = $true
    $start.RedirectStandardError = $true
    $start.Arguments = '--input "{0}"' -f $tracePath
    if ($Profile) {
        $start.Arguments += ' --driver-report --format json'
    }

    $timer = [System.Diagnostics.Stopwatch]::StartNew()
    $process = [System.Diagnostics.Process]::Start($start)
    try {
        $output = $process.StandardOutput.ReadToEndAsync()
        $errors = $process.StandardError.ReadToEndAsync()
        $process.WaitForExit()
        $timer.Stop()
        if ($process.ExitCode -ne 0) {
            throw "Replay returned $($process.ExitCode). $($errors.GetAwaiter().GetResult())"
        }
        $document = $output.GetAwaiter().GetResult()
        [pscustomobject]@{
            Mode = if ($Profile) { 'Driver profile JSON' } else { 'Baseline trace summary' }
            WallMs = [math]::Round($timer.Elapsed.TotalMilliseconds, 2)
            CpuMs = [math]::Round($process.TotalProcessorTime.TotalMilliseconds, 2)
            OutputCharacters = $document.Length
        }
    } finally {
        $process.Dispose()
    }
}

# Read the same trace once before timing to reduce the cold file-cache penalty.
$null = Measure-DriverReplay -Profile $false
$runs = foreach ($iteration in 0..($Iterations - 1)) {
    Measure-DriverReplay -Profile ($iteration % 2 -eq 1)
    Measure-DriverReplay -Profile ($iteration % 2 -eq 0)
}

function Get-Median([double[]]$Values) {
    $ordered = @($Values | Sort-Object)
    $middle = [int][math]::Floor($ordered.Count / 2)
    if ($ordered.Count % 2 -eq 1) { return $ordered[$middle] }
    return ($ordered[$middle - 1] + $ordered[$middle]) / 2
}

$summary = $runs | Group-Object Mode | ForEach-Object {
    [pscustomobject]@{
        Mode = $_.Name
        MedianWallMs = Get-Median -Values $_.Group.WallMs
        MedianCpuMs = Get-Median -Values $_.Group.CpuMs
    }
}
[pscustomobject]@{
    WindowsVersion = [Environment]::OSVersion.Version.ToString()
    LogicalProcessors = [Environment]::ProcessorCount
    TraceBytes = (Get-Item -LiteralPath $tracePath).Length
    TraceSha256 = (Get-FileHash -LiteralPath $tracePath -Algorithm SHA256).Hash
    Summary = $summary
    Runs = $runs
} | ConvertTo-Json -Depth 4
