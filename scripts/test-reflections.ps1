[CmdletBinding()]
param([string]$Compiler = 'cl.exe', [string]$Images)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$output = Join-Path $root 'build\reflection-tests'
New-Item -ItemType Directory -Force -Path $output | Out-Null
$binary = Join-Path $output 'ReflectionProbeTests.exe'
& $Compiler '/nologo' '/EHsc' '/O2' '/W4' '/WX' '/std:c++20' '/MT' (Join-Path $root 'tests\ReflectionProbeTests.cpp') ('/Fo' + $output + '\') ('/Fe' + $binary)
if ($LASTEXITCODE -ne 0) { throw 'Reflection tests did not compile' }
if ($Images) { & $binary $Images } else { & $binary }
if ($LASTEXITCODE -ne 0) { throw 'Reflection tests failed' }
