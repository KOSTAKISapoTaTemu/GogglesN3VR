/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Sparrow2 CP ITCM offload hook linker script (DJI Goggles N3 fw 01.00.0900).
 * - Entry + DSP code live in free CP ITCM (0x0006e500, 6912 B max; global 0x7006e500).
 * - CP private BSS lives at 0x611fe000 (4 KiB cached WT via CP MPU R12).
 */
ENTRY(cp_hook_idle)

MEMORY
{
    CP_ITCM (rx) : ORIGIN = 0x0006e500, LENGTH = 6912
    CP_RAM  (rw) : ORIGIN = 0x611fe000, LENGTH = 4K
}

SECTIONS
{
    .text : {
        KEEP(*(.text.entry))
        *(.text .text.*)
        *(.rodata .rodata.*)
    } > CP_ITCM

    .bss (NOLOAD) : {
        __cp_bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        __cp_bss_end = .;
    } > CP_RAM
    /* cp_reset_state() is the only .bss clear and covers g_st alone */
    ASSERT(__cp_bss_end - __cp_bss_start == 0x3c, "CP .bss must be g_st alone (cp_reset_state clears it)")

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment)
        *(.note*)
    }
}
