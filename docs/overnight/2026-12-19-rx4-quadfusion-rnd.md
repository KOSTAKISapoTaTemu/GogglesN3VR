# RX0/RX1 and 4-chain combining ("QuadFusion") on the N3: audit, probe and architecture (2026-12-19, PC only)

DJI Goggles N3 (`e3t_zv300`, Sparrow2 `za530_lite`, fw `01.00.0900`), branch `overnight/analog-limits-2026-12-20`.
No `adb` or hardware command was run for this note. No hook, daemon, `device/prebuilt/`, `*.sh` or
`host/dxgi-nvenc-sender/SHA256SUMS.txt` file was changed. New files: `tools/overnight/rx4/` (probe analyzer,
timing-model kernel generator) and `tests/test_rx4_probe_analyze.py`. Builds on ANALOG_RESEARCH §37.2.

Tags: **[code]** read in this repository, **[logs]** from local logs under `build/`, **[docs]** from earlier
notes, **[sibling]** from another project's notes (facts only, no code), **[model]** computed here,
**[unverified]** claimed somewhere but not backed by evidence found here.

## 1. Short answers

1. **Where "N3 has 2 chains" came from.** It rests on one register observation. On stock O4, the per-chain counters
   `RXDFE0..3 +0xb8` (`0x520410b8..0x520440b8`) tick at 1000 Hz on the G3, but only RXDFE2/3 tick on the N3
   [sibling: analog-n3 `findings/sdr/rxdfe-and-iq-streaming.md`]. That shows what DJI's firmware runs. It does not
   show what the silicon or the board can do. Nobody has captured RX0/RX1 on the N3: the N3 build of `CMD_SCAN_CH`
   has `npairs = 1u` [code `s2_ap_hook.c:3410`], and no log streams RX0/RX1 [docs report §3.4].
2. **Evidence for live RX0/RX1 hardware** (all indirect):
   - All four delay-calibration entries are valid, with distinct modes 2/3/2/2 [docs §37.1, §37.2].
   - The RFIC on SPI port "CH0" (`0x52008800`) echoes every gain write: `rb` high byte = CH0 reg `0x25`. In 1,797
     `rb=0x....` lines in local logs the CH0 byte always equals the CH1 byte, `0x02..0x17` [logs]. So a powered
     SPI register file answers on CH0.
3. **Evidence against:** the N3 has two fold-out antennas, and DJI's store page says its O4 antenna design is the
   same as Goggles 2. No chain count is published in the specs found. Two physical antennas are a strong prior that
   RX0/RX1 have either no antenna or share ANT2/ANT3's (splitter or diplexer). Only a capture settles it.
4. **CP ITCM `0x7006c000..0x7006ffff` "16 KiB free" is [unverified]** for the part below the hook:
   - The N3 LK dump that §10.2 cites covered `0x70000000..0x70020000` (128 KiB) [docs §10.2 item 7]. The claimed
     free range lies outside that window.
   - The `0x6e500` / 6,912 B layout is labelled "verified live on Goggles 3 fw 01.00.1600, … free past cp.bin end
     @ 0x6e490" [code `sdr/s2_cp_offload.h:6-7`]. It is a G3 inheritance, the same address and size as other G3
     projects.
   - So on the N3, `0x6e500..0x6ffff` is proven usable (our hook runs there). `0x6c000..0x6e4ff` (9,472 B) is
     unknown either way.
5. **No new M7 binary is needed to answer Question 1.** The shipped daemon (prebuilt too) has a debug command,
   `capture <hexmask>`, which sends `CMD_IQ_CAPTURE` with `ant_mask = hex & 0x0f` [code `s2_sdr_daemon_n3.c:5236-5246`].
   The hook passes the mask to the L1C dump control unchanged [code `s2_ap_hook.c:3305, 3156-3171`]. That path has
   run live at least 98 times with mask 4 [docs §27.6]. `set-antenna rx0|rx1` also exists. The probe is a runbook
   (§5) plus an offline analyzer.
6. **Architecture.** If RX0/RX1 do hear the VTX and mask `0x0f` packs int8 I/Q of four chains into 8 B/sample, as
   it does on the G3 [sibling: tinkerglass `mods/analog/README.md`, a doc statement only], the winner is
   **best-2-of-4 combining on the CP**:
   - ~30–33 cycles/sample, 75–81 % of the CP. Modelled +6.3 dB at 1 % outage over today's DUAL in independent
     Rayleigh fading; 1.1 dB short of full 4-way MRC.
   - Full 4-way MRC at 15.36 MSPS does not fit (98 % CP with the IF filter).
   - Ring depth is not the limit: 6.80 ms at 10 MHz for int8×4.

## 2. Register and data-path map (what the code actually does)

**Two different things are called "CH0/CH1" in this codebase:**

| Name | Address | What it is | Evidence |
|---|---|---|---|
| RFIC SPI port CH0 / CH1 | `0x52008800` / `0x52009000`, trigger `0x00a42001` / `0x00a42021` | SPI masters to two RF transceivers. `g3_rfic_apply_live_spi` writes regs `0x7c`, `0x25`, `0x2d`, `0x21`/`0x29` (pulse) to both | [code `s2_ap_hook.c:556-615`] |
| Dump-engine Ch0 / Ch1 | Ch0 `0x50013120/24` (stock, never touched); Ch1 = `*(0x71201ddc)`, fallback `0x50020000`, regs `+0x20..+0x5c` | DMA of RXDFE output into SHARERAM. We use Ch1 only | [code `s2_ap_hook.c:286-323`], [docs §2.1] |

- **Chain selection is a 4-bit mask in L1C's `RXDFE_DUMP_CTL`** (`0x71202e64` = `1 | tap << 8 | ant_mask << 16`), and
  it feeds our one dump channel. Nothing in our code uses two DMA channels at once, and dump Ch0 is the stock
  receiver's. So "dual DMA `0x03` + `0x0c`" is not available. 4-chain capture means one mask, `0x0f`, or switching
  masks.
- **Lane layout known on the N3:** 8 B/sample, `word0` = lower set bit (ANT2 for `0x0c`), `word1` = the other.
  `word1 = 0` for a single chain [docs §2.1, §11.4].
- When two chains have different path modes, `dup=1`: 16 B/sample, chain A in `word0`, chain B in `word3`
  [code `s2_cp_hook_n3.c:484-486`, `n3_path_align.h`].
- §37.1 found RX0 mode 2 and RX1 mode 3. **Prediction:** `0x03` arrives as `dup=1` (16 B/sample), like an unaligned
  DUAL, and so do mixed masks whose two chains differ in mode. The "0x03 is 16 B/sample duplicated" comment in
  `ant_sel_to_mask` (a G3 note) is probably the same path-mode effect, not a property of RX0/RX1.
- **Gain registers:** each RFIC gets the same `r25` value in reg `0x25` and reg `0x2d`, and the `0x21`/`0x29` pulse.
  - From the `+8` pairing, `0x21/0x25` drives one chain of a chip and `0x29/0x2d` the other. So CH0 = RX0/RX1 and
    CH1 = ANT2/ANT3 (the G3 naming in `s2_ap_hook.c:528`). This is an inference.
  - The gain path writes both chips (`rfic_mask 0`), so nothing measured so far separates them.
  - `CMD_SET_RX_GAIN` already takes `a1 = rfic_mask` (1 = CH0, 2 = CH1) [code `s2_ap_hook.c:615`]. Only the
    daemon has no command that sends it (§5.4).
- §34.7 has no CH0/CH1 finding. Its gain table holds for "the radio": both chips were always written together.

## 3. CP ITCM audit (`0x7006c000..0x7006ffff`)

| Range | Size | Status on the N3 |
|---|---|---|
| `0x70000000..0x7001ffff` | 128 KiB | Dumped in LK before boot. The idle loop `0x70003bc6` was found there [docs §10.2] |
| `0x70020000..0x7006bfff` | — | Not in any dump referenced in the repo. The N3 `cp` image is 441,440 B (`0x6bc60`) [docs §2.2], so if it is a flat image at 0 it ends below `0x6c000` [unverified: the file may carry headers or other sections] |
| `0x7006c000..0x7006e4ff` | 9,472 B | **Unknown.** "100 % unused" [docs §10.2, AGENT_KT:83] is not backed by the cited 128 KiB dump. A pre-boot dump would also miss runtime use (stack, `.bss`) |
| `0x7006e500..0x7006ffff` | 6,912 B | Proven usable: our CP hook lives there. 6,904 B used, 8 B free. **4,096 B of it is the `g_lut64` atan2 table** [code `s2_cp_hook_n3.c:42-45`], so the code itself is ~2.8 KiB |

Ways to get room for 4-lane CP code (~0.6 KiB, [model] from the kernel sizes), in order of risk:

- **(C1) Smaller atan2 table.** 32×32 = 1 KiB frees 3 KiB. Phase precision drops from the 64×64 table's 42.3 dB;
  how far is not measured. That needs an offline check like `test_cp_*` before anything else.
- **(C2) Drop a rarely used mode** for a probe build: mode 5 (7.68 MSPS dup=1) or the bench op.
- **(C3) Prove `0x6c000..0x6e4ff` free, then load the hook at `0x6c000`.** Moving the hook changes the conf's
  `CP_HOOK_LOAD` and branch words, and `n3_lk_load` (shipped) and its test. Proof design: §5.4 P2a.

## 4. Ring and cycle budgets

**Ring depth** (current rings: 10 MHz `0xcc000` = 835,584 B; 20 MHz `0x8a000` = 565,248 B):

| Format | B/sample | 10 MHz rate | 10 MHz ring | 20 MHz rate | 20 MHz ring |
|---|---|---|---|---|---|
| 1 chain or `0x0c` int16 (today) | 8 | 122,880 B/ms | **6.80 ms** | 245,760 B/ms | **2.30 ms** (0 holes/s with `bw5_v2`, §37.1) |
| 4 chains int8×4 (G3 behaviour for 3-4 bit masks [sibling]) | 8 | 122,880 B/ms | **6.80 ms** | 245,760 B/ms | 2.30 ms |
| `dup=1`, or a hypothetical 4-lane int16 | 16 | 245,760 B/ms | 3.40 ms | 491,520 B/ms | 1.15 ms (never run) |

The 3.40 ms of §36.2 holds only for a 16 B/sample format. It is above the 2.30 ms already proven at 20 MHz, so
ring depth is not the blocker at 10 MHz in any format. USB is unaffected: combining stays on the radio and USB
keeps carrying 15.36 MB/s of FM bytes. Raw 4-chain I/Q would need ~123 MB/s against our ~27 MB/s.

**CP cycles.** Cortex-M7 timing model (`llvm-mca -mcpu=cortex-m7`) of one 32-byte-line loop turn. Kernels:
`tools/overnight/rx4/gen_mca_kernels.py`. The shipped mode 1 loop was taken from the built
`s2_cp_hook_n3.elf` (`0x6e89c..0x6ea3c`). Memory cost = measured − model for mode 1 = 28.36 − 25.0 = 3.36
cycles/sample (13.4 per line), applied per line read.

| Kernel | Model cyc/sample | + memory | CP load (40.6 budget) | Verdict |
|---|---|---|---|---|
| Shipped mode 1, DUAL int16 + IF filter | 25.0 | 28.36 (measured, §34.10) | 70 % | reference |
| 4-chain int8×4, DC + `[1,1]/2` IF filter, cross-product sum | 36.25 | ~39.6 | ~98 % | ✗ no margin (mode 1's worst job is +14 %) |
| 4-chain int8×4, no IF filter | 32.25 | ~35.6 | ~88 % | marginal: worst job reaches the budget |
| 4-chain int16, 16 B/sample + IF filter | 41.25 | ~48 | ~118 % | ✗ |
| 2 lanes out of int8×4 (one word) | 27.0 | ~30.4 | ~75 % | ✓ |
| Any 2 of 4 lanes (+1 `pkhbt`/`pkhtb`, +1 load) | ~29 | ~32.4 | ~80 % | ✓ [model, extrapolated from the row above] |
| 4-chain int8×4 at 7.68 MSPS (pair average + 4-way sum, B/W) | ~35 a output | ~42 | ~52 % (81.2 budget) | ✓ but B/W only |

All models leave out the per-job overhead (MPU, cache invalidate, DC tracker). The measured mode 1 figure
includes it, which is why the memory column above is "measured minus model".

**What the extra chains buy** (ideal combiner, Monte Carlo, 400,000 draws, equal-mean Rayleigh branches;
level that 99 % / 90 % of the time is exceeded, relative to one branch's mean) [model]:

| Combiner | Mean | 1 % outage | 10 % outage |
|---|---|---|---|
| One antenna | 0.0 dB | −20.0 dB | −9.8 dB |
| **DUAL today (2-way)** | +3.0 | −8.3 | −2.7 |
| Select best of 4 | +3.2 | −4.2 | −0.8 |
| **Best 2 of 4, combined** | +5.0 | **−2.0** | +1.3 |
| All 4 combined | +6.0 | −0.9 | +2.4 |
| 2 antennas each split to 2 chains (independent noise) | +6.0 | −5.3 | +0.3 |

The shipped law sums cross-products, which weights each chain by power rather than SNR. It is not the ideal
combiner, and a noise-only lane adds noise. Any 4-lane mode must therefore drop lanes whose power is near the
noise floor.

## 5. The probe

### 5.1 What it changes on the radio

**What it touches:**

- Only lines appended to `/data/local/tmp/odji/analog.cmd`.
- For each `capture <m>`, the shipped hook:
  - writes `RXDFE_DUMP_CTL` with `ant_mask = m`. That word is written on every stream start; only the value is new
    for `m` ∈ {1, 2, 3, 5, 6, 7, 9, a, b, d, e, f};
  - arms, runs and stops dump Ch1 into our ring exactly as for mask 4.
- No TX, no `/vendor`, no flash, all RAM. `readmem` reads only SHARERAM (`0x73…`) and, optionally (step 9), four
  RXDFE counter words that analog-n3 read on an N3 [sibling].

**The one unknown risk:** how N3's L1C reacts to chain bits 0/1 it does not run.

- Best case: the capture works.
- Benign failure: the DMA never starts (the hook's 500 ms timeout, an empty file).
- Worst plausible case: L1C asserts and the radio drops off USB. The daemon then resets Sparrow2. That reset is safe
  **only while `dji_glasses` is stopped** (project guide §2.6). Hence:
  - unguarded tethered session only (`no_guard`);
  - unknown masks one at a time, with a health check after each;
  - the first failure ends the probe.

### 5.2 Runbook (PowerShell 5.1, run from the repo root)

```powershell
$adb = "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.EXE"
$out = "build\overnight\rx4_live"
New-Item -ItemType Directory -Force $out | Out-Null
function Invoke-N3([string]$s) { $s -replace "`r`n", "`n" | & $adb shell sh }
# analog.cmd is an append-only journal (sdr/sdr_command_reader.h): always append, never truncate
function Send-Cmd([string]$c) { Invoke-N3 "echo '$c' >> /data/local/tmp/odji/analog.cmd" }
function Test-N3 {
  Invoke-N3 @'
grep -E '^(frames|ant_active)=' /data/local/tmp/odji/analog.status
grep -cE 'site=5|USB error|reconnect' /data/local/tmp/odji/sdr_daemon.log
echo "glasses=$(getprop init.svc.dji_glasses) 0x1c00=$(grep -c 0x1c00 /proc/net/unix)"
'@
}
function Get-Cap([string]$m, [string]$tag) {
  Invoke-N3 "rm -f /data/local/tmp/odji/capture_*.iq"
  Send-Cmd "capture $m"
  $f = $null
  for ($i = 0; $i -lt 24 -and -not $f; $i++) {
    Start-Sleep -Milliseconds 250
    $f = Invoke-N3 "ls /data/local/tmp/odji/capture_*.iq 2>/dev/null" | Select-Object -First 1
  }
  if (-not $f) { Write-Warning "mask $m : no file (command failed)"; return }
  & $adb pull $f.Trim() "$out\cap_m$($m)_$tag.iq" | Out-Null   # adb pull: binary-safe (PS 5.1 '>' is not)
  (Get-Item "$out\cap_m$($m)_$tag.iq").Length
}

# 0. Preflight (STOCK_DIGITAL, /vendor ro), force an UNGUARDED session, start on the VTX channel (e.g. B2 5752)
Invoke-N3 @'
grep ' /vendor ' /proc/mounts
echo "svc=$(getprop init.svc.dji_glasses) prop=$(getprop dji.glasses_service) sock=$(grep -c 0x1c00 /proc/net/unix)"
touch /data/local/tmp/odji/no_guard
sh /data/dji/analog/n3_analog_launcher.sh start B 2 5752
'@
Start-Sleep -Seconds 8
Send-Cmd "set-antenna dual"; Start-Sleep -Seconds 4
Test-N3     # must show frames advancing and glasses=stopped before going on

# 1. Path modes at this boot (predicts which masks come out dup=1)
Send-Cmd "readmem 731d1c04 70"; Send-Cmd "readmem 73195d60 90"; Start-Sleep -Seconds 1
& $adb pull /data/local/tmp/odji/mem_731d1c04.bin "$out\mem_731d1c04.bin" | Out-Null
& $adb pull /data/local/tmp/odji/mem_73195d60.bin "$out\mem_73195d60.bin" | Out-Null

# 2. Pin the gain AUTO settled on, so every mask is captured at one gain (read idx from the log first)
Invoke-N3 "grep -E 'gain -> idx=|gain idx' /data/local/tmp/odji/sdr_daemon.log | tail -n 3"
# Send-Cmd "set-gain index 6"    # <- put the index shown above

# 3. Known-good references
foreach ($m in '4','8','c') { foreach ($k in 1,2) { Get-Cap $m "on$k" } }

# 4. Unknown singles: one at a time, health after each; STOP on the first site=5 / USB error
foreach ($m in '1','2') { foreach ($k in 1,2,3) { Get-Cap $m "on$k" }; Test-N3 }

# 5. Each unknown chain beside a known one in the SAME capture (coherent leakage test), then RX0+RX1
foreach ($m in '5','a','9','6','3') { foreach ($k in 1,2) { Get-Cap $m "on$k" }; Test-N3 }

# 6. 3- and 4-chain masks (the G3 packs int8 I/Q for these)
foreach ($m in 'f','7','b','d','e') { foreach ($k in 1,2) { Get-Cap $m "on$k" }; Test-N3 }

# 7. Only if step 4 showed the VTX on RX0/RX1: stream them live, 15 s each, then back to DUAL
# Send-Cmd "set-antenna rx0"; Start-Sleep 15; Invoke-N3 "grep '\[perf\]' /data/local/tmp/odji/sdr_daemon.log | tail -n 3"
# Send-Cmd "set-antenna rx1"; Start-Sleep 15; Invoke-N3 "grep '\[perf\]' /data/local/tmp/odji/sdr_daemon.log | tail -n 3"
# Send-Cmd "set-antenna dual"
# Then: split feed or own antenna? Cover the left, then the right antenna by hand while taking 3 x 'capture 5' and 'capture a':
# a split feed keeps the RX0/ANT2 power ratio; separate antennas do not.

# 8. VTX OFF: noise floor of every lane at the same gain
foreach ($m in '4','8','1','2','f') { Get-Cap $m "off1" }

# 9. Optional, last: RXDFE0..3 tick counters (4-byte MMIO reads; analog-n3 read these on an N3), twice 1 s apart
# foreach ($a in '520410b8','520420b8','520430b8','520440b8') { Send-Cmd "readmem $a 4" }; Start-Sleep 1
# (pull mem_520410b8.bin etc., repeat, compare)

# 10. Restore and clean up, then the STOCK_DIGITAL checklist (report section 9.5)
Send-Cmd "set-gain auto"
Invoke-N3 @'
sh /data/dji/analog/n3_analog_launcher.sh stop
rm -f /data/local/tmp/odji/no_guard /data/local/tmp/odji/capture_*.iq /data/local/tmp/odji/mem_*.bin
grep ' /vendor ' /proc/mounts
echo "dji_glasses=$(getprop init.svc.dji_glasses)/$(getprop dji.glasses_service) 0x1c00=$(grep -c 0x1c00 /proc/net/unix)"
echo "gfsk=$(getprop init.svc.dji_gfsk_agent) perf=$(getprop init.svc.sys_perf_log) media=$(getprop init.svc.dji_media_server)"
'@

# 11. Offline
.\.venv\Scripts\python.exe tools\overnight\rx4\rx4_probe_analyze.py $out --json "$out\report.json"
```

Each capture is one 835,584 B ring snapshot (6.8 ms at 8 B/sample). `capture` stops warm DMA and seize suppression
for its duration, as it always has, so a stock 6 ms seize can leave a stale stretch. The analyzer takes medians
over 8,192-sample blocks, and each mask is taken at least twice.

### 5.3 Reading the result

`rx4_probe_analyze.py` reads each file under the four layouts (`i16x2`, `i16dup`, `i16x4`, `i8x4`) and guesses
the true one from the bytes:

- packed int8 if the halfwords are not small sign-extended values;
- otherwise the int16 layout whose lanes show TV lines at the right rate.

Per lane it reports zero share, DC, RMS, lag-1 smoothness and the FM line rate (15,734 / 15,625 Hz = a VTX at the
assumed 15.36 MSPS; a doubled or halved rate means the layout's stride is wrong). Per pair it reports |ρ| and the
weak-lane SNR it implies, which detects VTX energy ~20–30 dB below the line test. Offline tests (synthetic):

- layouts told apart;
- a −3 dB lane found within 1.5 dB;
- a 2-sample path-mode lag found;
- noise lanes rejected.

| Observation | Verdict | Next |
|---|---|---|
| `capture 1/2` empty, or all-zero lanes | RX0/RX1 not clocked by this L1C build | QuadFusion closed on the N3. Keep DUAL |
| RX0/RX1 lanes noise only: no line rate, pair SNR vs ANT2 < −20 dB, level ≈ VTX-off level | Chains run, no antenna | Same: closed, with evidence. Note it in §2.2 |
| VTX on RX0/RX1, power ratio to ANT2/3 fixed under hand shadowing | Split feed (H1) | ≤ +3 dB array gain (model). Worth it only as best-2-of-4 if cheap |
| VTX on RX0/RX1, ratio changes under shadowing | Independent antennas (H2) | Build best-2-of-4 (§6) |
| `0x0f` gives `i8x4`, 4 live lanes | One-ring 4-chain format exists on the N3 | §6 path A |
| `0x0f` gives `i16x4` / dup (16 B/sample) | 4 lanes at twice the ring rate | §6 path B: 10 MHz only, 2-lane read |
| `0x0f` gives `i16x2` (only 2 lanes) or fails | No 4-chain format | Only slow mask switching (§6 D) |
| `0x03` / mixed masks `dup=1` exactly when their path modes differ (step 1) | Confirms §2's prediction | Extend `n3_path_align.h` to all four entries before any 4-lane mode |

### 5.4 Phase 2 probes (designed, not built)

- **P2a, CP ITCM tail.** An opt-in flag for `n3_lk_load`, the same LK console `dw` reads and `mw` writes it already
  issues:
  1. read `0x7006c000..0x7006e4ff` before boot; any non-zero word means it belongs to the CP image: stop there;
  2. fill it with an address-derived pattern;
  3. at the next radio reset (normal Analog stop/start), read it again before the images load.
  - Intact pattern: the CP never touched it in a whole session.
  - Zeros: SRAM was cleared by the reset (inconclusive).
  - Other data: used at runtime (negative result).
  - Touches only the shipped loader and its test; not done tonight.
- **P2b, which RFIC feeds which lane.** A daemon debug command `set-gain-chip <idx> <mask>` → `CMD_SET_RX_GAIN`
  with `a1 = 1` (CH0) or `2` (CH1), then `capture f` in the same `analog.cmd` batch. L1C's template refresh (~160 ms)
  restores both chips afterwards. A capture taken within milliseconds shows which lanes moved. Userspace only.
- **P2c, rate counter.** Not needed: the line rate in the capture gives each lane's sample rate.

## 6. Architecture blueprint (only if §5 shows the VTX on RX0/RX1)

Ranked:

1. **A. Best-2-of-4 cross-product combining on the CP (needs `0x0f` = int8×4, 8 B/sample).**
   - **Fit:**
     - CP ~30–33 cycles/sample (75–81 %);
     - ring 6.80 ms;
     - USB unchanged;
     - AP adds ~100–200 B (mode flag, path alignment for entries 0/1) inside its 591 B free.
   - **How it works:**
     - The combining law stays the shipped one: per-chain `z[n]·z*[n−1]` summed, one atan2.
     - Chains are picked once per job (0.53 ms) from lane powers measured on every 16th job (~2 % overhead), with a
       floor that drops noise-only lanes.
     - Every pair is one `pkhbt`/`pkhtb` away from a 2-lane word, so one loop serves all six pairs.
   - **Payoff:** +6.3 dB at 1 % outage over DUAL with independent antennas, +3 dB (array gain) with split feeds [model].
   - **Needs** CP ITCM space (§3: C1, C2 or C3) and all four antennas in one path mode.
2. **B. Same, from a 16 B/sample format:** read 2 of 4 lanes. Memory doubles to ~6.7 cycles/sample, so ~78–82 % CP
   [model]. 10 MHz only: the 20 MHz ring would be 1.15 ms.
3. **C. Four-chain B/W "range mode" at 7.68 MSPS:** all four summed, ~52 % CP [model].
   - Costs colour (Nyquist 3.84 MHz) and fine detail.
   - The 7.68 MSPS modes 3/4 already exist, so this is a variant of them.
   - Useful only at the edge of range, where the colour killer drops colour anyway.
4. **D. Mask switching `{0x03}` ↔ `{0x0c}`.** Each switch re-arms the DMA, with ≥ 1 full 1 ms tick held off
   (`VTASK_DELAY(2)` in `rxdfe_arm_dma_nowait`), so ~2–3 ms (30–50 lines) are lost per switch, plus a path-mode
   heal per pair. Only as slow (≥ 1 s) selection, which `AUTO` already does per antenna.
5. **E. Dual-core split (AP sums RX0/RX1 cross-products, CP adds them to RX2/RX3 before atan2).**
   - AP +~45 % on top of ~35 % [model; AP share from §37.1's fit cycles];
   - 123 MB/s more cross-core traffic through LK SRAM;
   - lock-step jobs and one job (0.53 ms) more latency.
   - Rejected while A fits on the CP alone.
6. **F. Full 4-way MRC at 15.36 MSPS:** 88–98 % CP [model]. Rejected: mode 1's worst job is already 14 % above its
   typical one.
7. **G. CEVA-X DSP:** the compute is there (§23.1). Still blocked by loading code into an encrypted, stock-shared
   core. Not before A.

## 7. Verified offline vs not

- **Verified offline:**
  - the code paths cited;
  - the 1,797 `rb` log lines;
  - the timing models (`llvm-mca`, calibrated on the built mode 1 loop);
  - the diversity Monte Carlo;
  - the analyzer on synthetic captures (`tests/test_rx4_probe_analyze.py`, 7 tests).
- **Not verified, needs the goggles:**
  - whether RX0/RX1 hear anything;
  - any mask other than 4/8/c on the N3;
  - the `0x0f` format;
  - L1C's reaction to chain bits 0/1;
  - CP ITCM below `0x6e500`;
  - every CP cycle figure for a 4-lane kernel (models only; no 4-lane kernel was built).

---

## 7. Live Hardware Verdict (2026-12-19, B2 5752 MHz, −30 dB, unguarded `no_guard`)

Ran the §5.2 probe verbatim with shipped binaries (`gain idx=2`) and analyzed all 18 captures (`build/overnight/rx4_live/report.json`):

- **`0x01` (`RX0`) and `0x03` (`RX0+RX1`):** 0 B (DMA never armed).
- **`0x05` (`RX0+ANT2`):** Lane 0 (`RX0`) `rms=0.0` (dead), Lane 1 (`ANT2`) `rms=1081` (NTSC).
- **`0x0a` (`RX1+ANT3`):** Lane 0 (`RX1`) `rms=12.5` (uncorrelated noise, no NTSC), Lane 1 (`ANT3`) `rms=880` (NTSC).
- **`0x0f` (all 4 chains, `i8x4`):** Sparrow2 **does** emit packed 8-bit 4-chain `i8x4` on N3, but **Lane 0 (`RX0`) and Lane 1 (`RX1`) are `zero=1.00` / `rms=0.0` (`|ρ| <= 0.04`, −28 dB uncorrelated noise in capture 2)** while **Lane 2 (`ANT2`, `rms=67.8`) and Lane 3 (`ANT3`, `rms=55.7`) lock full-strength NTSC (`15,737.7 Hz`, `r=1.00`, `|ρ|=0.999`)**.

**Verdict (settled on live hardware):** `RX0`/`RX1` have no connected 5.8 GHz antennas / active RXDFE signal on DJI Goggles N3 (`e3t_zv300`). QuadFusion is closed on N3; `DUAL` (`ANT2 + ANT3`) already uses 100% of the N3's physical antennas.
