/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Sparrow2 AP ITCM volatile hook linker script (N3 fw 01.00.0900).
 * - Code + rodata live in unused AP ITCM (0x00051000..0x00056fff), mapped RX (AP=6, XN=0) by MPU R0.
 * - Writable .bss lives in unused former LK SRAM from 0x61180000, already mapped full RW (AP=3, XN=1) by
 *   stock AP MPU R4 (0x61000000..0x61200000). It must end below the CP hook's .bss (CP_RAM, 0x611fe000,
 *   s2_cp_hook_n3.ld) and the shared control block (CP_CTRL_ADDR, 0x611ff000): HOOK_RAM is 504 KiB, which
 *   ends exactly at 0x611fe000, and the ASSERT below says so by name if .bss ever grows into it.
 */
ENTRY(odji_omc_hook)

MEMORY
{
    HOOK_ITCM (rx) : ORIGIN = 0x00051000, LENGTH = 24K
    HOOK_RAM  (rw) : ORIGIN = 0x61180000, LENGTH = 504K   /* 0x61180000..0x611fdfff */
}

SECTIONS
{
    .text : {
        KEEP(*(.text.entry))
        *(.text .text.*)
        *(.rodata .rodata.*)
    } > HOOK_ITCM

    .bss (NOLOAD) : {
        __bss_start = .;
        KEEP(*(.bss.odji_diag))
        KEEP(*(.bss.odji_path_align))
        *(.bss .bss.*)
        *(COMMON)
        __bss_end = .;
    } > HOOK_RAM

    ASSERT(__bss_end <= 0x611fe000, "s2_ap_hook .bss overlaps the CP hook .bss at 0x611fe000 (s2_cp_hook_n3.ld)")

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
        *(.note*)
    }
}
