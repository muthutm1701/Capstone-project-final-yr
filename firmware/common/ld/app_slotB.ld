/* app_slotB.ld - application linked for slot B.
 * Slot B = sector S6 at 0x0804_0000; app (vector table first) at 0x0804_0200. */

_estack = 0x2001FFF0;
_Min_Heap_Size  = 0x200;
_Min_Stack_Size = 0x800;

MEMORY
{
  FLASH (rx)  : ORIGIN = 0x08040200, LENGTH = 0x1FE00
  RAM   (xrw) : ORIGIN = 0x20000000, LENGTH = 128K - 16
}

INCLUDE sections.ld
