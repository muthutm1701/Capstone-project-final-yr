#!/usr/bin/env python3
"""verify_image.py - check a signed image with the public key (same checks as
the bootloader, in Python). Exit code 0 = valid.

  python tools/verify_image.py app_v2_B.img [--pub keys/public.key]
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sbimage  # noqa: E402

ROOT = Path(__file__).resolve().parent.parent


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("image")
    ap.add_argument("--pub", default=str(ROOT / "keys" / "public.key"))
    a = ap.parse_args()

    img = Path(a.image).read_bytes()
    h = sbimage.parse_header(img)
    ok, reason = sbimage.verify_image(img, sbimage.load_public_key(a.pub))
    print(f"magic=0x{h['magic']:08X} fw_version={h['fw_version']} slot={h['slot']} "
          f"load_addr=0x{h['load_addr']:08X} body_size={h['body_size']}")
    print("VALID" if ok else f"INVALID ({reason})")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
