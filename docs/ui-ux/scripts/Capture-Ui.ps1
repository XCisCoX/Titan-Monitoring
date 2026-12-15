param(
    [string] $Executable = "$PSScriptRoot\..\..\..\build-full\cmake-portable-Release\bin\TitanDashboard.exe",
    [ValidateSet('before','after')] [string] $Phase = 'after',
    [ValidateSet('dark','light')] [string] $Theme = 'dark',
    [ValidateSet('comfortable','compact','expert')] [string] $Density = 'compact',
    [switch] $Collapsed,
    [string] $Suffix = '',
    [string] $Report = '',
    [uint32] $ReportProcessId = 7001,
    [int] $Width = 1280,
    [int] $Height = 800,
    [ValidateRange(1,60)] [int] $WarmupSeconds = 4,
    [string[]] $Screens = @('overview','processes','network','timeline','drivers','process-details','driver-details','diagnostics','settings')
)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
if (-not ('TitanUiCapture' -as [type])) {
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class TitanUiCapture {
    private delegate bool EnumCallback(IntPtr h,IntPtr l);
    [DllImport("user32.dll")] private static extern bool EnumWindows(EnumCallback callback,IntPtr l);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr h,out uint pid);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] private static extern int GetClassName(IntPtr h,System.Text.StringBuilder text,int length);
    public static IntPtr WindowForProcess(int pid) {
        IntPtr found=IntPtr.Zero;
        EnumWindows((h,l)=> {
            uint owner; GetWindowThreadProcessId(h,out owner);
            if(owner!=pid) return true;
            var name=new System.Text.StringBuilder(128); GetClassName(h,name,name.Capacity);
            if(name.ToString()!="TitanKernelObservatoryDashboard") return true;
            found=h; return false;
        },IntPtr.Zero);
        return found;
    }
    [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left,Top,Right,Bottom; }
    [StructLayout(LayoutKind.Sequential)] public struct Point { public int X,Y; }
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool GetCursorPos(out Point point);
    [DllImport("user32.dll")] public static extern bool SetCursorPos(int x,int y);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out Rect r);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr h, IntPtr after, int x,int y,int w,int hgt,uint flags);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h,int cmd);
    [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr h);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr h, IntPtr dc,uint flags);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h,uint msg,IntPtr w,IntPtr l);
    [DllImport("user32.dll")] public static extern int GetSystemMetrics(int index);
}
'@
}
$repository = [IO.Path]::GetFullPath("$PSScriptRoot\..\..\..")
$destination = Join-Path $repository "docs\ui-ux\screenshots\$Phase"
New-Item -ItemType Directory -Force -Path $destination | Out-Null
$exePath = (Resolve-Path -LiteralPath $Executable).Path
$reportMode = [IO.Path]::GetFileName($exePath) -ieq 'TitanReportViewer.exe'
$reportPath = if ($Report) { (Resolve-Path -LiteralPath $Report).Path } else { '' }
$revision = (& git -C $repository rev-parse --short HEAD) 2>$null
$revision = if ($revision) { "$revision+working-tree" } else { 'unrecorded' }
$suffixLabel = if (-not $Suffix) { '' } elseif ($Suffix.StartsWith('-')) { $Suffix } else { "-$Suffix" }
# Each screen captures with an isolated profile: the saved page selects the
# workspace deterministically, and the user's own preferences are never read or
# written. Application arguments only add the recording/inspection inputs.
$screenSpecs = @{
    overview        = @{ page = 0; arguments = @() }
    processes       = @{ page = 1; arguments = @() }
    network         = @{ page = 2; arguments = @() }
    timeline        = @{ page = 3; arguments = @('--open','Documentation/Samples/PerfView-SelfDescribingSingleEvent.etl') }
    drivers         = @{ page = 4; arguments = @() }
    'process-details' = @{ page = 1; arguments = @('--inspect-pid',"$PID") }
    'driver-details'  = @{ page = 4; arguments = @('--inspect-driver','TitanMonitor.sys') }
    diagnostics     = @{ page = 5; arguments = @() }
    settings        = @{ page = 6; arguments = @() }
    capture         = @{ page = 0; arguments = @('--capture-options') }
}
$records = @()
$profile = Join-Path ([IO.Path]::GetTempPath()) ("titan-capture-" + [guid]::NewGuid().ToString('N'))
try {
foreach ($screen in $Screens) {
    if (-not $screenSpecs.ContainsKey($screen)) { throw "Unknown screen: $screen" }
    $spec = $screenSpecs[$screen]
    New-Item -ItemType Directory -Force -Path (Join-Path $profile 'TitanObservatory') | Out-Null
    $dark = if ($Theme -eq 'dark') { 1 } else { 0 }
    $densityValue = switch ($Density) { 'comfortable' { 0 } 'expert' { 2 } default { 1 } }
    $collapsedValue = if ($Collapsed) { 1 } else { 0 }
    $workspaceFile = if ($reportMode) { 'workspace-viewer.ini' } else { 'workspace.ini' }
    Set-Content -LiteralPath (Join-Path $profile "TitanObservatory\$workspaceFile") -Encoding ascii -Value @(
        "dark $dark", "density $densityValue", "collapsed $collapsedValue", 'inspector 340', "page $($spec.page)")
    $argsForScreen = @($spec.arguments) + @('--smoke-ms',"$([Math]::Max(25000, ($WarmupSeconds + 20) * 1000))")
    if ($reportPath) {
        $pageArguments = switch ($screen) {
            overview { @('--metric','0') }
            processes { @('--activity') }
            network { @('--network-activity') }
            timeline { @('--trace-overview') }
            drivers { @('--drivers') }
            diagnostics { @('--diagnostics') }
            settings { @('--settings') }
            'process-details' { @('--inspect-pid',"$ReportProcessId") }
            default { @() }
        }
        $argsForScreen = @('--report-viewer','--open',('"' + $reportPath + '"')) + @($pageArguments) + @('--smoke-ms','25000')
    }
    $started = [Diagnostics.Stopwatch]::StartNew()
    $previousProfile = $env:LOCALAPPDATA
    $env:LOCALAPPDATA = $profile
    try {
        $process = Start-Process -FilePath $exePath -ArgumentList $argsForScreen -WorkingDirectory $repository -WindowStyle Hidden -PassThru
    } finally {
        $env:LOCALAPPDATA = $previousProfile
    }
    $window = [IntPtr]::Zero
    $pointerWasParked = $false
    $pointerBefore = [TitanUiCapture+Point]::new()
    $pointerPark = [TitanUiCapture+Point]::new()
    try {
        while ($started.Elapsed.TotalSeconds -lt 12 -and -not $process.HasExited) {
            $process.Refresh()
            $window = [TitanUiCapture]::WindowForProcess($process.Id)
            if ($window -ne [IntPtr]::Zero) { break }
            Start-Sleep -Milliseconds 100
        }
        if ($window -eq [IntPtr]::Zero) { throw "No window for $screen" }
        $startupMs = $started.Elapsed.TotalMilliseconds
        $captureWidth = [Math]::Min($Width, [TitanUiCapture]::GetSystemMetrics(0) - 48)
        $captureHeight = [Math]::Min($Height, [TitanUiCapture]::GetSystemMetrics(1) - 80)
        # Only this test window is activated for its own runtime capture. No
        # other application is moved, closed or captured.
        [void][TitanUiCapture]::ShowWindow($window,5)
        [void][TitanUiCapture]::SetWindowPos($window,[IntPtr](-1),0,0,$captureWidth,$captureHeight,0x0040)
        [void][TitanUiCapture]::SetForegroundWindow($window)
        Start-Sleep -Seconds $WarmupSeconds
        $process.Refresh()
        if ($process.HasExited) { throw "Dashboard exited before capturing $screen (exit $($process.ExitCode)); requested warmup: $WarmupSeconds s." }
        if ([TitanUiCapture]::IsIconic($window)) {
            [void][TitanUiCapture]::ShowWindow($window,9)
            [void][TitanUiCapture]::SetWindowPos($window,[IntPtr](-1),0,0,$captureWidth,$captureHeight,0x0040)
            Start-Sleep -Milliseconds 350
        }
        $rectangle = [TitanUiCapture+Rect]::new()
        if (-not [TitanUiCapture]::GetWindowRect($window,[ref]$rectangle) -or
            $rectangle.Right-$rectangle.Left -lt 640 -or $rectangle.Bottom-$rectangle.Top -lt 480) {
            throw "Dashboard window has no valid capture bounds for $screen."
        }
        # Clear incidental hover tooltips only in our own foreground window.
        # Restore the pointer unless the user has moved it in the meantime.
        if ([TitanUiCapture]::GetForegroundWindow() -eq $window -and
            [TitanUiCapture]::GetCursorPos([ref]$pointerBefore)) {
            $pointerPark.X = $rectangle.Left + [int](($rectangle.Right-$rectangle.Left)/2)
            $pointerPark.Y = $rectangle.Top + 55
            $pointerWasParked = [TitanUiCapture]::SetCursorPos($pointerPark.X,$pointerPark.Y)
            Start-Sleep -Milliseconds 350
        }
        $bitmap = [Drawing.Bitmap]::new($rectangle.Right-$rectangle.Left,$rectangle.Bottom-$rectangle.Top)
        $graphics = [Drawing.Graphics]::FromImage($bitmap)
        try {
            $captureDc = $graphics.GetHdc()
            try {
                if (-not [TitanUiCapture]::PrintWindow($window,$captureDc,2)) { throw "PrintWindow failed for $screen" }
            } finally { $graphics.ReleaseHdc($captureDc) }
            $themeSuffix = if ($Theme -eq 'dark') { '' } else { '-light' }
            $file = Join-Path $destination "$screen$themeSuffix$suffixLabel-$($rectangle.Right-$rectangle.Left)x$($rectangle.Bottom-$rectangle.Top).png"
            $bitmap.Save($file,[Drawing.Imaging.ImageFormat]::Png)
        } finally { $graphics.Dispose(); $bitmap.Dispose() }
        $process.Refresh()
        $records += [pscustomobject]@{
            Screen="$screen$suffixLabel";Theme=$Theme;Density=$Density;Collapsed=[bool]$Collapsed
            File=$file.Substring($repository.Length+1);Executable=$exePath
            Revision=$revision;Width=$rectangle.Right-$rectangle.Left;Height=$rectangle.Bottom-$rectangle.Top
            WindowAvailableMs=[Math]::Round($startupMs,1);WorkingSetBytes=$process.WorkingSet64
            CapturedUtc=[DateTime]::UtcNow.ToString('o');Arguments=$argsForScreen
            WarmupSeconds=$WarmupSeconds
            DataMode= if($reportPath){'Recorded report; no live source'}elseif($screen -eq 'timeline'){'Repository ETL sample replay'}else{'Local counters; no service subscription'}
        }
        Write-Output "Captured $screen -> $file"
    } finally {
        if ($pointerWasParked) {
            $currentPointer = [TitanUiCapture+Point]::new()
            if ([TitanUiCapture]::GetCursorPos([ref]$currentPointer) -and
                $currentPointer.X -eq $pointerPark.X -and $currentPointer.Y -eq $pointerPark.Y) {
                [void][TitanUiCapture]::SetCursorPos($pointerBefore.X,$pointerBefore.Y)
            }
        }
        if ($window -ne [IntPtr]::Zero) {
            [void][TitanUiCapture]::SetWindowPos($window,[IntPtr](-2),0,0,0,0,0x0013)
            [void][TitanUiCapture]::PostMessage($window,0x0010,[IntPtr]::Zero,[IntPtr]::Zero)
        }
        if (-not $process.WaitForExit(10000)) { $process.Kill(); $process.WaitForExit() }
        $process.Dispose()
    }
}
$themeSuffix = if ($Theme -eq 'dark') { '' } else { '-light' }
$manifestPath = Join-Path $destination "capture-$Width`x$Height$themeSuffix.json"
$previous = if (Test-Path -LiteralPath $manifestPath) { @(Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json) } else { @() }
$replaced = @($Screens | ForEach-Object { "$_$suffixLabel" })
@($previous | Where-Object { ("" + $_.Screen) -notin $replaced }) + @($records) |
    ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $manifestPath -Encoding utf8
} finally {
    $resolvedProfile = [IO.Path]::GetFullPath($profile)
    $expectedRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath()).TrimEnd('\') + '\'
    if (-not $resolvedProfile.StartsWith($expectedRoot, [StringComparison]::OrdinalIgnoreCase) -or
        [IO.Path]::GetFileName($resolvedProfile) -notmatch '^titan-capture-[0-9a-f]{32}$') {
        throw "Refusing to remove unexpected UI test profile: $resolvedProfile"
    }
    Remove-Item -LiteralPath $profile -Recurse -Force -ErrorAction SilentlyContinue
}
