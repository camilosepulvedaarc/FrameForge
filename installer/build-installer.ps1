# Builds FrameForge (Release) and then the installer: installer\Output\FrameForge-Setup.exe
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
cmake --build (Join-Path $root 'build') --config Release
if ($LASTEXITCODE) { throw 'build failed' }
$iscc = @("$env:LOCALAPPDATA\Programs\Inno Setup 6\ISCC.exe", "${env:ProgramFiles(x86)}\Inno Setup 6\ISCC.exe") |
  Where-Object { Test-Path $_ } | Select-Object -First 1
if (-not $iscc) { throw 'Inno Setup 6 not found (winget install JRSoftware.InnoSetup)' }
& $iscc /Q (Join-Path $PSScriptRoot 'FrameForge.iss')
if ($LASTEXITCODE) { throw 'installer build failed' }
Get-Item (Join-Path $PSScriptRoot 'Output\FrameForge-Setup.exe')
