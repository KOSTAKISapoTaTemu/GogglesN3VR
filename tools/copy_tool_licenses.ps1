# SPDX-License-Identifier: GPL-3.0-or-later
# Puts the licence texts and versions of the FFmpeg and adb we ship into the package.
# Stops the build when one is missing (THIRD_PARTY_NOTICES.md section 2.1).
#
# A copy of the program alone, for example in bin\, has no licence texts beside it. Then the
# ones from an earlier package (-Staged: its licenses folders) count, but only when they were
# written for exactly this program: the FFmpeg notes name the source commit of one build.
param(
    [Parameter(Mandatory)][string]$Ffmpeg,
    [Parameter(Mandatory)][string]$Adb,
    [Parameter(Mandatory)][string]$Out,
    [string[]]$Staged = @()
)
$ErrorActionPreference = "Stop"

$FfVersion = @(& $Ffmpeg -version)
if ($LASTEXITCODE) { throw "$Ffmpeg -version failed" }
$AdbVersion = @(& $Adb version | Where-Object { $_ -notmatch "^Installed as" })
if ($LASTEXITCODE) { throw "$Adb version failed" }

# The version text as it reads back from an ASCII file, without the Windows version adb adds.
function Get-Comparable([string[]]$Lines) {
    ($Lines | Where-Object { $_ -notmatch "^Running on" } | ForEach-Object { ($_ -replace '[^\x20-\x7e]', '?').TrimEnd() }) -join "`n"
}

# The paths of all $Names from one folder: beside the program, or else from an earlier package.
function Find-Notices([string[]]$Names, [string[]]$Dirs, [string[]]$StagedNames, [string]$VersionFile, [string[]]$Version, [string]$Tool) {
    foreach ($d in $Dirs) {
        $paths = @($Names | ForEach-Object { Join-Path $d $_ })
        if (@($paths | Where-Object { -not (Test-Path $_ -PathType Leaf) }).Count -eq 0) { return $paths }
    }
    foreach ($d in $Staged) {
        $paths = @($StagedNames | ForEach-Object { Join-Path $d $_ })
        $was = Join-Path $d $VersionFile
        if (@(@($paths) + $was | Where-Object { -not (Test-Path $_ -PathType Leaf) }).Count) { continue }
        if ((Get-Comparable (Get-Content $was)) -cne (Get-Comparable $Version)) {
            Write-Host "Licence files in $d belong to another version than $Tool; not used."
            continue
        }
        Write-Host "Using the licence files in $d for $Tool (same version)."
        return $paths
    }
    throw "$($Names -join ' and ') missing beside $Tool, and no earlier package has them for this version, so this copy can't be shipped. Use a full download of it."
}

# FFmpeg builds keep LICENSE and README.txt next to the program or one folder up, beside bin\.
# Both have to come from one folder: above <repo>\bin there is a LICENSE too, but it is ours.
$FfDir = Split-Path -Parent $Ffmpeg
$FfFiles = @(Find-Notices @("LICENSE", "README.txt") @($FfDir, (Split-Path -Parent $FfDir)) `
    @("ffmpeg-LICENSE.txt", "ffmpeg-README.txt") "ffmpeg-version.txt" $FfVersion $Ffmpeg)
$AdbFiles = @(Find-Notices @("NOTICE.txt") @(Split-Path -Parent $Adb) `
    @("platform-tools-NOTICE.txt") "adb-version.txt" $AdbVersion $Adb)

# Written last, so a folder of ours is either complete or not there.
New-Item -ItemType Directory -Force -Path $Out | Out-Null
$FfVersion | Set-Content (Join-Path $Out "ffmpeg-version.txt") -Encoding ASCII
$AdbVersion | Set-Content (Join-Path $Out "adb-version.txt") -Encoding ASCII
Copy-Item $FfFiles[0] (Join-Path $Out "ffmpeg-LICENSE.txt") -Force
Copy-Item $FfFiles[1] (Join-Path $Out "ffmpeg-README.txt") -Force
Copy-Item $AdbFiles[0] (Join-Path $Out "platform-tools-NOTICE.txt") -Force
