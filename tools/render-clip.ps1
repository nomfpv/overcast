<#
Renders a short video clip of the kinetic lyrics from the built-in demo song.
Usage: tools\render-clip.ps1 [-Exe build\dev\overcast.exe] [-Level calm|mid|hard] [-Song 0] [-Start 8] [-Seconds 10] [-Out clip.mp4] [-Fps 60]
Writes <Out> (H.264, yuv420p, crf 18) and <Out without .mp4>_sheet.png (12 evenly spaced frames, 4x3 contact sheet).
Frames are rendered with a fixed 1/60 s simulated step (one file per frame, the lyric layer with its post pass over a
plain background); -Fps must divide 60 (60, 30, 20, 15 ...) and just keeps every (60/Fps)th frame.
#>
param(
    [string]$Exe = "build\dev\overcast.exe",
    [ValidateSet("calm", "mid", "hard")][string]$Level = "hard",
    [int]$Song = 0,
    [double]$Start = 0,
    [double]$Seconds = 10,
    [string]$Out = "clip.mp4",
    [int]$Fps = 30,
    [double]$Scale = 0.5,   # frame size: 0.5 = half (1280x720 on a 2560x1440 screen), 0.25, or 1 for full size
    [ValidateSet("bmp", "png")][string]$Format = "bmp"   # bmp costs almost nothing to write; png only for final stills
)
$ErrorActionPreference = "Stop"
$root = Split-Path $PSScriptRoot -Parent
if (-not [IO.Path]::IsPathRooted($Exe)) { $Exe = Join-Path $root $Exe }
if (-not [IO.Path]::IsPathRooted($Out)) { $Out = Join-Path (Get-Location) $Out }
if (-not (Test-Path $Exe)) { throw "exe not found: $Exe" }
if ($Fps -le 0 -or 60 % $Fps -ne 0) { throw "-Fps must divide 60" }
$stride = 60 / $Fps
$count = [int][math]::Round($Seconds * $Fps)
$outDir = Split-Path $Out -Parent
New-Item -ItemType Directory -Force $outDir | Out-Null
$tmp = Join-Path ([IO.Path]::GetTempPath()) ("overcast-clip-" + [guid]::NewGuid().ToString("N").Substring(0, 8))
New-Item -ItemType Directory $tmp | Out-Null
try {
    # plain dark background for the dump (the layer is composited over it)
    $bg = Join-Path $tmp "bg.png"
    & ffmpeg -v error -y -f lavfi -i "color=c=0x1c1e26:s=1920x1080:d=1" -frames:v 1 $bg
    $frames = Join-Path $tmp "f"; New-Item -ItemType Directory $frames | Out-Null
    $env:OVERCAST_LYRICS_DUMP_SCALE = "$Scale"; $env:OVERCAST_LYRICS_DUMP_FMT = $Format
    $env:OVERCAST_LYRICS_DUMP = "$frames|$bg|0|-$stride|$count"
    $sw = [Diagnostics.Stopwatch]::StartNew()
    $runSeconds = $Seconds + 2   # the run ends by simulated time; the dump itself stops after $count frames
    $args = @("--snapshot", (Join-Path $tmp "s.png"), "--demo", $Level, "--demo-start", "$Start", "--demo-song", "$Song", "--seconds", "$runSeconds", "--frames", "1")
    for ($try = 1; $try -le 2; $try++) {   # one retry: a run was once cut short for no visible reason
        Get-ChildItem $frames -Filter "l_*.$Format" | Remove-Item
        Start-Process -FilePath $Exe -ArgumentList $args -Wait -WindowStyle Hidden | Out-Null
        if (@(Get-ChildItem $frames -Filter "l_*.$Format").Count -eq $count) { break }
        Write-Host "run $try produced a wrong frame count, retrying"
    }
    $sw.Stop()
    Remove-Item Env:\OVERCAST_LYRICS_DUMP, Env:\OVERCAST_LYRICS_DUMP_SCALE, Env:\OVERCAST_LYRICS_DUMP_FMT
    $got = @(Get-ChildItem $frames -Filter "l_*.$Format").Count
    if ($got -ne $count) { throw "expected $count frames, got $got" }
    Write-Host ("rendered {0} frames in {1:N1} s" -f $got, $sw.Elapsed.TotalSeconds)
    & ffmpeg -v error -y -framerate $Fps -i (Join-Path $frames "l_%05d.$Format") -c:v libx264 -preset medium -crf 18 -pix_fmt yuv420p -movflags +faststart $Out
    if ($LASTEXITCODE) { throw "ffmpeg encode failed" }
    $sheet = [IO.Path]::ChangeExtension($Out, $null).TrimEnd('.') + "_sheet.png"
    $sel = "select='not(mod(n\,$([math]::Max(1, [int][math]::Floor($count / 12)))))',scale=480:-1,tile=4x3"
    & ffmpeg -v error -y -framerate $Fps -i (Join-Path $frames "l_%05d.$Format") -vf $sel -frames:v 1 $sheet
    if ($LASTEXITCODE) { throw "ffmpeg sheet failed" }
    Write-Host "video: $Out"
    Write-Host "sheet: $sheet"
} finally {
    Remove-Item Env:\OVERCAST_LYRICS_DUMP, Env:\OVERCAST_LYRICS_DUMP_SCALE, Env:\OVERCAST_LYRICS_DUMP_FMT -ErrorAction SilentlyContinue
    Remove-Item -Recurse -Force $tmp -ErrorAction SilentlyContinue
}
