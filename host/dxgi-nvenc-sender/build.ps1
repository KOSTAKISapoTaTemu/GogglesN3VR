# SPDX-License-Identifier: GPL-3.0-or-later
# Reproducible Windows x64 build script for n3_dxgi_nvenc.exe (LLVM-MinGW UCRT)
$ErrorActionPreference = "Stop"
$dir = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location $dir  # build_exe.ps1 goes on with relative paths after this script
try {
    $cc = Get-Command "x86_64-w64-mingw32-clang++.exe" -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source
    if (-not $cc) {
        $cand = Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\MartinStorsjo.LLVM-MinGW.UCRT*\*\bin\x86_64-w64-mingw32-clang++.exe" -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($cand) { $cc = $cand.FullName }
    }
    if (-not $cc) {
        throw "x86_64-w64-mingw32-clang++.exe not found. Install via: winget install MartinStorsjo.LLVM-MinGW.UCRT"
    }

    # --no-insert-timestamp keeps the PE/debug-directory timestamps at zero so two
    # builds of the same source are byte-identical (the source has no __DATE__/__TIME__).
    & $cc -O2 -std=c++17 -D_WIN32_WINNT=0x0A00 -Wall -Wextra -static "-Wl,--no-insert-timestamp" `
        n3_dxgi_nvenc.cpp -o n3_dxgi_nvenc.exe -ld3d11 -ldxgi -lws2_32 -luser32
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

    Get-Item n3_dxgi_nvenc.exe | Select-Object Name, Length
    $hash = (Get-FileHash -Path "n3_dxgi_nvenc.exe" -Algorithm SHA256).Hash.ToLowerInvariant()
    [System.IO.File]::WriteAllText((Join-Path $dir "SHA256SUMS.txt"), "$hash  n3_dxgi_nvenc.exe`n", (New-Object System.Text.UTF8Encoding($false)))
    Write-Host "SHA-256: $hash"
    .\n3_dxgi_nvenc.exe --version
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    .\n3_dxgi_nvenc.exe --self-test
} finally { Pop-Location }
