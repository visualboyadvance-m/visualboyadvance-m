/* Where biosCalls.c goes in the built-in BIOS, whose other parts are below 0xC00
 * (gba.h, joyBoot.h). */
ENTRY(Entry)
SECTIONS
{
    . = 0xC00;
    .entry : { *(.entry) }
    .text.link : { *(.text.CableBoot) *(.text.MultiBoot) *(.text.Exchange) *(.rodata.CableBoot*) }
    ASSERT(. <= 0x1708, "the link's part is too big")
    /* As in the GBA's BIOS. */
    . = 0x1708;
    .at_nothing : { KEEP(*(.at_nothing)) }
    . = 0x2148;
    .at_play : { KEEP(*(.at_play)) }
    . = 0x2424;
    .at_note : { KEEP(*(.at_note)) }
    .text : { *(.text .text.* .rodata .rodata.*) }
    ASSERT(. <= 0x3738, "the music player is too big")
    . = 0x3738;
    .at_list : { KEEP(*(.at_list)) }
    /DISCARD/ : { *(.ARM.*) *(.comment) *(.note*) }
}
