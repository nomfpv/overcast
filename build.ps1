# Builds overcast with the newest Visual Studio C++ tools, CMake and Ninja.
param([ValidateSet('Release', 'Debug')][string]$Config = 'Release')
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$build = Join-Path $root "build\$Config"
cmd /c "`"$vcvars`" >nul && cmake -S `"$root`" -B `"$build`" -G Ninja -DCMAKE_BUILD_TYPE=$Config >nul && cmake --build `"$build`""
if ($LASTEXITCODE) { exit $LASTEXITCODE }
Write-Host "Built: $build\overcast.exe"
