/*
 * Linker script for bare-metal tests on the e200-test machine.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * RAM starts at 0. The vector table must be 64 KB aligned because IVPR
 * holds only bits 0:15 of its address (e200z4RM 1.3.3).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

ENTRY(_start)

SECTIONS
{
    . = 0x00000100;
    .text.start : { KEEP(*(.text.start)) }

    . = ALIGN(0x10000);
    .vectors : {
        __vectors = .;
        KEEP(*(.vectors))
    }

    .text : { *(.text .text.*) }
    .rodata : { *(.rodata .rodata.* .sdata2 .sdata2.*) }
    .data : { *(.data .data.* .sdata .sdata.*) }
    .bss (NOLOAD) : {
        __bss_start = .;
        *(.sbss .sbss.* .bss .bss.* COMMON)
        __bss_end = .;
    }

    . = ALIGN(16);
    . = . + 0x10000;
    __stack_top = .;
}
