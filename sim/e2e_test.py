#!/usr/bin/env python3
"""e2e_test.py - host tools against the simulated board, end to end:
keygen.py -> sign.py-format images -> flash_tool.py / sblink -> UART framing
-> updater -> bootloader -> trial -> confirm, plus attacks, rollback and a
power cut (process kill) in the middle of a download.

Run via:  make -C sim e2e
"""
import argparse
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import sbimage  # noqa: E402
import sblink   # noqa: E402

failures = 0


def expect(name, cond, detail=""):
    global failures
    print(f"[{'PASS' if cond else 'FAIL'}] {name}" + (f"  ({detail})" if detail and not cond else ""))
    if not cond:
        failures += 1


def fake_body(slot, behaviour=0, size=24000):
    """Stand-in for an app binary: plausible vector table + the simulator's
    behaviour tag ('SAPP', 0 = good, 1 = buggy) + random filler."""
    load = sbimage.SLOT_BASE[slot] + sbimage.HEADER_AREA
    body = bytearray(os.urandom(size))
    struct.pack_into("<IIII", body, 0, 0x2001FFF0, load + 0x101, 0x50504153, behaviour)
    return bytes(body)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim-device", required=True)
    ap.add_argument("--work", required=True)
    ap.add_argument("-v", "--verbose", action="store_true")
    a = ap.parse_args()

    exe = Path(a.sim_device).resolve()
    work = Path(a.work)
    shutil.rmtree(work, ignore_errors=True)
    work.mkdir(parents=True)
    py = sys.executable
    flash = work / "flash.bin"

    subprocess.run([py, ROOT / "tools/keygen.py", "--out-dir", work / "k", "--header", work / "pk.h"],
                   check=True, capture_output=True)
    subprocess.run([py, ROOT / "tools/keygen.py", "--out-dir", work / "evil", "--header", work / "evil.h"],
                   check=True, capture_output=True)
    sk = sbimage.load_private_key(work / "k/private.key")
    evil = sbimage.load_private_key(work / "evil/private.key")
    pub = work / "k/public.key"

    def img(version, slot, behaviour=0, key=sk):
        return sbimage.build_image(fake_body(slot, behaviour), version, slot, key)

    echo = (lambda line: print(f"    dev| {line}")) if a.verbose else None

    def power_on():
        return sblink.Link(sblink.SimTransport(exe, flash, pub), echo=echo)

    # factory provisioning: blank chip + slot A v1 (like STM32CubeProgrammer)
    (work / "v1A.img").write_bytes(img(1, "A"))
    subprocess.run([exe, "--flash", flash, "--erase-all"], check=True)
    subprocess.run([exe, "--flash", flash, "--provision", work / "v1A.img"], check=True, capture_output=True)

    # 1. first boot
    link = power_on()
    m = link.wait_line(r"^BOOT slot=A v=1 why=FACTORY", 5, start=0)
    expect("first boot: factory path, slot A v1 (BOOT report line R7)", m is not None)
    expect("first boot: app confirms", link.wait_line(r"^CONFIRM ok slot=A v=1", 5, start=0) is not None)
    i = link.info()
    expect("INFO: running A v1, next update goes to B",
           i["running_slot"] == 0 and i["running_version"] == 1 and i["target_slot"] == 1, sblink.format_info(i))
    link.close()

    # 2. normal update through the real CLI
    (work / "v2A.img").write_bytes(img(2, "A"))
    (work / "v2B.img").write_bytes(img(2, "B"))
    r = subprocess.run([py, ROOT / "tools/flash_tool.py", "--sim-exe", exe, "--sim-flash", flash,
                        "--sim-pubkey", pub, "update", work / "v2A.img", work / "v2B.img"],
                       capture_output=True, text=True)
    out = r.stdout
    expect("flash_tool.py update v2: chooses slot B, trial boot, confirm",
           r.returncode == 0 and "accepted v2 into slot B" in out and "why=TRIAL try=1" in out
           and "confirmed itself" in out, out[-600:] + r.stderr)

    link = power_on()
    link.wait_line(r"^CONFIRM", 5, start=0)
    i = link.info()
    expect("after update: running B v2, floor raised to 2",
           i["running_slot"] == 1 and i["running_version"] == 2 and i["min_version"] == 2, sblink.format_info(i))

    # 3. attacks, all against the inactive slot A
    def refused(name, image, phase_word, reason):
        try:
            sblink.send_image(link, image)
            expect(name, False, "accepted!")
        except sblink.UpdateError as e:
            expect(name, phase_word in str(e) and reason in str(e), str(e))

    refused("downgrade (signed v1) refused at START: ROLLBACK", img(1, "A"), "START", "ROLLBACK")
    refused("same version (v2) refused at START: ROLLBACK", img(2, "A"), "START", "ROLLBACK")
    bad = bytearray(img(5, "A"))
    bad[sbimage.HEADER_AREA + 5000] ^= 0x01
    refused("tampered body refused at END: HASH", bytes(bad), "END", "HASH")
    bad = bytearray(img(5, "A"))
    bad[8] = 6                                   # fw_version 5 -> 6
    refused("tampered header refused at START: SIGNATURE", bytes(bad), "START", "SIGNATURE")
    refused("wrong signing key refused at START: SIGNATURE", img(5, "A", key=evil), "START", "SIGNATURE")
    refused("image for the other slot refused at START: LOAD_ADDR", img(5, "B"), "START", "LOAD_ADDR")
    i = link.info()
    expect("after attacks: nothing pending, still B v2",
           i["pending_slot"] == 0xFF and i["running_version"] == 2, sblink.format_info(i))

    # 4. buggy v3: three trial boots, then rollback to B v2
    mark = link.mark()
    sblink.send_image(link, img(3, "A", behaviour=1))
    ok = all(link.wait_line(rf"^BOOT slot=A v=3 why=TRIAL try={t}", 5, start=mark) for t in (1, 2, 3))
    expect("buggy v3: trial boots 1, 2, 3", ok)
    expect("buggy v3: ROLLBACK after 3 trials", link.wait_line(r"^ROLLBACK slot=A v=3", 5, start=mark) is not None)
    expect("buggy v3: back on B v2", link.wait_line(r"^BOOT slot=B v=2 why=NORMAL", 5, start=mark) is not None)
    i = link.info()
    expect("after rollback: floor still 2", i["min_version"] == 2 and i["running_slot"] == 1, sblink.format_info(i))

    # 5. power cut half-way through the download (kill the process)
    v4a = img(4, "A")

    class Cut(Exception):
        pass

    def cutter(phase, done, total):
        if phase == "DATA" and done >= total // 2:
            raise Cut()

    try:
        sblink.send_image(link, v4a, cutter)
    except Cut:
        pass
    link.t.kill()
    link = power_on()
    expect("power cut mid-download: boots old B v2",
           link.wait_line(r"^BOOT slot=B v=2 why=NORMAL", 5, start=0) is not None)
    link.wait_line(r"^CONFIRM", 5, start=0)
    mark = link.mark()
    v = sblink.send_image(link, v4a)
    expect("retry after power cut: v4 accepted", v == 4)
    expect("v4 trial boot + confirm",
           link.wait_line(r"^BOOT slot=A v=4 why=TRIAL try=1", 5, start=mark) is not None
           and link.wait_line(r"^CONFIRM ok slot=A v=4", 5, start=mark) is not None)
    link.close()

    r = subprocess.run([py, ROOT / "tools/flash_tool.py", "-q", "--sim-exe", exe, "--sim-flash", flash,
                        "--sim-pubkey", pub, "info"], capture_output=True, text=True)
    expect("flash_tool.py info: running A v4, floor 4", "running=A v4" in r.stdout and "floor=4" in r.stdout,
           r.stdout + r.stderr)

    print(f"\ne2e: {'ALL PASS' if failures == 0 else f'{failures} FAILED'}")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
