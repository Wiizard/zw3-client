[CmdletBinding()]
param([string]$Compiler = 'cl.exe', [string]$Shaders, [string]$Improved)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$output = Join-Path $root 'build\material-tests'
New-Item -ItemType Directory -Force -Path $output | Out-Null
$folders = @($Shaders, $Improved | Where-Object { $_ })

foreach ($name in 'ModelMaterialTests', 'SurfaceDetailTests', 'WallMaterialTests', 'EffectShaderTests') {
    $binary = Join-Path $output ($name + '.exe')
    & $Compiler '/nologo' '/EHsc' '/O2' '/W4' '/WX' '/std:c++20' '/MT' (Join-Path $root "tests\$name.cpp") ('/Fo' + $output + '\') ('/Fe' + $binary) '/link' 'd3d9.lib' 'd3dcompiler.lib' 'user32.lib'
    if ($LASTEXITCODE -ne 0) { throw "$name did not compile" }
    & $binary @folders
    if ($LASTEXITCODE -ne 0) { throw "$name failed" }
}
