# Runs the built game for -Seconds, stops it, and prints the log.
# usage: tools\try.ps1 [-Seconds 40] [-Tail 60] [-DumpAt 20,35]
#   -DumpAt  seconds after launch at which F3 is sent to the game window: the runtime then logs every guest thread's
#            stack (and captures a frame when XBE_CAPTURE_DIR is set), which shows where a silent game is waiting
param([int]$Seconds = 40, [int]$Tail = 60, [int[]]$DumpAt = @())
Add-Type @'
using System; using System.Runtime.InteropServices;
public class Native { [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr h, uint msg, IntPtr w, IntPtr l); }
'@
$out = Join-Path $PSScriptRoot '..\out\build\release'
$env:XBE_VERBOSE = '1'
$watch = [Diagnostics.Stopwatch]::StartNew()
$p = Start-Process -FilePath (Join-Path $out 'Riddick.exe') -WorkingDirectory $out -PassThru
foreach ($at in ($DumpAt | Sort-Object)) {
    $wait = [int]($at * 1000 - $watch.ElapsedMilliseconds)
    if ($wait -gt 0 -and $p.WaitForExit($wait)) { break }
    $p.Refresh()
    if ($p.MainWindowHandle -ne [IntPtr]::Zero) {
        [void][Native]::PostMessage($p.MainWindowHandle, 0x100, [IntPtr]0x72, [IntPtr]0)   # WM_KEYDOWN VK_F3
        [void][Native]::PostMessage($p.MainWindowHandle, 0x101, [IntPtr]0x72, [IntPtr]0)
    } else { 'no game window to send F3 to' }
}
$null = $p.WaitForExit([Math]::Max(1000, $Seconds * 1000 - $watch.ElapsedMilliseconds))
if (-not $p.HasExited) { "still running, stopping"; Stop-Process -Id $p.Id -Force } else { "exited by itself, code 0x{0:X8}" -f $p.ExitCode }
Start-Sleep 1
Get-Content (Join-Path $out 'logs\riddick.log') -Tail $Tail | ForEach-Object { $_.Substring(0, [Math]::Min(240, $_.Length)) }
