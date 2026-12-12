# Run with Windows PowerShell after build.ps1 -Portable, with ffmpeg.exe on PATH.
param([string] $Launcher = (Join-Path $PSScriptRoot '..\build\packages\SoundDesk.exe'))

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes, WindowsBase
Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;
public static class PlayerWindow {
    [DllImport("user32.dll")]
    private static extern IntPtr SendMessage(IntPtr hwnd, uint message, IntPtr wParam, IntPtr lParam);
    public static bool HasIcons(IntPtr hwnd) {
        const uint WM_GETICON = 0x007F;
        return SendMessage(hwnd, WM_GETICON, IntPtr.Zero, IntPtr.Zero) != IntPtr.Zero
            && SendMessage(hwnd, WM_GETICON, new IntPtr(1), IntPtr.Zero) != IntPtr.Zero;
    }
}
'@

function Wait-ForCondition([scriptblock] $Condition) {
    $timer = [Diagnostics.Stopwatch]::StartNew()
    do {
        if (& $Condition) { return }
        Start-Sleep -Milliseconds 50
    } while ($timer.ElapsedMilliseconds -lt 10000)
    throw "Timed out waiting for $Condition"
}

function Find-PlayerControl([string] $Id) {
    $condition = [Windows.Automation.PropertyCondition]::new([Windows.Automation.AutomationElement]::AutomationIdProperty, $Id)
    $window.FindFirst([Windows.Automation.TreeScope]::Descendants, $condition)
}

function Invoke-PlayerControl([string] $Id) {
    Wait-ForCondition { (Find-PlayerControl $Id).Current.IsEnabled }
    (Find-PlayerControl $Id).GetCurrentPattern([Windows.Automation.InvokePattern]::Pattern).Invoke()
}

function Start-TestPlayer([string] $Path) {
    $directory = if ([IO.Path]::IsPathRooted($Path)) { $PSScriptRoot } else { $folder }
    $bootstrap = Start-Process -FilePath $Launcher -ArgumentList ('"' + $Path + '"') -WorkingDirectory $directory -PassThru
    if (-not $bootstrap.WaitForExit(15000) -or $bootstrap.ExitCode) { throw 'Launcher failed' }
    return $bootstrap.Id
}

function New-TestTrack([string] $Seconds) {
    & ffmpeg.exe -v error -f lavfi -i 'anullsrc=r=48000:cl=stereo' -t $Seconds -metadata 'title=Embedded title' -y $file
    if ($LASTEXITCODE) { throw 'Could not generate test audio' }
}

function Find-SelectedTrack {
    foreach ($browser in $shell.Windows()) {
        if ($browser.Document.Folder.Self.Path -eq $folder -and $browser.Document.SelectedItems().Item(0).Path -eq $file) {
            return $browser
        }
    }
}

if (Get-Process -Name SoundDesk -ErrorAction Ignore) { throw 'Close Sound Desk before running the file activation test.' }
$folder = (New-Item -ItemType Directory -Path (Join-Path $env:TEMP ([guid]::NewGuid().ToString('N')))).FullName
$file = Join-Path $folder ("Mix, " + [char]0x0407 + " & take 1.wav")
$moved = Join-Path $folder 'moved.wav'
$renamed = Join-Path $folder 'renamed-during-loop.wav'
$shell = New-Object -ComObject Shell.Application
$previous = @($shell.Windows() | ForEach-Object { $_.HWND })
$player = $null
try {
    New-TestTrack 1
    $launcherId = Start-TestPlayer $file
    $child = Get-CimInstance Win32_Process -Filter "Name='SoundDesk.exe' AND ParentProcessId=$launcherId"
    $player = Get-Process -Id $child.ProcessId
    Wait-ForCondition { $player.Refresh(); $player.MainWindowHandle -ne 0 }
    $window = [Windows.Automation.AutomationElement]::FromHandle($player.MainWindowHandle)
    Wait-ForCondition { (Find-PlayerControl 'PlayerStatus').Current.Name -eq 'Finished' }
    if (-not [PlayerWindow]::HasIcons($player.MainWindowHandle)) { throw 'Missing small or large window icon' }
    if ((Find-PlayerControl 'TrackTitle').Current.Name -ne 'Embedded title') { throw 'Missing test metadata' }
    $loop = (Find-PlayerControl 'Loop').GetCurrentPattern([Windows.Automation.TogglePattern]::Pattern)
    if ($loop.Current.ToggleState -ne 'Off') { throw 'Loop should start off' }

    Invoke-PlayerControl 'FileActions'
    Wait-ForCondition { (Find-PlayerControl 'OpenWith').Current.IsEnabled }
    Invoke-PlayerControl 'ShowInExplorer'
    Wait-ForCondition { $null -ne (Find-SelectedTrack) }
    $explorer = Find-SelectedTrack
    if ($explorer.HWND -notin $previous) { $explorer.Quit() }

    $range = (Find-PlayerControl 'Seek').GetCurrentPattern([Windows.Automation.RangeValuePattern]::Pattern)
    if ($range.Current.Maximum -ne 1) { throw 'Unexpected original duration' }
    New-TestTrack 16
    Invoke-PlayerControl 'Play'
    Wait-ForCondition { (Find-PlayerControl 'PlayerStatus').Current.Name -eq 'Playing' -and $range.Current.Maximum -eq 16 }
    Invoke-PlayerControl 'Play'
    Wait-ForCondition { (Find-PlayerControl 'PlayerStatus').Current.Name -eq 'Paused' }
    Move-Item -LiteralPath $file -Destination $moved
    Invoke-PlayerControl 'FileActions'
    Invoke-PlayerControl 'OpenWith'
    Wait-ForCondition { (Find-PlayerControl 'PlayerStatus').Current.Name -notin @('', 'Paused') }
    New-TestTrack 8
    $range.SetValue(3)
    Wait-ForCondition { (Find-PlayerControl 'PlayerStatus').Current.Name -eq 'Paused' -and $range.Current.Maximum -eq 8 }
    'File actions, missing file handling and timeline refresh passed.'

    $range.SetValue(7.7)
    Wait-ForCondition { $range.Current.Value -gt 7.6 }
    Start-Sleep -Milliseconds 300
    Move-Item -LiteralPath $file -Destination $renamed
    $loop.Toggle()
    Wait-ForCondition { $loop.Current.ToggleState -eq 'On' }
    Start-Sleep -Milliseconds 450
    if ((Find-PlayerControl 'PlayerStatus').Current.Name -ne 'Paused' -or $range.Current.Value -lt 7.6) {
        throw 'Enabling loop moved the paused playhead'
    }
    Invoke-PlayerControl 'Play'
    Wait-ForCondition { (Find-PlayerControl 'PlayerStatus').Current.Name -eq 'Playing' -and $range.Current.Value -lt 1 }
    Move-Item -LiteralPath $renamed -Destination $file
    $loop.Toggle()
    Wait-ForCondition { $loop.Current.ToggleState -eq 'Off' }
    $range.SetValue(7.7)
    Wait-ForCondition { (Find-PlayerControl 'PlayerStatus').Current.Name -eq 'Finished' }

    New-TestTrack '0.25'
    $loop.Toggle()
    Wait-ForCondition { $loop.Current.ToggleState -eq 'On' }
    Invoke-PlayerControl 'Play'
    Wait-ForCondition { $range.Current.Maximum -eq 0.25 -and (Find-PlayerControl 'PlayerStatus').Current.Name -eq 'Playing' }
    Start-Sleep -Milliseconds 900
    if ((Find-PlayerControl 'PlayerStatus').Current.Name -ne 'Playing' -or $range.Current.Value -ge 0.25) {
        throw 'Short clip did not repeat'
    }
    $loop.Toggle()
    Wait-ForCondition { (Find-PlayerControl 'PlayerStatus').Current.Name -eq 'Finished' }
    'Looping through a rename, paused seeking, short clips and stopping at the end passed.'

    Invoke-PlayerControl 'Edit'
    Wait-ForCondition { (Find-PlayerControl 'Preview').Current.IsEnabled }
    Invoke-PlayerControl 'Edit'
    [void](Start-TestPlayer $moved)
    Wait-ForCondition { $range.Current.Maximum -eq 16 -and (Find-PlayerControl 'PlayerStatus').Current.Name -eq 'Playing' }
    [void](Start-TestPlayer ([IO.Path]::GetFileName($file)))
    Wait-ForCondition { $range.Current.Maximum -eq 0.25 -and (Find-PlayerControl 'PlayerStatus').Current.Name -eq 'Finished' }
    'First editor use and subsequent file activations in the original window passed.'
} finally {
    if ($player -and -not $player.HasExited) {
        [void]$player.CloseMainWindow()
        [void]$player.WaitForExit(3000)
    }
    if (Test-Path -LiteralPath $file) { Remove-Item -LiteralPath $file }
    if (Test-Path -LiteralPath $moved) { Remove-Item -LiteralPath $moved }
    if (Test-Path -LiteralPath $renamed) { Remove-Item -LiteralPath $renamed }
    [IO.Directory]::Delete($folder)
}
