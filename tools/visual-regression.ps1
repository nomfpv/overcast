# Visual regression test harness for overcast.
# Runs offscreen --snapshot across key presets + --ui-snapshot, checks exit codes and HLSL logs,
# and optionally compares mean absolute pixel difference against a saved baseline directory.
param(
    [string]$Exe = "$PSScriptRoot\..\build\Release\overcast.exe",
    [string]$OutDir = "$env:TEMP\overcast-visreg",
    [string]$BaselineDir = "",
    [switch]$SaveBaseline,
    [double]$MaxMae = 6.0
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path $Exe)) { throw "Executable not found: $Exe" }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$cases = @(
    @{ Name = "rain_glass";     Args = @("--preset", "2",  "--viewability", "0.15", "--seconds", "2", "--fixed-step", "--no-lyrics") },
    @{ Name = "thunderstorm";   Args = @("--preset", "4",  "--viewability", "0.15", "--seconds", "2", "--fixed-step", "--no-lyrics", "--strike-at", "1.9") },
    @{ Name = "blizzard_frost"; Args = @("--preset", "8",  "--viewability", "0.15", "--seconds", "3", "--fixed-step", "--no-lyrics", "--frost-age", "160") },
    @{ Name = "hail";           Args = @("--preset", "10", "--viewability", "0.15", "--seconds", "2", "--fixed-step", "--no-lyrics") },
    @{ Name = "after_storm";    Args = @("--preset", "11", "--viewability", "0.15", "--seconds", "2", "--fixed-step", "--no-lyrics") },
    @{ Name = "misty_sunrise";  Args = @("--preset", "12", "--viewability", "0.15", "--seconds", "2", "--fixed-step", "--no-lyrics") },
    @{ Name = "midnight_rain";  Args = @("--preset", "13", "--viewability", "0.15", "--seconds", "2", "--fixed-step", "--no-lyrics") },
    @{ Name = "neon_drizzle";   Args = @("--preset", "14", "--viewability", "0.15", "--seconds", "2", "--fixed-step", "--no-lyrics") }
)

$logPath = Join-Path $env:APPDATA "overcast\log-test.txt"
$failures = @()

foreach ($c in $cases) {
    $png = Join-Path $OutDir "$($c.Name).png"
    if (Test-Path $png) { Remove-Item $png -Force }
    if (Test-Path $logPath) { Remove-Item $logPath -Force }
    $argList = @("--snapshot", $png) + $c.Args
    Write-Host "Rendering $($c.Name)..." -NoNewline
    $proc = Start-Process -FilePath $Exe -ArgumentList $argList -Wait -PassThru -NoNewWindow
    if ($proc.ExitCode -ne 0 -or -not (Test-Path $png) -or (Get-Item $png).Length -lt 4096) {
        Write-Host " FAIL (exit=$($proc.ExitCode))" -ForegroundColor Red
        $failures += "$($c.Name): exit=$($proc.ExitCode)"
        continue
    }
    if (Test-Path $logPath) {
        $errs = Select-String -Path $logPath -Pattern "error X|shader.*fail|FAILED|D3D.*fail" -CaseSensitive:$false
        if ($errs) {
            Write-Host " SHADER/LOG ERROR" -ForegroundColor Red
            $failures += "$($c.Name): $($errs[0].Line)"
            continue
        }
    }
    Write-Host " OK ($([math]::Round((Get-Item $png).Length / 1KB)) KB)" -ForegroundColor Green
}

# UI snapshot check
$uiPng = Join-Path $OutDir "ui_overview.png"
if (Test-Path $uiPng) { Remove-Item $uiPng -Force }
Write-Host "Rendering ui_overview..." -NoNewline
$proc = Start-Process -FilePath $Exe -ArgumentList @("--ui-snapshot", $uiPng, "--ui-tab", "0") -Wait -PassThru -NoNewWindow
if ($proc.ExitCode -ne 0 -or -not (Test-Path $uiPng) -or (Get-Item $uiPng).Length -lt 4096) {
    Write-Host " FAIL" -ForegroundColor Red
    $failures += "ui_overview: exit=$($proc.ExitCode)"
} else {
    Write-Host " OK ($([math]::Round((Get-Item $uiPng).Length / 1KB)) KB)" -ForegroundColor Green
}

if ($SaveBaseline -and $BaselineDir) {
    New-Item -ItemType Directory -Force -Path $BaselineDir | Out-Null
    Copy-Item (Join-Path $OutDir "*.png") $BaselineDir -Force
    Write-Host "Saved baseline PNGs to $BaselineDir"
}

if ($BaselineDir -and -not $SaveBaseline -and (Test-Path $BaselineDir)) {
    Add-Type -AssemblyName System.Drawing
    foreach ($png in Get-ChildItem $OutDir -Filter "*.png") {
        $base = Join-Path $BaselineDir $png.Name
        if (-not (Test-Path $base)) { continue }
        $a = New-Object System.Drawing.Bitmap($png.FullName)
        $b = New-Object System.Drawing.Bitmap($base)
        if ($a.Width -ne $b.Width -or $a.Height -ne $b.Height) {
            $failures += "$($png.Name): dimension mismatch"
        } else {
            $stepX = [math]::Max(1, [int]($a.Width / 160))
            $stepY = [math]::Max(1, [int]($a.Height / 90))
            $sum = 0.0; $cnt = 0
            for ($y = 0; $y -lt $a.Height; $y += $stepY) {
                for ($x = 0; $x -lt $a.Width; $x += $stepX) {
                    $pa = $a.GetPixel($x, $y); $pb = $b.GetPixel($x, $y)
                    $sum += ([math]::Abs($pa.R - $pb.R) + [math]::Abs($pa.G - $pb.G) + [math]::Abs($pa.B - $pb.B)) / 3.0
                    $cnt++
                }
            }
            $mae = $sum / [math]::Max(1, $cnt)
            Write-Host ("Diff {0}: MAE = {1:F2}" -f $png.Name, $mae)
            if ($mae -gt $MaxMae) { $failures += "$($png.Name): MAE $mae > $MaxMae" }
        }
        $a.Dispose(); $b.Dispose()
    }
}

if ($failures.Count -gt 0) {
    Write-Host "`nFAILURES:" -ForegroundColor Red
    $failures | ForEach-Object { Write-Host " - $_" -ForegroundColor Red }
    exit 1
}
Write-Host "`nAll visual regression checks passed." -ForegroundColor Green
