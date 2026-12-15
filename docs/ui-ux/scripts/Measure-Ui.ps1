[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Executable,
    [Parameter(Mandatory)] [string] $OutputFile,
    [ValidateSet('Overview', 'Trace')] [string] $Workspace = 'Overview',
    [ValidateSet('Hidden', 'Visible', 'Minimized')] [string] $PresentationState = 'Hidden',
    [ValidateRange(8, 120)] [int] $DurationSeconds = 12,
    [ValidateRange(0, 30)] [int] $WarmupSeconds = 2,
    [ValidateRange(640, 3840)] [int] $Width = 1280,
    [ValidateRange(480, 2160)] [int] $Height = 720,
    [string] $Revision = 'unrecorded',
    [switch] $CollectFrameMetrics
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) {
    throw 'Use PowerShell 7 or later; ProcessStartInfo.ArgumentList is required for exact native arguments.'
}
if ($WarmupSeconds -ge $DurationSeconds - 2) { throw 'Leave at least two seconds after warmup.' }
$repository = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..'))
$binary = (Resolve-Path -LiteralPath $Executable).Path
$destination = [IO.Path]::GetFullPath($OutputFile)
$null = New-Item -ItemType Directory -Force -Path (Split-Path $destination -Parent)

if (-not ('TitanUiBenchmarkNative' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class TitanUiBenchmarkNative {
    public delegate bool EnumCallback(IntPtr window, IntPtr parameter);
    [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left, Top, Right, Bottom; }
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumCallback callback, IntPtr parameter);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr window, StringBuilder text, int length);
    [DllImport("user32.dll")] public static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr window);
    [DllImport("user32.dll")] public static extern bool ShowWindowAsync(IntPtr window, int command);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr window, out Rect bounds);
    [DllImport("user32.dll")] public static extern uint GetDpiForWindow(IntPtr window);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("kernel32.dll", SetLastError=true)] public static extern bool GetProcessTimes(IntPtr process, out long creation, out long exit, out long kernel, out long user);
    public static double CpuSeconds(IntPtr process) {
        long creation, exit, kernel, user;
        if (!GetProcessTimes(process, out creation, out exit, out kernel, out user))
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
        return (kernel + user) / 10000000.0;
    }
    public static IntPtr FindMainWindow(int process) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((window, parameter) => {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner != process) return true;
            var name = new StringBuilder(128);
            GetClassName(window, name, name.Capacity);
            if (name.ToString() != "TitanKernelObservatoryDashboard") return true;
            found = window;
            return false;
        }, IntPtr.Zero);
        return found;
    }
}
'@
}

$start = [Diagnostics.ProcessStartInfo]::new($binary)
$start.WorkingDirectory = $repository
$start.UseShellExecute = $false
$start.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
$start.CreateNoWindow = $true
if ($Workspace -eq 'Trace') {
    $start.ArgumentList.Add('--open')
    $start.ArgumentList.Add('Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl')
}
$start.ArgumentList.Add('--smoke-ms')
$start.ArgumentList.Add(([int]($DurationSeconds * 1000)).ToString())
$frameMetricsPath = [IO.Path]::ChangeExtension($destination, '.frames.json')
if ($CollectFrameMetrics) {
    $start.ArgumentList.Add('--ui-metrics')
    $start.ArgumentList.Add($frameMetricsPath)
}
$timer = [Diagnostics.Stopwatch]::StartNew()
$testProcess = [Diagnostics.Process]::Start($start)
$window = [IntPtr]::Zero
while ($timer.Elapsed.TotalSeconds -lt 8 -and -not $testProcess.HasExited) {
    $window = [TitanUiBenchmarkNative]::FindMainWindow($testProcess.Id)
    if ($window -ne [IntPtr]::Zero) { break }
    Start-Sleep -Milliseconds 20
}
if ($window -eq [IntPtr]::Zero) {
    throw "Test process $($testProcess.Id) did not create its main window."
}
$launchToWindowMs = $timer.Elapsed.TotalMilliseconds
[void][TitanUiBenchmarkNative]::SetWindowPos($window, [IntPtr]::Zero, 16, 16, $Width, $Height, 0x0014)
if ($PresentationState -eq 'Visible') {
    [void][TitanUiBenchmarkNative]::ShowWindowAsync($window, 4) # SW_SHOWNOACTIVATE
} elseif ($PresentationState -eq 'Minimized') {
    [void][TitanUiBenchmarkNative]::ShowWindowAsync($window, 6) # SW_MINIMIZE
} else {
    [void][TitanUiBenchmarkNative]::ShowWindowAsync($window, 0) # SW_HIDE
}
Start-Sleep -Seconds $WarmupSeconds
$bounds = [TitanUiBenchmarkNative+Rect]::new()
[void][TitanUiBenchmarkNative]::GetWindowRect($window, [ref]$bounds)
$wasVisible = [TitanUiBenchmarkNative]::IsWindowVisible($window)
$wasMinimized = [TitanUiBenchmarkNative]::IsIconic($window)
$wasForeground = [TitanUiBenchmarkNative]::GetForegroundWindow() -eq $window
$dpi = [TitanUiBenchmarkNative]::GetDpiForWindow($window)
$testProcess.Refresh()
$previousCpu = [TitanUiBenchmarkNative]::CpuSeconds($testProcess.Handle)
$previousWall = $timer.Elapsed.TotalSeconds
$samples = [Collections.Generic.List[object]]::new()
while (-not $testProcess.HasExited) {
    Start-Sleep -Seconds 1
    if ($testProcess.HasExited) { break }
    $testProcess.Refresh()
    $wall = $timer.Elapsed.TotalSeconds
    $cpu = [TitanUiBenchmarkNative]::CpuSeconds($testProcess.Handle)
    $elapsed = $wall - $previousWall
    $samples.Add([pscustomobject]@{
        ElapsedSeconds = $wall
        IntervalSeconds = $elapsed
        CpuSeconds = $cpu
        CpuPercentOfMachine = 100. * ($cpu - $previousCpu) / ($elapsed * [Environment]::ProcessorCount)
        WorkingSetBytes = $testProcess.WorkingSet64
        PrivateBytes = $testProcess.PrivateMemorySize64
        Handles = $testProcess.HandleCount
        Threads = $testProcess.Threads.Count
        Foreground = [TitanUiBenchmarkNative]::GetForegroundWindow() -eq $window
    })
    $previousWall = $wall
    $previousCpu = $cpu
    if ($wall -gt $DurationSeconds + 15) {
        throw "Test process $($testProcess.Id) exceeded its smoke deadline; investigate it separately."
    }
}
$testProcess.WaitForExit()
$result = [ordered]@{
    TimestampUtc = [DateTime]::UtcNow.ToString('o')
    Executable = $binary
    SHA256 = (Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash
    Revision = $Revision
    Workspace = $Workspace
    Arguments = @($start.ArgumentList)
    Source = $(if ($Workspace -eq 'Trace') { 'Repository ETL fixture' } else { 'Local counters; no collector feed' })
    RequestedPresentationState = $PresentationState
    VisibleAtSamplingStart = $wasVisible
    MinimizedAtSamplingStart = $wasMinimized
    ForegroundAtSamplingStart = $wasForeground
    WindowWidth = $bounds.Right - $bounds.Left
    WindowHeight = $bounds.Bottom - $bounds.Top
    Dpi = $dpi
    LogicalProcessors = [Environment]::ProcessorCount
    WindowsVersion = [Environment]::OSVersion.VersionString
    LaunchToNativeWindowMs = $launchToWindowMs
    RequestedSmokeSeconds = $DurationSeconds
    WarmupSeconds = $WarmupSeconds
    SampleCount = $samples.Count
    ExitCode = $testProcess.ExitCode
    CpuTimeProvider = 'Win32 GetProcessTimes'
    FrameMetricsRequested = [bool]$CollectFrameMetrics
    FrameMetrics = $(if ($CollectFrameMetrics -and (Test-Path -LiteralPath $frameMetricsPath)) {
        Get-Content -LiteralPath $frameMetricsPath -Raw | ConvertFrom-Json
    } else { $null })
    CpuPercentOfMachineMean = $(if ($samples.Count) { ($samples | Measure-Object CpuPercentOfMachine -Average).Average } else { $null })
    WorkingSetBytesMean = $(if ($samples.Count) { ($samples | Measure-Object WorkingSetBytes -Average).Average } else { $null })
    PrivateBytesMean = $(if ($samples.Count) { ($samples | Measure-Object PrivateBytes -Average).Average } else { $null })
    Samples = @($samples.ToArray())
}
$result | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $destination -Encoding utf8
$testProcess.Dispose()
[pscustomobject]@{
    Output = $destination
    Revision = $Revision
    Workspace = $Workspace
    State = $PresentationState
    StartupMs = [math]::Round($launchToWindowMs, 1)
    Samples = $samples.Count
    CpuPercentOfMachineMean = $result.CpuPercentOfMachineMean
    WorkingSetMiB = $result.WorkingSetBytesMean / 1MB
    PrivateMiB = $result.PrivateBytesMean / 1MB
    ExitCode = $result.ExitCode
}
