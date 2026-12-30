[CmdletBinding()]
param([string]$Compiler = 'cl.exe')

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$output = Join-Path $root 'build\social-last-seen-tests'
New-Item -ItemType Directory -Force -Path $output | Out-Null
$source = [IO.File]::ReadAllText((Join-Path $root 'src\Components\Modules\Friends.cpp'))
$parts = @(
    @{ Start = 'static bool IsPublicGuid('; End = 'static bool TryParseZombieRankValue(' },
    @{ Start = 'enum class SocialPresence'; End = 'struct IncomingFriendRequest' },
    @{ Start = 'static std::int64_t ParseSocialTimestamp('; End = 'static std::string ReadSocialActivityDetail(' },
    @{ Start = 'static std::string FormatSocialAgo('; End = 'static const std::string& SocialPresenceDot(' },
    @{ Start = 'static std::string SocialActivityLine('; End = 'static std::string SocialPlayingText(' },
    @{ Start = 'static void LoadSocialLastSeen('; End = 'static bool TryReplaceSocialFriends(' }
)
$code = foreach ($part in $parts) {
    $start = $source.IndexOf($part.Start, [StringComparison]::Ordinal)
    if ($start -lt 0) { throw "Missing $($part.Start)" }
    $end = $source.IndexOf($part.End, $start, [StringComparison]::Ordinal)
    if ($end -le $start) { throw "Missing $($part.End)" }
    $source.Substring($start, $end - $start)
    if ($part.Start -eq 'enum class SocialPresence') { 'static std::vector<SocialFriend> socialFriends;' }
}
[IO.File]::WriteAllLines((Join-Path $output 'SocialLastSeen.inc'), [string[]]$code)
$binary = Join-Path $output 'SocialLastSeenTests.exe'
& $Compiler '/nologo' '/EHsc' '/W4' '/WX' '/std:c++20' '/utf-8' '/MT' '/D_CRT_SECURE_NO_WARNINGS' ('/I' + $output) ('/I' + (Join-Path $root 'deps\json\single_include')) (Join-Path $root 'tests\SocialLastSeenTests.cpp') ('/Fo' + $output + '\') ('/Fe' + $binary)
if ($LASTEXITCODE -ne 0) { throw 'Social last-seen tests did not compile' }
& $binary
if ($LASTEXITCODE -ne 0) { throw 'Social last-seen tests failed' }
