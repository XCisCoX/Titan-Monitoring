[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Executable,
    [string] $EvidenceDirectory = "$PSScriptRoot\..\evidence\keyboard",
    [ValidateRange(640, 3840)] [int] $Width = 1280,
    [ValidateRange(480, 2160)] [int] $Height = 720,
    [switch] $ProfilesOnly
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if ($PSVersionTable.PSVersion.Major -lt 7) { throw 'Use PowerShell 7 or later.' }
Add-Type -AssemblyName System.Drawing
if (-not ('TitanUiInteractionNative' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
using System.Text;
public static class TitanUiInteractionNative {
    public delegate bool EnumCallback(IntPtr window, IntPtr parameter);
    [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] public struct MouseInput { public int x,y; public uint data,flags,time; public UIntPtr extra; }
    [StructLayout(LayoutKind.Sequential)] public struct KeyInput { public ushort key,scan; public uint flags,time; public UIntPtr extra; }
    [StructLayout(LayoutKind.Explicit)] public struct InputUnion {
        [FieldOffset(0)] public MouseInput mouse;
        [FieldOffset(0)] public KeyInput key;
    }
    [StructLayout(LayoutKind.Sequential)] public struct Input { public uint type; public InputUnion data; }
    [DllImport("user32.dll")] public static extern bool EnumWindows(EnumCallback callback, IntPtr parameter);
    [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
    [DllImport("user32.dll", CharSet=CharSet.Unicode)] public static extern int GetClassName(IntPtr window, StringBuilder text, int length);
    [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window, int command);
    [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);
    [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr window, out Rect bounds);
    [DllImport("user32.dll")] public static extern bool PrintWindow(IntPtr window, IntPtr context, uint flags);
    [DllImport("user32.dll")] public static extern short GetAsyncKeyState(int key);
    [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window, uint message, IntPtr wparam, IntPtr lparam);
    [DllImport("user32.dll", SetLastError=true)] public static extern uint SendInput(uint count, Input[] input, int size);
    public static IntPtr FindMainWindow(int process) {
        IntPtr found = IntPtr.Zero;
        EnumWindows((window, parameter) => {
            uint owner;
            GetWindowThreadProcessId(window, out owner);
            if (owner != process) return true;
            var name = new StringBuilder(128);
            GetClassName(window, name, name.Capacity);
            if (name.ToString() != "TitanKernelObservatoryDashboard") return true;
            found = window; return false;
        }, IntPtr.Zero);
        return found;
    }
    public static int ForegroundProcess() {
        uint owner;
        GetWindowThreadProcessId(GetForegroundWindow(), out owner);
        return (int)owner;
    }
    public static void Key(int key, bool up) {
        var input = new Input { type=1, data=new InputUnion { key=new KeyInput {key=(ushort)key, flags=up?2u:0u} } };
        if (SendInput(1, new[]{input}, Marshal.SizeOf<Input>()) != 1)
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
    }
    public static void Text(string text) {
        foreach (char character in text) {
            var input = new Input { type=1, data=new InputUnion {key=new KeyInput {scan=character, flags=4u}} };
            if (SendInput(1, new[]{input}, Marshal.SizeOf<Input>()) != 1)
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
            input.data.key.flags = 6;
            if (SendInput(1, new[]{input}, Marshal.SizeOf<Input>()) != 1)
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
        }
    }
}
'@
}

$repository = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..\..'))
$binary = (Resolve-Path -LiteralPath $Executable).Path
$evidence = [IO.Path]::GetFullPath($EvidenceDirectory)
$null = New-Item -ItemType Directory -Force -Path $evidence
$profile = Join-Path $repository ('build-ui-ux\interaction-profile-' + [Guid]::NewGuid().ToString('N'))
$profileDirectory = Join-Path $profile 'TitanObservatory'
$null = New-Item -ItemType Directory -Force -Path $profileDirectory
$preferences = Join-Path $profileDirectory 'workspace.ini'
$records = [Collections.Generic.List[object]]::new()
$testProcess = $null
$window = [IntPtr]::Zero
$heldKeys = [Collections.Generic.HashSet[int]]::new()

function Assert-TestForeground {
    if (-not $testProcess -or $testProcess.HasExited -or
        [TitanUiInteractionNative]::ForegroundProcess() -ne $testProcess.Id) {
        throw 'Input stopped because this test process does not own the foreground window.'
    }
}
function Invoke-TestChord([int[]] $Keys) {
    Assert-TestForeground
    try {
        foreach ($key in $Keys) {
            [TitanUiInteractionNative]::Key($key, $false)
            [void]$heldKeys.Add($key)
        }
        Start-Sleep -Milliseconds 60
    } finally {
        for ($index = $Keys.Count - 1; $index -ge 0; --$index) {
            [TitanUiInteractionNative]::Key($Keys[$index], $true)
            [void]$heldKeys.Remove($Keys[$index])
        }
    }
    Start-Sleep -Milliseconds 250
}
function Write-TestText([string] $Text) {
    Assert-TestForeground
    [TitanUiInteractionNative]::Text($Text)
    Start-Sleep -Milliseconds 250
}
function Capture-TestWindow([string] $Name) {
    $bounds = [TitanUiInteractionNative+Rect]::new()
    [void][TitanUiInteractionNative]::GetWindowRect($window, [ref]$bounds)
    $bitmap = [Drawing.Bitmap]::new($bounds.Right-$bounds.Left, $bounds.Bottom-$bounds.Top)
    $graphics = [Drawing.Graphics]::FromImage($bitmap)
    try {
        $context = $graphics.GetHdc()
        try {
            if (-not [TitanUiInteractionNative]::PrintWindow($window,$context,2)) {
                throw 'PrintWindow could not capture the owned test window.'
            }
        } finally { $graphics.ReleaseHdc($context) }
        $path = Join-Path $evidence ($Name + '.png')
        $bitmap.Save($path, [Drawing.Imaging.ImageFormat]::Png)
        return $path
    } finally { $graphics.Dispose(); $bitmap.Dispose() }
}
function Read-SavedPage {
    if (-not (Test-Path -LiteralPath $preferences)) { return -1 }
    $content = [IO.File]::ReadAllText($preferences)
    $match = [regex]::Match($content, '(?m)^page\s+(\d+)')
    return $(if ($match.Success) { [int]$match.Groups[1].Value } else { -1 })
}
function Assert-SavedPage([int] $Expected, [string] $Action) {
    $actual = Read-SavedPage
    $records.Add([pscustomobject]@{Action=$Action; ExpectedPage=$Expected; ActualSavedPage=$actual; Passed=($actual -eq $Expected)})
    if ($actual -ne $Expected) { throw "$Action saved page $actual; expected $Expected. Inspect screenshots." }
}
function Start-TestWindow([string] $Name, [bool] $Dark, [int] $Density) {
    @("dark $([int]$Dark)","density $Density",'collapsed 0','inspector 340','page 6') |
        Set-Content -LiteralPath $preferences -Encoding utf8
    $start = [Diagnostics.ProcessStartInfo]::new($binary)
    $start.UseShellExecute = $false
    $start.CreateNoWindow = $true
    $start.WindowStyle = [Diagnostics.ProcessWindowStyle]::Hidden
    $start.WorkingDirectory = $repository
    $start.Environment['LOCALAPPDATA'] = $profile
    foreach ($argument in @('--settings','--smoke-ms','30000','--ui-metrics',(Join-Path $evidence ($Name+'-frames.json')))) {
        $start.ArgumentList.Add($argument)
    }
    $script:testProcess = [Diagnostics.Process]::Start($start)
    $script:window = [IntPtr]::Zero
    $timer = [Diagnostics.Stopwatch]::StartNew()
    while ($timer.Elapsed.TotalSeconds -lt 8 -and -not $testProcess.HasExited) {
        $script:window = [TitanUiInteractionNative]::FindMainWindow($testProcess.Id)
        if ($window -ne [IntPtr]::Zero) { break }
        Start-Sleep -Milliseconds 40
    }
    if ($window -eq [IntPtr]::Zero) { throw 'Test main window was not created.' }
    [void][TitanUiInteractionNative]::ShowWindow($window,4)
    [void][TitanUiInteractionNative]::SetWindowPos($window,[IntPtr](-1),16,16,$Width,$Height,0x0050)
    if (-not $ProfilesOnly) { [void][TitanUiInteractionNative]::SetForegroundWindow($window) }
    Start-Sleep -Milliseconds 600
    if (-not $ProfilesOnly) { Assert-TestForeground }
}
function Stop-TestWindow {
    if ($testProcess -and -not $testProcess.HasExited -and $window -ne [IntPtr]::Zero) {
        [void][TitanUiInteractionNative]::PostMessage($window,0x0010,[IntPtr]::Zero,[IntPtr]::Zero)
        if (-not $testProcess.WaitForExit(6000)) { throw "Owned test process $($testProcess.Id) did not close." }
    }
    if ($testProcess) {
        $testProcess.Refresh()
        $records.Add([pscustomobject]@{Action='Owned test shutdown';ExitCode=$testProcess.ExitCode;Passed=($testProcess.ExitCode -eq 0)})
        $testProcess.Dispose()
    }
    $script:testProcess = $null
    $script:window = [IntPtr]::Zero
}

try {
    foreach ($key in @(0x10,0x11,0x12,0x5B,0x5C)) {
        if ([TitanUiInteractionNative]::GetAsyncKeyState($key) -band 0x8000) {
            throw 'A modifier key is already held; no input was injected.'
        }
    }
    Start-TestWindow 'keyboard-dark-compact' $true 1
    $null = Capture-TestWindow 'settings-dark-compact'
    if (-not $ProfilesOnly) {
    Invoke-TestChord @(0x11,0x4B) # Ctrl+K
    $null = Capture-TestWindow 'command-palette'
    Write-TestText 'Processes'
    Invoke-TestChord @(0x09) # Tab to the matching result.
    Invoke-TestChord @(0x0D)
    $null = Capture-TestWindow 'palette-processes'
    Assert-SavedPage 1 'Command palette -> Processes via keyboard'
    Invoke-TestChord @(0x11,0x34)
    $null = Capture-TestWindow 'shortcut-timeline'
    Assert-SavedPage 3 'Ctrl+4 -> Live timeline'
    Invoke-TestChord @(0x11,0x31)
    Assert-SavedPage 0 'Ctrl+1 -> Overview'
    Invoke-TestChord @(0x11,0x46)
    Write-TestText 'Titan'
    Invoke-TestChord @(0x0D)
    $null = Capture-TestWindow 'global-search-processes'
    Assert-SavedPage 1 'Ctrl+F search -> Processes'
    Invoke-TestChord @(0x11,0x4B)
    $null = Capture-TestWindow 'palette-before-escape'
    Invoke-TestChord @(0x1B)
    $null = Capture-TestWindow 'palette-after-escape'
    }
    Stop-TestWindow

    Start-TestWindow 'settings-light-comfortable' $false 0
    $null = Capture-TestWindow 'settings-light-comfortable'
    Stop-TestWindow
    Start-TestWindow 'settings-dark-expert' $true 2
    $null = Capture-TestWindow 'settings-dark-expert'
    Stop-TestWindow
} catch {
    $records.Add([pscustomobject]@{Action='Harness execution';Passed=$false;Error=$_.Exception.Message})
    throw
} finally {
    # Release only modifiers used by this test, then close only its own process.
    foreach ($key in @($heldKeys)) {
        [TitanUiInteractionNative]::Key($key,$true)
        [void]$heldKeys.Remove($key)
    }
    try { Stop-TestWindow } catch { $records.Add([pscustomobject]@{Action='Owned test shutdown';Passed=$false;Error=$_.Exception.Message}) }
    [ordered]@{
        TimestampUtc=[DateTime]::UtcNow.ToString('o')
        Executable=$binary
        SHA256=(Get-FileHash -LiteralPath $binary -Algorithm SHA256).Hash
        IsolatedLocalAppData=$profile
        Width=$Width;Height=$Height
        Scope='Keyboard navigation and isolated appearance profiles; no collector feed or privileged actions'
        ProfilesOnly=[bool]$ProfilesOnly
        AppearanceProfiles='Settings screenshots load actual isolated preferences; they do not prove mouse interaction with each appearance control.'
        Records=@($records.ToArray())
        VisualReview='Screenshots require human/agent review; injection or saved-page checks alone do not prove visual correctness.'
    } | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath (Join-Path $evidence 'interaction-report.json') -Encoding utf8
}
