#!/usr/bin/env python3
"""powercut_hw.py - automated power-cut experiments on the real board
(handoff Phase 6), or on the simulated board for a dry run of the rig.

  # E1: random cuts during the update; E2: cuts during trial boot/confirm
  python tools/powercut_hw.py cut --mode update --trials 300 \
      --dut-port COM5 --tester-port COM6 \
      --bin-a firmware/app/build/slotA/app_slotA.bin \
      --bin-b firmware/app/build/slotB/app_slotB.bin --out results/hw_cut_update.csv
  python tools/powercut_hw.py cut --mode trial ...  --out results/hw_cut_trial.csv

  # E6/E7: update time (and energy, if the INA219 tester is attached) vs size
  python tools/powercut_hw.py bench --reps 5 --dut-port COM5 [--tester-port COM6] \
      --pair firmware/app/build/slotA/app_slotA.bin firmware/app/build/slotB/app_slotB.bin \
      --pair .../slotA_pad32k/app_slotA.bin .../slotB_pad32k/app_slotB.bin --out results/hw_bench.csv

  # Same orchestration against sim/build/sim_device (power cut = process kill):
  python tools/powercut_hw.py cut --sim sim/build/sim_device --trials 50 --out results/rig_dryrun.csv

Each trial signs the binary for the inactive slot with a fresh, higher
version (anti-rollback would refuse re-installing an old one).
"""
import argparse
import csv
import math
import os
import random
import re
import struct
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sbimage  # noqa: E402
import sblink   # noqa: E402

ROOT = Path(__file__).resolve().parent.parent


# --------------------------------------------------------------------------- rigs

class HwRig:
    """Real board on the ST-LINK COM port + Arduino tester on its own port."""

    def __init__(self, dut_port, tester_port, baud, echo):
        self.link = sblink.Link(sblink.SerialTransport(dut_port, baud), echo=echo)
        self.tester = None
        if tester_port:
            import serial
            self.tester = serial.Serial(tester_port, 115200, timeout=2)
            time.sleep(2.0)                     # Uno resets when the port opens
            self.tester.reset_input_buffer()
            if self.cmd("PING") != "PONG":
                raise SystemExit("tester did not answer PING")

    def cmd(self, line):
        self.tester.write((line + "\n").encode())
        return self.tester.readline().decode(errors="replace").strip()

    def power_off(self):
        if not self.tester:
            raise SystemExit("cut experiments need --tester-port")
        self.cmd("OFF")

    def power_on(self):
        self.cmd("ON")
        self.link.resync()

    def energy_reset(self):
        if self.tester:
            self.cmd("RESETE")

    def energy_read(self):
        """(energy_uJ, ms) since energy_reset, or (None, None)."""
        if not self.tester:
            return None, None
        m = re.search(r"E=(-?\d+) T=(\d+)", self.cmd("READ"))
        return (int(m.group(1)), int(m.group(2))) if m else (None, None)

    def close(self):
        self.link.close()
        if self.tester:
            self.tester.close()


class SimRig:
    """sim_device child process; killing it = pulling the power."""

    def __init__(self, exe, flash, pubkey, extra, echo):
        self.args = (exe, flash, pubkey, extra)
        self.echo = echo
        self.link = None
        self.power_on()

    def power_off(self):
        self.link.aborted = True
        self.link.t.kill()

    def power_on(self):
        exe, flash, pubkey, extra = self.args
        self.link = sblink.Link(sblink.SimTransport(exe, flash, pubkey, extra), echo=self.echo)

    def energy_reset(self):
        pass

    def energy_read(self):
        return None, None

    def close(self):
        self.link.close()


# --------------------------------------------------------------------------- helpers

BOOT_RX = re.compile(r"^BOOT slot=(\S) v=(\d+) why=(\S+) try=(\d+) reset=(\S+) sig_us=(\d+) "
                     r"hash_us=(\d+) verify_us=(\d+)")


def wilson(k, n, z=1.959963984540054):
    if n == 0:
        return 0.0, 0.0
    p = k / n
    den = 1 + z * z / n
    c = (p + z * z / (2 * n)) / den
    h = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n)) / den
    return c - h, min(1.0, c + h)


def wait_settled(link, start, timeout):
    """Follow the device log from line index 'start' until the app confirms
    (settled), recovery mode starts, or timeout. Returns a dict."""
    end = time.monotonic() + timeout
    idx = start
    boots, last_boot, result = 0, None, None
    while time.monotonic() < end and result is None:
        link.pump(0.05)
        while idx < len(link.lines) and result is None:
            line = link.lines[idx][1]
            idx += 1
            m = BOOT_RX.match(line)
            if m:
                boots += 1
                last_boot = m
                if m.group(3) == "RECOVERY":
                    result = "RECOVERY"
            elif line.startswith("CONFIRM ok"):
                result = "CONFIRMED"
            elif line.startswith("RECOVERY"):
                result = "RECOVERY"
    return {"result": result or "TIMEOUT", "boots": boots, "boot": last_boot}


def device_info(link, tries=5):
    for _ in range(tries):
        try:
            return link.info(timeout=1.5)
        except (TimeoutError, sblink.UpdateError):
            link.pump(0.5)
    raise SystemExit("device does not answer INFO - is it running and on the right port?")


def make_image(bins, slot_idx, version, sk):
    slot = "AB"[slot_idx]
    return sbimage.build_image(Path(bins[slot]).read_bytes(), version, slot, sk)


class Updater(threading.Thread):
    """Runs send_image in the background so the main thread can cut power."""

    def __init__(self, link, img):
        super().__init__(daemon=True)
        self.link, self.img = link, img
        self.phase, self.offset, self.total = "INIT", 0, 0
        self.t_start = self.t_end = None
        self.error = None
        self.version = None

    def progress(self, phase, done, total):
        self.phase, self.offset, self.total = phase, done, total

    def run(self):
        self.t_start = time.monotonic()
        try:
            self.version = sblink.send_image(self.link, self.img, self.progress)
            self.phase = "DONE"
        except (sblink.UpdateError, TimeoutError) as e:
            self.error = str(e)
        self.t_end = time.monotonic()


def recover_if_needed(rig, settle, bins, sk, next_version):
    """If the device fell into recovery mode, push a fresh image so the
    experiment can continue. Returns True if a rescue was done."""
    if settle["result"] != "RECOVERY":
        return False
    info = device_info(rig.link)
    img = make_image(bins, info["target_slot"], next_version, sk)
    sblink.send_image(rig.link, img)
    wait_settled(rig.link, rig.link.mark(), 30)
    return True


# --------------------------------------------------------------------------- cut

def cmd_cut(a, rig, bins, sk):
    rnd = random.Random(a.seed)
    link = rig.link
    print("calibrating: one full update without a cut ...")
    info = device_info(link)
    version = max(info["active_version"], a.base_version) + 1
    mark = link.mark()
    up = Updater(link, make_image(bins, info["target_slot"], version, sk))
    up.start()
    up.join()
    if up.error:
        raise SystemExit(f"calibration update failed: {up.error}")
    t_update = up.t_end - up.t_start
    t0 = time.monotonic()
    settle = wait_settled(link, mark, a.settle_timeout)
    t_confirm = time.monotonic() - t0
    if settle["result"] != "CONFIRMED":
        raise SystemExit(f"calibration: device did not confirm ({settle['result']})")
    print(f"  update {t_update:.2f} s, END->CONFIRM {t_confirm:.2f} s")

    out = open(a.out, "w", newline="")
    w = csv.writer(out)
    w.writerow(["trial", "rig", "mode", "seed", "t_cut_ms", "window_ms", "phase", "offset", "body_size",
                "old_version", "new_version", "outcome", "boots", "final_slot", "final_version",
                "final_why", "verify_us", "recovery_ms", "rescued"])
    tally = {"BOOTED_OLD": 0, "BOOTED_NEW": 0, "BRICKED": 0}

    for trial in range(1, a.trials + 1):
        info = device_info(link)
        old_v = info["running_version"]
        version = max(version, info["active_version"], a.base_version) + 1
        img = make_image(bins, info["target_slot"], version, sk)
        body = sbimage.parse_header(img)["body_size"]
        mark = link.mark()
        up = Updater(link, img)

        if a.mode == "update":
            window = t_update
            t_cut = rnd.uniform(0, window)
            up.start()
            time.sleep(t_cut)
            phase, offset = up.phase, up.offset
            rig.power_off()
        else:                                  # cut after END: trial boot / confirm
            window = t_confirm
            up.start()
            up.join()
            if up.error:
                print(f"trial {trial}: update failed before the cut: {up.error}")
                continue
            t_cut = rnd.uniform(0, window)
            time.sleep(t_cut)
            phase, offset = "AFTER_END", body
            rig.power_off()

        up.join(timeout=15)
        time.sleep(a.off_ms / 1000.0)
        t_on = time.monotonic()
        rig.power_on()
        link = rig.link
        settle = wait_settled(link, 0 if isinstance(rig, SimRig) else link.mark(), a.settle_timeout)
        recovery_ms = (time.monotonic() - t_on) * 1000

        if settle["result"] == "CONFIRMED" and settle["boot"]:
            fv = int(settle["boot"].group(2))
            outcome = "BOOTED_NEW" if fv == version else ("BOOTED_OLD" if fv == old_v else "BOOTED_OTHER")
        else:
            outcome, fv = "BRICKED", None
        tally[outcome if outcome in tally else "BRICKED"] += 1
        rescued = recover_if_needed(rig, settle, bins, sk, version + 1)
        if rescued:
            version += 1
        b = settle["boot"]
        w.writerow([trial, "sim" if isinstance(rig, SimRig) else "hw", a.mode, a.seed,
                    round(t_cut * 1000, 1), round(window * 1000, 1), phase, offset, body, old_v, version,
                    outcome, settle["boots"], b.group(1) if b else "", fv if fv is not None else "",
                    b.group(3) if b else "", b.group(8) if b else "", round(recovery_ms), int(rescued)])
        out.flush()
        print(f"trial {trial:4d}: cut at {t_cut * 1000:7.1f} ms ({phase:9s} {offset:6d}/{body}) -> "
              f"{outcome} after {settle['boots']} boot(s)")

    out.close()
    n = sum(tally.values())
    lo, hi = wilson(tally["BOOTED_OLD"] + tally["BOOTED_NEW"], n)
    print(f"\n{n} trials: {tally}  recovery {100 * (n - tally['BRICKED']) / max(n, 1):.2f}% "
          f"(95% CI {100 * lo:.2f}-{100 * hi:.2f}%)  -> {a.out}")


# --------------------------------------------------------------------------- bench

def cmd_bench(a, rig, sk):
    out = open(a.out, "w", newline="")
    w = csv.writer(out)
    w.writerow(["rig", "body_size", "rep", "version", "slot", "update_s", "throughput_Bps",
                "energy_uJ", "energy_ms", "boot_verify_us", "boot_sig_us", "boot_hash_us"])
    link = rig.link
    version = None
    for pair in a.pair:
        bins = {"A": pair[0], "B": pair[1]}
        for rep in range(1, a.reps + 1):
            info = device_info(link)
            version = max(version or 0, info["active_version"], a.base_version) + 1
            img = make_image(bins, info["target_slot"], version, sk)
            body = sbimage.parse_header(img)["body_size"]
            mark = link.mark()
            rig.energy_reset()
            up = Updater(link, img)
            up.start()
            up.join()
            e_uj, e_ms = rig.energy_read()
            if up.error:
                raise SystemExit(f"update failed: {up.error}")
            dt = up.t_end - up.t_start
            settle = wait_settled(link, mark, a.settle_timeout)
            b = settle["boot"]
            w.writerow(["sim" if isinstance(rig, SimRig) else "hw", body, rep, version, "AB"[info["target_slot"]],
                        round(dt, 3), round(body / dt), e_uj if e_uj is not None else "",
                        e_ms if e_ms is not None else "", b.group(8) if b else "", b.group(6) if b else "",
                        b.group(7) if b else ""])
            out.flush()
            print(f"{body:7d} B rep {rep}: {dt:6.2f} s  {body / dt:8.0f} B/s"
                  + (f"  {e_uj / 1000:.1f} mJ" if e_uj is not None else "")
                  + (f"  boot verify {b.group(8)} us" if b else ""))
    out.close()
    print(f"-> {a.out}")


# --------------------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--dut-port")
    ap.add_argument("--tester-port")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--sim", help="path to sim_device: run against the simulator instead")
    ap.add_argument("--sim-flash", default=str(ROOT / "build" / "rig_flash.bin"))
    ap.add_argument("--sim-delays", default="4000,20",
                    help="sim flash delays 'erase_us_per_kb,write_us' (placeholders, not measured)")
    ap.add_argument("--key", default=str(ROOT / "keys" / "private.key"))
    ap.add_argument("--pubkey", default=str(ROOT / "keys" / "public.key"))
    ap.add_argument("--base-version", type=int, default=100)
    ap.add_argument("--settle-timeout", type=float, default=40.0)
    ap.add_argument("-v", "--verbose", action="store_true")
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("cut")
    c.add_argument("--mode", choices=["update", "trial"], default="update")
    c.add_argument("--trials", type=int, default=300)
    c.add_argument("--off-ms", type=float, default=300)
    c.add_argument("--seed", type=int, default=20261226)
    c.add_argument("--bin-a")
    c.add_argument("--bin-b")
    c.add_argument("--out", default=str(ROOT / "results" / "hw_cut.csv"))
    b = sub.add_parser("bench")
    b.add_argument("--pair", nargs=2, action="append", metavar=("BIN_A", "BIN_B"))
    b.add_argument("--reps", type=int, default=5)
    b.add_argument("--out", default=str(ROOT / "results" / "hw_bench.csv"))
    a = ap.parse_args()

    echo = (lambda line: print(f"    dev| {line}")) if a.verbose else None
    sk = sbimage.load_private_key(a.key)
    Path(a.out).parent.mkdir(parents=True, exist_ok=True)

    if a.sim:
        a.sim = str(Path(a.sim).resolve())
        work = Path(a.sim_flash).parent
        work.mkdir(parents=True, exist_ok=True)
        if a.cmd == "cut":
            if not a.bin_a:
                fake = sim_bins(work)
                a.bin_a, a.bin_b = fake["A"], fake["B"]
            factory_bin = a.bin_a
        else:
            if not a.pair:
                a.pair = [sim_bins(work, size)["pair"] for size in (16000, 60000, 120000)]
            factory_bin = a.pair[0][0]
        provision_sim(a, factory_bin, sk)
        erase_us, write_us = (int(x) for x in a.sim_delays.split(","))
        rig = SimRig(a.sim, a.sim_flash, a.pubkey,
                     ["--erase-us-per-kb", erase_us, "--write-us", write_us], echo)
    else:
        if not a.dut_port:
            sys.exit("give --dut-port (board) or --sim (simulator)")
        rig = HwRig(a.dut_port, a.tester_port, a.baud, echo)

    try:
        if a.cmd == "cut":
            bins = {"A": a.bin_a, "B": a.bin_b}
            if not bins["A"] or not bins["B"]:
                sys.exit("cut needs --bin-a and --bin-b")
            cmd_cut(a, rig, bins, sk)
        else:
            if not a.pair:
                sys.exit("bench needs at least one --pair BIN_A BIN_B")
            cmd_bench(a, rig, sk)
    finally:
        rig.close()


def sim_bins(work, size=24000):
    """Fake app bodies for the simulator (vector table + 'good' behaviour tag)."""
    out = {}
    for slot in ("A", "B"):
        load = sbimage.SLOT_BASE[slot] + sbimage.HEADER_AREA
        body = bytearray(os.urandom(size))
        struct.pack_into("<IIII", body, 0, 0x2001FFF0, load + 0x101, 0x50504153, 0)
        p = work / f"sim_app_{size}_{slot}.bin"
        p.write_bytes(bytes(body))
        out[slot] = str(p)
    out["pair"] = (out["A"], out["B"])
    return out


def provision_sim(a, factory_bin, sk):
    """Blank simulated chip + factory image v1 in slot A."""
    import subprocess
    img = Path(a.sim_flash).parent / "rig_v1_A.img"
    img.write_bytes(sbimage.build_image(Path(factory_bin).read_bytes(), 1, "A", sk))
    subprocess.run([a.sim, "--flash", a.sim_flash, "--erase-all"], check=True)
    subprocess.run([a.sim, "--flash", a.sim_flash, "--provision", img], check=True, capture_output=True)


if __name__ == "__main__":
    main()
