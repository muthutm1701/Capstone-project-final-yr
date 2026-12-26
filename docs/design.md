# Design notes

How the implementation maps onto the handoff document, and every place where it
deliberately differs from it (with the reason). Read this alongside
`PROJECT_HANDOFF_Secure_FailSafe_Bootloader_STM32F446RE.md`.

## 1. Architecture

```
core/        portable logic, identical on PC and STM32, no hardware access,
             no static variables (all state is in flash or in caller structs)
  sb_config.h    flash map (handoff 6)            crc32.c     CRC-32 (metadata)
  sb_common.*    error codes, slot helpers        image.*     header format + checks
  verify.*       Ed25519 + SHA-512 (Monocypher)   meta.*      two-copy metadata, confirm
  boot_core.*    boot state machine (8.1)         updater.*   streaming updater (8.2)
  proto.*        UART frame codec + CRC-16        proto_dev.* device side of the protocol
port/port.h  the only hardware interface the core may call
  sim/port_sim.c     PC: 512 KB array, strict flash rules, power-cut injection
  stm32/port_stm32.c STM32F446: HAL flash, IWDG, DWT timer, RCC reset flags, jump
```

The same `core/*.c` files are compiled into the PC test programs, the bootloader
and the application. Only the port differs. This is what makes the simulation
results meaningful for the real device: the logic under test *is* the firmware
logic.

## 2. Flash map (unchanged from handoff 6)

| Region | Sector | Address | Size |
|---|---|---|---|
| Bootloader + public key | S0-S2 | 0x0800_0000 | 48 KB (25.7 KB used) |
| Metadata copy A | S3 | 0x0800_C000 | 16 KB |
| Metadata copy B | S4 | 0x0801_0000 | 64 KB |
| Slot A (header + app) | S5 | 0x0802_0000 | 128 KB |
| Slot B (header + app) | S6 | 0x0804_0000 | 128 KB |
| Reserved | S7 | 0x0806_0000 | 128 KB |

Apps are linked at slot + 0x200 (0x0802_0200 / 0x0804_0200): one binary per slot.

## 3. Image format (handoff 7.1, unchanged)

512-byte header + body. `signature = Ed25519(sk, header[0x00..0x60))` where those
96 bytes include `body_sha512`. The bootloader checks structure → version policy →
signature → body hash. Version fields are checked before the slow crypto: rejecting
on an unverified field is safe, *accepting* only happens after the signature.

Pre-check from the handoff confirmed: Python `cryptography` signatures verify with
Monocypher 4.0.3 `crypto_ed25519_check`, in both directions (`make -C sim interop`).

## 4. Metadata (handoff 7.2) - one refinement

Two 40-byte records, highest valid `seq` wins, writes go to the invalid/older copy,
CRC-32 is the last word so a torn write is always detected.

**Deviation: `reserved0` became `flags`.** Bits `META_FLAG_BAD_A/B` mark a slot whose
image was *rolled back* (genuine signature, but never confirmed itself).
*Why:* without it there is a double-fault boot loop: buggy-but-signed v3 rolled back
in slot A, then the active slot B gets corrupted → the bootloader falls back to A
(valid signature, version ≥ floor) → A hangs → watchdog → fallback to A again,
forever, and recovery mode is never reached. With the flag, the bootloader goes to
recovery mode instead (test X2). The flag is cleared when the updater rewrites that
slot or the image confirms.

## 5. Boot state machine (handoff 8.1)

Implemented as specified, with these details:

- `boot_run()` *decides* and updates metadata; the caller starts the IWDG and jumps.
  This keeps the jump out of the logic so the PC tests can run it.
- If the trial-counter write fails, the trial is skipped (boot the active image):
  a crashing image whose counter can't be saved would otherwise be retried forever.
- Fallback to the other slot enforces the anti-rollback floor and skips slots marked
  bad (section 4).
- One-line boot report (R7), machine-parseable:
  `BOOT slot=B v=2 why=TRIAL try=1 reset=SOFTWARE sig_us=... hash_us=... verify_us=...`
- **B1 held at reset → recovery mode.** Manual escape hatch (e.g. after flashing a
  signed-but-broken image with no other valid slot).

## 6. Updater (handoff 8.2) - refinements

- Header checks and the Ed25519 header signature are verified **before** erasing the
  inactive slot, so a fake image never costs the slot erase.
- After the last chunk, `updater_finish()` verifies **what is in flash** (signature +
  hash), not what it thinks it wrote. Only then is `pending` set: the metadata write
  is the very last step.
- Re-sent chunks (lost ACK) are accepted idempotently; gaps are refused.
- **Refuses while running an unconfirmed (trial) image** (`SB_ERR_BUSY`): the other
  slot holds the only known-good fallback and must not be erased (R3). Test X1.
- **Two policies.** `UPDATE` (from the app): image becomes *pending* and must pass its
  trial; version must be > active and ≥ floor. `RECOVERY` (from bootloader recovery
  mode, no app running): image becomes *active* directly; version must be ≥ floor.
  *Why ≥ and not >:* in the handoff 8.4 situation (v2 corrupted, v1 forbidden) the
  operator must be able to re-install v2 - that is not a downgrade. Test T9c.
- `meta_confirm()` also raises the floor when the running active image is newer than
  the floor (happens after a recovery install). It writes flash only if something
  changes, so normal boots cause no flash wear.

## 7. UART protocol (handoff Phase 5.4) - small changes

Frame exactly as specified: `0xA5 | type | seq u16 | len u16 | payload | CRC-16`
(CRC-16/CCITT-FALSE). Changes:

- `DATA` payload = `offset (u32) + up to 256 data bytes`, so `len ≤ 260` (handoff: ≤256).
  The explicit offset makes retransmission and resync trivial.
- `START` carries only the 0xA0 meaningful header bytes (the rest is 0xFF padding),
  because the 512-byte header does not fit a 260-byte payload.
- Added `INFO` (device reports running/active/pending slot, versions and **which slot
  the next update must target**) and `RESET`. `flash_tool.py` uses INFO to pick the
  binary linked for the inactive slot automatically.
- `NACK` payload = `sb_err_t` code (+ expected offset for DATA).
- Log text and frames share USART2; the receiver hunts for `0xA5` (never present in
  ASCII logs) and validates the CRC, so they demultiplex cleanly. On the device, log
  lines and frames are serialised by one mutex.

## 8. STM32 specifics

- **Builds are Makefile-based** (arm-none-eabi-gcc) instead of CubeMX-generated
  projects: reproducible, CI-buildable, and every HAL/register name is checked by the
  compiler against the vendored ST headers. They can be opened in STM32CubeIDE as
  "Makefile Project with Existing Code" for editing and debugging (see hardware guide).
- Vendored, unmodified: CMSIS-Core 5.9.0 (ST mirror), cmsis-device-f4 2.6.12, STM32F4
  HAL 1.8.6 (used modules only), FreeRTOS-Kernel 11.3.3, Monocypher 4.0.3.
- **Clock:** HSI 16 MHz → PLL (M=8, N=180, P=2) → 180 MHz with over-drive, APB1 45 MHz,
  APB2 90 MHz, 5 flash wait states. HSI avoids depending on the ST-LINK MCO solder
  bridges. `make BOARD_SYSCLK_MHZ=16` builds a 16 MHz bootloader for E4.
- **Jump** (handoff Phase 4 reference code) with two changes: `HAL_RCC_DeInit()` and
  `HAL_DeInit()` run *before* `__disable_irq()` because they use SysTick-based
  timeouts; and setting MSP + branching happen in one `asm` block so the compiler
  cannot touch the old stack frame after MSP changes. The reset vector's Thumb bit is
  also checked.
- **Boot → app mailbox:** 16 bytes at 0x2001_FFF0 (top of SRAM, excluded from both
  stacks) carry why/trial/reset-reason to the app, because the bootloader clears the
  RCC reset flags.
- **IWDG:** prescaler /64, reload 4095 → about 8.2 s nominal at 32 kHz LSI. Must stay
  longer than the worst-case 128 KB erase (the CPU is stalled during an erase and
  cannot feed it). `port_flash_erase_sector()` feeds it right before and after.
- **Flash driver** refuses bootloader sectors (S0-S2) and non-erased words (same rule
  as the simulator), checks read-back, and flushes the ART caches after programming.
- **Application:** native FreeRTOS API (not the CMSIS-RTOS2 wrapper). The HAL tick and
  the FreeRTOS tick share SysTick (`SysTick_Handler` calls both; both run at 1 kHz)
  instead of moving the HAL timebase to a TIM - simpler, same effect here.
  Watchdog-manager pattern: the lowest-priority heartbeat feeds the IWDG only if every
  task checked in since the previous beat. The buggy build (`BUGGY=1`) disables
  interrupts and spins after its self-test, so the IWDG fires.
- **Trace pin PA8** goes high during every flash erase/program, so a logic analyser
  or the Arduino tester (`ARM` command) can see or target flash operations.

## 9. Simulator power-cut model

- Every sector erase and every 32-bit word program is one operation.
- Torn **write**: a random subset of the bits that should go 1→0 actually do.
- Torn **erase**, two models: `prefix` (handoff: random-length prefix erased) and
  `random` (every 0 bit independently became 1 or not - erase drives bits 0→1).
- Write-through mode (`sim_device`) persists every operation to the flash file, so
  killing the process is a power cut at an arbitrary instant.

What it does **not** model (discussion material for E8): unstable/marginal cells that
read differently on each read after a torn operation, brown-out (slow voltage sag)
instead of a clean cut, the timing of operations (the sim is operation-uniform,
hardware is time-uniform, so long erases attract most real cuts), and UART bytes lost
while the CPU is stalled by an erase.

## 10. Known, accepted trade-offs (state in the report)

- Handoff 8.4: after v2 is confirmed and later corrupted, v1 is not allowed → recovery
  mode. Security over availability.
- Both metadata copies destroyed (only possible with debugger/physical access, which
  is out of scope) → factory path → highest valid version becomes active.
- Each metadata write erases a whole 16/64 KB sector. Normal boots never write; an
  update costs 3 writes (pending, trial counter, confirm). With ~10k erase cycles per
  sector and two sectors alternating, that is thousands of updates. A log-structured
  record area would cut wear further (future work).
- `seq` wrap-around at 2^32 is unreachable within flash endurance; `meta_write()`
  refuses it anyway.
- Ed25519 private key handling (key on a developer laptop, optional CI secret) is
  out of scope; RDP Level 1 is a stretch goal; **never** RDP Level 2.
