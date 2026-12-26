"""sblink.py - host side of the UART update protocol (see core/proto.h).

The device's USART2 carries both human-readable log lines and binary frames.
Link separates them: bytes outside a frame are collected into text lines,
a 0xA5 byte starts a frame, which is checked with CRC-16 before use.

Transports:
  SerialTransport  real board (ST-LINK virtual COM port, pyserial)
  SimTransport     sim/build/sim_device as a child process (stdin/stdout)
"""
import os
import queue
import re
import struct
import subprocess
import threading
import time

import sbimage

SOF = 0xA5
T_START, T_DATA, T_END, T_INFO, T_RESET = 0x01, 0x02, 0x03, 0x04, 0x05
T_ACK, T_NACK = 0x80, 0x81
CHUNK = 256
MAX_PAYLOAD = 4 + CHUNK
SLOT_NAMES = {0: "A", 1: "B", 0xFF: "-"}


def crc16(data, crc=0xFFFF):
    """CRC-16/CCITT-FALSE, same as crc16_ccitt() in core/proto.c."""
    for b in data:
        crc ^= b << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def encode(ftype, seq, payload=b""):
    body = struct.pack("<BHH", ftype, seq & 0xFFFF, len(payload)) + payload
    return bytes([SOF]) + body + struct.pack("<H", crc16(body))


class UpdateError(Exception):
    pass


# --------------------------------------------------------------------------- transports

class SerialTransport:
    def __init__(self, port, baud=115200):
        import serial  # pyserial
        self.s = serial.Serial(port, baud, timeout=0.02)
        self.s.reset_input_buffer()

    def read(self):
        return self.s.read(4096)

    def write(self, data):
        self.s.write(data)

    def close(self):
        self.s.close()


class SimTransport:
    """sim_device child process. kill() is a power cut; a new instance is a
    power-on (the flash file persists in between)."""

    def __init__(self, exe, flash, pubkey=None, extra=()):
        args = [str(exe), "--flash", str(flash)]
        if pubkey:
            args += ["--pubkey", str(pubkey)]
        args += [str(a) for a in extra]
        self.p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, bufsize=0)
        self.q = queue.Queue()
        self.t = threading.Thread(target=self._reader, daemon=True)
        self.t.start()

    def _reader(self):
        fd = self.p.stdout.fileno()
        while True:
            try:
                data = os.read(fd, 4096)
            except OSError:
                data = b""
            if not data:
                self.q.put(None)
                return
            self.q.put(data)

    def read(self):
        out = bytearray()
        try:
            item = self.q.get(timeout=0.02)
            while item is not None:
                out += item
                item = self.q.get_nowait()
        except queue.Empty:
            pass
        return bytes(out)

    def write(self, data):
        try:
            self.p.stdin.write(data)
            self.p.stdin.flush()
        except (BrokenPipeError, OSError):
            pass

    def kill(self):
        self.p.kill()
        self.p.wait()

    def alive(self):
        return self.p.poll() is None

    def close(self):
        try:
            self.p.stdin.close()
        except OSError:
            pass
        try:
            self.p.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.kill()


# --------------------------------------------------------------------------- link

class Link:
    def __init__(self, transport, echo=None):
        self.t = transport
        self.echo = echo            # callable(line) for live log output, or None
        self.lines = []             # (host_time, text)
        self.frames = []            # (type, seq, payload)
        self.seq = 0
        self.aborted = False        # set from another thread to stop request() now
        self._text = bytearray()
        self._fb = None             # bytes of the frame being received

    def resync(self):
        """Forget a half-received line/frame (after a power cut)."""
        self._text.clear()
        self._fb = None
        self.frames.clear()
        self.aborted = False

    # -- receive side -------------------------------------------------------
    def _feed(self, data):
        for b in data:
            if self._fb is None:
                if b == SOF:
                    self._fb = bytearray()
                elif b == 0x0A:
                    line = self._text.decode("ascii", "replace").rstrip("\r")
                    self._text.clear()
                    self.lines.append((time.monotonic(), line))
                    if self.echo:
                        self.echo(line)
                else:
                    self._text.append(b)
                continue
            self._fb.append(b)
            if len(self._fb) == 5:
                (length,) = struct.unpack_from("<H", self._fb, 3)
                if length > MAX_PAYLOAD:
                    self._fb = None                       # not a real frame
                    continue
            if len(self._fb) >= 5:
                (length,) = struct.unpack_from("<H", self._fb, 3)
                if len(self._fb) == 5 + length + 2:
                    body, (crc,) = bytes(self._fb[:-2]), struct.unpack_from("<H", self._fb, len(self._fb) - 2)
                    if crc16(body) == crc:
                        ftype, seq, _ = struct.unpack_from("<BHH", body)
                        self.frames.append((ftype, seq, body[5:]))
                    self._fb = None

    def pump(self, seconds=0.0):
        end = time.monotonic() + seconds
        while True:
            self._feed(self.t.read())
            if time.monotonic() >= end:
                return

    def mark(self):
        return len(self.lines)

    def wait_line(self, pattern, timeout, start=None):
        """Wait for a log line matching regex 'pattern' (searching from line
        index 'start', default: lines received from now on)."""
        rx = re.compile(pattern)
        idx = len(self.lines) if start is None else start
        end = time.monotonic() + timeout
        while True:
            while idx < len(self.lines):
                m = rx.search(self.lines[idx][1])
                idx += 1
                if m:
                    return m
            if time.monotonic() >= end:
                return None
            self._feed(self.t.read())

    # -- request / reply -----------------------------------------------------
    def request(self, ftype, payload=b"", timeout=2.0, retries=3):
        seq = self.seq = (self.seq + 1) & 0xFFFF
        frame = encode(ftype, seq, payload)
        for _attempt in range(retries + 1):
            self.frames = [f for f in self.frames if f[1] != seq]
            self.t.write(frame)
            end = time.monotonic() + timeout
            while time.monotonic() < end:
                if self.aborted:
                    raise UpdateError("aborted (power cut)")
                self._feed(self.t.read())
                for f in self.frames:
                    if f[1] == seq and f[0] in (T_ACK, T_NACK):
                        self.frames.remove(f)
                        return f[0], f[2]
        raise TimeoutError(f"no reply to frame type 0x{ftype:02X} seq {seq}")

    def info(self, timeout=2.0):
        t, p = self.request(T_INFO, timeout=timeout)
        if t != T_ACK or len(p) < 20:
            raise UpdateError("bad INFO reply")
        return {
            "proto": p[0], "running_slot": p[1], "target_slot": p[2], "active_slot": p[3],
            "pending_slot": p[4], "trial_count": p[5], "policy": p[6], "target_err": p[7],
            "active_version": struct.unpack_from("<I", p, 8)[0],
            "min_version": struct.unpack_from("<I", p, 12)[0],
            "running_version": struct.unpack_from("<I", p, 16)[0],
        }

    def reset(self):
        return self.request(T_RESET, retries=0)

    def close(self):
        self.t.close()


def format_info(i):
    return (f"running={SLOT_NAMES.get(i['running_slot'], '?')} v{i['running_version']}  "
            f"active={SLOT_NAMES.get(i['active_slot'], '?')} v{i['active_version']}  "
            f"floor={i['min_version']}  pending={SLOT_NAMES.get(i['pending_slot'], '?')} "
            f"trials={i['trial_count']}  next-update-slot={SLOT_NAMES.get(i['target_slot'], '?')}"
            + (f" (refused: {sbimage.err_name(i['target_err'])})" if i["target_slot"] == 0xFF else ""))


def pick_image(images, target_slot):
    """images: list of image bytes; returns the one linked for target_slot."""
    want = SLOT_NAMES[target_slot]
    for img in images:
        if sbimage.parse_header(img)["slot"] == want:
            return img
    raise UpdateError(f"device wants an image for slot {want}, none given")


def send_image(link, img, progress=None, start_timeout=10.0, end_timeout=10.0):
    """Send one image (header + body). Returns the fw_version the device
    accepted. The device resets right after acknowledging END."""
    h = sbimage.parse_header(img)
    body = img[sbimage.HEADER_AREA:sbimage.HEADER_AREA + h["body_size"]]
    say = progress or (lambda phase, done, total: None)

    say("START", 0, len(body))         # device: checks + erases the slot (seconds on HW)
    t, p = link.request(T_START, img[:sbimage.FIELDS_LEN], timeout=start_timeout, retries=1)
    if t == T_NACK:
        raise UpdateError(f"START refused: {sbimage.err_name(p[0])}")

    off = 0
    while off < len(body):
        chunk = body[off:off + CHUNK]
        t, p = link.request(T_DATA, struct.pack("<I", off) + chunk, timeout=2.0, retries=5)
        if t == T_ACK:
            off = struct.unpack_from("<I", p, 0)[0]
            say("DATA", off, len(body))
            continue
        code = p[0]
        expected = struct.unpack_from("<I", p, 1)[0] if len(p) >= 5 else None
        if sbimage.err_name(code) == "STATE" and expected is not None and expected <= off:
            off = expected                # resync after a lost ACK
            continue
        raise UpdateError(f"DATA at {off} refused: {sbimage.err_name(code)}")

    say("END", len(body), len(body))   # device: verifies flash, writes metadata
    t, p = link.request(T_END, timeout=end_timeout, retries=0)
    if t == T_NACK:
        raise UpdateError(f"END refused: {sbimage.err_name(p[0])}")
    return struct.unpack_from("<I", p, 0)[0]
