/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Copyright (C) 2026 nitinbngowda. See sdr/LICENSE. */
/* n3_mem_guard.h - radio address ranges the daemon's debug commands must never touch.
 *
 * L1C ITCM (0x71000000..0x711fffff) cannot be reached by the M7 CPU or the USB DMA while L1C runs: a load or a
 * store there faults the radio (CLAUDE.md section 2 rule 7, AGENT_KT section 4). The hook's own write filter
 * (is_write_forbidden in s2_ap_hook.c) covers only the TX registers, so the daemon checks ITCM itself, for reads
 * (readmem) and writes (w32) alike. Inspect L1C TCM over LK UART instead (sdr/sparrow2_lk_dump.py). */
#ifndef N3_MEM_GUARD_H
#define N3_MEM_GUARD_H

#include <stdint.h>

#define N3_L1C_ITCM_BASE 0x71000000u
#define N3_L1C_ITCM_END  0x71200000u

/* 1 when [addr, addr + len) overlaps L1C ITCM; len 0 overlaps nothing. 64-bit sum, so no wrap-around. */
static inline int n3_l1c_itcm_overlaps(uint32_t addr, uint32_t len)
{
    return len != 0u && addr < N3_L1C_ITCM_END && (uint64_t)addr + len > N3_L1C_ITCM_BASE;
}

/* The hook's receive-only write filter (is_write_forbidden in s2_ap_hook.c): TXDFE/TXSRP/TXBRP and the CP/TX
 * core release registers. Mirrored here so a refused w32 never reaches the radio. */
static inline int n3_tx_write_forbidden(uint32_t addr)
{
    return (addr >= 0x52080000u && addr < 0x520a0000u) || (addr >= 0x50013150u && addr < 0x50013160u);
}

/* L1C's dump-engine base pointer (L1C_DUMP_BASE_PTR in s2_ap_hook.c, N3 build). The hook arms its capture DMA at
 * base + 0x20..0x5c and accepts any 4 KiB-aligned base in 0x50000000..0x53000000, so a written base of 0x52080000
 * would turn the next capture into writes to TXDFE that the hook's own filter never sees. */
#define N3_L1C_DUMP_BASE_PTR 0x71201ddcu

/* The AP<->CP control page (CP_CTRL_ADDR in sdr/s2_cp_offload.h). The CP hook runs whatever job it describes and
 * stores its output at the job's dst, which it does not check (s2_cp_hook_n3.c cp_demod_block): a written dst could
 * aim CP stores at the TX registers. Only the two hooks write this page; the daemon only reads it (CMD_R32). */
#define N3_CP_CTRL_PAGE     0x611ff000u
#define N3_CP_CTRL_PAGE_END 0x61200000u

/* 1 when the daemon's "w32 <addr> <val>" debug command must refuse addr: L1C ITCM, the hook's TX ranges, the
 * dump-base pointer word (any byte of it), and the CP control page. */
static inline int n3_w32_forbidden(uint32_t addr)
{
    return n3_l1c_itcm_overlaps(addr, 4u) || n3_tx_write_forbidden(addr) ||
           (addr < N3_L1C_DUMP_BASE_PTR + 4u && addr + 4u > N3_L1C_DUMP_BASE_PTR) ||
           (addr < N3_CP_CTRL_PAGE_END && addr + 4u > N3_CP_CTRL_PAGE);
}

#endif
