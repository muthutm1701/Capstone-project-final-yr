#!/usr/bin/env python3
"""interop_test.py - prove that Python signing (tools/sign.py, cryptography)
and C verification (core/verify.c, Monocypher) agree, in both directions.

Run via:  make -C sim interop
"""
import argparse
import os
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TOOLS = ROOT / "tools"
sys.path.insert(0, str(TOOLS))
import sbimage  # noqa: E402

failures = 0


def run(args):
    return subprocess.run([str(a) for a in args], capture_output=True, text=True)


def expect(name, cond, detail=""):
    global failures
    print(f"[{'PASS' if cond else 'FAIL'}] {name}" + (f"  ({detail})" if detail and not cond else ""))
    if not cond:
        failures += 1


def fake_body(slot, size=20000):
    load = sbimage.SLOT_BASE[slot] + sbimage.HEADER_AREA
    body = bytearray(os.urandom(size))
    struct.pack_into("<II", body, 0, 0x20020000, load + 0x101)   # SP, reset vector
    return bytes(body)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim-tool", required=True)
    ap.add_argument("--work", required=True)
    a = ap.parse_args()
    work = Path(a.work)
    work.mkdir(parents=True, exist_ok=True)
    tool = Path(a.sim_tool).resolve()
    py = sys.executable

    # 1. throw-away key pairs (never the real project key)
    for name in ("k1", "k2"):
        r = run([py, TOOLS / "keygen.py", "--out-dir", work / name, "--header", work / f"{name}.h", "--force"])
        expect(f"keygen.py ({name})", r.returncode == 0, r.stderr)
    pub1, priv1, pub2 = work / "k1/public.key", work / "k1/private.key", work / "k2/public.key"

    # 2. Python signs -> C verifies
    for slot in ("A", "B"):
        binf = work / f"app_{slot}.bin"
        binf.write_bytes(fake_body(slot))
        img = work / f"app_{slot}.img"
        r = run([py, TOOLS / "sign.py", "--bin", binf, "--version", "5", "--slot", slot,
                 "--out", img, "--key", priv1])
        expect(f"sign.py slot {slot}", r.returncode == 0, r.stderr)
        r = run([tool, "verify", img, pub1])
        expect(f"C verifies Python-signed image (slot {slot})", r.stdout.startswith("PASS"), r.stdout)

    good = (work / "app_A.img").read_bytes()
    cases = {
        "tampered body": (lambda b: b[:0x300] + bytes([b[0x300] ^ 1]) + b[0x301:], "HASH"),
        "tampered version": (lambda b: b[:8] + struct.pack("<I", 6) + b[12:], "SIGNATURE"),
        "tampered signature": (lambda b: b[:0x70] + bytes([b[0x70] ^ 1]) + b[0x71:], "SIGNATURE"),
    }
    for name, (mutate, reason) in cases.items():
        bad = work / "bad.img"
        bad.write_bytes(mutate(good))
        r = run([tool, "verify", bad, pub1])
        expect(f"C rejects {name} ({reason})", r.stdout.strip() == f"FAIL {reason}", r.stdout)
        ok, why = sbimage.verify_image(mutate(good), sbimage.load_public_key(pub1))
        expect(f"Python rejects {name} ({reason})", not ok and why == reason, why)
    r = run([tool, "verify", work / "app_A.img", pub2])
    expect("C rejects image checked against another key", r.stdout.strip() == "FAIL SIGNATURE", r.stdout)

    # 3. sign.py refuses a binary linked for the other slot
    r = run([py, TOOLS / "sign.py", "--bin", work / "app_A.bin", "--version", "5", "--slot", "B",
             "--out", work / "wrong.img", "--key", priv1])
    expect("sign.py refuses slot-A binary for slot B", r.returncode != 0)

    # 4. C signs (Monocypher) -> Python verifies
    cimg, cpub = work / "c_made.img", work / "c_test_pub.key"
    r1 = run([tool, "make", cimg, "9", "B", "12345"])
    r2 = run([tool, "testkey", cpub])
    ok, why = sbimage.verify_image(cimg.read_bytes(), sbimage.load_public_key(cpub))
    expect("Python verifies C-signed image", r1.returncode == 0 and r2.returncode == 0 and ok, why)
    r = run([py, TOOLS / "verify_image.py", cimg, "--pub", cpub])
    expect("verify_image.py CLI says VALID", r.returncode == 0 and "VALID" in r.stdout, r.stdout + r.stderr)

    print(f"\ninterop: {'ALL PASS' if failures == 0 else f'{failures} FAILED'}")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
