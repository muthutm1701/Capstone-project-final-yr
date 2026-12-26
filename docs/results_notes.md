# Results notes (what has been measured so far)

All numbers below were produced on 2026-12-26 by the commands shown, on a Windows 11
PC (MinGW GCC 6.3 for the simulator, xPack arm-none-eabi-gcc 15.2.1 for the
firmware). Seeds are fixed (20261226), so every simulation result is reproducible.
**No hardware measurements exist yet** - those rows stay empty until Phase 6.

## 1. Functional tests (handoff 1.6)

`make -C sim test` → unit tests 7/7, system tests T1-T10 10/10, extra tests 5/5.
`make -C sim interop` → 16/16 (Python sign.py ↔ C/Monocypher, both directions).
`make -C sim e2e` → 20/20 (flash_tool.py + UART protocol + simulated board: update,
5 attack types, rollback, power cut mid-download and retry).

## 2. Power-cut simulation (Table A, full design)

From `results/summary.md` (`make -C sim powercut N=2000`), 16 KB image body:

| Setting | Trials | Bricked | Recovery (95% CI) | Invariant violations |
|---|---|---|---|---|
| Sweep: cut at every one of the 4,170 flash operations | 4170 | 0 | 100% (99.91-100) | 0 |
| Random operation | 2000 | 0 | 100% (99.81-100) | 0 |
| Random operation, random-bit erase model | 2000 | 0 | 100% (99.81-100) | 0 |
| Stratified by operation type, good update | 2000 | 0 | 100% (99.81-100) | 0 |
| Stratified, buggy update (never confirms) | 2000 | 0 | 100% (99.81-100) | 0 |
| Stratified + a second cut during recovery | 2000 | 0 | 100% (99.81-100) | 0 |

How to read it:
- The **sweep** is exhaustive for this sequence: power was cut once at *every* flash
  operation of the update, trial boot and confirm. The outcome switches from "old"
  to "new" only once the pending-flag metadata write has fully completed - a cut on
  its last word (the CRC) still ends on the old image
  (`results/figures/fig_sim_sweep_timeline.png`).
- **Random-by-operation** puts 99% of cuts into slot writes (4,136 of 4,170 operations),
  so the **stratified** mode samples each operation type equally to stress the rare,
  critical metadata writes (`fig_sim_outcome_by_operation.png`).
- A cut during the trial-counter or confirm write ends on the new image (it is still
  pending and gets another trial); every cut before the pending flag is complete ends
  on the old image; in the buggy scenario every cut ends on the old image.
- After a cut the device needed 1 boot (67%) or 2 boots (33%) to settle.
- Zero bricks out of N trials gives a 95% lower bound on the recovery rate (the CI),
  not a proof of 100%: report the interval.

## 3. Ablations (Table C) - each mechanism is necessary

Same harness, the whole core rebuilt with one safety mechanism removed
(`make -C sim ablation N=2000`; `#error` prevents these flags in firmware):

| Design | Buggy-update scenario | What goes wrong |
|---|---|---|
| Full design | 0% bricked, 0 violations | - |
| Single metadata copy | **64.9% bricked** | a cut while rewriting the only record loses all state; the factory path then activates the newest image without a trial (R5 broken), resets the floor, and a buggy image boot-loops forever |
| No metadata CRC | **8.6% bricked** | a torn record (0xFF tail) is accepted; e.g. a floor of 0xFFFFFFFF rejects every image |
| Naive order + no boot-time verification | 0% bricked, **17.6% violations** | the trial/rollback mechanism saves availability, but a half-written image is *executed* (in the sweep: 4,096 of 4,181 cuts) - a security failure |

This is the core research argument: the simulator detects failures when a mechanism
is missing, so the full design's zero is meaningful (`fig_sim_ablation.png`).

## 4. Footprint (E5, from the build)

`arm-none-eabi-size`, `-Os`, newlib-nano, xPack GCC 15.2.1:

| Image | Flash | RAM (static) |
|---|---|---|
| Bootloader | **25,700 B of 48 KB (52%)** | 12,440 B (incl. 8 KB stack, 1 KB heap, 2 KB UART RX ring) |
| App (FreeRTOS, 4 tasks, updater) | 30,780 B of 127.5 KB slot | 30,920 B (incl. 24 KB FreeRTOS heap) |

Bootloader flash by component (from the `.map`): Monocypher Ed25519 + SHA-512
10.7 KB (42%), our code 6.7 KB (26%), HAL + CMSIS 4.6 KB (18%), newlib (vsnprintf)
3.5 KB (14%). Dropping printf formatting would save most of the newlib share if
space ever gets tight.

## 5. Not yet measured (needs the board)

E1/E2 hardware recovery, E3 attack rejection on hardware, E4 boot verification time
at 180/16 MHz, E6 update time vs size, E7 energy per update, E8 sim-vs-hardware.
The PC timing numbers printed by the simulator (`sig_us`, `hash_us`) are host
timings and must **not** be reported as device results; neither are the timings from
`powercut_hw.py --sim` (pipes + placeholder delays, used only to test the scripts).

## 6. Bugs found during development (report material)

- The first version of the T10 test "corrupted" metadata by writing 0x00 over a byte
  that was already 0x00, so it tested nothing; a bit-inverting corruption helper
  fixed it. Lesson: test the tests (the ablation runs are the same idea at system level).
- Initial invariant set missed a real failure: with a single metadata copy the device
  *looked* fine in the good-update scenario but had silently skipped the trial boot.
  Adding "metadata lost / factory path re-entered" as an invariant exposed it.
