ENTRY(_start)

PHDRS
{
    code PT_LOAD FLAGS(5);
    ro PT_LOAD FLAGS(4);
    rw PT_LOAD FLAGS(6);
}

SECTIONS
{
    . = 0x40000000;
    .text : ALIGN(4096) {
        KEEP(*(.text.entry))
        *(.text .text.*)
    } :code

    .rodata : ALIGN(4096) {
        *(.rodata .rodata.* .srodata .srodata.*)
    } :ro

    .data : ALIGN(4096) {
        *(.data .data.* .sdata .sdata.* .got .got.*)
    } :rw

    .bss (NOLOAD) : ALIGN(4096) {
        *(.bss .bss.* .sbss .sbss.*)
        *(COMMON)
    } :rw

    /DISCARD/ : {
        *(.comment)
        *(.eh_frame)
        *(.eh_frame_hdr)
        *(.ARM.exidx*)
        *(.ARM.extab*)
    }
}
