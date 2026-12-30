[CmdletBinding()]
param([string]$Compiler = 'cl.exe')

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$output = Join-Path $root 'build\remix-effect-names-tests'
New-Item -ItemType Directory -Force -Path $output | Out-Null
$binary = Join-Path $output 'RemixEffectNamesTests.exe'

& $Compiler '/nologo' '/EHsc' '/O2' '/W4' '/WX' '/std:c++20' '/MT' ('/I' + (Join-Path $root 'src')) (Join-Path $root 'tests\RemixEffectNamesTests.cpp') ('/Fo' + $output + '\') ('/Fe' + $binary)
if ($LASTEXITCODE -ne 0) { throw 'RemixEffectNamesTests did not compile' }
& $binary
if ($LASTEXITCODE -ne 0) { throw 'RemixEffectNamesTests failed' }
