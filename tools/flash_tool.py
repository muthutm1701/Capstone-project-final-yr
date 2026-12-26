#!/usr/bin/env python3
"""flash_tool.py - update the board over the ST-LINK virtual COM port
(or the PC-simulated board) using the framed UART protocol.

  python tools/flash_tool.py --port COM5 info
  python tools/flash_tool.py --port COM5 update images/app_v2_A.img images/app_v2_B.img
  python tools/flash_tool.py --port COM5 update --bin-a A.bin --bin-b B.bin --version 7
  python tools/flash_tool.py --port COM5 monitor --seconds 20
  python tools/flash_tool.py --port COM5 reset

Give one image per slot: the device reports which slot is inactive and the
tool sends the image linked for that slot. --bin-a/--bin-b sign on the fly
with keys/private.key.

Simulated board instead of --port:
  --sim-exe sim/build/sim_device --sim-flash build/flash.bin [--sim-pubkey keys/public.key]
"""
import argparse
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import sbimage  # noqa: E402
import sblink   # noqa: E402

ROOT = Path(__file__).resolve().parent.parent


def open_link(a, echo):
    if a.sim_exe:
        t = sblink.SimTransport(a.sim_exe, a.sim_flash, a.sim_pubkey)
    elif a.port:
        t = sblink.SerialTransport(a.port, a.baud)
    else:
        sys.exit("give --port COMx (board) or --sim-exe/--sim-flash (simulator)")
    return sblink.Link(t, echo=echo)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--sim-exe")
    ap.add_argument("--sim-flash")
    ap.add_argument("--sim-pubkey")
    ap.add_argument("-q", "--quiet", action="store_true", help="do not echo device log lines")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("info")
    sub.add_parser("reset")
    m = sub.add_parser("monitor")
    m.add_argument("--seconds", type=float, default=10)
    u = sub.add_parser("update")
    u.add_argument("images", nargs="*", help="signed .img files (one per slot)")
    u.add_argument("--bin-a")
    u.add_argument("--bin-b")
    u.add_argument("--version", type=int)
    u.add_argument("--key", default=str(ROOT / "keys" / "private.key"))
    u.add_argument("--wait-confirm", type=float, default=15.0,
                   help="seconds to wait for the new image to boot and confirm (0 = do not wait)")
    a = ap.parse_args()

    echo = None if a.quiet else (lambda line: print(f"  dev| {line}"))
    link = open_link(a, echo)
    link.pump(0.3)       # collect the boot banner, if any
    try:
        if a.cmd == "monitor":
            link.pump(a.seconds)
        elif a.cmd == "reset":
            link.reset()
            link.pump(1.0)
        elif a.cmd == "info":
            print(sblink.format_info(link.info()))
        elif a.cmd == "update":
            images = [Path(p).read_bytes() for p in a.images]
            if a.bin_a or a.bin_b:
                if a.version is None:
                    sys.exit("--version is required with --bin-a/--bin-b")
                sk = sbimage.load_private_key(a.key)
                for slot, path in (("A", a.bin_a), ("B", a.bin_b)):
                    if path:
                        images.append(sbimage.build_image(Path(path).read_bytes(), a.version, slot, sk))
            if not images:
                sys.exit("nothing to send")
            info = link.info()
            print(sblink.format_info(info))
            if info["target_slot"] == 0xFF:
                sys.exit(f"device refuses updates right now: {sbimage.err_name(info['target_err'])}")
            img = sblink.pick_image(images, info["target_slot"])
            h = sbimage.parse_header(img)
            last = [-1]

            def progress(phase, done, total):
                pct = 100 * done // max(total, 1)
                if phase != "DATA" or pct // 10 != last[0]:
                    last[0] = pct // 10
                    print(f"  {phase:5s} {done:7d}/{total} bytes ({pct}%)")

            mark = link.mark()
            v = sblink.send_image(link, img, progress)
            print(f"device accepted v{v} into slot {h['slot']}, it is resetting")
            if a.wait_confirm > 0:
                if link.wait_line(r"^CONFIRM ok", a.wait_confirm, start=mark):
                    print("new firmware booted and confirmed itself")
                else:
                    boot = [ln for _, ln in link.lines[mark:] if ln.startswith(("BOOT", "REJECT", "ROLLBACK"))]
                    print("no CONFIRM seen; last boot lines:", *boot[-3:], sep="\n  ")
    except (sblink.UpdateError, TimeoutError) as e:
        print(f"ERROR: {e}")
        sys.exit(1)
    finally:
        link.close()


if __name__ == "__main__":
    main()
