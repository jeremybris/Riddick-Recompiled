# live test driver: tools\live.ps1 start | press <NAME> | shot | stop    (restores the save backup on stop)
param([string]$Cmd, [string]$Arg)
Add-Type @'
using System; using System.Runtime.InteropServices;
public class Native2 { [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l); }
'@
Add-Type -AssemblyName System.Drawing
$root = Join-Path $PSScriptRoot '..'
$out = Join-Path $root 'out\build\release'
$live = Join-Path $out 'live_press.txt'
if ($Cmd -eq 'start') {
    $env:XBE_VERBOSE = '1'; $env:XBE_CAPTURE_DIR = 'live'; $env:RIDDICK_INPUT_LIVE = $live
    Remove-Item (Join-Path $out 'live') -Recurse -Force -ErrorAction SilentlyContinue
    Start-Process -FilePath (Join-Path $out 'Riddick.exe') -WorkingDirectory $out | Out-Null
    'started'
} elseif ($Cmd -eq 'press') {
    Set-Content -Path $live -Value $Arg -Encoding ascii; "pressed $Arg"
} elseif ($Cmd -eq 'shot') {
    $p = Get-Process Riddick -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $p) { 'not running'; exit }
    $before = @(Get-ChildItem (Join-Path $out 'live') -Directory -ErrorAction SilentlyContinue).Count
    [void][Native2]::PostMessage($p.MainWindowHandle, 0x100, [IntPtr]0x72, [IntPtr]0)
    [void][Native2]::PostMessage($p.MainWindowHandle, 0x101, [IntPtr]0x72, [IntPtr]0)
    Start-Sleep -Milliseconds 2500
    $d = Get-ChildItem (Join-Path $out 'live') -Directory | Sort-Object Name | Select-Object -Last 1
    $b = [System.Drawing.Image]::FromFile((Join-Path $d.FullName 'final.bmp'))
    $b.Save((Join-Path $out 'live\shot.png'), [System.Drawing.Imaging.ImageFormat]::Png); $b.Dispose()
    $draws = (Select-String -Path (Join-Path $d.FullName 'frame.txt') -Pattern '^\d{4} draw').Count
    "$($d.Name) $draws draws"
} elseif ($Cmd -eq 'stop') {
    Get-Process Riddick -ErrorAction SilentlyContinue | Stop-Process -Force
    Start-Sleep 1
    Remove-Item (Join-Path $out 'hdd\E\UDATA') -Recurse -Force
    Copy-Item (Join-Path $root 'save-backup\UDATA_dec6c') (Join-Path $out 'hdd\E\UDATA') -Recurse
    'stopped, save restored'
}
