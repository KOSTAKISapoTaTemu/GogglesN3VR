# SPDX-License-Identifier: GPL-3.0-or-later
<#
.SYNOPSIS
Release keys and signatures for the in-app updater (src/openn3display/update.py).

.DESCRIPTION
-GenerateKeys makes a primary and a spare RSA-3072 key OUTSIDE the repository (default
%USERPROFILE%\.n3hub-release-keys) and prints the PUBLIC_KEYS tuple to paste into
src/openn3display/update.py. Keep both private keys offline and backed up; the spare is
there so a lost or leaked primary can be retired by an update signed with the spare.

-Sign <dist\SHA256SUMS.txt> -Key <private key .pem> writes SHA256SUMS.txt.sig next to the
list (RSA PKCS#1 v1.5, SHA-256) and checks it twice: with OpenSSL and with the app's own
verifier. Upload SHA256SUMS.txt, SHA256SUMS.txt.sig and the ZIP files to the GitHub release.

Needs openssl.exe: Git for Windows has one (C:\Program Files\Git\usr\bin), or pass -OpenSsl.

.EXAMPLE
powershell -NoProfile -ExecutionPolicy Bypass -File tools\sign_release.ps1 -GenerateKeys
.EXAMPLE
powershell -NoProfile -ExecutionPolicy Bypass -File tools\sign_release.ps1 -Sign dist\SHA256SUMS.txt -Key $env:USERPROFILE\.n3hub-release-keys\n3hub-release-primary.pem
#>
[CmdletBinding(DefaultParameterSetName = 'Sign')]
param(
    [Parameter(ParameterSetName = 'Keys', Mandatory = $true)][switch]$GenerateKeys,
    [Parameter(ParameterSetName = 'Keys')][string]$KeyDir = "",
    [Parameter(ParameterSetName = 'Sign', Mandatory = $true)][string]$Sign,
    [Parameter(ParameterSetName = 'Sign', Mandatory = $true)][string]$Key,
    [string]$OpenSsl = ""
)

$ErrorActionPreference = 'Stop'
$Repo = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)

function Find-OpenSsl {
    if ($OpenSsl) {
        if (-not (Test-Path -LiteralPath $OpenSsl)) { throw "openssl not found at $OpenSsl" }
        return $OpenSsl
    }
    $cmd = Get-Command openssl -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    foreach ($cand in @("$env:ProgramFiles\Git\usr\bin\openssl.exe", "$env:ProgramFiles\Git\mingw64\bin\openssl.exe",
                        "$env:ProgramFiles\OpenSSL-Win64\bin\openssl.exe")) {
        if (Test-Path -LiteralPath $cand) { return $cand }
    }
    throw ("openssl.exe was not found. Install Git for Windows (it includes OpenSSL) or " +
           "'winget install ShiningLight.OpenSSL.Light', or pass -OpenSsl <path>.")
}

function Invoke-OpenSsl([string[]]$OpenSslArgs) {
    $out = & $script:Ssl @OpenSslArgs
    if ($LASTEXITCODE -ne 0) { throw "openssl $($OpenSslArgs[0]) failed (exit $LASTEXITCODE)." }
    return $out
}

function Get-Modulus([string]$Pem) {
    $line = (Invoke-OpenSsl @('rsa', '-in', $Pem, '-noout', '-modulus')) | Select-Object -First 1
    if ($line -notmatch '^Modulus=([0-9A-Fa-f]+)$') { throw "Unexpected openssl output: $line" }
    return $Matches[1].ToLowerInvariant()
}

function Find-Python {
    $venv = Join-Path $Repo ".venv\Scripts\python.exe"
    if (Test-Path -LiteralPath $venv) { return $venv }
    return 'python'
}

function Test-InsideRepo([string]$Path) {
    $full = [System.IO.Path]::GetFullPath($Path).TrimEnd('\') + '\'
    $root = [System.IO.Path]::GetFullPath($Repo).TrimEnd('\') + '\'
    return $full.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)
}

$script:Ssl = Find-OpenSsl

if ($GenerateKeys) {
    if (-not $KeyDir) { $KeyDir = Join-Path $env:USERPROFILE ".n3hub-release-keys" }
    if (Test-InsideRepo $KeyDir) { throw "Refusing to write private keys inside the repository ($KeyDir)." }
    New-Item -ItemType Directory -Force -Path $KeyDir | Out-Null
    $moduli = @()
    foreach ($name in @('primary', 'spare')) {
        $pem = Join-Path $KeyDir "n3hub-release-$name.pem"
        if (Test-Path -LiteralPath $pem) { throw "$pem exists already. Nothing was overwritten." }
        Invoke-OpenSsl @('genpkey', '-algorithm', 'RSA', '-pkeyopt', 'rsa_keygen_bits:3072', '-out', $pem) | Out-Null
        # Only this Windows user may read the private key.
        & icacls $pem /inheritance:r /grant:r "$($env:USERNAME):F" | Out-Null
        Invoke-OpenSsl @('rsa', '-in', $pem, '-pubout', '-out', ($pem -replace '\.pem$', '.pub.pem')) | Out-Null
        $moduli += , @($name, (Get-Modulus $pem), $pem)
        Write-Host "Wrote $pem"
    }
    Write-Host ""
    Write-Host "Paste this into src\openn3display\update.py, replacing PUBLIC_KEYS:"
    Write-Host ""
    Write-Host "PUBLIC_KEYS: tuple[int, ...] = ("
    foreach ($m in $moduli) { Write-Host ("    0x{0},  # {1}: {2}" -f $m[1], $m[0], (Split-Path -Leaf $m[2])) }
    Write-Host ")"
    Write-Host ""
    Write-Host "Keep both .pem files offline and backed up. Never commit them."
    exit 0
}

# ------------------------------------------------------------------ Sign
$SumsPath = (Resolve-Path -LiteralPath $Sign).ProviderPath
$KeyPath = (Resolve-Path -LiteralPath $Key).ProviderPath
if (Test-InsideRepo $KeyPath) { Write-Warning "The private key is inside the repository: $KeyPath. Move it out." }
$bytes = [System.IO.File]::ReadAllBytes($SumsPath)
$text = [System.Text.Encoding]::UTF8.GetString($bytes)
if ($text.Contains("`r")) { throw "$SumsPath has CR line endings. build_exe.ps1 writes it with LF only; don't edit it." }
if ($text -notmatch '^# N3Hub \S+\n') { throw "$SumsPath doesn't start with '# N3Hub <version>'." }
$SigPath = "$SumsPath.sig"
if (Test-Path -LiteralPath $SigPath) { Remove-Item -LiteralPath $SigPath -Force }

Invoke-OpenSsl @('dgst', '-sha256', '-sign', $KeyPath, '-out', $SigPath, $SumsPath) | Out-Null

$pub = [System.IO.Path]::GetTempFileName()
try {
    Invoke-OpenSsl @('rsa', '-in', $KeyPath, '-pubout', '-out', $pub) | Out-Null
    $verified = Invoke-OpenSsl @('dgst', '-sha256', '-verify', $pub, '-signature', $SigPath, $SumsPath)
    if (($verified -join ' ') -notmatch 'Verified OK') { throw "OpenSSL couldn't verify the new signature: $verified" }
} finally {
    Remove-Item -LiteralPath $pub -Force -ErrorAction SilentlyContinue
}

# The same check the app makes before it downloads anything.
$check = @'
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[4])
from openn3display import update
data, sig, n = Path(sys.argv[1]).read_bytes(), Path(sys.argv[2]).read_bytes(), int(sys.argv[3], 16)
ok = update.signed_by_us(data, sig, keys=(n,))
print("App verifier: " + ("OK" if ok else "FAILED"))
print("This key is in update.PUBLIC_KEYS: " + ("yes" if n in update.PUBLIC_KEYS else "NO - the app won't accept it yet"))
sys.exit(0 if ok else 1)
'@
$modulus = Get-Modulus $KeyPath
$check | & (Find-Python) - $SumsPath $SigPath $modulus (Join-Path $Repo 'src')
if ($LASTEXITCODE -ne 0) { throw "The app's verifier refused the signature." }
Write-Host "Signed: $SigPath"
Write-Host "Upload $(Split-Path -Leaf $SumsPath), $(Split-Path -Leaf $SigPath) and the ZIP files it lists to the GitHub release."
