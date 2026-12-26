/* app_slotA.ld - application linked for slot A.
 * Slot A = sector S5 at 0x0802_0000; the first 0x200 bytes hold the signed
 * image header, so the app (vector table first) starts at 0x0802_0200. */

_estack = 0x2001FFF0;      /* keep the 16-byte handoff mailbox untouched */
_Min_Heap_Size  = 0x200;   /* FreeRTOS uses its own heap (heap_4) in .bss */
_Min_Stack_Size = 0x800;   /* main() stack before the scheduler starts */

MEMORY
{
  FLASH (rx)  : ORIGIN = 0x08020200, LENGTH = 0x1FE00
  RAM   (xrw) : ORIGIN = 0x20000000, LENGTH = 128K - 16
}

INCLUDE sections.ld
