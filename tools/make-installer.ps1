# Builds the overcast installer: a distribution build (no local paths in the binary) into build\Installer, then
# installer\overcast.iss with Inno Setup 6, giving build\package\overcast-<version>-setup.exe and a portable zip.
# Needs Inno Setup 6 (winget install JRSoftware.InnoSetup) and ImageMagick (for the wizard's small picture).
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$version = [regex]::Match((Get-Content "$root\CMakeLists.txt" -Raw), 'project\(overcast VERSION ([0-9.]+)').Groups[1].Value
if (-not $version) { throw 'no version in CMakeLists.txt' }

$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$build = Join-Path $root 'build\Installer'
cmd /c "`"$vcvars`" >nul && cmake -S `"$root`" -B `"$build`" -G Ninja -DCMAKE_BUILD_TYPE=Release -DOVERCAST_DIST=ON >nul && cmake --build `"$build`""
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# the wizard's corner picture: the pixel-art icon at whole multiples, so it stays sharp
foreach ($n in 64, 128) {
    & magick "$root\res\overcast_32.png" -filter point -resize "${n}x${n}" -define bmp:format=bmp4 "$root\installer\wizard_small_$n.bmp"
}

$iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe") | Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup 6 not found: winget install JRSoftware.InnoSetup' }
& $iscc /Q "/DAppVersion=$version" "/DDist=$build" "$root\installer\overcast.iss"
if ($LASTEXITCODE) { exit $LASTEXITCODE }

# the portable zip, for those who prefer no installer
$stage = Join-Path $root "build\package\overcast-$version"
Remove-Item $stage -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force "$stage\sounds" | Out-Null
Copy-Item "$build\overcast.exe" $stage
Copy-Item "$build\shaders" "$stage\shaders" -Recurse
Copy-Item "$build\fonts" "$stage\fonts" -Recurse
Copy-Item "$root\sounds\README.txt" "$stage\sounds"
Copy-Item "$root\LICENSE" "$stage\LICENSE.txt"
Compress-Archive -Path "$stage\*" -DestinationPath "$root\build\package\overcast-$version-portable.zip" -Force
Remove-Item $stage -Recurse -Force
Write-Host "Built: $root\build\package\overcast-$version-setup.exe and overcast-$version-portable.zip"
