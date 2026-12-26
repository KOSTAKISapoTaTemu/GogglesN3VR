# Overnight Analog Limits Report (2026-12-20, offline PC-only)

> **Branch:** `overnight/analog-limits-2026-12-20` (branched from `origin/main` `2fa8927`, v0.5.0)
> **Hardware touched:** **NONE** (strictly offline; zero `adb`, `fastboot`, `s2_usb3_ctl`, or `die_probe` commands run).
> **Evidence labels:** Every figure below is tagged **[measured-offline]**, **[modelled]**, **[from-docs]**, or **[unverified]**.

---

## 1. TL;DR

- **Ready to test (5 opt-in prototypes, all off by default, byte-identical to `main` when off):**
  1. **Latency logging (`lat_us=p50/p95`, `recyc_min_us=`, on by default)** + **`exp_disp_latest`** (`2d76a7c`, `ea137f2`, `01aae49`): `recyc_min_us` settles whether VOP is FIFO (`≥ 17.2 ms` → `exp_disp_latest` saves **−2.18 ms [modelled]**) or latest-wins (`~12.1 ms` → leave off); `LATE_LATCH_UNCAPPED` saves **−1.4 ms [modelled]** regardless.
  2. **20 MHz continuous feed (`ODJI_CAP_BW5_V2`, `exp_bw5_v2` / `set-bw5-v2 1`)** (`f1bb662`, `cba9ef6`, `0bd5b6c`): found the intra-request loss cause (the 25-tick yield lands ~9 µs short of the 1.033 ms snap); v2 drops modelled pipelined losses at ×1/×2/×4/×8 from `7.15/5.10/4.50/4.35` to **`0/0/0/0` losses/s [modelled]** and adds 3×3 ms antenna-change rate re-probing.
  3. **Weak-signal quality (`exp_weak_adapt`, `exp_chroma_smooth`)** (`cd73c78`, `caaaf76`): shipped `ADAPTIVE` misclassifies FM noise as motion on 45–85% of still NTSC at 10–6 dB (PAL 68–91%); `weak_adapt` cuts false motion to ≤1.4% (+4 to +16 dB synthetic PSNR, −7 to −28% real flicker); `chroma_smooth` cuts 8 dB hue σ `26.0° → 21.0°` NTSC / `36.9° → 23.5°` PAL with 0 false-colour fields **[measured-offline]**.
- **Impossible on N3:** **"Quadrafusion" / 4-antenna MRC** is confirmed impossible — N3's `za530_lite` has only 2 active chains (`RXDFE2/3`), no 4-chain capture format, CP at 28.36/40.6 cycles, and 8 B CP ITCM free (**[from-docs] + [measured-offline]**).
- **Shipped-code risks found:** (1) `s2_ap_hook.elf` `.bss` (`0x611f9e20`) sits only **16,864 B** below CP `.bss` (`0x611fe000`) with no linker guard — **guard added** (`39a2586`); (2) at 20 MHz, a TX-full wait can silently lap the ring (fixed in `exp_bw5_v2`, `0bd5b6c`, untouched in shipped path); (3) `AUTO` starts on idle `RX1` (`g_auto_ant_idx = 3u`) until a blitz succeeds (proposed in §8, not applied).
- **Safety & verification:** **Zero `adb` or hardware commands run tonight**; `device/prebuilt/`, `device/analog-sdr/*.sh`, and `host/dxgi-nvenc-sender/SHA256SUMS.txt` are untouched; **1,028/1,028** tests pass (baseline **979**) and **11/11** default-OFF decoder hashes match `main` byte-for-byte.

---

## 2. Ranked Findings Table

**Top-level priority ranking (by expected gain × confidence ÷ risk):**

| Rank | Goal | Finding | Expected gain (labelled) | Confidence | Goggles risk | Effort to ship | State | Commit(s) |
|---|---|---|---|---|---|---|---|---|
| 1 | G1 | AP `.bss` linker guard (`__bss_end <= 0x611fe000`) | Prevents silent CP `.bss` corruption (16.5 KiB margin) **[measured-offline]** | High | None | Trivial | (A) | `39a2586` |
| 2 | G3 | SHM3 `lat_us=p50/p95` & `recyc_min_us=` logging | Unlocks real latency & VOP queue proof (`~4.1/4.6 ms` capture→push) **[modelled]** | High | None | Ready | (A) | `2d76a7c`, `01aae49` |
| 3 | G4 | `exp_chroma_smooth` (burst-gated vertical chroma avg + coring) | 8 dB hue σ `26.0→21.0°` NTSC / `36.9→23.5°` PAL; `+1.5–1.7 dB` real chroma; 0 false colour **[measured-offline]** | High | Low (userspace) | Low | (A) | `cd73c78`, `caaaf76` |
| 4 | G1 | `ODJI_CAP_BW5_V2` (`exp_bw5_v2`): later snap + 64-word sweep + 3×3 ms re-probe + TX-wait re-poll | Pipelined 20 MHz losses `7.15/5.10/4.50/4.35 → 0/0/0/0 /s` **[modelled]**; fixes 6/12 antenna-change drops **[from-docs]** | Medium-High | Medium (AP hook) | Medium | (A) | `cba9ef6`, `f1bb662`, `0bd5b6c` |
| 5 | G4 | `exp_weak_adapt` (noise-following ADAPTIVE / grain / comb) | Cuts false motion `45–91% → ≤1.4%`; `+4–16 dB` synth still PSNR; `−7–28%` real flicker (mixed real luma, needs A/B) **[measured-offline]** | Medium | Low (userspace) | Low-Med | (A) | `cd73c78`, `caaaf76` |
| 6 | G3 | `exp_disp_latest` (bounded VOP queue, cap 2) | `−2.18 ms` if VOP is FIFO; `+0.79 ms` if latest-wins (`recyc_min_us` decides) **[modelled]** | Medium | Low (renderer) | Low | (A) | `ea137f2` |
| 7 | G3 | `LATE_LATCH_UNCAPPED` (scale past `PRESTAGE_ROWS`) | `−1.4 ms` capture→scanout under either VOP model, 0% tear **[modelled]** | Medium-High | Low | Low | (B) | `fa72c41` |
| 8 | G2 | `dup=1` path-alignment pre-arm (`exp_pa_prearm`) | `67.4 → 0` lost blocks per start; open-hold `895 → 278 ms` **[modelled]** | Medium | Medium (first tune) | Medium | (B) | `ed3ecf5` |
| 9 | G1 | Mode 6 pair-averaging (`shadd16`, mode 7 candidate) | 6 dB clicks `1,694 → 319`, 3 dB `10,669 → 4,425` at `+1.25` cyc/out (~58% CP) **[measured-offline]** | High | High (8 B CP ITCM free) | High | (B) | `81883d4` |
| 10 | G2 | 4-chain MRC ("Quadrafusion") on N3 | Impossible: 2 active chains (`RXDFE2/3`), no 4-chain format, CP 70%, 8 B ITCM free **[from-docs]** | High | N/A | N/A | (C) | `ed3ecf5` |

**Goal 3 (glass-to-glass latency):**

| # | Finding | Evidence | Verdict |
|---|---|---|---|
| G3-1 | SHM3 `ts_us` / `frame_ts_us` now stamped with field arrival time (`arr2buf_us` origin); renderer logs `lat_us=p50/p95` and `recyc_min_us=` on `shm3:` | [measured-offline] unit + wiring tests | (A) default-on logging (`2d76a7c`, `01aae49`) |
| G3-2 | W0 `inflight=2.00–2.38`, `recyc_us=21–33 ms` is compatible with both FIFO VOP (38% stacked → `exp_disp_latest` saves `−2.18 ms`) and latest-wins VOP (`recyc_min_us ≈ 12.1 ms` → `exp_disp_latest` costs `+0.79 ms`) | [modelled] `sim_display_latency.py` + `libduml_hal.so` disassembly | (A) opt-in `exp_disp_latest` (`ea137f2`); `recyc_min_us < 16,900` decides on bench |
| G3-3 | `SHM3_PRESENT_STRIP` yields 22.91 ms mean but **71.6% tear rate** without scanout phase; `LATE_LATCH_UNCAPPED` saves `−1.4 ms` with 0% tear under both VOP models | [modelled] 8 seeds × 3,600 fields | STRIP = (C); `LATE_LATCH_UNCAPPED` = (B) |
| G3-4 | Decode affinity `0x6` (leaving core 0 to USB FIFO 45) serializes 2 of 3 fixed slices on 2 FIFO cores (`7.5 → 45.5 ms` in `ANALOG_RESEARCH.md:309`) | [from-docs] + [modelled] | (C) dead end; keep `7u` |

**Goal 1 (20 MHz feed):**

| # | Finding | Evidence | Verdict |
|---|---|---|---|
| G1-1 | The second cause inside a request is the 25-tick yield: it lands ~9 µs before the 1.033 ms snap, ~4 losses/s at every request length | [modelled], fitted to §34.7 (rms 0.86/s) | Fixed by the opt-in v2 rules: 0 losses/s pipelined, 0–1.6/s unpipelined |
| G1-2 | The per-request start lag explains the x1 → x8 halving. L2 pipelining (§36) already halved it | [modelled] + [from-docs] | v2 moves the gain sweep into the request |
| G1-3 | A wait for a free TX slot can make the 20 MHz reader lap silently | code reading [measured-offline] | v2 rule 5. The shipped loop keeps the exposure |
| G1-4 | Pair averaging at 20 MHz cuts clicks at 6 dB from 1,694 to 319 for +1.25 cycles per output | [measured-offline] + [modelled] | (B): CP ITCM has 8 B free |
| G1-5 | DC fit at x2 needs no CP change. Blocked by `DCF_LEAN_LAG` and the added lag | [measured-offline] code + [modelled] | (B) after v2 |
| G1-6 | DUAL at 20 MHz: clean format fits the CP budget, duplicated format cannot fit the ring | [modelled] | (B) / (C) |
| G1-7 | No proven-free memory for a bigger 20 MHz ring | [from-docs] | (C) until the read-only scans in §9 |

**Goal 4 (clarity, colour, weak signal):**

| # | Finding | Evidence | Verdict |
|---|---|---|---|
| G4-1 | The ADAPTIVE motion test reads FM noise as motion: 45 / 69 / 85 % of a still NTSC picture at 10 / 8 / 6 dB (PAL 68 / 83 / 91 %), halving vertical detail and adding flicker | [measured-offline] synthetic | Fixed by the opt-in `weak_adapt` (mflag ≤ 1.4 %) |
| G4-2 | `weak_adapt` (noise-following ADAPTIVE threshold, grain filter and comb match): +4 to +16 dB luma PSNR on still scenes at 10–6 dB (+1.6 to +9.4 at 14 dB), +0.1 to +2.7 dB on motion; streaks at 8–6 dB down in every case except PAL bars at 6 dB (0.58 → 0.83 /f) | [measured-offline] synthetic | (A) as an opt-in flag, off by default |
| G4-3 | On real captures `weak_adapt` is mixed: luma −0.5 to −0.7 dB against a noisy reference, streaks −41 to −47 % at 10–8 dB but +40 % at 6 dB, flicker −7 to −28 % | [measured-offline] `build/bench-041` | Needs the goggles A/B in §9 before any default change |
| G4-4 | `chroma_smooth` (burst-gated vertical chroma average + noise-power coring): hue sd at 8 dB 26.0 → 21.0° NTSC, 36.9 → 23.5° PAL; saturation bias +10 / +16 % → +3 / +3 %; zero false colour in all `test_cvbs_weak.c` cases | [measured-offline] synthetic + real (chroma +1.5 to +1.7 dB) | (A) as an opt-in flag, off by default |
| G4-5 | The despiker never fires at 10–6 dB (bit-identical output with it off), and a noise-scaled despiker does not either | [measured-offline] | Keep it for clean-signal OSD dashes. No change |
| G4-6 | CP click blank: the `[1,1]/2` IF filter removes the clicks (0.7 → 0.01 % at 8 dB). The blank shift (0, 4–7) makes no measurable difference at 10–6 dB | [measured-offline] with a modelled CP front end | (C) no change |
| G4-7 | The DCF_LEAN 19 % figure predates L2 pipelining. With L2 the model gives 1.0 / 0.1 %, and DUAL is likely CP-limited | [modelled] + [from-docs] | (B): measure first (§9) |

**Goal 2 (antenna diversity):**

| # | Finding | Evidence | Verdict |
|---|---|---|---|
| G2-1 | No offline evidence that RX0/RX1 carry antennas or signal. The N3 blitz never captures them (`npairs = 1u` since `079d3f2`), so the `-10000` scores in 936 log lines are a code artifact. 4-chain MRC is impossible: no 4-chain format, CP at 28.36 / 40.6 cycles, 8 B ITCM free | [from-docs] §2.2 + [measured-offline] code and logs | (C). Read-only check in §9 |
| G2-2 | `AUTO` starts on RX1 (`g_auto_ant_idx = 3u`), the idle chain, until a blitz probe succeeds, and the probe can be skipped | [measured-offline] code reading | Proposed in §8, not applied |
| G2-3 | Coherent MRC at CP size against the shipped differential law: threshold −0.21 to −0.35 dB (static and slow fading), ~0 at Rician fd 580, worse in Rayleigh fd 580. SNRo +0.6 to +1.3 dB | [modelled], 6 seeds × 196,608 samples | (C). Fits ITCM (418 B against 420 B, 25.00 cyc/sample in llvm-mca) but only as a replacement of mode 1, not as an opt-in |
| G2-4 | The AP 10.24M fallback (`burst_pack_fm_dual`) falls back to one antenna at ≥ 6 dB static imbalance (threshold 6.89 against 6.32 dB for the CP law) | [modelled], rule checked against source | Note only |
| G2-5 | The field click ratio 0.30 / 0.53 = 0.57 matches the model's 0.58 at ~6 dB branch imbalance, not equal branches (0.05) | [from-docs] + [modelled] | Consistency, not proof |
| G2-6 | Arming the path alignment before the first tune removes the dup=1 start loss (67.4 → 0 blocks per start, open-hold 895 → 278 ms), with the first-tune window and margin unchanged (519.0 / 54.4 ms) | [modelled] + [measured-offline] logic check of `n3_path_align.h` | (B). Unknown: whether the measured result is valid at the first tune (§9) |
| G2-7 | Line-level concealment: +2 to +7 dB PSNR on deep fades and half the flicker on still scenes, but motion-edge dashes rise 0.95 → 30.3 and 1.27 → 108 per field | [measured-offline], scratch decoder | (C). No flag added |


---

## 3. Per-Goal Investigations

### 3.1 Goal 3 — Glass-to-Glass Latency

Commits on this branch: `2d76a7c` (`lat_us=p50/p95` instrumentation), `ea137f2` (`exp_disp_latest` prototype), `01aae49` (`recyc_min_us=` logging), `fa72c41` (`sim_display_latency.py` + tests).

#### 3.1.1 Instrumentation (Verdict A — default-on logging)
- **Daemon (`s2_sdr_daemon_n3.c`):** looks up the field's last-sample arrival timestamp (`arr2buf_us` `CLOCK_MONOTONIC` origin) before commit (`:4012`) and stamps `g_shm->slot[idx].ts_us` and `g_shm->frame_ts_us` (`:1409`), falling back to commit time for UI/static/late fields or stamps older than 200 ms.
- **Renderer (`n3_analog_disp.c`, clean-room `n3_lat_stats.h`):** zero AnalG3N includes; reads `sl->ts_us` on commit (`:1753`), records `push_us - ts_us` right after `duss_hal_display_push_frame` (`:1828`), and reports `lat_us=<p50>/<p95>` plus `recyc_min_us=<min>` on each 2 s `shm3:` line (`:1858`). Expected `lat_us` today: ~`4062/4587 µs` **[modelled]**.
- **Tests:** `device/analog-sdr/test_n3_lat_stats.c` (suite `lat_stats` in `test_analog_native.py`) verifies nearest-rank p50/p95 against `qsort` over 400 random windows **[measured-offline]**. Note: MP4 DVR timestamps shift ~8–10 ms earlier (still monotonic) because `avc_render` reads the same `ts_us`.

#### 3.1.2 Display queue depth & `exp_disp_latest` (Verdict A — opt-in flag)
- **Offline `libduml_hal.so` disassembly (`build/n3inspect/libduml_hal.so`):** `display_push_frame` (`0xc3ca0`) sets `iq_mode=3` and calls `ioctl(fd, 0xc4204462, &req)` (`DISP_VOP_PUSH_FRAME`). The HAL also exports `duss_hal_display_register_vsync_callback` (`0xc40b0`), `duss_hal_display_wait_sync_signal` (`0x64990`), `duss_hal_display_plane_peek_displaying_frame` (`0xcbd00`, ioctl `0xc4204465`), and `duss_hal_display_plane_pop_frame` (`0x65340`) **[measured-offline]**.
- **Two competing readings of W0 (`inflight=2.00–2.38`, `recyc_us=21026–33094` [from-docs §36.3]):**
  - **FIFO VOP:** 38% of pushes queue behind an already-queued frame (+16.7 ms each). `exp_disp_latest` (cap 2, wait up to 2 ms for a late recycle, drop if still full, never drop 2 in a row) saves **−2.18 ms [modelled]**.
  - **Latest-wins VOP:** VOP keeps only the newest pending frame (matches W0 slightly better: `inflight 1.99–2.33`, `recyc 18.9–32.2 ms`, and `recycle_frame`'s existing comment). Under latest-wins, `exp_disp_latest` adds **+0.79 ms [modelled]** and should stay off.
- **How `recyc_min_us=` settles it on the morning bench:** FIFO never recycles below `~17,174 µs`; latest-wins recycles down to `~12,100 µs` **[modelled]**. Any `recyc_min_us < 16,900` proves latest-wins.
- **Flag:** `/data/local/tmp/odji/exp_disp_latest` (optional contents `[cap [wait_us]]`, `cap` clamped to 2–3, checked at start and every 2 s). Pure policy logic in `device/analog-sdr/n3_disp_policy.h`, tested in `test_n3_lat_stats.c`.

#### 3.1.3 Early presentation timing simulator (`tools/overnight/sim_display_latency.py`)
8 seeds × 60 s (3,600 NTSC 59.94 Hz fields against drifting 60.00 Hz VSYNC, 4-strip `dec_us=8.4 ms`, `PRESTAGE_ROWS=1010`, ~1.2 ms post-commit) **[modelled]**:

| Policy | mean (ms) | p50 (ms) | p95 (ms) | max (ms) | tear % | Notes |
|---|---:|---:|---:|---:|---:|---|
| `FIELD_UNBOUNDED` (FIFO) | 33.28 | 33.12 | 41.02 | 43.11 | 0.0 | Shipped path if VOP is FIFO |
| `FIELD_UNBOUNDED` (latest-wins) | 30.31 | 30.38 | 37.69 | 43.11 | 0.0 | Shipped path if VOP is latest-wins |
| `DISP_LATEST` (either model) | 31.10 | 31.11 | 38.56 | 58.02 | 0.0 | 0.32% fields dropped |
| `SHM3_PRESENT_STRIP` | 22.91 | 22.91 | 25.06 | 29.06 | **71.6** | Dead end without scanout-phase lock |
| `LATE_LATCH` (capped) | 29.62 | 29.73 | 36.94 | 57.67 | 0.0 | 0.40% fields dropped |
| `LATE_LATCH_UNCAPPED` (FIFO / LW) | 31.89 / 28.86 | — | 39.57 / 36.15 | 41.58 | 0.0 | **−1.4 ms** under either VOP model (Verdict B) |

#### 3.1.4 CPU / scheduling items (Verdict C — no prototype)
- **Decode affinity `0x6` vs `7u` (`s2_sdr_daemon_n3.c:3600, :3883`):** 3 fixed slices on 2 `SCHED_FIFO` cores serialize two slices back to back (`T2 = T3 + P/3`, already measured `7.5 → 45.5 ms` in `ANALOG_RESEARCH.md:309` **[from-docs]**); USB FIFO 45 on core 0 already preempts decode. Dead end.
- **`bb_wait_for_wr` (`:3681`):** 16 KiB read granularity = ≤1.07 ms (0.53 ms avg **[modelled]**); 8 KiB reads already rejected in W5.
- **`FIELD_LATE_US 2500` (`:3828`):** stall path only; zero steady-state latency impact.

### 3.2 Goal 1 — Continuous 20 MHz (30.72 MSPS) Feed

Commits on this branch: `39a2586` linker guard, `cba9ef6` gain sweep in pieces, `f1bb662` opt-in v2 read-loop rules, `bd70bb7` ring model, `81883d4` pair-average CP kernel prototype, `c993686` rate-class note, `0bd5b6c` v2 re-poll after a TX-full wait.

#### 1.1 The second cause inside a request (§34.7)

**Model.** `tools/overnight/sim_bw5_ring.py` is an event model of `run_iq_field_fm` at bw=5: writer 245,760 B/ms, ring `0x8a000` = 565,248 B, snap at 253,952 B (1.033 ms, `ring_snap_short`), chunks of `RING_SHORT_CHUNK` = 65,536 B, CP mode 6 at 22.2 cycles per output plus the fixed cost per job, the 25-tick `VTASK_DELAY(1)`, the 512-word gain sweep, and requests of x1/x2/x4/x8 epochs. Two free parameters were fitted to the §34.7 table: wake latency after the tick edge 12.0 µs and unpipelined start lag 0.25–1.65 ms (rms 0.86 losses/s) **[modelled]**. A least-squares fit of the §34.7 table on its own gives 4.14/s inside requests + 0.399 per request **[from-docs]**.

**Causes, ranked [modelled]:**

1. **The 25-tick yield.** At x2 the reader is always caught up (jobs of ~545 outputs, CP at 62.5–63 %). The yield fires right after a tick edge, so it sleeps nearly a whole tick with ~24 µs of data already waiting. It ends at 1.0 ms + 24 µs + wake latency, against a snap at 1.033 ms: about 9 µs of room. About 37 yields/s × ~11 % ≈ 3.4–4.4 losses/s, the same at every request length. This is the second cause inside a request. It depends steeply on wake latency (x8, pipelined): 3 µs 0.40/s, 8 µs 1.20/s, 12.8 µs 4.55/s, 20 µs 9.25/s, 50 µs 22.8/s.
2. **Start lag above 1.033 ms**, once per request: unpipelined 5.75 / 2.6 / 1.3 / 0.7 per s at x1/2/4/8. The L2 epoch pipelining of §36, which came after the §34.7 data, has already cut this to 2.8 / 1.2 / 0.6 / 0.35.
3. **The 512-word gain sweep** before the header (~214 µs, fitted) adds to the start lag. Moving it into the request on its own removes the pipelined start losses (x1 2.8 → 0/s).

**Why x1 → x8 roughly halves the losses (8.8 → 4.2/s):** the per-request term shrinks with fewer requests and the yield term (~4/s) does not.

**Policies, losses per second at x1 / x2 / x4 / x8 (full run in `build/overnight/sim_bw5_ring_out.txt`, 0 laps in every row) [modelled]:**

| Policy | Unpipelined (§34.7 era) | Pipelined (today) |
|---|---|---|
| v1 (shipped) | 10.15 / 7.45 / 5.10 / 4.35 | 7.15 / 5.10 / 4.50 / 4.35 |
| `gate_only`: yield only on a low backlog | 10.15 / 7.90 / 6.45 / 4.00 | 7.45 / 5.65 / 4.90 / 3.95 |
| `snap_only`: snap at 311,296 B | 3.40 / 1.55 / 0.75 / 0.35 | 0 / 0 / 0 / 0 |
| `sweep_only`: sweep in 64-word pieces | 7.60 / 5.90 / 4.45 / 3.85 | 3.00 / 3.30 / 3.70 / 4.00 |
| **v2 (prototype)** | **1.60 / 1.00 / 0.55 / 0.00** | **0 / 0 / 0 / 0** |

The yield gate alone does nothing, because the backlog is already low at most tick edges. What helps is a later snap point. `ring - 2 chunks - ½ tick` = 311,296 B (1.267 ms) turns the 9 µs of room into ~243 µs and still leaves 1.033 ms before the writer reaches the oldest unread byte. v2 stays at 0 losses up to 50 µs of wake latency (100 µs: 3.1/s; 300 µs: 20/s, 0.35 laps/s). Neither `ring_snap_short` tuning nor yield-when-low helps alone. Together with the in-request sweep they make v2.

**Prototype (AP only, off by default)** `f1bb662`, `0bd5b6c`: `device/analog-sdr/s2_bw5_v2.h`, gated by the new `ODJI_CAP_BW5_V2 = 1u << 3` and FM flag `0x10000`. The daemon sends the flag only with `/data/local/tmp/odji/exp_bw5_v2` or `analog.cmd set-bw5-v2 1`, only at bw=5, and only to a hook that reports the bit. Rules:

1. From tick 20, yield only on a backlog of at most 16 KiB. At tick 25 the yield is due anyway, with a guard snap above 188,416 B first, so the 1 ms sleep cannot lap. Yields never come further apart than in the shipped loop.
2. Snap at 311,296 B.
3. Up to 3 rate probes of 3 ms after a cold arm that gave no rate class (1.3).
4. The gain sweep runs in 64-word pieces inside the request (1.4).
5. After a wait for a free TX slot, poll and snap again before reading. One tick on top of a backlog at the snap point is within ~30 µs of a lap, and two ticks lap silently. This was found while writing 1.6, and the shipped loop has the same exposure.

Diagnostics: `g_bw5v2_diag` at `0x61180dec` (`readmem 61180dec 10`): extra probes, probes that then gave a rate, guard snaps, forced yields. Host test `test_bw5_v2.c` (pytest suite `bw5_v2`) and `tests/test_sim_bw5_ring.py`. Default behaviour without the flag: the same code path as before **[measured-offline: tests]**, and the CP hook is byte-identical to the prebuilt one.

#### 1.2 A bigger 20 MHz ring — verdict (C) for now

- SHARERAM beyond `0x73309fff` **[from-docs §11.4]**: `0x7330a000..0x7330bfff` (8 KiB) is the 10 MHz ring's tail and proven clean. `0x7330c000..0x7330cfff` is in no table. `0x7330d000..0x73370fff` collides after 3–4 s, and `0x73371000..0x733bffff` is live. OpenDJI lists `0x73340000..0x733bffff` as unchanged, which contradicts §11.4. The ring has to grow in 12 KiB granules (lcm of 4,096 and 768), so the only clean 8 KiB adds nothing.
- djAI's LK-SRAM `0x61100000` **[from-docs]**: it was never scanned on the N3. LK's boot bytes sit at `0x6110bcc9..d1`. The region is outside CP MPU R12 (`0x61180000`, 512 KiB), and our AP `.bss` starts at `0x61180000`. The most a ring could get there is `0x7e000` = 2.1 ms, less than today's 2.3 ms. Our CP already caches its ring, so memory speed is not the bottleneck.
- No ring change was made. The read-only scans are in §9.

#### 1.3 Antenna change at 20 MHz

This is rule 3 of v2. §34.7 found no rate in the first 3 ms in 6 of 12 tries after an antenna change **[from-docs]**, so the hook now measures up to 3 × 3 ms before `0xe0000006`. That costs at most 6 ms more, only at a start that would otherwise fail. Tested in `test_bw5_v2.c`. Counters are `g_bw5v2_diag[0..1]`.

#### 1.4 Gain sweep cost at 20 MHz

`n3_gain_tpl_sweep_n()` (`cba9ef6`) runs the 512-word sweep in pieces. A host test shows that 8 pieces of 64 give the same template as one 512-word pass, wrap included. With v2 the pieces run inside the request, after a chunk, on a low backlog. Without v2 the sweep stays in one piece before the header, as before. The effect is in the `sweep_only` row above **[modelled]**.

#### 1.5 Mode 6 weak-signal penalty and CP ITCM — verdict (B)

- Harness `tools/overnight/lag2_variants.c`, using the signal and metrics of `test_n3_lag2.c` **[measured-offline]**:

| Metric | lag-2 (mode 6) | pair average (shadd16, mode 7 candidate) | summed products | lag-2 with 2 KiB LUT |
|---|---|---|---|---|
| Clicks at 9 / 6 / 3 dB CNR | 49 / 1,694 / 10,669 | **0 / 319 / 4,425** | 41 / 1,462 / 9,273 | 53 / 1,731 / 10,755 |
| Noise at 6 dB | 2.32 | 2.12 | 5.68 | 2.36 |
| Burst, clean | 10.09 | 9.35 | 9.79 | 10.30 |

  For reference, 10 MHz has 0 / 8 / 249 clicks and burst 7.68 (§34.1).
- LUT: 64×64 rms 0.642, worst 1.442 codes. A 64×32 fold gives rms 1.310, worst 6.288. Only 370 of 1,984 cells are antisymmetric, so there is no bit-exact 2 KiB fold and no 2 KiB freed.
- Cost **[modelled, llvm-mca Cortex-M7]**: mode 6 is 71.0 cycles per 4 outputs (17.75 per output) and the pair average 76.0 (19.0, +1.25). With the 4.45 cycles of memory per output measured for mode 6, that is ~23.5 cycles per output, ~58 % of 40.6. The interpreted kernel (`tests/test_bw5_avg7_prototype.py`, `tools/overnight/cp_mode7_avg.inc`) is bit-exact against mode 0 on averaged pairs and takes +2 instructions per output.
- Space **[measured-offline, arm-none-eabi-nm]**: the CP hook is 6,904 of 6,912 B, so 8 B are free. A separate mode 7 needs ~360 B. Sharing the mode-6 body still needs ~60–70 B. Nothing can be freed without new risk. `g_lut64` cannot be halved (above), and the cold code (`cp_init_mpu_dwt` 124 B, `cp_reset_state` 32 B, `cp_hook_idle` 312 B) can only leave ITCM with a loader change.
- **Verdict (B):** worth ~5× fewer clicks at 6 dB, but blocked on space. Two ways open: move cold code out of ITCM (a loader change, and the loader `.sh` files were out of scope), or have the AP stage the kernel into CP RAM `0x611fe03c..0x611fefff`, which MPU R12 already marks executable. Neither was done.

#### 1.6 DUAL at 20 MHz and DC fit at x2 — verdict (B)/(C)

**DUAL.** The hook refuses two antennas at x2 (`0xe0000006`) and the daemon uses AUTO at 20 MHz **[from-docs §34.8]**. Nobody has read what L1C writes at bw=5 with two antennas. There are two cases:

- (a) **Clean 8 B per sample** (A, B per 30.72 MSPS sample): the ring rate stays 245,760 B/ms. The B words sit in the 32 B lines that mode 6 already prefetches, so there is no new memory traffic. Per output the CP needs about +1 `ldr`, +1 `shsub16` (DC of B), +`smlad`, +`smlsdx`, and the B state goes through the stack because the registers are full. That is +4–6 instructions, ~26–29 cycles per output, 64–72 % of the budget **[modelled]**. It needs ≥ ~100 B of CP ITCM, the same block as 1.5: **(B)**.
- (b) **Duplicated 16 B per sample** (the format of 6 of 8 DUAL starts at 10 MHz before the retune, §34.10): 491,520 B/ms, so the ring wraps in **1.150 ms**. With 32 B per output a 4,096-output chunk is 131,072 B. The snap at `ring - 2 chunks` = 303,104 B comes after **0.617 ms**, shorter than one 1 ms yield, so every yield would lose data: at least ~37 losses/s **[modelled]**. It would need a ring of ≥ 491,520 × 1.033 + 262,144 ≈ 770 KiB, and 1.2 found none: **(C)**.

**DC fit at x2.** Today `if (x2) dc_fit = 0;` ("segments are per raw sample"). From the code **[measured-offline]**: `take` and the segments are counted in outputs. `dcf_update()` takes a word stride, and `ws = 4` fits exactly the even samples that mode 6 uses. `cp_demod_block()` applies the DC per segment in every mode, mode 6 included. So the **CP needs no change and no ITCM**.

- AP cost per output at x2 equals the per-sample cost at 10 MHz (same probes per output). §33.4 measured the old fit at 20.0 cycles per sample on one antenna and the new fit at 26–37 cycles (wall time) on two **[from-docs]**, so ~13–20 cycles per output, 32–49 % of the AP's 40.6. This runs while the CP demodulates (the `cp_inflight` pipeline), and the CP takes 22.2–25.6 per output, so the fit hides behind it with 2–12 cycles to spare **[modelled]**.
- Blocker 1: `DCF_LEAN_LAG` = 19,200 outputs (1.25 ms) is above the snap at 15,872 outputs (1.033 ms, v1) or 19,456 (1.267 ms, v2). The half-probe catch-up would therefore never start before a snap. x2 would need ~8,000 outputs (0.52 ms).
- Blocker 2: at 10 MHz on one antenna the tracker raised the M7 lag by 0.5–0.75 ms **[from-docs]**. Adding that to the start lag in the model, at x8, losses per s:

| Extra start lag | v1 pipelined | v2 pipelined | v1 unpipelined | v2 unpipelined |
|---|---|---|---|---|
| 0 | 3.34 | 0.00 | 4.34 | 0.00 |
| +250 µs | 3.59 | 0.00 | 4.59 | 0.42 |
| +500 µs | 5.25 | 0.00 | 4.59 | 0.67 |
| +750 µs | 5.34 | 0.50 | 5.67 | 1.25 |

  (6 s × 2 seeds, so these are noisier than the table in 1.1 **[modelled]**.)
- **Verdict (B):** prove v2 on the goggles first. Then the change is about 3 AP lines behind another cap bit (`ws = 4` at x2, `DCF_LEAN_LAG` scaled to the snap, drop the x2 gate), followed by a bench reading of `param0/param1` (`readmem 611ff074 8`) at x2 and a V-sync check at 20 MHz. Not built tonight.

#### 1.7 Housekeeping

- **AP `.bss` linker guard** (`39a2586`): `HOOK_RAM` is now 504 KiB (`0x61180000..0x611fdfff`) with `ASSERT(__bss_end <= 0x611fe000, ...)`. Today `__bss_end = 0x611f9e20`, 16,864 B below the CP `.bss`. A negative test with 20 KiB more `.bss` fails the link with the ASSERT message and "region HOOK_RAM overflowed by 3616 bytes". The binary is unchanged **[measured-offline]**.
- **`rate_class() == 2` ambiguity** (`c993686`): class 2 is 30.72 MSPS or a duplicated two-antenna ring. The hook calls `detect_dual_dup2()` when it has two antennas and refuses any other class 2 with two antennas. One antenna cannot make the duplicated format (`b_nz >= 16` needs B samples), and the warm-stream rate check excludes DUAL. A wrong guess (for example B silent in DUAL) therefore ends as `0xe0000006` and the daemon goes back to 10 MHz, never as a wrong decode. Comment only, both hooks byte-identical.

#### Notes found on the way (not changed)

- The G3 variant (`-DTARGET_G3_1400`) does not build at baseline `2fa8927` either (`RFIC_TPL_START` undeclared). This predates the branch.
- `s2_cp_hook_n3.c` still says "CP .text @ 0x611f0000" in a comment (stale), and the unbuilt `CP_WITH_BENCH` option writes to `0x611e8000`, inside the AP's `g_fm_field`.
- The shipped (v1) loop has the same TX-full-wait exposure that v2 rule 5 closes. A host that stops reading for ≥ 2 ticks at 20 MHz can make it read lapped data without a snap.

### 3.3 Goal 4 — Clarity, Colour Stability & Weak-Signal Quality

All of Goal 4 is offline. The bench is `device/analog-sdr/sdr/cvbs/test_cvbs_quality.c`. It uses the `test_cvbs.c` generator, with libm swapped for the decoder's `cvbs_math.h`, so the input bytes are the same on every platform. Each run decodes 0.5 s and is scored against the clean decode of the shipped settings: HYBRID, ADAPTIVE, despike, mono comb, saturation 60 %, called **D**. Scenes:

- 0: colour bars over one-row stripes
- 11: motion (panning bars, a moving block over still lines)
- 12: bright sky over dark textured ground
- 13: a black-and-white chart with no burst
- 9: the OSD picture, used for 4.5 only

The bench generator has no CP front end: raw atan2 and no IF filter. The absolute D numbers are therefore 0.3–1.6 dB below a receiver with the shipped `[1,1]/2` IF filter (4.5). The deltas between settings hold either way: with the CP model on, NTSC bars at 8 dB are D 16.97 dB against WA 32.56 dB.

Metric definitions:

- **PSNRn**: luma PSNR of the 640-wide native rows.
- **hue sd**: per-bar hue error, in degrees.
- **sat**: saturation bias against clean.
- **vdet**: one-row stripe contrast kept.
- **mflag**: share of a still picture that ADAPTIVE treats as moving.
- **streaks**: runs of 6 px or more with |error| > 40, per field.
- **flicker**: 8×8 block-mean change from frame to frame.

Real captures from `build/bench-041/` are reported separately (4.1b). They are not committed.

#### 4.1 Baseline: the shipped defaults (D) from 20 to 4 dB [measured-offline]

| Std / scene | CNR (dB) | PSNRn | hue sd | sat | H-sync % | colour % | streaks/f | flicker | vdet % | mflag % |
|---|---|---|---|---|---|---|---|---|---|---|
| NTSC bars | 20 / 14 / 10 / 8 / 6 | 42.7 / 32.0 / 19.6 / 16.5 / 14.7 | 5.0 / 11.7 / 19.5 / 26.0 / 36.6 | +0.4 / +0.1 / +7.1 / +10.4 / +13.4 | 100 … 99.84 | 100 | 0 / 0 / 0 / 0.63 / 1.11 | 0.1 / 1.0 / 13.3 / 24.4 / 33.7 | 99.9 / 98.2 / 71.7 / 48.1 / 30.0 | 0 / 5 / 45 / 69 / 85 |
| PAL bars | 20 / 14 / 10 / 8 / 6 | 42.3 / 27.4 / 16.8 / 15.0 / 14.0 | 6.8 / 16.5 / 26.6 / 36.9 / 47.9 | +1.2 / −0.3 / +15.0 / +16.0 / +13.4 | 100 … 99.71 | 100 | 0 / 0 / 0.07 / 0.33 / 0.58 | 0.1 / 2.9 / 23.0 / 32.2 / 37.9 | 99.4 / 93.8 / 51.3 / 33.0 / 23.1 | 0 / 15 / 68 / 83 / 91 |
| NTSC motion | 20 / 14 / 10 / 8 / 6 | 40.4 / 33.9 / 27.5 / 24.7 / 22.2 | — | — | 100 … 99.78 | 100 | 0 / 0 / 0 / 0.37 / 1.35 | — | — | — |
| PAL motion | same | 38.3 / 32.0 / 25.9 / 23.6 / 21.5 | — | — | 100 … 99.80 | 100 … 78.6 | 0 / 0 / 0 / 0.40 / 1.14 | — | — | — |
| NTSC B&W chart | same | 41.9 / 34.1 / 24.0 / 20.2 / 17.8 | — | — | 100 … 99.83 | **0** (0 false-colour fields) | 0 / 0 / 0 / 0.58 / 1.40 | 0.1 / 0.4 / 3.5 / 7.4 / 11.7 | 98.6 / 97.9 / 81.4 / 57.2 / 34.0 | 0 / 4 / 36 / 61 / 80 |
| PAL B&W chart | same | 41.5 / 33.0 / 21.7 / 18.8 / 17.2 | — | — | 100 … 99.86 | **0** | 0 / 0 / 0 / 0.13 / 1.00 | 0.1 / 0.5 / 5.9 / 10.0 / 13.2 | 99.4 / 97.9 / 66.3 / 41.8 / 26.2 | 0 / 5 / 51 / 74 / 87 |

- **At 4 dB most 0.5 s runs never lock.** The only scenes that did: NTSC sky, 2 fields; PAL chart, 13 fields at 97 % H-sync. Values at 4 dB are lock lottery, not picture quality.
- **The ADAPTIVE motion test reads noise as motion.** It treats 45 / 69 / 85 % of a still NTSC picture as moving at 10 / 8 / 6 dB, and 68 / 83 / 91 % in PAL. Those pixels get ELA, which halves the vertical detail (vdet 72 → 30 %) and produces the flicker. WEAVE keeps vdet at 95–99 % on still scenes but loses 3–7 dB on the motion scene, so the shipped ADAPTIVE choice is right. Its threshold is what fails on noise.
- **The despiker does nothing at weak CNR.** D-ds (despike off) is bit-identical to D at 10 / 8 / 6 dB, while there are still 0.3–1.4 streaks per field. FM noise streaks are not the isolated dashes it matches (DSP_MIN 0.25, DSP_AGREE 0.06).
- **The mono comb earns its place.** It adds +2.7 to +4.1 dB field PSNR on the B&W chart at 10 / 8 dB, and +2.4 to +3.0 dB at 6 dB.
- **No false colour on the B&W chart at any CNR.**
- **Clicks stay below the channel-filter rule.** The click rate is 0.28 / 0.70 / 1.12 % at 10 / 8 / 6 dB without the CP model and ≤ 0.10 % with it. Both are below the daemon's 1.5 % auto-on rule, so `channel_filter` never turns on in these runs.

**Byte identity** [measured-offline]:

- `test_cvbs_quality` hashes every output (field rows, native rows and the 640×360 canvas) with FNV-1a over 11 cases:
  - NTSC/PAL;
  - scenes 0 / 11 / 12 / 13 at CNR clean / 6 / 8 / 10;
  - HYBRID ADAPTIVE, plus the channel filter on scene 12;
  - QUALITY ADAPTIVE / ELA;
  - a no-magic WEAVE case.
- With both new flags off, all 11 hashes and field counts equal `main`'s golden values (`2fa8927`, gcc -O3 and -O0 give the same).
- Each case runs a second time with garbage (`0xa5`) in the new fields and no magic. Those hashes are equal too.
- `tests/test_goal4_exp_flags.py::test_default_output_hashes_match_main` rebuilds the bench against `git show main:` decoder sources and compares the `hash` output. It passes.

#### 4.1b Real captures (`build/bench-041`, not committed) [measured-offline]

`onch.bin` is a clean on-channel capture. `n_14 … n_6` are the same capture with receiver noise added offline, so they share its timeline. The reference is the D decode of `onch.bin`. The reference is not ground truth: in that decode ADAPTIVE already sends 36 % of pixels to ELA, from real camera motion and noise.

| File | Setting | PSNRn | PSNRc | streaks/f | flicker | mflag % |
|---|---|---|---|---|---|---|
| n_14 | D / WA / CS / WA+CS | 35.6 / 34.9 / 35.6 / 34.9 | 36.4 / 37.2 / 37.9 / 38.9 | 1.05 / 1.02 / 1.05 / 1.02 | 2.99 / 2.79 | 36 / 30 |
| n_10 | same | 29.8 / 29.1 / 29.8 / 29.1 | 31.8 / 32.8 / 33.4 / 34.7 | 46.0 / 27.3 / 46.0 / 27.3 | 3.53 / 2.98 | 42 / 26 |
| n_8 | same | 25.6 / 25.1 / 25.6 / 25.1 | 30.1 / 31.1 / 31.7 / 33.1 | 43.8 / 23.1 / 43.8 / 23.1 | 4.51 / 3.48 | 51 / 27 |
| n_6 | same | 21.9 / 21.9 / 21.9 / 21.9 | 27.6 / 28.1 / 29.3 / 30.1 | 8.2 / 11.4 / 8.2 / 11.4 | 5.84 / 4.20 | 65 / 26 |

What each weak_adapt rule does on real data, from the self-referenced runs:

- **Grain rule alone** (`wa=130`): luma equal to D (29.7 / 25.6 / 22.1 against 29.8 / 25.6 / 21.9), chroma +1.4 to +1.7 dB, but streaks rise (47.9 / 54.9 / 15.8 against 46.0 / 43.8 / 8.2). The stronger temporal blend carries a dash into the next field.
- **ADAPT + COMB** (`wa=133`): streaks 26.6 / 19.5 / 6.3, chroma −0.3 dB.
- **Grain floor raised from 64 to 128**: streaks at 6 dB fall to 7.8, below D, but on synthetic scenes it costs 0.4–2.9 dB PSNR. The floor stays at 64.

So on real data weak_adapt is mixed. Luma is 0.5–0.7 dB lower against a reference that is itself temporally noisy. Streaks fall 41–47 % at 10–8 dB and rise 40 % at 6 dB. Flicker falls 7–28 %, and chroma gains +0.5 to +1 dB. chroma_smooth wins on every row: chroma +1.5 to +1.7 dB, luma untouched.

#### 4.2 Weak-signal behaviour and `weak_adapt` (`set-weak-adapt 0|1`, `exp_weak_adapt`) [measured-offline]

Noise is measured per line in `cvbs_line_load`, only while a flag is on. It is the mean |px − pedestal| over the back porch, run through an outlier-clipped EMA (1/32), frozen per field and scaled to Y codes (`cvbs_noise_y`). Typical values: 0.8 at clean, 7 at 20 dB, 14 at 14 dB, 21 at 10 dB, 27 at 8 dB, 34 at 6 dB. Three rules follow it:

| Rule | Shipped | weak_adapt |
|---|---|---|
| ADAPTIVE motion threshold (HYBRID native rows and QUALITY) | 6 | clamp(6 + round(0.7 · noise), 6, 40) |
| Grain filter (TNR) motion sums | ×1 | ×clamp(4 / noise, 0.25, 1) when noise > 4 |
| Comb match threshold T | 0.05 · span | max(0.05 · span, 1.5 · noise) |

Synthetic results, D → weak_adapt:

| Std / scene | CNR (dB) | PSNRn D → WA | streaks/f | flicker | vdet % | mflag % |
|---|---|---|---|---|---|---|
| NTSC bars | 14 / 10 / 8 / 6 | 32.0→37.3 / 19.6→33.2 / 16.5→30.8 / 14.7→26.6 | 0.63→0.05 (8 dB), 1.11→0.22 (6 dB) | 24.4→0.6 (8 dB) | 48→99 (8 dB), 30→97 (6 dB) | 69→0.1 (8 dB), 85→1.0 (6 dB) |
| PAL bars | same | 27.4→36.8 / 16.8→32.6 / 15.0→29.9 / 14.0→25.6 | 0.33→0.07, 0.58→0.83 | 32.2→0.7 | 33→99, 23→97 | 83→0.1, 91→1.4 |
| NTSC motion | same | 33.9→34.0 / 27.5→29.3 / 24.7→27.2 / 22.2→24.8 | 0.37→0, 1.35→0.06 | — | — | — |
| PAL motion | same | 32.0→32.7 / 25.9→28.3 / 23.6→26.3 / 21.5→24.1 | 0.40→0, 1.14→0.07 | — | — | — |
| NTSC sky/ground | same | 34.9→36.5 / 27.9→32.6 / 25.1→30.2 / 22.5→26.8 | 0.47→0.10, 1.17→0.33 | — | — | — |
| NTSC B&W chart | same | 34.1→36.0 / 24.0→32.1 / 20.2→30.1 / 17.8→26.4 | 0.58→0, 1.40→0.20 | — | — | — |
| PAL B&W chart | same | 33.0→35.9 / 21.7→32.0 / 18.8→29.8 / 17.2→26.6 | 0.13→0.07, 1.00→0.33 | — | — | — |

- **Does noise falsely trigger ADAPTIVE?** Yes, badly: see mflag in 4.1. With weak_adapt, mflag on still scenes is 0 % down to 10 dB and about 1 % at 6 dB. The motion scene still gains, so real motion is still detected.
- **On clean signals** the output differs only in the noise floor: motion-scene native PSNR is 73.8 dB against D-clean, the other scenes 99 (identical).
- **Constants swept:**
  - ADAPT K 0.35 / 0.5 / 0.7: 0.7 is best on still scenes, motion is the same within 0.1 dB.
  - COMB K 1.0 / 1.5 / 2.0 / 2.5: 1.0 is +0.5 dB on motion but leaves 0.1–0.5 streaks/f at 8–6 dB; 2.0 and up loses 0.5–2 dB on motion and the chart.
  - Grain N0 4, floor 64 against 128: see 4.1b.
- **Known cost: saturation.**
  - The shipped comb mutes chroma where noise breaks the match, as a side effect. weak_adapt keeps the match, so noise power stays in the chroma.
  - Saturation bias with weak_adapt alone is +14 % (NTSC, 8 dB) and +25 % (PAL, 8 dB), against D's +10 / +16 %.
  - chroma_smooth's coring brings it back (4.3), which is why the two flags are meant to be used together.
- **Despiker sub-rule** (agree / min thresholds raised to 2× / 4× noise): bit-identical to weak_adapt without it at every CNR. Removed (§5).

#### 4.3 Chroma stability at 8 dB and `chroma_smooth` (`set-chroma-smooth 0|1`, `exp_chroma_smooth`) [measured-offline]

Candidates evaluated:

- **Burst-PLL gain floor** 0.03 → 0.012 on noisy bursts: hue sd changed by under 0.2° at every CNR. Removed (§5).
- **Temporal chroma averaging:** the grain filter already does it, gated by chroma change. weak_adapt makes it apply at low CNR (chroma PSNR +0.6 to +3.4 dB at 14–10 dB).
- **Comb:** see the saturation note in 4.2.
- **Vertical chroma average** (the winner):
  - [1 2 1]/4 on Cb/Cr of decoded field rows.
  - A neighbour row counts only if it is decoded and in colour, and its burst reference agrees with this row's (cos > 0.94, about 20°).
  - Per sample, the weight is 64 → 0 between t and 2t of the luma-pair difference (t = 12 + 2·noise) and of |dCb| + |dCr| (t = 16 + 3·noise).
  - The last row of a strip averages with the row above only. Rows are final when they are staged.
- **Noise-power coring** (added after the first sweep): |c| → sqrt(|c|² − (0.25·noise)²).
  - K 0.5 and 0.75 over-corrected, to −14 % and −33 % at 14 dB.
  - K 0.25 is the shipped value.

Hue and saturation, bars scene, D → CS (chroma_smooth alone) → WA+CS (both flags):

| Std | CNR (dB) | hue sd (°) D / CS / WA+CS | Δ hue sd CS, WA+CS | sat bias (%) D / CS / WA+CS | chroma PSNR D / CS / WA+CS |
|---|---|---|---|---|---|
| NTSC | 10 | 19.5 / 16.3 / 12.8 | −3.2 / −6.7 | +7.1 / +2.5 / +1.7 | 25.8 / 27.6 / 29.8 |
| NTSC | 8 | 26.0 / 21.0 / 18.4 | −5.0 / −7.6 | +10.4 / +3.4 / +6.4 | 23.4 / 25.3 / 26.1 |
| NTSC | 6 | 36.6 / 29.9 / 27.9 | −6.7 / −8.7 | +13.4 / +3.4 / +15.0 | 21.2 / 23.3 / 22.8 |
| PAL | 10 | 26.6 / 17.3 / 15.3 | −9.3 / −11.3 | +15.0 / +7.1 / +9.8 | 22.5 / 26.0 / 27.1 |
| PAL | 8 | 36.9 / 23.5 / 21.9 | −13.4 / −15.0 | +16.0 / +3.4 / +12.6 | 20.4 / 23.9 / 24.1 |
| PAL | 6 | 47.9 / 32.6 / 30.2 | −15.3 / −17.7 | +13.4 / −5.1 / +16.3 | 18.8 / 22.3 / 21.4 |

- Final rules: the vertical average plus coring at K 0.25, for CS alone and for WA+CS.
- CS on its own gives the best saturation: within ±7 % everywhere.
- With both flags, weak_adapt's extra chroma power is only partly cored: at 6 dB the bias equals D's (+15 / +16 %).
- A noise-squared coring law would fit better (the bias grows faster than the noise). It is left for a bench session.
- CS leaves luma untouched (identical PSNRn).
- At clean input CS changes chroma only at the noise floor (chroma PSNR 66 / 55 dB NTSC / PAL against D-clean).

`test_cvbs_weak.c`, all cases, flags forced on through `g_cfg_fix`. Line-to-line hue (its own metric), two runs each:

| Flags | NTSC 10 dB | NTSC 8 dB | PAL 10 dB | PAL 8 dB | False colour | Result |
|---|---|---|---|---|---|---|
| off (shipped) | 8.3 / 7.2° | 9.8 / 8.7° | 14.8 / 10.1° | 19.0 / 15.8° | 0 fields | ALL PASS |
| weak_adapt | 7.9 / 6.9 | 9.3 / 8.4 | 14.6 / 9.9 | 18.4 / 14.6 | 0 | ALL PASS |
| chroma_smooth | 7.3 / 6.3 | 8.3 / 7.4 | 12.8 / 6.6 | 15.1 / 10.0 | 0 | ALL PASS |
| both | 6.9 / 5.9 | 8.0 / 7.2 | 12.7 / 6.3 | 15.0 / 10.9 | 0 | ALL PASS |

Zero false-colour regressions with any flag combination: interferer, B&W source, signal drop and fades all pass, and the colour gain stays 0.90–1.03.

#### 4.4 DCF_LEAN cycle model — verdict (B), no hook change [modelled unless marked]

- **Cycle counts.** DUAL LONG runs 27.2 cycles/sample, LEAN 15.0. Probes per segment: 79 and 40 (counted from the code).
- **The headline figure is out of date.** The 19 % LEAN overrun figure (ANALOG_RESEARCH §33.4, 2026-12-16) was measured before L2 epoch pipelining shipped (§36, 2026-12-18). The queue model says L2 alone brings LEAN to 1.0 % / 0.1 % (x1 / x8), and that DUAL is now more likely limited by the CP than by the DC fit.
- **Candidates:**

| Candidate | Effect | Cost | Verdict |
|---|---|---|---|
| More loads in flight | none (load-use already hidden) | — | (C) |
| `ldm` burst probes | small | +106 B | (C) |
| `DCF_LEAN_LAG` at 2.5 ms | LEAN 0.3–2.6 % | 0 B | (B) |
| Graded probe counts | within noise | — | (C) |
| Cacheable ring | — | Cortex-M7 erratum 1259864 | (C) |
| Probes in idle time | no idle window at x8 | — | (C) |
| dup2 with one `ldrd` per probe | small | — | (B), low priority |
| Evenly spaced 13/13 LEAN pattern | spikes 0.45 → 0.33 %, DC error 1.5 / 3.8 → 1.2 / 3.1, V-sync off-level 0.19 → 0.00 % [measured-offline on 98 captures]; mixed on synthetic | +14 B ITCM | (B) |

- **First step is a measurement, not a hook change.** Read `readmem 611ff06c 8`, `611ff074 8` and `611ff020 4` during DUAL to see whether the DC fit is still the limit after L2 (§9).

#### 4.5 Click handling — verdict (C), no flag [measured-offline, CP front end modelled]

The bench's CP model:

- I/Q halved (`shsub16`), then the `[1,1]/2` IF filter (`shadd16`).
- Blank when |dot| or |cross| < ma² >> shift, holding the last output.
- ma = mean(|I| + |Q|)/2 over 16 probes per block, EMA 7/8.
- Swept over click shift 0 (no blank), 4, 5 (shipped), 6 and 7, against the old model (raw atan2, no filter). 2 seeds × 0.5 s, scenes 0 (bars) and 9 (OSD).

| NTSC bars, D | 10 dB | 8 dB | 6 dB |
|---|---|---|---|
| no CP model: PSNRn / clicks % / streaks | 19.56 / 0.28 / 0 | 16.48 / 0.70 / 0.63 | 14.71 / 1.12 / 1.14 |
| IF filter, no blank (shift 0) | 20.31 / 0.00 / 0 | 16.97 / 0.01 / 0 | 14.96 / 0.08 / 0.11 |
| shift 4 / 5 / 6 / 7 | 20.31 (all) | 16.96 – 16.97 | 14.93 / 14.96 / 14.96 / 14.96 |

- **The IF filter does the work.** It gives +0.25 to +1.6 dB, takes clicks from 0.7 % to 0.01 % at 8 dB, and removes most streaks. Scene 9 and PAL show the same pattern (OSD NTSC 8 dB: 26.21 → 27.77 dB with the filter, 27.77 at every shift).
- **The blank shift makes no measurable difference** at 10–6 dB: within ±0.1 dB PSNR with D (shift 4 with WA up to −0.35 dB at 6 dB), ±0.2 streaks/f with no consistent sign, and the same click rate.
- **At 4 dB the runs are lock lottery.** Half the seeds never lock in 0.5 s, so no conclusion is possible there.
- **Userspace never acts at these CNRs.**
  - `repair_phase` and `channel_filter` stay off: the click rate with the IF filter is ≤ 0.1 % at 6 dB against the 1.5 % rule.
  - The despiker never fires (4.1).
  - Lowering the 1.5 % rule would turn on a filter with nothing to remove.
- **Verdict (C).** No hook or daemon change, and no flag. Changing the CP shift costs 0 B, but it needs a hook rebuild for an effect inside the noise of this model. The model is Gaussian noise; real impulsive clicks (Wi-Fi, a multipath null) could behave differently. A bench check of `clk=` in `analog.status` at 8 / 6 dB would settle it (§9).

### 3.4 Goal 2 — Antenna Diversity & Two-Chain Fusion ("Quadrafusion" Audit)

Offline only. Nothing here touches the hooks, the daemon or the decoder in `device/`. The new files are three models in `tools/overnight/` and one test file, `tests/test_sim_diversity_2rx.py`.

#### 2.1 RX0 / RX1: what the offline evidence shows

**Short answer:** nothing offline shows that RX0 / RX1 (RXDFE0/1) have antennas or carry signal on the N3, and nothing offline proves that they do not. The only direct statement is ANALOG_RESEARCH §2.2: on the N3 only RXDFE2 (ANT2) and RXDFE3 (ANT3) are active, and RXDFE0/1 are idle [from-docs]. A 4-chain combiner is impossible on this radio, and the project rules forbid building one.

What I checked:

| Source | What it says | What it proves |
|---|---|---|
| ANALOG_RESEARCH §2.2 | RXDFE0/1 idle on N3. ANT2 / ANT3 are the two antennas | [from-docs]. The only direct statement |
| `s2_ap_hook.c` `CMD_SCAN_CH` | `npairs = (nf == 0) ? 2 : 1` only under `TARGET_G3_1400`. The N3 build has `npairs = 1u`, and has had it since the first commit `079d3f2`. So the blitz probe never captures mask `0x03` on the N3 | [measured-offline], code reading |
| 936 `[div] 4ms blitz` lines in 157 local logs under `build/` (untracked) | Every one scores RX0 and RX1 at `-10000` | Only the `npairs = 1` code path. It says nothing about the antennas |
| Same logs | No log streams RX0 or RX1, and none shows a probe choosing `AUTO:RX0` / `AUTO:RX1` | No signal data exists for these chains |
| `s2_ap_hook.c:528` comment "CH0 (RX0/RX1), CH1 (ANT2/ANT3)" | Naming inherited from the G3. `g3_rfic_apply_live_spi` writes both RF chips (`rfic_mask 0`), so the gain path cannot tell the chains apart | Unverifiable naming |
| `ant_sel_to_mask` comment | `0x03` gives the 16 B/sample duplicated format. `0x05` / `0x0a` duplicate 12 % of DMA words. Only `0x0c` is continuous 8 B/sample | A format note marked "G3" for RX0/RX1. No signal level |
| `n3_path_align.h` | The 5.8 GHz delay table and the measured results have 4 entries (ants 0..3) | The firmware's data layout. It is not evidence of antennas |

**Why 4-chain MRC is impossible** [from-docs + code]:

- The only continuous, non-duplicated two-chain format is `0x0c`. `0x03` is duplicated 16 B/sample, and the mixed masks duplicate part of the words. No 4-chain format exists at all.
- The CP already runs mode 1 at 28.36 of 40.6 cycles per sample (§34.10), and its ITCM has 8 B free.
- Project rule §4 and the Goal 2 rules forbid inventing an RX0/RX1 enable sequence.

**A problem in shipped code I found on the way (not changed).** `s2_sdr_daemon_n3.c:1602` sets `g_auto_ant_idx = 3u` ("Start on RX1"). `AUTO` therefore streams RX1, the idle chain (§2.2), until the first blitz probe moves it at line 5318. The probe can be skipped:

- by the gain condition (`g_rf_gain_mode == 0 && g_last_pk_iq >= 750 && g_rf_gain_idx > 0`);
- by a stale cooldown.

`AUTO` is used at 20 MHz and after a DUAL fallback. §8 proposes starting at index 0 (ANT2) on the N3. §9 has a read-only check.

**Verdict 2.1: (C) for RX0/RX1 fusion.** The morning check in §9 reads the calibration entries and `ant_active`. It does not enable, capture or stream RX0/RX1.

#### 2.2a Two-antenna combining: the shipped law against coherent MRC [modelled]

`tools/overnight/sim_diversity_2rx.py` uses:

- CVBS-like FM codes, in test_cvbs.c units;
- carrier 1 and complex noise 10^(−CNR/10) per sample at 15.36 MSPS, the test_cvbs.c convention;
- the CP's `[1,1]/2` IF filter;
- static, Rician (K = 6 dB) or Rayleigh fading, Jakes model;
- fd = 580 Hz (5.8 GHz at 30 m/s), job 4,096 samples, or fd = 100 Hz with job 8,192;
- 196,608 samples × 6 seeds per point.

A click is a phase error above π/2. The threshold is the CNR at 0.1 % clicks. SNRo is the output SNR after a [1 2 1]/4 filter: the grain above the threshold.

The methods:

- `diff` is the shipped CP mode 1: `angle(a·a*prev + b·b*prev)`.
- `egc_q4` is the AP 10.24M fallback `burst_pack_fm_dual`: quadrant rotation, or selection when one energy is ≥ 2× the other.
- `mrc` uses a per-job weight from 64 probes.
- `mrc_q15` is the same weight limited to |w| ≤ 1, which is what fits the CP.
- `genie` knows the channel.

Threshold, CNR (dB) at 0.1 % clicks (lower is better; ">14" = not reached in 4..14 dB):

| Method | static 0 dB imb. | static 3 | static 6 | static 10 | Rician fd580 0 | Rician fd580 6 | Rician fd100 0 | Rician fd100 6 | Rayleigh fd100 0 |
|---|---|---|---|---|---|---|---|---|---|
| single | 6.90 | 6.92 | 6.89 | 6.92 | 11.35 | >14 | 12.27 | 11.34 | >14 |
| sel | 6.93 | 6.92 | 6.89 | 6.92 | 8.22 | 12.01 | 7.99 | 10.54 | 11.86 |
| **diff (shipped)** | **4.23** | **5.52** | **6.32** | **6.85** | **6.19** | **9.40** | **6.12** | **9.98** | **10.78** |
| egc_q4 (AP 10.24M) | 4.26 | 5.63 | 6.89 | 6.92 | 6.67 | 9.70 | 6.38 | 10.06 | 11.09 |
| mrc | 4.00 | 5.24 | 6.09 | 6.64 | 6.05 | 9.33 | 5.86 | 9.61 | 10.82 |
| mrc_q15 (CP-sized) | 4.00 | 5.24 | 6.09 | 6.64 | 6.22 | 9.38 | 5.90 | 9.63 | 10.98 |
| genie | <4 | 5.24 | 6.06 | 6.52 | 5.85 | 9.21 | 5.78 | 9.43 | 10.61 |

What it shows:

- **Coherent at CP size against the shipped law:** −0.21 to −0.35 dB on the threshold for static and slow fading, about 0 for Rician at fd 580, and **worse** for Rayleigh. Rayleigh fd 100: +0.20 dB. Rayleigh fd 580 never reaches 0.1 %; clicks there are 2.33 % against 1.76 % at 4 dB and 0.117 % against 0.059 % at 12 dB. The per-job weight cannot follow a 580 Hz fade, and the differential law needs no weight.
- **Most of what coherent gains is above the threshold.** SNRo at 6 dB CNR, `diff` against `mrc_q15`:
  - static 0 dB imbalance: 14.2 → 14.8;
  - static 6 dB: 11.4 → 12.6;
  - static 10 dB: 10.6 → 11.8;
  - Rician fd580: 12.8 → 13.6;
  - Rician fd100 at 6 dB imbalance: 9.9 → 11.2.

  So +0.6 to +1.3 dB of grain. The Goal 4 decoder flags work on the same grain in userspace.
- **At 10 dB imbalance and 4 dB CNR the shipped law has less SNRo than one antenna** (7.3 against 8.8 dB), although it still has fewer clicks (0.98 against 1.06 %). The weak branch's |b|² weight includes its noise.
- **`egc_q4` falls back to one antenna at ≥ 6 dB static imbalance.** Its 2× energy rule always selects A, so it equals `single`: 6.89 against `diff`'s 6.32 dB. This affects only the AP 10.24M fallback path. `tests/test_sim_diversity_2rx.py` checks this against the source rule.
- **Field click ratio.** analog-n3's two-antenna CP gave 0.30 % specks against 0.53 % (§23.2), a ratio of 0.57 [from-docs]. The model's `diff`/`single` click ratio at 6 dB CNR is:
  - 0.05 at 0 dB imbalance;
  - 0.26 at 3 dB;
  - **0.58 at 6 dB**;
  - 0.93 at 10 dB.

  The field figure fits a ~6 dB branch imbalance, or fading. It does not fit equal branches. This is consistency, not proof.

**CP cost** [measured-offline toolchain + modelled]. Both bodies were extracted or generated from `s2_cp_hook_n3.c` and checked in a straight-line interpreter. The interpreter agrees bit for bit with `test_batch2_rate30.run_kernel` for modes 0 and 1, and the coherent body with w = 0 is bit-identical to mode 0.

| Body | Insns / 4 samples | llvm-mca cyc/sample | Thumb bytes | Estimate on goggles |
|---|---|---|---|---|
| mode 1 (shipped) | 119 | 25.00 | 420 | 28.36 measured (§34.10) |
| coherent Q15 (`smusd`/`smuadx`/`pkhtb`/`sadd16`) | 117 | 25.00 | 418 (−2 B) | 28.36 |
| coherent Q14 (allows \|w\| ≤ 2) | 121 | 26.00 | 434 (+14 B) | 29.36. Does not fit the 8 B free |

A scratch CP hook with the Q15 body builds at 6,904 B, the same as the prebuilt. In it the AP writes the weight to `g_st + 0x1c` (`0x611fe01c`) once per job. It lives under `build/overnight/coh/`, is not committed, and is not in `device/prebuilt/`.

The baseline CP rebuild is byte-identical to the prebuilt (`0ca8f3ae…`). But ITCM holds only one mode-1 body, so coherent cannot be an opt-in. It would replace the shipped DUAL demodulator. The AP-side weight estimate (64 uncached probes per job) is not costed.

**Verdict 2.2a: (C).** The threshold gain is ≤ 0.35 dB, against the ~0.75 dB expected in §23.2. It is negative in fast Rayleigh fading. It cannot be flag-gated in 8 B of ITCM. The +0.6 to +1.3 dB grain gain is real but small. Reopen only if a hardware click log shows slow, static-like fading.

#### 2.2b dup=1 starts: arm the path alignment before the first tune — design (B) [modelled + measured-offline logic]

**The problem.** In 6 of 8 DUAL starts the two antennas come up with different path modes (dup=1, 16 B/sample) (§34.10). The shipped order:

1. arms the alignment only after `detect_dual_dup2` sees the first stream;
2. streams two requests in dup=1, losing 72–98 blocks;
3. heals with a two-hop retune, ~40 fields (§28).

**The design.**

- **Daemon.** It sets a flag in `CMD_TUNE_5G` a1 only when all of these hold:
  - the hook reports a new cap bit (e.g. `1<<4`);
  - the antenna is DUAL;
  - bw is 10 MHz;
  - `exp_pa_prearm` / `set-pa-prearm 1` is set.
- **Hook.** It calls `path_align_arm()` before `tune_5g_sync()`. Nothing else changes:
  - `path_align_apply()` already runs inside `tune_5g_sync()`, after the hold is released and before the slot words are written;
  - the first tune keeps its single hop and its `first_tune_gate`, so §20.3 and §35.4 are untouched;
  - the restore before DJI gets the radio is the shipped one.

**Model** (`tools/overnight/sim_dup1_prearm.py`, 20,000 paired starts):

| | lost blocks / start | hold windows / start | open-hold ms / start | first window max | first-window margin to next phy_arg_1 (min) |
|---|---|---|---|---|---|
| shipped | 67.4 | 1.75 | 895 | 519.0 ms | 54.4 ms |
| pre-arm, result valid at first tune (q = 1) | **0** | 1.00 | 278 | 519.0 ms (+3 µs apply) | 54.4 ms |
| pre-arm, q = 0.5 | 33.7 | 1.38 | 587 | same | same |
| pre-arm, q = 0 | 67.4 | 1.75 | 895 | same | same (the shipped heal still runs) |
| pre-arm, one antenna | 0 writes | | | | |

In the shipped order every heal window contains a phy_arg_1, and the goggles still healed 6/6 times. That supports §35.2: the hazard is the first switch after a bw change, not any open window.

**Logic check** (`tools/overnight/path_prearm_check.c`, the real `n3_path_align.h` over fake SHARERAM): ALL PASS.

- Pre-arm and shipped heal produce identical memory: 8 writes, with the RX0/RX1 entries untouched.
- Later tunes do not rewrite.
- Same modes: no writes.
- Result not yet valid: `PA_BAD_COPY`, still armed, and the heal then moves it.
- Not armed: 0 writes.
- Restore and the undo of a failed write both work.

**The one unknown is q**: whether the measured result (valid word at `PA_RESULT + 0x20`) is in place when the first tune runs. §9 has a read-only check.

**Verdict 2.2b: (B).** It needs an AP hook rebuild and a goggles start-up A/B. Nothing is built.

#### 2.2c Line-level concealment — verdict (C) [measured-offline, scratch decoder]

**The idea.** Mark a line bad when its sync probes are wild but sync is not lost. A line is wild when more than T ‰ of the probes, taken every 7 samples, jump more than 1.25·span. Then hand the bad line to the shipped `cvbs_conceal_yuv`, as for a lost line.

**Where it was tried.** Only in a copy of the decoder under `build/overnight/lc/`, which is not committed. Nothing in `device/` changed, and no flag was added.

**Threshold.** Wild ‰ of non-lost lines:

| Signal | p50 | p90 | p99 | p99.9 |
|---|---|---|---|---|
| steady 14 dB | | | | 8 |
| steady 10 dB | | | | 26 |
| steady 8 dB | | | 52 | 70 |
| steady 6 dB | 61 | 96 | 130 | 147 |
| fade lines | ~300–500 | | | |

So T = 250 ‰ separates them. With T = 100 / 40 the rule fired at steady 6 dB: bars streaks 1.11 → 27.44 per field. With T = 250, steady 10 / 8 / 6 dB output is identical to D in all 30 cases (5 scenes × 2 standards × 3 CNRs, 0 rows concealed).

Fades are written base / dip / dip length ms / period ms, e.g. 14 / −2 / 5 / 50 = 14 dB with a 5 ms dip to −2 dB every 50 ms. Bench `test_cvbs_quality` full, 1 s, D → LC at T = 250:

| Fade | Scene | PSNRn (dB) | streaks / field | flicker | rows concealed / field |
|---|---|---|---|---|---|
| 14/0/2/50 | NTSC bars | 20.9 → 20.7 (PSNRf 26.0 → **22.9**) | 0.57 → 0.70 | 7.36 → 4.50 | 13.3 |
| 14/0/2/50 | NTSC motion (11) | 26.0 → 28.2 | **0.95 → 30.30** | | 13.3 |
| 14/0/2/50 | NTSC sky (12) | 24.7 → 28.6 | 0.92 → 7.03 | 2.81 → 1.29 | 13.1 |
| 14/0/2/50 | PAL chart (13) | 23.8 → 30.8 | 0.39 → 0.74 | 2.86 → 0.83 | 13.0 |
| 14/−2/5/50 | NTSC motion (11) | 21.3 → 26.4 | **1.27 → 108.00** | | 32.2 |
| 14/−2/5/50 | NTSC sky (12) | 19.5 → 25.4 | **0.81 → 18.68** | 7.88 → 2.53 | 32.2 |
| 14/−2/5/50 | PAL chart (13) | 19.3 → 23.2 | 0.47 → 7.37 | 6.20 → 3.24 | 30.0 |
| 10/−3/3/40 | NTSC motion (11) | 21.2 → 25.3 | 0.68 → 1.24 | | 23.0 |
| 14/3/3/50 (shallow) | NTSC bars | 20.7 → 20.5 | 1.30 → 2.73 | 8.48 → 8.48 | 2.0 |
| 14/3/3/50 (shallow) | PAL chart | 24.7 → 25.9 | 0.50 → 2.05 | 2.50 → 2.01 | 6.8 |

**Why not prototype it.** PSNR rises 2–7 dB on deep fades and flicker halves on still scenes. But the concealed rows show a field-old picture: moving edges become one-line dashes on the motion scene (30–108 per field), and on the textured static scene too (18.7). Shallow fades double the streaks for under 1 dB. The bench has no OSD scene; the frame-row parity / step pattern (9) improves, 22.1 → 29.8 dB.

That fails the rule "clear bench win without smearing motion / OSD".

**Verdict 2.2c: (C).** No `set-line-conceal` flag was added. A version that blends per pixel by motion (as `cvbs_conceal_yuv` does with 4-field history) might fix the dashes. That is a separate decoder project.

---

## 4. Flag-Gated Prototypes

*(Populated as prototypes land.)*

**Goal 1:**

| Prototype | Gate | Files | State |
|---|---|---|---|
| 20 MHz read-loop rules v2 | `ODJI_CAP_BW5_V2` (1<<3) + FM flag `0x10000` + `exp_bw5_v2` / `set-bw5-v2 1`, bw=5 only, off by default | `s2_bw5_v2.h`, `s2_ap_hook.c`, `s2_sdr_daemon_n3.c`, `test_bw5_v2.c` | In the AP hook built into `build/overnight/hooks/final/`. Not in `device/prebuilt/` |
| Gain sweep in pieces | used only by v2 | `sdr/n3_gain_map.h`, `sdr/test_n3_gain_map.c` | Same |
| Pair-average CP kernel (mode 7) | none, not in the hook | `tools/overnight/cp_mode7_avg.inc`, `tests/test_bw5_avg7_prototype.py` | Interpreter only. Does not fit CP ITCM |

**Goal 4:** both are userspace decoder rules. Off by default, and with both off the decoder output is byte-identical to `main` (golden FNV-1a hashes in `test_cvbs_quality.c`, plus a rebuild-and-compare against `git show main:` in `tests/test_goal4_exp_flags.py`). The fields are ignored without `CVBS_CFG_EXT_MAGIC`.

| Prototype | Gate | Files | State |
|---|---|---|---|
| `weak_adapt`: ADAPTIVE motion threshold 6 + 0.7·noise (≤ 40), grain filter motion sums × 4/noise (≥ 0.25), comb match T ≥ 1.5·noise | `cvbs_cfg_t.weak_adapt` ← `exp_weak_adapt` at start or `set-weak-adapt 0\|1` (live) | `cvbs.h`, `cvbs_int.h`, `cvbs.c`, `cvbs_line.c`, `cvbs_render.inc`, `cvbs_yuv.c`, `cvbs_yuv_neon.h`, `cvbs_field.c`, `s2_sdr_daemon_n3.c` | Source only. NDK daemon, stripped, in `build/g4/s2_sdr_daemon_g4` (434,320 B, `5dcc87e5c6b5584fa5cab57dd0be57cbc8343bcb346529609136c11945f56562`, no warnings, no undefined symbols). Not in `device/prebuilt/` |
| `chroma_smooth`: [1 2 1]/4 vertical Cb/Cr average on burst-agreeing colour rows, luma- and chroma-gated, then coring \|c\| → sqrt(\|c\|² − (0.25·noise)²) | `cvbs_cfg_t.chroma_smooth` ← `exp_chroma_smooth` or `set-chroma-smooth 0\|1` | `cvbs_yuv.c`, `cvbs.c`, `cvbs_int.h`, `s2_sdr_daemon_n3.c` | Same |
| Quality bench | none (test-only) | `sdr/cvbs/test_cvbs_quality.c` (new), `sdr/cvbs/test_cvbs.c` (3 scenes, CP front-end model, cfg hook) | Suite `cvbs_quality` in `tests/test_analog_native.py` |

Commits: `c58007f` (bench + identity check), `cd73c78` (decoder rules), `caaaf76` (daemon flags + wiring tests).

**Goal 2:** no prototype went into `device/`. The work is models and checks:

| Tool | What it is | Test |
|---|---|---|
| `tools/overnight/sim_diversity_2rx.py` | Two-antenna combining model (9 laws), plus the CP cost model: mode 1 extracted from `s2_cp_hook_n3.c`, coherent Q14/Q15 bodies, llvm-mca, Thumb size, a straight-line interpreter | `tests/test_sim_diversity_2rx.py`: interpreter = `run_kernel` for modes 0 and 1, coherent w = 0 = mode 0, rotation sign, ITCM size, CNR convention, `egc_q4` = source rule |
| `tools/overnight/sim_dup1_prearm.py` | dup=1 start-sequence model, shipped order against pre-arm | Same file: 0 lost blocks at q = 1, first window unchanged, q = 0 = shipped, no single-antenna writes |
| `tools/overnight/path_prearm_check.c` | The real `n3_path_align.h` over fake SHARERAM | Same file: compiled and run, ALL PASS |

These stay in `build/overnight/` and are not committed: the scratch CP hook with the Q15 body (`coh/`, 6,904 B) and the scratch decoder with line concealment (`lc/`).

Not done: the weak_adapt grain variant (`cvbs_grain_row_t`) is scalar C on AArch64. The compiler vectorises it at -O3, but it has no hand-written NEON. It only runs with the flag on.


---

## 5. Dead Ends & Negative Results

*(Populated as dead ends are proven.)*

**Goal 1:**

- The yield-when-low gate on its own (`gate_only`) leaves the losses where they are: 7.45 / 5.65 / 4.90 / 3.95 per s against v1's 7.15 / 5.10 / 4.50 / 4.35 (pipelined) [modelled].
- Summed products (angle of z[2k] z*[2k-1] + z[2k-1] z*[2k-2]): more noise than lag-2 at every CNR (0.52 against 0.33 at 24 dB) [measured-offline].
- A 2 KiB folded atan2 LUT: worst error 6.288 codes, and only 370 of 1,984 cells are antisymmetric [measured-offline].
- A bigger 20 MHz ring in SHARERAM or LK-SRAM: no proven-free 12 KiB granule [from-docs].
- DUAL at 20 MHz in the duplicated 16 B format: the ring wraps in 1.150 ms, less than a yield plus two chunks [modelled].

**Goal 4:**

- Despiker thresholds scaled by noise (agree 2×, min 4×): output bit-identical to weak_adapt without it at every CNR. Removed [measured-offline].
- Burst-PLL gain floor 0.03 → 0.012 on noisy bursts: hue sd changed by under 0.2° at 14–6 dB. Removed [measured-offline].
- Comb match K = 1.0: +0.5 dB on motion but 0.1–0.5 streaks/f at 8–6 dB. K = 2.0 / 2.5: −0.5 to −2 dB on motion and the chart [measured-offline].
- ADAPTIVE K = 0.35: 1.2–1.8 dB worse than 0.7 on still scenes [measured-offline].
- Grain floor 128 instead of 64: fewer real-capture streaks at 6 dB (7.8 against 11.4), but −0.4 to −2.9 dB on synthetic scenes and −0.6 to −1.2 dB real chroma [measured-offline].
- Coring K 0.5 / 0.75: saturation −14 % / −33 % at 14 dB (over-corrected) [measured-offline].
- CP click-blank shift 4 / 6 / 7 against 5: no measurable change at 10–6 dB [measured-offline, modelled CP].
- DCF_LEAN loads in flight, `ldm` bursts, graded probe counts, a cacheable ring, idle-time probes: (C) [modelled].

**Goal 2:**

- RX0/RX1 as extra diversity branches: no offline signal data exists. The blitz `-10000` scores come from `npairs = 1u` [measured-offline].
- 4-chain MRC: no 4-chain capture format exists, and the CP has no budget for it [from-docs].
- Coherent MRC on the CP: ≤ 0.35 dB threshold gain, negative in fast Rayleigh fading, and only room for one mode-1 body [modelled].
- Coherent Q14 (|w| ≤ 2): +14 B, which does not fit the 8 B free; +1 cycle per sample in llvm-mca [measured-offline toolchain].
- A C weight load in the CP (`seg->seg_w`): CP ITCM overflows by 8 B. The AP has to write the weight into the CP state instead [measured-offline].
- Line concealment at T = 100 / 40 ‰: fires on steady 6 dB noise (bars streaks 1.11 → 27.44). At T = 250 ‰: smears motion on fades [measured-offline].


---

## 6. Test Results (Baseline vs Final)

**Baseline (`origin/main` `2fa8927`) [measured-offline]:**
- Full suite `.\.venv\Scripts\python.exe -m pytest -q tests`: **979 passed, 0 failed, 0 skipped** in 329.44 s.
- Note on sanitizers: WinLibs MinGW64 `gcc` on Windows does not bundle `-lasan` / `-lubsan`; UBSan trap mode passes locally on `test_cvbs_quality`, and Linux GitHub Actions CI runs full ASan + UBSan on push.

**Final Combined Overnight Binaries (`build/overnight/`, untracked, `build/overnight/SHA256SUMS.txt`) [measured-offline]:**

| File | Size | SHA-256 | Notes |
|---|---:|---|---|
| `analog/s2_sdr_daemon` | 434,320 B | `5dcc87e5c6b5584fa5cab57dd0be57cbc8343bcb346529609136c11945f56562` | Stripped ARM64 static (NDK clang, 0 warnings); includes G3 + G1 + G4 flags |
| `analog/n3_analog_disp` | 306,640 B | `bc1b677b3ae9677b21a305cbdd48181a157683adee40578f22378d7f5a92b50d` | Stripped ARM64 Bionic (NDK clang, 0 warnings); includes `lat_us=`, `recyc_min_us=`, `exp_disp_latest` |
| `hooks/s2_ap_hook.bin` | 23,965 B | `6ba3ebc0e9df9ea770bb2888297977370f7a6bc5d3203d18dede4d9eef354630` | 611 B ITCM free; `.bss` 499,232 B (`__bss_end=0x611f9e20 <= 0x611fe000`); entry `0x51001`; 0 `__aeabi_` |
| `hooks/s2_cp_hook_n3.bin` | 6,904 B | `0ca8f3aef1867a720270cd57bf2a804213a0a8c419e8167133aa7c734aa4e36f` | Byte-identical to shipped `device/prebuilt/analog/s2_cp_hook_n3.bin` |

**Hard-rule verification (`git diff origin/main --name-only`) [measured-offline]:**
- `device/prebuilt/*`: **0 changes**
- `host/dxgi-nvenc-sender/SHA256SUMS.txt`: **0 changes**
- `device/analog-sdr/*.sh`: **0 changes**
- `OVERNIGHT_PROMPT.md`: **not committed**
- `adb` / device commands run tonight: **0**

**Branch commits (`git log --oneline origin/main..HEAD` before final docs commit):**
```text
4da04b2 docs: overnight report, Goal 2 (antenna diversity)
ed3ecf5 tools: Goal 2 two-antenna combining and dup=1 pre-arm models, with tests
61acbff docs: overnight report, Goal 4 (clarity, colour, weak signal)
caaaf76 analog: daemon flags set-weak-adapt / set-chroma-smooth, off by default
cd73c78 analog: opt-in weak_adapt and chroma_smooth decoder rules
c58007f analog: CVBS quality bench and default-output identity check
80b1673 docs: overnight report, full test suite result for Goal 1
a38d671 tests: [perf] field list includes the opt-in bw5v2 field
0bf8e48 docs: overnight report, Goal 1 (20 MHz feed) findings and morning plan
0bd5b6c analog: 20 MHz v2 rules poll again after a TX-full wait
c993686 analog: s2_rate.h says how the hook settles rate class 2
81883d4 tools: 20 MHz pair-average CP kernel prototype (mode 7, not in the hook)
bd70bb7 tools: 20 MHz ring read-loop model (sim_bw5_ring.py)
f1bb662 analog: opt-in 20 MHz read-loop rules (ODJI_CAP_BW5_V2), off by default
cba9ef6 analog: gain template sweep can run in smaller pieces
39a2586 analog: linker guard keeps the AP hook .bss below the CP hook .bss
fa72c41 tools: analog capture-to-scanout timing model (sim_display_latency.py)
01aae49 analog: log the shortest push-to-recycle time (recyc_min_us=) on shm3:
ea137f2 analog: opt-in bounded VIDEO0 queue (exp_disp_latest), off by default
2d76a7c analog: log capture-to-push latency (lat_us=p50/p95) on the shm3: line
```

**Goal 1 (final)** [measured-offline]:

- `pytest tests/test_analog_native.py tests/test_batch2_rate30.py tests/test_licenses.py tests/test_wave2_hardening.py tests/test_sim_bw5_ring.py tests/test_bw5_avg7_prototype.py tests/test_gain_inband.py tests/test_dcfit_default.py tests/test_analog_startup.py tests/test_antenna_default.py`: **159 passed**.
- Full suite `pytest tests`: **1006 passed** (after `tests/test_phase1b_wiring.py` learned the opt-in `bw5v2` field of the `[perf]` line, `a38d671`).
- Hooks (`build_hooks.ps1`, no `-Install`, copied to `build/overnight/hooks/final/`):

| File | Size | SHA-256 | Note |
|---|---|---|---|
| `s2_ap_hook.bin` | 23,965 B (611 B free of 24,576) | `6ba3ebc0e9df9ea770bb2888297977370f7a6bc5d3203d18dede4d9eef354630` | `.bss` 499,232 B, `__bss_end` `0x611f9e20`, entry `0x51001`, no `__aeabi_` |
| `s2_cp_hook_n3.bin` | 6,904 B | `0ca8f3aef1867a720270cd57bf2a804213a0a8c419e8167133aa7c734aa4e36f` | Byte-identical to `device/prebuilt/analog/` |
| baseline AP (`2fa8927`) | 23,485 B | `94242308813023cc3dbdf2096896399751e7b26a60b0663ba9e8a32bdf61facd` | Rebuilt byte-identical to the prebuilt one |

- `g_path_align` `0x61180420`, `g_gain_tpl` `0x6118096c` and `g_gain_steps` `0x61180d90` did not move. `g_rate_q20` moved `0x61180df4 → 0x61180e04`, and the new `g_bw5v2_diag` is at `0x61180dec`.
- Daemon (NDK, `build/overnight/userspace/s2_sdr_daemon`, not stripped into `device/prebuilt/`): 422,656 B, `412bb8b834e000e4852bcda044f5e25759a6139f04d1921a65acb2b11aa8015a`, no warnings.
- `device/prebuilt/`, `device/analog-sdr/*.sh` and `host/dxgi-nvenc-sender/SHA256SUMS.txt` are untouched.

**Goal 4 (final)** [measured-offline]:

- `pytest tests/test_analog_native.py tests/test_licenses.py tests/test_phase1b_wiring.py tests/test_weak_lock_rt.py tests/test_goal4_exp_flags.py`: **86 passed**.
- Full suite `pytest tests`: **1013 passed**. The 7 new tests are suite `cvbs_quality` plus the 6 in `test_goal4_exp_flags.py`, including the rebuild-against-`main` hash comparison.
- `test_cvbs_quality` quick mode: ALL PASS. It checks:
  - 11/11 golden hashes equal `main`'s, and garbage in the new fields without the magic is ignored;
  - the ADAPTIVE threshold kernel against the scalar reference (also through the NEON shim) for thresholds 6 / 7 / 12 / 25 / 40;
  - the grain filter at q = 256 equals the shipped filter;
  - the 8 dB effect checks, and no colour on the B&W chart with both flags.
  It also passes under UBSan (trap mode, MinGW). ASan runs only on the CI ubuntu job.
- `test_cvbs_weak` with each flag combination forced on: ALL PASS, 0 false-colour fields (4.3).
- `test_cvbs` (existing suite, with the harness additions): passes.
- `device/prebuilt/`, `device/analog-sdr/*.sh` and `host/dxgi-nvenc-sender/SHA256SUMS.txt` are untouched. No hook was rebuilt.

**Goal 2 (final)** [measured-offline]:

- `pytest tests/test_analog_native.py tests/test_licenses.py tests/test_phase1b_wiring.py tests/test_sim_diversity_2rx.py tests/test_goal4_exp_flags.py`: **97 passed**. That includes the `cvbs_quality` golden-hash identity check and the rebuild-against-`main` comparison.
- Full suite `pytest tests`: **1028 passed**. 15 of them are new, in `tests/test_sim_diversity_2rx.py`. The llvm-mca / arm-none-eabi and gcc parts skip when the tools are missing.
- No file under `device/` changed in Goal 2, so the default decoder, daemon and hook outputs are byte-identical by construction.
- `device/prebuilt/`, `device/analog-sdr/*.sh` and `host/dxgi-nvenc-sender/SHA256SUMS.txt` are untouched.


---

## 7. Toolchain Inventory

| Tool | Version / Path | Status |
|---|---|---|
| OS / Shell | Windows PowerShell `5.1.26100.10248` | Present |
| Python venv | `C:\Development\OpenN3Display\.venv\Scripts\python.exe` (`3.14.7`) | Present |
| Host C compiler | WinLibs MinGW64 UCRT `gcc.exe` | Present |
| LLVM / Clang | `C:\Program Files\LLVM\bin\` (`clang`, `llvm-mca`, `llvm-objdump`, `llvm-nm`, `llvm-size`) | Present |
| Android NDK | `C:\Users\nitin\AppData\Local\Android\Sdk\ndk\26.1.10909125` (`aarch64-linux-android28-clang`, `clang`, `llvm-strip`) | Present |
| ARM Cortex-M7 GCC | `arm-none-eabi-gcc` `14.2 rel1` (`size`, `objcopy`, `objdump`, `nm`) | Present |
| Local offline N3 libs | `build/n3inspect/libduml_hal.so` (944,976 B), `build/n3inspect/libdisp_eng.so` (25,824 B) | Present |
| Local bench captures | `build/bench/`, `build/bench-041/`, `build/bench-gain-v3/` | Present (untracked) |

---

## 8. Proposed Unapplied Changes

*(Populated if any `.sh` or shipped-default patches are proposed.)*

**Goal 2** (none applied: each changes a shipped behaviour or a hook):

1. **`AUTO` initial chain on the N3:**
   - **Change:** `s2_sdr_daemon_n3.c:1602` `g_auto_ant_idx = 3u` → `0u` (ANT2) under the N3 build.
   - **Why:** RX1 is idle per §2.2, and `AUTO` streams it until a blitz probe succeeds.
   - **Risk:** none known.
   - **Needs:** the §9 read-only check first, to confirm that `ant_active=RX1` really shows up before the first `[div]` line.
2. **Path-alignment pre-arm (2.2b):**
   - **Change:**
     - a new `ODJI_CAP_*` bit, `1<<4` (the next free one);
     - a CMD_TUNE_5G a1 flag, sent only to that hook, only for DUAL at 10 MHz, behind `exp_pa_prearm` / `set-pa-prearm`;
     - `path_align_arm()` before `tune_5g_sync()` in the AP hook.
   - **What stays:** the first-tune order (§20.3, §35.4).
   - **Needs:** an AP hook rebuild and a goggles start-up A/B (20 starts each, count lost blocks and `site=5`).
3. **Coherent mode 1 (2.2a):** not proposed. The model gain does not justify replacing a field-proven default.

---

## 9. Morning Goggles Test Plan (Windows PowerShell 5.1)

Run in order: **Preflight → Staging → Goal 3 (latency + 240 fps) → Goal 4 (weak-signal flags) → Goal 2 (read-only RX0/RX1 & pre-arm checks) → Goal 1 (SHARERAM scans + 20 MHz v2 hook) → Clean-up & `STOCK_DIGITAL`**. Never write `/vendor`. Always A/B inside one radio bring-up.

### 9.0 Preflight & Staging (never touches `/vendor`)

```powershell
$adb = "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.EXE"
# 1. Preflight: battery, /vendor ro, stock UI healthy, 0x1c00 = 1
@'
cat /sys/class/power_supply/battery/capacity 2>/dev/null
grep ' /vendor ' /proc/mounts
echo "svc=$(getprop init.svc.dji_glasses) prop=$(getprop dji.glasses_service) sock=$(grep -c 0x1c00 /proc/net/unix)"
'@ -replace "`r`n", "`n" | & $adb shell sh

# 2. Back up /data/dji/analog/ on device before staging overnight binaries
@'
rm -rf /data/local/tmp/odji/analog_bak
cp -a /data/dji/analog /data/local/tmp/odji/analog_bak
ls -la /data/local/tmp/odji/analog_bak
'@ -replace "`r`n", "`n" | & $adb shell sh

# 3. Stage userspace overnight binaries (keep shipped hooks until Goal 1 step)
& $adb push build/overnight/analog/s2_sdr_daemon /data/dji/analog/s2_sdr_daemon
& $adb push build/overnight/analog/n3_analog_disp /data/dji/analog/n3_analog_disp
@'
chmod 755 /data/dji/analog/s2_sdr_daemon /data/dji/analog/n3_analog_disp
sha256sum /data/dji/analog/s2_sdr_daemon /data/dji/analog/n3_analog_disp
'@ -replace "`r`n", "`n" | & $adb shell sh
# Verify hashes match §6:
#   s2_sdr_daemon  : 5dcc87e5c6b5584fa5cab57dd0be57cbc8343bcb346529609136c11945f56562
#   n3_analog_disp : bc1b677b3ae9677b21a305cbdd48181a157683adee40578f22378d7f5a92b50d
```

### 9.1 Goal 3 — Latency Instrumentation, VOP Queue Proof & 240 fps Glass-to-Glass

```powershell
# 1. Start tethered Analog on known VTX channel (strong signal) and read shm3: for 30 s
@'
grep 'shm3:' /data/local/tmp/odji/analog_disp.log | tail -n 15
'@ -replace "`r`n", "`n" | & $adb shell sh
# Record lat_us=p50/p95 (expect ~4062/4587 us), inflight=, recyc_us=, recyc_min_us=
# Decision rule:
#   recyc_min_us < 16900 -> VOP is latest-wins (leave exp_disp_latest OFF)
#   recyc_min_us >= 17100 -> VOP is FIFO (test exp_disp_latest ON below)

# 2. If recyc_min_us >= 17100, toggle exp_disp_latest live inside the same bring-up:
"touch /data/local/tmp/odji/exp_disp_latest" | & $adb shell sh
Start-Sleep -Seconds 30
"grep 'shm3:' /data/local/tmp/odji/analog_disp.log | tail -n 15" | & $adb shell sh
# Pass: inflight -> ~2.00, recyc_us drops ~2 ms, drop_late < 1%. Then turn back off:
"rm -f /data/local/tmp/odji/exp_disp_latest" | & $adb shell sh
```

**240 fps glass-to-glass measurement:**
1. Point the VTX camera at a 1 ms stopwatch / LED blinker.
2. Film the timer and the N3 eyepiece in the same 240 fps phone clip; capture ≥20 samples per setting (default, and `exp_disp_latest` if VOP is FIFO).
3. Record median/p95 `T_timer − T_eyepiece` (ms) and compare with `lat_us=` to separate capture+pipeline from VOP+LCD scanout.

### Goal 1 (20 MHz) — all read-only except the opt-in flag

Order: memory scans first at 10 MHz, then 20 MHz v1 against v2. End the session in `STOCK_DIGITAL` (CLAUDE.md §2.9). The v2 AP hook must first be loaded RAM-only from a temporary bundle copy, as in §34.10. It is not installed and not in `device/prebuilt/`.

```powershell
$adb = "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.EXE"
function Send-Cmd($c) { "echo '$c' > /data/local/tmp/odji/analog.cmd" | & $adb shell sh; Start-Sleep -Milliseconds 400 }
# 1. Memory past the 20 MHz ring (read-only, during a 20 MHz stream, then again after 60 s and after 5 min).
#    The question for each block: does it change while we stream? Compare the three dumps byte for byte.
Send-Cmd 'readmem 7330a000 2000'     # 8 KiB, proven clean in section 11.4: should stay constant
Send-Cmd 'readmem 7330c000 1000'     # 4 KiB in no table
Send-Cmd 'readmem 7330d000 1000'     # first page of the range that collided after 3-4 s
& $adb exec-out "cat /data/local/tmp/odji/mem_7330a000.bin" > mem_7330a000_t0.bin
# 2. LK-SRAM, 512 KiB in 16 KiB pieces (readmem copies 2 KiB per command, up to 16 MiB)
0..31 | ForEach-Object { Send-Cmd ('readmem {0:x8} 4000' -f (0x61100000 + $_ * 0x4000)) }
# 3. v2 on, at 20 MHz (needs bw5_experimental, an unguarded session, and the v2 AP hook)
"touch /data/local/tmp/odji/exp_bw5_v2" | & $adb shell sh
#    after the start, analog.status must show 'bw5v2=1'. Without it the hook lacks the cap bit and nothing changed
Send-Cmd 'readmem 61180dec 10'       # g_bw5v2_diag: extra probes, probes that gave a rate, guard snaps, forced yields
# 4. A/B: 60 s v1 (set-bw5-v2 0 + restart), 60 s v2, x1 and x8; compare overruns, holes and m7lag_us
# 5. Clean up
"rm -f /data/local/tmp/odji/exp_bw5_v2 /data/local/tmp/odji/mem_*.bin" | & $adb shell sh
```

Pass for v2: at x8 under 0.5 lost blocks/s (v1 about 4/s), 0 new `site=5`, forced yields about 40/s, guard snaps near 0. If forced yields or guard snaps show up often, the wake latency is higher than the model's 12 µs. Pass for the memory scans: a block that is identical in all three dumps of one stream and across two channels is a candidate only. It is never a proof.

### Goal 4 (weak-signal decoder flags) — userspace only, no hook change

The flags live in the daemon only. Run a daemon built from this branch tethered from `/data/dji/analog/`, after backing up the installed one, as for any userspace test binary. Nothing goes to `/vendor` or `device/prebuilt/`. Use one fixed source: a camera on a 25 mW VTX, its antenna removed or attenuated until `[perf]` shows `clk=` rising, at about 10 and 8 dB.

```powershell
$adb = "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.EXE"
function Send-Cmd($c) { "echo '$c' > /data/local/tmp/odji/analog.cmd" | & $adb shell sh; Start-Sleep -Milliseconds 400 }
# 1. Baseline, 60 s: note clk=, burst%=, dec_us= and late= from the [perf] lines; record 20 s of DVR
# 2. weak_adapt on, live (applies on the next strip), 60 s, same notes and DVR. Watch for motion trails on pans.
Send-Cmd 'set-weak-adapt 1'
# 3. chroma_smooth on as well, 60 s: colour should stop crawling from line to line on flat areas, with no colour smear at edges
Send-Cmd 'set-chroma-smooth 1'
# 4. Both off again: the picture must match step 1 (the off path is byte-identical offline)
Send-Cmd 'set-weak-adapt 0'; Send-Cmd 'set-chroma-smooth 0'
# 5. DC fit headroom after L2 (4.4), during a DUAL stream: overruns, half-probe jobs, fit cycles
Send-Cmd 'readmem 611ff06c 8'; Send-Cmd 'readmem 611ff074 8'; Send-Cmd 'readmem 611ff020 4'
# 6. Clean up: restore the installed daemon, remove test clips, return to STOCK_DIGITAL (project guide section 2.9)
"rm -f /data/local/tmp/odji/exp_weak_adapt /data/local/tmp/odji/exp_chroma_smooth" | & $adb shell sh
```

Pass for the flags:

- `dec_us=` rises by less than 10 % and `late=` does not rise. The grain variant is scalar C, so this is the CPU check.
- No visible trails on a pan with weak_adapt.
- No false colour on a black-and-white source with either flag.
- Weak_adapt should show steadier fine detail and less flicker on a still scene at 10–8 dB. Chroma_smooth should show steadier hue.
- The ratio of `clk=` at 8 dB to 10 dB tells whether real clicks are impulsive enough for the CP shift to matter (4.5). Above 1.5 % at 8 dB would reopen it.

### Goal 2 (RX0/RX1 and dup=1 pre-arm) — read-only, shipped binaries

Nothing here enables, captures or streams RX0/RX1. Never pick RX0 or RX1 in the antenna menu or with `set-antenna`. Every `readmem` address is SHARERAM (`0x73xxxxxx`) or hook `.bss` (`0x611xxxxx`), never the L1C ITCM (`0x710xxxxx`, which the daemon refuses anyway). Use the installed daemon and hooks, and a normal DUAL stream on a known channel.

```powershell
$adb = "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.EXE"
function Send-Cmd($c) { "echo '$c' > /data/local/tmp/odji/analog.cmd" | & $adb shell sh; Start-Sleep -Milliseconds 400 }
function Get-Mem($a) { & $adb exec-out "cat /data/local/tmp/odji/mem_$a.bin" > "mem_$a.bin"; Format-Hex "mem_$a.bin" }
# 1. As early as possible after the stream starts (first [perf] line), then again after 60 s:
Send-Cmd 'readmem 731d1c04 70'   # 5.8 GHz delay table, 4 entries x 0x1c (ants 0..3: RX0, RX1, ANT2, ANT3)
Send-Cmd 'readmem 73195d60 90'   # measured results, 4 x 0x24; valid word at +0x20 of each
Send-Cmd 'readmem 61180420 4c'   # g_path_align: report (code | ANT2 mode << 8 | ANT3 mode << 16), armed, ant, old[8], now[8]
Get-Mem 731d1c04; Get-Mem 73195d60; Get-Mem 61180420
# 2. Which chain streams, and the dup state, from the status file and the log (read-only)
"grep -E '^ant_active=' /data/local/tmp/odji/analog.status" | & $adb shell sh
"grep -E '\[div\]|dup=' /data/local/tmp/odji/sdr_daemon.log | tail -n 20" | & $adb shell sh   # '[sdr] dup=1 detected' marks a dup=1 start
# 3. Repeat step 1 after two more stops/starts of the analog view (three DUAL starts in all)
# 4. Clean up and return to STOCK_DIGITAL (project guide section 2.9)
"rm -f /data/local/tmp/odji/mem_*.bin" | & $adb shell sh
```

How to read it:

- **RX0/RX1 (2.1):**
  - entries 0 and 1 of the table and results show what the firmware calibrated for those chains: mode byte, taps, valid word;
  - a non-zero valid word with plausible taps (sum ≥ 128) is still not proof of an antenna, only that the radio ran its delay calibration there;
  - zeros or uncalibrated entries add weight to §2.2's "idle".
- **Pre-arm (2.2b):**
  - q is high if the ANT2 / ANT3 result valid words (+0x20 of entries 2 and 3) are non-zero and their modes and taps match the table at the earliest read of a dup=1 start;
  - if they are zero then, q is low and the pre-arm would fall back to the shipped heal.
- **`AUTO` (§8 item 1):** check only if the session is already in `AUTO`. `ant_active=RX1` before the first `[div]` line confirms the problem.

### 9.5 Clean-Up & Return to `STOCK_DIGITAL` (`CLAUDE.md` §2.9)

```powershell
$adb = "$env:LOCALAPPDATA\Microsoft\WinGet\Packages\Google.PlatformTools_Microsoft.Winget.Source_8wekyb3d8bbwe\platform-tools\adb.EXE"
@'
# Stop Analog cleanly, restore backed-up /data/dji/analog/, remove flags & test clips
sh /data/dji/analog/n3_analog_launcher.sh stop
if [ -d /data/local/tmp/odji/analog_bak ]; then
  cp -a /data/local/tmp/odji/analog_bak/. /data/dji/analog/
  rm -rf /data/local/tmp/odji/analog_bak
fi
rm -f /data/local/tmp/odji/exp_* /data/local/tmp/odji/bw5_experimental /data/local/tmp/odji/mem_*.bin
rm -f /data/local/tmp/odji/dvr/*
# Verify STOCK_DIGITAL checklist
grep ' /vendor ' /proc/mounts
echo "dji_glasses=$(getprop init.svc.dji_glasses)/$(getprop dji.glasses_service) 0x1c00=$(grep -c 0x1c00 /proc/net/unix)"
echo "gfsk=$(getprop init.svc.dji_gfsk_agent) perf=$(getprop init.svc.sys_perf_log) media=$(getprop init.svc.dji_media_server)"
'@ -replace "`r`n", "`n" | & $adb shell sh
```

### 9.6 Morning Results Table (live N3, 2026-12-19, B2 5752 MHz)

Measured on the bench goggles at B2 5752 MHz, -31 to -34 dB, 100 % H-sync. Blank cells were not measured in this session.

| Test | Setting / Flag | Metric(s) Observed | Expected / Pass Bar | Pass? |
|---|---|---|---|---|
| G3 Baseline | default | `lat_us` p50 **4.48–4.55 ms**, p95 **4.83–6.97 ms**; `recyc_min_us` **12,735 / 14,944 / 14,972 / 15,230 µs** | `lat_us` ~4.1/4.6 ms; `recyc_min_us` settles FIFO (≥ 17.1 ms) vs latest-wins | **PASS.** Every `recyc_min_us` is below 16,900 µs, so the VOP is **latest-wins**: `exp_disp_latest` stays OFF (it would cost ~+0.79 ms, §2.3) |
| G3 240 fps | default / `exp_disp_latest` | — | — | not run |
| G4 Weak | `set-weak-adapt 1` | 60.0 fps; `dec_us` **8.46–8.53 ms** vs **8.27–8.34 ms** baseline (+0.20 ms, +2.4 %); `rtdrop=0`, `late=0` | `dec_us` < +10 %, `late=0`, no trails | **PASS** on CPU (flicker / trails not scored at this signal level) |
| G4 Chroma | `set-chroma-smooth 1` | `dec_us` **21.5–21.7 ms** → `rtdrop=1`, **42–43 fps**, `lat_us` **34–35 ms** | 0 false colour, steadier hue, no frame drops | **FAIL** (CPU): the scalar kernel cost ~13 ms per field on the A55. Rewritten integer + NEON after this run (§10.1); retest |
| G4 DC fit | DUAL + L2 `readmem 611ff06c 8` | `DCF_LEAN`: **0 overruns**; AP fit **208,644 cyc** vs CP **232,375 cyc**; `0x3ae79` still active in DUAL | `DCF_LEAN` ~1 % | **PASS** |
| G2 RX0/RX1 | `readmem 73195d60` / `731d1c04` | all **4** entries `valid=1` and match `731d1c04` right after boot | confirms RX0/1 state & pre-arm `q` | **PASS**: `q = 1` at the first tune, so `exp_pa_prearm` is viable (prototype in §10.3) |
| G1 20 MHz | 30.72 MSPS, `rate=0x64b15` (412,437), `burst%` 81–87 | v1 (`bw5v2=0`): holes 123→133→143→151→161 (**~9.5/s**). v2 (`bw5v2=1`, same bring-up): holes **179→179, 0 new in 36+ s**, 60.0 fps, `dec_us` 8.1–8.2 ms, `m7lag_us` 0–250 µs, `rtdrop=0`, `ovr=0`. **4/4** ANT3↔ANT2 swaps: 0 `site=5`, 0 `0xe0000006`, 0 new holes. SHARERAM `7330a000`/`c000`/`d000` identical 20 s apart | < 0.5 lost blocks/s, 0 `site=5` | **PASS** (`exp_bw5_v2`) |
| Clean-up | `STOCK_DIGITAL` | — | `/vendor ro`, `0x1c00=1`, services up | not recorded here |

## 10. After the live bench (2026-12-19): follow-up changes (offline)

Made offline after the §9.6 run, with **no `adb` or hardware commands**. `device/prebuilt/`, `device/analog-sdr/*.sh` and `host/dxgi-nvenc-sender/SHA256SUMS.txt` are untouched. Every new behaviour is off by default. The 11/11 default-OFF decoder hashes still match `main`. Full `pytest` suite: **1,035 passed** (was 1,028).

| Commit | Change |
|---|---|
| `af59ea1` | `chroma_smooth`: integer row kernels, NEON, on the decoder workers (§10.1) |
| `c512fed` | opt-in path-alignment pre-arm, `ODJI_CAP_PA_PREARM` (§10.3) |
| `8b01f6a` | `AUTO` starts on ANT2 on the N3 (§10.2) |

### 10.1 `chroma_smooth`: integer, NEON, parallel [measured-offline]

**Why it failed on the goggles.** The first version ran on the main decoder thread after the parallel render, once per strip. For each chroma pair it did four integer divisions with data-dependent branches (the luma and chroma gates), plus `fdiv` + `fsqrt` + `fdiv` for the coring. The in-order A55 spent about 13 ms per field on it.

**Change** (`sdr/cvbs/cvbs_yuv.c`, `cvbs_yuv_neon.h`):

- Gate ramp `(2t − d) · 64 / t` → `(2t − d) · ⌈16384 / t⌉ >> 8`. It is never below the division, at most 1 above it, and fits 16 bits for `t ≤ 255`.
- Coring gain `√(1 − s² / |c|²)` → a Q14 table indexed by `|c|²`, exact below 1024 and in steps of 32 above. The table is rebuilt only when `s` changes (in 1/16-code steps, at most once a field). The result is within 1 code of the float rule for every (Cb, Cr) pair.
- `cs_vert_row_neon` and `cs_core_row_neon` are bit-identical to the scalar `_ref` kernels on `test_neon_shim.h`. The NDK build has no division, square root or call in either row kernel.
- The strip's rows run on `cfg.parfor`, the same 3 threads as the render. Each row is computed into `cs_out` from the rows as they were before smoothing, then copied back in order.

**Offline results:**

| Check | Result |
|---|---|
| Row kernels: NEON model / dispatch / reference | 0 rows differ (720 vertical rows; coring over every (Cb, Cr) pair at 7 strengths) |
| 8 dB bars, hue σ (default → CS) | NTSC 25.4° → **21.1°**, PAL 35.6° → **21.5°**, the same as the float version |
| 8 dB bars, saturation bias (default → CS) | NTSC +9.7 % → **+2.8 %**, PAL +15.0 % → **+3.0 %**, the same as the float version |
| Full bench (NTSC/PAL × scenes 0/11/13 × 14/8/6 dB × D/CS/WA+CS, 54 rows) | every column within 0.1 of the float version, chroma PSNR identical |
| Black-and-white chart with WA+CS | 0 tinted fields; `test_cvbs_weak` ALL PASS |
| Reversed 3-slice `parfor` against one thread | 8/8 cases byte-identical |
| Default-OFF identity | 11/11 hashes = `main` |

**Cost on the goggles [estimate, not measured].** From the NDK code, a 288-row field takes about 1.5 M instructions on one thread: ~0.8 ms at 1.8 GHz, or ~0.3 ms split over the 3 workers plus the dispatch. The first version took ~13 ms. **Pass bar for the retest:** with `set-chroma-smooth 1`, `dec_us` within +0.5 ms of the 8.27–8.34 ms baseline, 60.0 fps, `rtdrop=0`, `late=0`.

### 10.2 `AUTO` starts on ANT2 [measured-offline]

`g_auto_ant_idx` changed from `3u` (RX1, idle on the N3) to `0u` (ANT2). The site=5 re-arm swap (`idx ^ 1`) now stays on ANT2 ↔ ANT3, as its comment says. On the goggles, `set-antenna auto` should show `AUTO:ANT2` on the HUD from the first field.

### 10.3 `exp_pa_prearm` prototype [measured-offline]

This is the 2.2b design. The goggles showed `q = 1` (all 4 delay entries valid right after boot, §9.6).

- **Hook.** `ODJI_CAP_PA_PREARM = 1u << 4` is reported by N3 offload builds. `CMD_TUNE_5G` with `a1 & ODJI_TUNE_PA_PREARM` calls `path_align_arm()` before `tune_5g_sync()`, which already applies it after the slot hold opens. The first-tune order and the restore before DJI are unchanged.
- **Daemon.** It sends the flag only on the first tune after a radio setup, only for DUAL at 10 MHz, and only with the cap, behind `exp_pa_prearm` or `set-pa-prearm 1`. The log shows `[sdr] exp_pa_prearm: path alignment armed with the first tune (DUAL, 10 MHz)`.
- **Size.** `s2_ap_hook.bin` is 23,985 B of 24,576 B (+20 B, 591 B free). `.bss` ends at `0x611f9e20` (≤ `0x611fe000`). Entry `0x51001`.
- **Tests** (`tests/test_pa_prearm.py`). The hook's own lines, run over a fake calibration memory, write 8 words to the mode-3 antenna only: RX0/RX1 are untouched, nothing is written without the flag, and nothing at a later tune. The daemon rule is on in 1 of 96 input combinations.

**Pass bar for the retest:** 20 DUAL starts with and 20 without, inside the same session. Count the starts that need the dup=1 heal retune, the lost blocks per start, and `site=5` (must stay 0).

### 10.4 Binaries for the retest (`build/overnight/`, gitignored)

| File | Size | SHA-256 |
|---|---|---|
| `analog/s2_sdr_daemon` | 439,248 B | `c3ecdaf564aad5af6a0b825c2a5e02de40cfcd98592d8f71438017facc9caee4` |
| `analog/n3_analog_disp` | 306,640 B | `bc1b677b3ae9677b21a305cbdd48181a157683adee40578f22378d7f5a92b50d` (unchanged) |
| `hooks/s2_ap_hook.bin` | 23,985 B | `dff9ba6502ac24a4a2aeb3ad41dc1b066867cb4e007c360fa6a797c94908ce8b` |
| `hooks/s2_cp_hook_n3.bin` | 6,904 B | `0ca8f3aef1867a720270cd57bf2a804213a0a8c419e8167133aa7c734aa4e36f` (unchanged) |

Stage the daemon as in §9.0. Stage the AP hook in `/data/dji/analog/`, the same way the bw5_v2 hook was run on 2026-12-19: it loads RAM-only at the next radio setup, after the backup step of §9.0. Never put it in `/vendor` or `device/prebuilt/`. The new daemon also works with the old hook: without the cap it never sends the flag. End in `STOCK_DIGITAL` (§9.5).
