# Builds the viewer, runs the tests, then the installer.
#   installers\win\build.ps1 [-Version 1.1.1]
param([string]$Version = '1.1.1')
$ErrorActionPreference = 'Stop'
$root = Resolve-Path (Join-Path $PSScriptRoot '..\..')
Push-Location $root
try {
  cmake -S . -B build -G 'Visual Studio 17 2022' -A x64
  cmake --build build --config Release
  if ($LASTEXITCODE) { throw 'build failed' }
  $env:HF_REQUIRE_BUILD = '1'
  python -m pytest tests -q
  if ($LASTEXITCODE) { throw 'tests failed' }
  $iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe") |
    Where-Object { Test-Path $_ } | Select-Object -First 1
  if (-not $iscc) { throw 'Inno Setup 6 (ISCC.exe) not found' }
  & $iscc /Q "/DMyAppVersion=$Version" installers\win\HighFrequencyView.iss
  if ($LASTEXITCODE) { throw 'installer failed' }
  Get-Item "build\installer\HighFrequencyView-Setup-$Version.exe"
} finally {
  Pop-Location
}
