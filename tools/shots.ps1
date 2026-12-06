# Converts every captured frame's final.bmp under out\build\release\capture to capture\shot_<n>.png
Add-Type -AssemblyName System.Drawing
$d = Join-Path $PSScriptRoot '..\out\build\release\capture'
$n = 0
Get-ChildItem $d -Directory | Sort-Object Name | ForEach-Object {
    $src = Join-Path $_.FullName 'final.bmp'
    if (Test-Path $src) {
        $b = [System.Drawing.Image]::FromFile($src); $b.Save((Join-Path $d "shot_$n.png"), [System.Drawing.Imaging.ImageFormat]::Png); $b.Dispose()
        $draws = (Select-String -Path (Join-Path $_.FullName 'frame.txt') -Pattern '^\d{4} draw').Count
        "shot_$n.png  $($_.Name)  $draws draws"
        $n++
    }
}
