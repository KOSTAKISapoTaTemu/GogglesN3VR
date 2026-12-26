# SPDX-License-Identifier: GPL-3.0-or-later
# Build the Sparrow2 Cortex-M7 radio hooks (s2_ap_hook.bin, s2_cp_hook_n3.bin) from source.
#
# Output goes to build/hooks/ (gitignored). The shipped device/prebuilt/analog/*.bin
# are NOT touched unless -Install names the hook to ship, e.g. -Install s2_ap_hook.
#
# Provenance note: both shipped hooks come from this script (arm-none-eabi-gcc 14.2):
# s2_ap_hook.bin since 2026-12-16 (docs/ANALOG_RESEARCH.md 33.7), s2_cp_hook_n3.bin since 34.8.
# Before that the CP hook came from an unrecorded command line that no compiler here reproduces.
# Bench-verify a changed hook (n3-analog-bench) before a release.
#
# Install both at once from PowerShell (powershell -File cannot pass a list):
#   ./device/analog-sdr/build_hooks.ps1 -Install s2_ap_hook, s2_cp_hook_n3
#
# Flags follow the AnalG3N/analog-n3 sdr/build.sh hook recipe. The N3 AP hook needs
# -DENABLE_CP_OFFLOAD (CP offload + RFIC gain path) and -I sdr (s2_cp_offload.h).
param(
    [ValidateSet('s2_ap_hook', 's2_cp_hook_n3')]
    [string[]]$Install = @()
)
$ErrorActionPreference = 'Stop'

$gcc = Get-Command 'arm-none-eabi-gcc.exe' -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source
if (-not $gcc) {
    $cand = Get-ChildItem "${env:ProgramFiles(x86)}\Arm GNU Toolchain arm-none-eabi\*\bin\arm-none-eabi-gcc.exe" -ErrorAction SilentlyContinue |
        Select-Object -First 1
    if ($cand) { $gcc = $cand.FullName }
}
if (-not $gcc) { throw 'arm-none-eabi-gcc not found. Install: winget install Arm.GnuArmEmbeddedToolchain' }
$bin = Split-Path -Parent $gcc
$objcopy = Join-Path $bin 'arm-none-eabi-objcopy.exe'
$nm = Join-Path $bin 'arm-none-eabi-nm.exe'

Push-Location (Join-Path $PSScriptRoot '..\..')
try {
    $d = 'device/analog-sdr'
    $out = 'build/hooks'
    New-Item -ItemType Directory -Force $out | Out-Null
    $common = @('-mcpu=cortex-m7', '-mthumb', '-Os', '-ffreestanding', '-fno-builtin', '-nostdlib',
                '-Wall', '-Wextra', '-Wno-attributes', '-I', "$d/sdr", '-I', $d)

    $hooks = @(
        @{ Name = 's2_ap_hook';    Src = "$d/s2_ap_hook.c";    Ld = "$d/s2_ap_hook.ld";    Extra = @('-DENABLE_CP_OFFLOAD'); Entry = 'odji_omc_hook' },
        @{ Name = 's2_cp_hook_n3'; Src = "$d/s2_cp_hook_n3.c"; Ld = "$d/s2_cp_hook_n3.ld"; Extra = @();                       Entry = $null }
    )
    foreach ($h in $hooks) {
        $elf = "$out/$($h.Name).elf"
        $binf = "$out/$($h.Name).bin"
        & $gcc @common @($h.Extra) -T $h.Ld $h.Src -o $elf
        if ($LASTEXITCODE) { throw "$($h.Name) build failed" }
        & $objcopy -O binary $elf $binf
        if ($LASTEXITCODE) { throw "$($h.Name) objcopy failed" }
        $syms = & $nm $elf
        if (($syms | Select-String -Pattern '__aeabi_' -Quiet)) { throw "$($h.Name) needs libgcc helpers (64-bit division?)" }
        if ($h.Entry -and -not ($syms | Select-String -Pattern " T $($h.Entry)$" -Quiet)) { throw "$($h.Name): entry $($h.Entry) missing" }
        $sha = (Get-FileHash $binf -Algorithm SHA256).Hash.ToLowerInvariant()
        Write-Host ("{0,-16} {1,6} B  {2}" -f "$($h.Name).bin", (Get-Item $binf).Length, $sha)
    }

    if (-not $Install) {
        Write-Host 'Built into build/hooks/ only. device/prebuilt/analog/ unchanged (pass -Install <hook> after a bench check).'
        return
    }
    $prebuilt = 'device/prebuilt/analog'
    foreach ($name in $Install) { Copy-Item -LiteralPath "$out/$name.bin" -Destination $prebuilt -Force }
    $manifest = (Resolve-Path "$prebuilt/SHA256SUMS.txt").Path
    $lines = foreach ($line in Get-Content $manifest) {
        $name = ($line -split '\s+')[1]
        "$((Get-FileHash "$prebuilt/$name" -Algorithm SHA256).Hash.ToLowerInvariant())  $name"
    }
    [IO.File]::WriteAllText($manifest, ($lines -join "`n") + "`n", [Text.Encoding]::ASCII)
    Write-Host "Installed $($Install -join ', ') into $prebuilt and refreshed SHA256SUMS.txt"
} finally {
    Pop-Location
}
