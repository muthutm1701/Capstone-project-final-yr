#!/usr/bin/env python3
"""sign.py - wrap an application binary into a signed image (handoff 1.3).

  python tools/sign.py --bin app_slotB.bin --version 2 --slot B --out app_v2_B.img

The output is the 512-byte header followed by the binary. Flash it at the
slot base (A: 0x08020000, B: 0x08040000) or send it with flash_tool.py.
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sbimage  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bin", required=True, help="raw application binary (objcopy -O binary)")
    ap.add_argument("--version", required=True, type=int, help="monotonic firmware version")
    ap.add_argument("--slot", required=True, choices=["A", "B"], help="slot the binary was linked for")
    ap.add_argument("--out", required=True, help="output image file")
    ap.add_argument("--key", default=str(ROOT / "keys" / "private.key"), help="raw 32-byte private key")
    ap.add_argument("--no-check", action="store_true", help="skip the vector-table / slot sanity check")
    a = ap.parse_args()

    body = Path(a.bin).read_bytes()
    load_addr = sbimage.SLOT_BASE[a.slot] + sbimage.HEADER_AREA
    if not a.no_check:
        problem = sbimage.check_vector_table(body, load_addr)
        if problem:
            sys.exit(f"refusing to sign: {problem}")

    img = sbimage.build_image(body, a.version, a.slot, sbimage.load_private_key(a.key))
    Path(a.out).write_bytes(img)
    print(f"{a.out}: slot {a.slot}, v{a.version}, load_addr 0x{load_addr:08X}, "
          f"body {len(body)} B, image {len(img)} B")


if __name__ == "__main__":
    main()
