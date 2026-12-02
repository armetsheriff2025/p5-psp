ENTRY(_start)

PHDRS {
    text PT_LOAD FLAGS(7);
}

SECTIONS {
    . = 0x08804000;
    .text : {
        *(.text.startup)
        *(.text .text.*)
        . = ALIGN(4);
        *(.rodata.sceModuleInfo)
        *(.rodata.sceResident)
        *(.rodata .rodata.*)
        . = ALIGN(4);
        __stub_top = .;
        *(.lib.stub .lib.stub.*)
        __stub_end = .;
    } :text

    .data : {
        *(.data .data.*)
    } :text

    .bss : {
        *(.bss .bss.*)
        *(COMMON)
    } :text
}