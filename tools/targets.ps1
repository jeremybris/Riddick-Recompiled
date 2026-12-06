# Converts the render target snapshots (NNNN_address.bmp) of the newest captured frame to capture\t_*.png
Add-Type -AssemblyName System.Drawing
$d = Join-Path $PSScriptRoot '..\out\build\release\capture'
$f = (Get-ChildItem $d -Directory | Sort-Object Name | Select-Object -Last 1).FullName
Get-ChildItem $d -Filter 't_*.png' | Remove-Item
Get-ChildItem $f -Filter '*.bmp' | Where-Object { $_.Name -match '^\d{4}_' } | ForEach-Object {
    $b = [System.Drawing.Image]::FromFile($_.FullName); $o = "t_$($_.BaseName).png"
    $b.Save((Join-Path $d $o), [System.Drawing.Imaging.ImageFormat]::Png); "$o $($b.Width)x$($b.Height)"; $b.Dispose()
}
