<#
Puts Discord's Social SDK (C++) in deps\discord_social_sdk, which turns on Discord friends.

Discord only offers it behind a login and its terms don't allow publishing it, so it can't
be a public submodule. It comes from, in this order:
  1. -Source: the downloaded zip.
  2. DISCORD_SDK_REPO (owner/name): the latest release of a private GitHub repository with the
     zip attached, read with DISCORD_SDK_TOKEN. This is what the GitHub builds use.
  3. The newest DiscordSocialSdk-*.zip in Downloads.
Without any of them the client still builds, with Discord friends turned off.
#>
[CmdletBinding()]
param(
	[string]$Source,
	[string]$Destination,
	[string]$Downloads
)

$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'

if (-not $Destination) { $Destination = Join-Path (Split-Path -Parent $PSScriptRoot) 'deps/discord_social_sdk' }
if (-not $Downloads -and $env:USERPROFILE) { $Downloads = Join-Path $env:USERPROFILE 'Downloads' }

$marker = Join-Path $Destination 'version.txt'
$installed = ''
if ((Test-Path -LiteralPath $marker) -and (Test-Path -LiteralPath (Join-Path $Destination 'include/discordpp.h')))
{
	$installed = [System.IO.File]::ReadAllText($marker).Trim()
}

function Get-SdkVersion([string]$Name)
{
	if ($Name -match '^DiscordSocialSdk-(\d+(?:\.\d+)+)') { return [version]$Matches[1] }
	return [version]'0.0'
}

function Test-X64Image([System.IO.Compression.ZipArchiveEntry]$Entry)
{
	$stream = $Entry.Open()
	try
	{
		$bytes = New-Object byte[] 4096
		$count = 0
		while ($count -lt $bytes.Length)
		{
			$read = $stream.Read($bytes, $count, $bytes.Length - $count)
			if ($read -le 0) { break }
			$count += $read
		}
	}
	finally { $stream.Dispose() }

	if ($count -lt 64 -or $bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) { return $false }
	$header = [BitConverter]::ToInt32($bytes, 0x3C)
	return $header -gt 0 -and $header + 6 -le $count -and [BitConverter]::ToUInt16($bytes, $header + 4) -eq 0x8664
}

function Install-Sdk([string]$Zip, [string]$Version)
{
	Add-Type -AssemblyName System.IO.Compression
	Add-Type -AssemblyName System.IO.Compression.FileSystem
	$archive = [System.IO.Compression.ZipFile]::OpenRead($Zip)

	try
	{
		$entries = @($archive.Entries | Where-Object { $_.Name } | ForEach-Object {
			[pscustomobject]@{ Path = $_.FullName.Replace('\', '/'); Entry = $_ }
		})

		$header = $entries | Where-Object { $_.Path -match '(^|/)include/discordpp\.h$' } | Select-Object -First 1
		$dll = $entries | Where-Object { $_.Path -match '(^|/)release/([^/]+/)*discord_partner_sdk\.dll$' -and (Test-X64Image $_.Entry) } | Select-Object -First 1
		if (-not $header -or -not $dll) { throw "$Zip is not Discord's Social SDK for C++ (Windows x64)." }

		# The library sits in lib the way the DLL sits in bin.
		$libraryPath = ($dll.Path -replace '(^|/)bin/', '$1lib/') -replace '\.dll$', '.lib'
		$library = $entries | Where-Object { $_.Path -eq $libraryPath } | Select-Object -First 1
		if (-not $library) { throw "$Zip has no $libraryPath." }

		$folder = $header.Path.Substring(0, $header.Path.Length - 'discordpp.h'.Length)
		$files = @{}
		foreach ($item in $entries | Where-Object { $_.Path.StartsWith($folder) })
		{
			$files['include/' + $item.Path.Substring($folder.Length)] = $item.Entry
		}
		$files['lib/release/discord_partner_sdk.lib'] = $library.Entry
		$files['bin/release/discord_partner_sdk.dll'] = $dll.Entry

		if (Test-Path -LiteralPath $Destination) { Remove-Item -LiteralPath $Destination -Recurse -Force }
		$root = [System.IO.Path]::GetFullPath($Destination)
		foreach ($name in $files.Keys)
		{
			$target = [System.IO.Path]::GetFullPath((Join-Path $root $name))
			if (-not $target.StartsWith($root)) { throw "Unexpected file in ${Zip}: $name" }
			New-Item -ItemType Directory -Force -Path (Split-Path -Parent $target) | Out-Null
			[System.IO.Compression.ZipFileExtensions]::ExtractToFile($files[$name], $target, $true)
		}
		[System.IO.File]::WriteAllText((Join-Path $root 'version.txt'), $Version)
	}
	finally { $archive.Dispose() }

	Write-Host "Discord Social SDK $Version ready: Discord friends are on."
}

if ($Source)
{
	$file = Get-Item -LiteralPath $Source
	Install-Sdk $file.FullName (Get-SdkVersion $file.Name)
	return
}

if ($env:DISCORD_SDK_REPO)
{
	if ($env:DISCORD_SDK_REPO -notmatch '^[\w.-]+/[\w.-]+$') { throw 'DISCORD_SDK_REPO must look like owner/name.' }
	if (-not $env:DISCORD_SDK_TOKEN)
	{
		# Pull requests from forks don't get secrets.
		Write-Host 'No DISCORD_SDK_TOKEN: building without Discord friends.'
		return
	}

	[Net.ServicePointManager]::SecurityProtocol = [Net.ServicePointManager]::SecurityProtocol -bor [Net.SecurityProtocolType]::Tls12
	$headers = @{ Authorization = "Bearer $($env:DISCORD_SDK_TOKEN)"; 'User-Agent' = 'zw3-client'; Accept = 'application/vnd.github+json' }
	$release = Invoke-RestMethod -Uri "https://api.github.com/repos/$($env:DISCORD_SDK_REPO)/releases/latest" -Headers $headers
	$asset = $release.assets | Where-Object { $_.name -like 'DiscordSocialSdk-*.zip' } |
		Sort-Object { Get-SdkVersion $_.name } -Descending | Select-Object -First 1
	if (-not $asset) { throw "The latest release of $($env:DISCORD_SDK_REPO) has no DiscordSocialSdk-*.zip." }

	$version = Get-SdkVersion $asset.name
	if ($installed -eq "$version") { Write-Host "Discord Social SDK $version is up to date."; return }

	$zip = Join-Path ([System.IO.Path]::GetTempPath()) "$([guid]::NewGuid()).zip"
	try
	{
		$headers.Accept = 'application/octet-stream'
		Invoke-WebRequest -Uri $asset.url -Headers $headers -OutFile $zip -UseBasicParsing
		Install-Sdk $zip $version
	}
	finally { Remove-Item -LiteralPath $zip -Force -ErrorAction SilentlyContinue }
	return
}

$found = $null
if ($Downloads -and (Test-Path -LiteralPath $Downloads))
{
	$found = Get-ChildItem -LiteralPath $Downloads -Filter 'DiscordSocialSdk-*.zip' -File |
		Sort-Object { Get-SdkVersion $_.Name } -Descending | Select-Object -First 1
}

if ($found)
{
	$version = Get-SdkVersion $found.Name
	if (-not $installed -or $version -gt [version]$installed)
	{
		Install-Sdk $found.FullName $version
		return
	}
}

if ($installed) { Write-Host "Discord Social SDK $installed is installed." }
else { Write-Host 'Discord Social SDK not found: building without Discord friends. Download it from the Discord Developer Portal, then run this again.' }
