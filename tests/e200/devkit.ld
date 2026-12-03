/*
 * Linker script for Book E boot tests on the devkit-mpc5744p machine.
 * e200 fork only; not for upstream (docs/devel/code-provenance.rst).
 *
 * The image is laid out the way the SSCM boot search expects
 * (MPC5744PRM 56.4.5, Table 5-4): a boot header (RCHW, then the start
 * address) at 0x00FA0000, the third boot location, as in the DEVKIT
 * linker script. Code and constants stay in code flash (0x00F98000 to
 * 0x011FFFFF); .data is copied to SRAM (0x40000000, 384 KB, Table 5-1)
 * by the startup, and .bss and the stack live in SRAM.
 *
 * The vector table must be 64 KB aligned because IVPR holds only bits
 * 0:15 of its address (e200z4RM 1.3.3).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

ENTRY(_start)

MEMORY
{
    FLASH (rx)  : ORIGIN = 0x00FA0000, LENGTH = 0x00260000
    SRAM  (rwx) : ORIGIN = 0x40000000, LENGTH = 384K
}

SECTIONS
{
    .rchw : { KEEP(*(.rchw)) } > FLASH
    .text.start : { KEEP(*(.text.start)) } > FLASH

    .vectors ALIGN(0x10000) : {
        __vectors = .;
        KEEP(*(.vectors))
    } > FLASH

    .text : { *(.text .text.*) } > FLASH
    .rodata : { *(.rodata .rodata.* .sdata2 .sdata2.*) } > FLASH

    .data : ALIGN(4) {
        __data_start = .;
        *(.data .data.* .sdata .sdata.*)
        . = ALIGN(4);
        __data_end = .;
    } > SRAM AT > FLASH
    __data_load = LOADADDR(.data);

    .bss (NOLOAD) : ALIGN(4) {
        __bss_start = .;
        *(.sbss .sbss.* .bss .bss.* COMMON)
        . = ALIGN(4);
        __bss_end = .;
    } > SRAM

    . = ALIGN(16);
    . = . + 0x4000;
    __stack_top = .;
}
