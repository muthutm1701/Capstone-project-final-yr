# Hardware guide: Phases 3-7 once the board arrives

Everything below has been prepared and compiled, but **nothing here has run on a
real STM32 yet.** Work through it in order; each step has a "done when" check.
Before wiring anything, verify each item in section 0 against the ST documents.

## 0. Facts to verify in the ST documents first

| Assumption used in the code | Where | Check in |
|---|---|---|
| Flash sectors 16/16/16/16/64/128/128/128 KB from 0x0800_0000 | `core/sb_config.h` | RM0390, Embedded Flash memory |
| LD2 = PA5, B1 = PC13 (reads 0 when pressed), USART2 = PA2/PA3 AF7 → ST-LINK VCP | `firmware/common/board.c` | UM1724 |
| PA8 is free and is Arduino header D7 (trace pin) | `board.c` | UM1724 (CN9 pinout) |
| JP6 (IDD) is in series with the MCU supply only | wiring | UM1724, power section |
| 180 MHz needs over-drive, 5 wait states at 2.7-3.6 V, APB1 ≤ 45 MHz, APB2 ≤ 90 MHz | `board_clock_init()` | RM0390 RCC + Flash sections |
| 128 KB sector erase worst case < IWDG timeout (~8.2 s nominal, LSI-dependent) | `port_stm32.c` | DS10693 "Flash memory programming" + LSI accuracy table |
| IWDG: KR/PR/RLR behaviour, prescaler /64 | HAL_IWDG | RM0390 IWDG |
| RCC_CSR reset flags, RMVF clears them | `port_stm32_init()` | RM0390 RCC_CSR |
| VTOR alignment 512 B for this device | slot + 0x200 | PM0214 (VTOR) + vector count in RM0390 |

Never write option bytes that set **RDP Level 2** (permanent lock).

## 1. Toolchain

Option A (what was used to build and size-check everything): any `arm-none-eabi-gcc`
(xPack 15.2.1 was used; STM32CubeIDE ships one too) plus `make`:

```bash
make -C firmware PREFIX=/path/to/bin/arm-none-eabi-      # bootloader + apps + signed images
# or put arm-none-eabi-gcc on PATH and just: make -C firmware
```

Option B, STM32CubeIDE as editor/debugger: *File → New → Makefile Project with
Existing Code*, point it at `firmware/bootloader` (and again at `firmware/app`),
toolchain "MCU ARM GCC". For debugging create a *Debug Configuration → STM32 C/C++
Application*, select the `.elf` in `build/`. For the app, debug *after* the
bootloader has jumped (or set the app as the debug target and load the bootloader's
symbols too).

Signing needs Python with `cryptography` (`.venv/` in the repo root) and
`keys/private.key` (git-ignored - copy it from whoever generated it; **all teammates
must sign with the same key** because its public half is compiled into the bootloader).

## 2. Phase 3 - bring-up

1. Plug in the NUCLEO, find the ST-LINK COM port (Device Manager → "STMicroelectronics
   STLink Virtual COM Port"), open it at 115200 8N1 in Tera Term/PuTTY.
2. Install STM32CubeProgrammer. Full chip erase, then flash only the bootloader:
   ```
   STM32_Programmer_CLI -c port=SWD -e all
   STM32_Programmer_CLI -c port=SWD -w firmware/images/bootloader.bin 0x08000000 -v -rst
   ```
   **Done when** the terminal shows
   `SB bootloader clk=180MHz`, `FACTORY no valid image in either slot`,
   `BOOT slot=- v=0 why=RECOVERY ...`, `RECOVERY waiting for image ...` and LD2 blinks
   fast. (This already proves clocks, UART and the flash-reading path.)
3. Logic analyser on PA2 → decode UART in PulseView (115200 8N1). Probe PA8 too.
4. Note `SystemCoreClock` (printed) - all timing results must state it.

## 3. Phase 4 - bootloader with a signed image

```
STM32_Programmer_CLI -c port=SWD -w firmware/images/app_v1_A.img 0x08020000 -v -rst
```
**Done when** the terminal shows
`BOOT slot=A v=1 why=FACTORY ... verify_us=...`, then
`APP slot=A v=1 why=FACTORY ...`, and after 5 s `CONFIRM ok slot=A v=1`; LD2 blinks at 2 Hz.

Then:
- **Tampered image rejected:** flip one byte of `app_v2_B.img` with a hex editor,
  write it at 0x08040000, and force it pending by running `flash_tool.py update` -
  or simply flash a tampered `app_v1_A.img` over slot A after erasing the metadata
  sectors: the bootloader must print `ACTIVE slot=A invalid err=HASH` and go to recovery.
- Record `sig_us`, `hash_us`, `verify_us` from the BOOT line (E4). Repeat with the
  16 MHz bootloader (`make -C firmware/bootloader BOARD_SYSCLK_MHZ=16`, output in
  `build_16mhz/`).
- Footprint (E5): `arm-none-eabi-size firmware/bootloader/build/bootloader.elf`
  and the `.map` file (current numbers are in `docs/results_notes.md`).
- **Measure the real erase time:** PA8 is high during each erase; measure the pulse
  for a 128 KB slot erase and a 16/64 KB metadata erase with the logic analyser.
  Confirm the IWDG timeout is comfortably longer.

## 4. Phase 5 - updates from the PC

```bash
.venv/Scripts/python tools/flash_tool.py --port COM5 info
.venv/Scripts/python tools/flash_tool.py --port COM5 update firmware/images/app_v2_A.img firmware/images/app_v2_B.img
```
The tool asks the device which slot is inactive and sends the matching image.

| Test | Command | Expected |
|---|---|---|
| T2 update | `update app_v2_A.img app_v2_B.img` | `BOOT slot=B v=2 why=TRIAL try=1`, `CONFIRM ok`, INFO floor=2 |
| T3 tampered body | tamper `app_v4_A.img` body, `update` it | `END refused: HASH` |
| T6 downgrade | `update app_v1_A.img` | `START refused: ROLLBACK` |
| T7 wrong slot | send a slot-B image while A is inactive (edit the call or use `sbimage`) | `START refused: LOAD_ADDR` |
| T8 buggy | `update app_v3_A_buggy.img app_v3_B_buggy.img` | 3× `why=TRIAL`, `SELFTEST FAIL`, IWDG resets (~8 s each), `ROLLBACK`, back on v2 |
| after T8 | `update app_v4_A.img app_v4_B.img` | v4 trial + confirm |

`sim/e2e_test.py` runs exactly this sequence against the simulated board and is a
good template for a hardware script.

## 5. Phase 6 - power-cut tester

### Wiring (verify against UM1724 and your modules first)

```
 NUCLEO JP6 (IDD) jumper REMOVED
   JP6 pin 1 ──► relay COM ── relay NC ──► INA219 VIN+ ── shunt ── VIN- ──► JP6 pin 2
 Arduino D7  ──► relay module IN        (CUT_LEVEL in the sketch = level that cuts)
 Arduino A4/A5 ──► INA219 SDA/SCL, 5 V + GND to the INA219
 NUCLEO PA8 (CN9 D7) ──► Arduino D2     (optional trace input for ARM mode)
 NUCLEO GND ──► Arduino GND             (common ground)
```
- Upload `tester/arduino_tester.ino`; in the Arduino serial monitor (115200, newline):
  `PING` → `PONG`, `OFF` → the NUCLEO stops, `ON` → it boots.
- **Back-powering check (handoff 6.1):** with `OFF`, measure MCU VDD (JP6 pin 2 side)
  with a multimeter. It must be near 0 V and the MCU must do a full power-on reset on
  `ON` (BOOT line says `reset=POWER_ON`). If VDD stays up (ST-LINK TX feeding the
  MCU through PA3's protection diode), add ~1 kΩ in series with that line or use a
  separate USB-UART adapter.
- Relays switch in milliseconds and bounce; a P-MOSFET high-side switch gives
  cleaner, faster cuts if needed.

### Experiments

```bash
PY=.venv/Scripts/python
A=firmware/app/build/slotA/app_slotA.bin; B=firmware/app/build/slotB/app_slotB.bin
# E1: random time during the update (>= 300-500 trials)
$PY tools/powercut_hw.py --dut-port COM5 --tester-port COM6 cut --mode update --trials 500 \
    --bin-a $A --bin-b $B --out results/hw_cut_update.csv
# E2: random time during trial boot / confirm
$PY tools/powercut_hw.py --dut-port COM5 --tester-port COM6 cut --mode trial --trials 300 \
    --bin-a $A --bin-b $B --out results/hw_cut_trial.csv
# E6 + E7: update time and energy vs image size
$PY tools/powercut_hw.py --dut-port COM5 --tester-port COM6 bench --reps 5 \
    --pair $A $B \
    --pair firmware/app/build/slotA_pad32k/app_slotA.bin firmware/app/build/slotB_pad32k/app_slotB.bin \
    --pair firmware/app/build/slotA_pad90k/app_slotA.bin firmware/app/build/slotB_pad90k/app_slotB.bin \
    --out results/hw_bench.csv
$PY tools/plot_results.py        # adds hardware rows/figures automatically
```
The script calibrates with one uncut update, then for every trial signs a fresh
higher version for the inactive slot, cuts at a random time, restores power and
classifies the outcome from the boot log. A device that ends in recovery mode is
counted as BRICKED and rescued automatically so the run can continue.

Try the whole flow first without hardware (power cut = killing the simulator):
`$PY tools/powercut_hw.py --sim sim/build/sim_device cut --trials 30 --out build/dry.csv`

Targeted cuts (optional): the tester's `ARM <delay_us>` cuts power a fixed delay
after PA8 rises, i.e. inside a chosen flash operation. Useful to hit the short
metadata writes deliberately (E1b).

## 6. Phase 7 - results and demo

- `results/summary.md` and `results/figures/` regenerate from the CSVs.
- E8 (sim vs hardware): compare Table A rows and the per-phase outcome figure; discuss
  the differences listed in `docs/design.md` section 9.
- Demo video order: normal update → tampered rejected → downgrade rejected → buggy v3
  rolls back → relay cuts power mid-update → device recovers.
