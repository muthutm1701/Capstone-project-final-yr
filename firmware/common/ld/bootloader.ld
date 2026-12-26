/* bootloader.ld - bootloader in flash sectors S0..S2 (48 KB). */

_estack = 0x2001FFF0;      /* top 16 bytes of SRAM = boot->app handoff mailbox */
_Min_Heap_Size  = 0x400;   /* newlib-nano printf may allocate a little */
_Min_Stack_Size = 0x2000;  /* 8 KB: Ed25519 verification uses a few KB of stack */

MEMORY
{
  FLASH (rx)  : ORIGIN = 0x08000000, LENGTH = 48K
  RAM   (xrw) : ORIGIN = 0x20000000, LENGTH = 128K - 16
}

INCLUDE sections.ld
