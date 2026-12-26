# pc-display: the older OMX receiver

> **Legacy.** The app streams through [`n3_video0_rx`](../video0-rx/), which is
> faster (25–30 ms, against 38–52 ms at best here) and writes nothing to
> `/vendor`. This receiver is kept for comparison and is reachable only from the
> command line: `openn3display stream --backend omx`. Read
> [SAFETY.md](../../docs/SAFETY.md) first, because it needs a file in `/vendor`.

It comes from OpenDJI (MIT) and has two parts: a listener that reads the stream,
and an OpenMAX IL client (`pc_omx.c`) that decodes and shows it.

## Protocol

```
TCP 5572, each access unit = [u32 LE length][Annex-B AU]
```

The framing and the tunnel were documented by E420Z (`PC-TO-GOGGLES.md`). Only
those facts are used; E420Z's own `h264live.c` is AGPL and is not copied.

## Pipeline

```
OMX.dji.video_decoder.avc.vc8000d  --SetupTunnel(1 -> 0)-->
OMX.dji.iv_renderer.yuv.extra_blending
```

The client sets the sink URL (`0x0100000D`), configures the ports, allocates the
decoder input and sink sub buffers **before** `OMX_SetupTunnel` and Idle, and
then feeds the access units, with SPS/PPS first as `CODECCONFIG`. The sink main
buffer is `3317760` bytes with stride `2048`.

It runs inside `dji_glasses`. A forked child opens the tunnel after the DJI
screen has let go of the display. Confirmed on the goggles on 2026-12-04: 60 s,
1800 access units, no drops. Later measurements are in
[RESEARCH.md](../../docs/RESEARCH.md) §2 and §3.1.

## Settings (environment variables)

| Variable | Effect |
|---|---|
| `ODJI_PC_DISPLAY_OMX=1` | Decode and show the stream, not only log it |
| `ODJI_PC_DISPLAY_AUTOSTART=1` | Start when the library is loaded |
| `ODJI_PC_DISPLAY_ARM=1` | Wait for the arm file before taking the display |
| `ODJI_PC_DISPLAY_RELEASE=1` | Fork and close the DJI screen to free the display |
| `ODJI_PC_MAIN_BUF`, `ODJI_PC_IN_BUF` | Number of buffers (default 7 and 16) |
| `ODJI_PC_DISABLE_REORDER`, `ODJI_PC_SKIP_SUB`, `ODJI_PC_TS_MODE`, `ODJI_PC_TCP_NODELAY` | Latency options, compared in RESEARCH.md §2 |

[`run_pcd_exp.sh`](../scripts/run_pcd_exp.sh) starts it with the right set.

## Build and test

```sh
./build.sh          # mod_pc_display.so for the goggles (needs the Android NDK)
./test_host.sh      # stream parser, on the PC
./test_pc_omx.sh    # tunnel client against a fake OMX core, on the PC
```

CI runs both tests with ASan and UBSan. The library in `device/prebuilt/` is
named `mod_pc_display_exp.so`, so that it never replaces DJI's or OpenDJI's own
`mod_pc_display.so`.

## On the goggles

- Library: `/vendor/mod_pc_display_exp.so`. It is never loaded at boot.
- Log: `/data/local/tmp/odji/pc-display.log`
