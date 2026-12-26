# Secure, fail-safe firmware update for STM32F446RE

Final-year project: *Design and Evaluation of a Secure, Fail-Safe Firmware Update
System for ARM Cortex-M Microcontrollers Under Power-Loss Conditions*
(Muthu T M, Peghan K, Saravanan M).

A bootloader for the NUCLEO-F446RE that installs firmware updates **securely**
(Ed25519 signature + SHA-512, anti-rollback) and **safely** (A/B slots, two-copy
metadata with sequence number + CRC, trial boot with watchdog and automatic
rollback), plus an automated **power-cut tester** that interrupts updates thousands
of times, first in a PC simulation and then on real hardware.

The full plan is the project handoff document (keep a copy of
`PROJECT_HANDOFF_Secure_FailSafe_Bootloader_STM32F446RE.md` in the repo root);
how the code implements it, and where it deliberately differs, is in
[docs/design.md](docs/design.md).

## Status

| Phase | State |
|---|---|
| 0 Setup | done (repo, venv, Monocypher 4.0.3, keys) |
| 1 PC simulation of the bootloader logic | **done** - 7 unit + T1-T10 + 5 extra tests pass |
| 2 Power-cut simulation | **done** - 14,170 cuts, 0 bricked; ablations show each mechanism is needed |
| 3-5 Bootloader + FreeRTOS app | **code complete and compiled** (bootloader 25.7 KB / 48 KB); not yet run on a board |
| 6 Power-cut tester | Arduino sketch + orchestrator written, orchestrator dry-run against the simulator; hardware runs pending |
| 7 Results / paper | simulation results, tables and figures generated; hardware results pending |

Next step with the board: [docs/hardware_guide.md](docs/hardware_guide.md).

## Quick start (PC, no board needed)

Requirements: `gcc`, `make`, Python 3 with `cryptography matplotlib pyserial`
(Linux/WSL, or Git Bash + MinGW on Windows).

```bash
python3 -m venv .venv && .venv/bin/pip install cryptography matplotlib pyserial   # Windows: .venv/Scripts/
make -C sim test              # unit + system tests T1..T10
make -C sim interop           # Python signing <-> C verification
make -C sim e2e               # flash_tool.py against the simulated board
make -C sim powercut N=2000   # power-cut experiments -> results/*.csv
make -C sim ablation N=2000   # the same with one safety mechanism removed
make -C sim plots             # results/figures/*.png + results/summary.md
```

Firmware (needs `arm-none-eabi-gcc`; see the hardware guide):

```bash
python tools/keygen.py        # only once per project! creates keys/ (git-ignored) + core/public_key.h
make -C firmware              # bootloader + app variants + signed images in firmware/images/
```

## Layout

```
core/            portable bootloader logic (same files on PC and STM32)
port/            port.h + sim/ (PC fake flash, power-cut injection) + stm32/ (HAL)
sim/             tests, power-cut harness, simulated board, interop/e2e tests
firmware/        bootloader/, app/ (FreeRTOS), common/ (board, linker scripts, HAL conf)
tools/           keygen, sign, verify_image, flash_tool, powercut_hw, plot_results
tester/          Arduino power-cut tester (relay + INA219)
third_party/     Monocypher, CMSIS, cmsis-device-f4, STM32F4 HAL, FreeRTOS (vendored, unmodified)
results/         experiment CSVs, summary.md, figures/
docs/            design notes, hardware guide, results notes
keys/            signing keys - git-ignored, never commit
```

## Results so far (simulation)

| Experiment | Trials | Bricked | Recovery (95% CI) |
|---|---|---|---|
| Cut at every flash operation of an update | 4,170 | 0 | 100% (99.91-100) |
| Random / stratified / buggy-update / double-cut runs | 2,000 each | 0 | 100% (99.81-100) |
| Ablation: single metadata copy (buggy update) | 2,000 | 1,297 | 35.2% |
| Ablation: no metadata CRC | 2,000 | 172 | 91.4% |
| Ablation: naive write order, no boot-time verification | 2,000 | 0 | 100%, but 17.6% of trials ran a half-written image |

Details: [results/summary.md](results/summary.md), [docs/results_notes.md](docs/results_notes.md).

## Rules

- Never commit `keys/private.key`; share it with teammates out of band. All images must
  be signed with the key whose public half is in `core/public_key.h`.
- Never set Readout Protection Level 2 (permanent lock).
- Hardware facts in the code are listed with their ST document sections in the
  hardware guide; verify them before relying on them.

Base paper: Noprianto et al., *Sensors* 26(5):1535, 2026, doi:10.3390/s26051535.
