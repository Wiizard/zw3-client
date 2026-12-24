[CmdletBinding()]
param([string]$Compiler = 'cl.exe', [string]$Pictures)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$output = Join-Path $root 'build\postfx-tests'
New-Item -ItemType Directory -Force -Path $output | Out-Null
$binary = Join-Path $output 'PostFxPassTests.exe'
& $Compiler '/nologo' '/EHsc' '/O2' '/W4' '/WX' '/std:c++20' '/MT' (Join-Path $root 'tests\PostFxPassTests.cpp') ('/Fo' + $output + '\') ('/Fe' + $binary) '/link' 'd3d9.lib' 'user32.lib'
if ($LASTEXITCODE -ne 0) { throw 'PostFx tests did not compile' }
if ($Pictures) { & $binary $Pictures } else { & $binary }
if ($LASTEXITCODE -ne 0) { throw 'PostFx tests failed' }
