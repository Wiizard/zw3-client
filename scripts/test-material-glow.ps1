[CmdletBinding()]
param([string]$Compiler = 'cl.exe')

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$output = Join-Path $root 'build\material-glow-tests'
New-Item -ItemType Directory -Force -Path $output | Out-Null
$binary = Join-Path $output 'MaterialGlowTests.exe'

& $Compiler '/nologo' '/EHsc' '/O2' '/W4' '/WX' '/std:c++20' '/MT' (Join-Path $root 'tests\MaterialGlowTests.cpp') ('/Fo' + $output + '\') ('/Fe' + $binary)
if ($LASTEXITCODE -ne 0) { throw 'MaterialGlowTests did not compile' }
& $binary
if ($LASTEXITCODE -ne 0) { throw 'MaterialGlowTests failed' }
