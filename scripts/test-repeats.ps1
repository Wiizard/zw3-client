[CmdletBinding()]
param([string]$Compiler = 'cl.exe')

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$output = Join-Path $root 'build\repeats-tests'
New-Item -ItemType Directory -Force -Path $output | Out-Null
$binary = Join-Path $output 'RendererRepeatsTests.exe'

& $Compiler '/nologo' '/EHsc' '/O2' '/W4' '/WX' '/std:c++20' '/MT' (Join-Path $root 'tests\RendererRepeatsTests.cpp') ('/Fo' + $output + '\') ('/Fe' + $binary)
if ($LASTEXITCODE -ne 0) { throw 'RendererRepeatsTests did not compile' }
& $binary
if ($LASTEXITCODE -ne 0) { throw 'RendererRepeatsTests failed' }
