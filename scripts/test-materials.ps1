[CmdletBinding()]
param([string]$Compiler = 'cl.exe', [string]$Shaders, [string]$Improved)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$output = Join-Path $root 'build\material-tests'
New-Item -ItemType Directory -Force -Path $output | Out-Null
$binary = Join-Path $output 'ModelMaterialTests.exe'
& $Compiler '/nologo' '/EHsc' '/O2' '/W4' '/WX' '/std:c++20' '/MT' (Join-Path $root 'tests\ModelMaterialTests.cpp') ('/Fo' + $output + '\') ('/Fe' + $binary) '/link' 'd3d9.lib' 'user32.lib'
if ($LASTEXITCODE -ne 0) { throw 'Material tests did not compile' }
if ($Improved) { & $binary $Shaders $Improved } elseif ($Shaders) { & $binary $Shaders } else { & $binary }
if ($LASTEXITCODE -ne 0) { throw 'Material tests failed' }
