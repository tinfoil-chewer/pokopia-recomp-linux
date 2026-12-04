/* SPDX-License-Identifier: GPL-3.0-or-later */
ENTRY(_start)
SECTIONS
{
  . = 0;
  .text : { *(.text.boot) *(.text) }
  . = 0x20000;
  .data : { *(.data) }
  . = ALIGN(0x1000);
  .bss (NOLOAD) : { *(.bss) }
  /DISCARD/ : { *(.comment) *(.note*) }
}
