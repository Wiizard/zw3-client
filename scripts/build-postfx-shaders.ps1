# Compiles src/Components/Modules/PostFx.hlsl into PostFxShaders.hpp with the
# d3dcompiler_47.dll that ships with Windows, so no Windows SDK is needed.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$source = Join-Path $root 'src\Components\Modules\PostFx.hlsl'
$target = Join-Path $root 'src\Components\Modules\PostFxShaders.hpp'

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class PostFxCompiler
{
	[ComImport, Guid("8BA5FB08-5195-40e2-AC58-0D989C3A0102"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
	private interface IBlob
	{
		[PreserveSig] IntPtr GetBufferPointer();
		[PreserveSig] IntPtr GetBufferSize();
	}

	[DllImport("d3dcompiler_47.dll", CharSet = CharSet.Ansi)]
	private static extern int D3DCompile(byte[] source, IntPtr size, string name, IntPtr defines, IntPtr include,
		string entry, string profile, uint flags, uint effectFlags, out IBlob code, out IBlob errors);

	private static byte[] Read(IBlob blob)
	{
		var bytes = new byte[blob.GetBufferSize().ToInt64()];
		Marshal.Copy(blob.GetBufferPointer(), bytes, 0, bytes.Length);
		return bytes;
	}

	public static byte[] Compile(byte[] source, string entry, string profile)
	{
		const uint optimizationLevel3 = 1 << 15;
		IBlob code, errors;
		int result = D3DCompile(source, (IntPtr)source.Length, "PostFx.hlsl", IntPtr.Zero, IntPtr.Zero, entry, profile, optimizationLevel3, 0, out code, out errors);
		string messages = errors == null ? "" : System.Text.Encoding.ASCII.GetString(Read(errors)).TrimEnd('\0', '\n');
		if (messages.Length > 0) Console.WriteLine(messages);
		if (result < 0) throw new Exception(entry + " did not compile: " + messages);
		return Read(code);
	}
}
'@

$passes = @(
	@('Quad', 'vs_3_0'),
	@('ModelDepth', 'ps_3_0'),
	@('Occlusion', 'ps_3_0'),
	@('OcclusionLight', 'ps_3_0'),
	@('OcclusionBlur', 'ps_3_0'),
	@('Temporal', 'ps_3_0'),
	@('TemporalLight', 'ps_3_0'),
	@('Mirror', 'ps_3_0'),
	@('MirrorBlur', 'ps_3_0'),
	@('SunMask', 'ps_3_0'),
	@('SunBlur', 'ps_3_0'),
	@('Atmosphere', 'ps_3_0'),
	@('AtmosphereLight', 'ps_3_0'),
	@('BloomPrefilter', 'ps_3_0'),
	@('BloomDown', 'ps_3_0'),
	@('BloomUp', 'ps_3_0'),
	@('AaEdges', 'ps_3_0'),
	@('AaWeights', 'ps_3_0'),
	@('AaBlend', 'ps_3_0'),
	@('Composite', 'ps_3_0'),
	@('CompositeLight', 'ps_3_0')
)

$bytes = [System.IO.File]::ReadAllBytes($source)
$text = [System.Text.StringBuilder]::new()
[void]$text.Append("#pragma once`r`n`r`n// Generated from PostFx.hlsl by scripts/build-postfx-shaders.ps1, do not edit.`r`n`r`n#include <cstdint>`r`n`r`nnamespace Components::PostFxShaders`r`n{`r`n")

foreach ($pass in $passes)
{
	$code = [PostFxCompiler]::Compile($bytes, $pass[0], $pass[1])
	$name = $pass[0].Substring(0, 1).ToLowerInvariant() + $pass[0].Substring(1)
	[void]$text.Append("`talignas(4) inline constexpr std::uint8_t $name[] =`r`n`t{`r`n")

	for ($i = 0; $i -lt $code.Length; $i += 16)
	{
		$line = $code[$i..([Math]::Min($i + 15, $code.Length - 1))] -join ', '
		[void]$text.Append("`t`t$line,`r`n")
	}

	[void]$text.Append("`t};`r`n`r`n")
	Write-Host ("{0,-16} {1,6} bytes" -f $pass[0], $code.Length)
}

$text.Length -= 2
[void]$text.Append("}`r`n")
[System.IO.File]::WriteAllText($target, $text.ToString())
Write-Host "wrote $target"
