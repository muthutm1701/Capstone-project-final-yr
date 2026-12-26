"""sbimage.py - the signed image format (handoff Section 7.1), shared by
sign.py, verify_image.py, flash_tool.py and powercut_hw.py.

Layout (little-endian):
  0x000 magic u32 = 0x4D494253 ("SBIM")    0x010 body_size u32
  0x004 header_version u32 = 1              0x014 flags u32 = 0
  0x008 fw_version u32                      0x018 reserved[8] = 0
  0x00C load_addr u32 = slot_base + 0x200   0x020 body_sha512[64]
  0x060 signature[64] = Ed25519(sk, header[0x000:0x060])
  0x0A0 .. 0x1FF  0xFF padding
  0x200 ..        application body
"""
import hashlib
import struct

from cryptography.exceptions import InvalidSignature
from cryptography.hazmat.primitives import serialization
from cryptography.hazmat.primitives.asymmetric.ed25519 import (
    Ed25519PrivateKey,
    Ed25519PublicKey,
)

MAGIC = 0x4D494253
HEADER_VERSION = 1
HEADER_AREA = 0x200
SIGNED_LEN = 0x60
FIELDS_LEN = 0xA0
SLOT_SIZE = 0x20000
MAX_BODY = SLOT_SIZE - HEADER_AREA  # 0x1FE00 = 130,560 bytes
SLOT_BASE = {"A": 0x08020000, "B": 0x08040000}
SRAM_START, SRAM_END = 0x20000000, 0x20020000  # STM32F446RE: 128 KB SRAM

# Must match sb_err_t in core/sb_common.h (sent as the NACK reason code).
SB_ERR_NAMES = [
    "OK", "ARG", "FLASH", "NO_META", "MAGIC", "HDR_VERSION", "LOAD_ADDR",
    "SIZE", "SIGNATURE", "HASH", "ROLLBACK", "STATE", "BUSY",
]


def err_name(code):
    return SB_ERR_NAMES[code] if 0 <= code < len(SB_ERR_NAMES) else f"ERR{code}"


def load_private_key(path):
    raw = open(path, "rb").read()
    if len(raw) != 32:
        raise ValueError(f"{path}: expected a raw 32-byte Ed25519 private key")
    return Ed25519PrivateKey.from_private_bytes(raw)


def load_public_key(path):
    raw = open(path, "rb").read()
    if len(raw) != 32:
        raise ValueError(f"{path}: expected a raw 32-byte Ed25519 public key")
    return Ed25519PublicKey.from_public_bytes(raw)


def public_bytes(pk):
    return pk.public_bytes(serialization.Encoding.Raw, serialization.PublicFormat.Raw)


def check_vector_table(body, load_addr):
    """Sanity check that the binary was linked for this slot: the first word
    (initial stack pointer) must point into SRAM, the second (reset handler)
    into the body itself. Returns an error string or None."""
    if len(body) < 8:
        return "body shorter than a vector table"
    sp, reset = struct.unpack_from("<II", body, 0)
    if not (SRAM_START < sp <= SRAM_END):
        return f"initial SP 0x{sp:08X} is not inside SRAM"
    if not (load_addr <= (reset & ~1) < load_addr + len(body)):
        return (f"reset vector 0x{reset:08X} is outside this slot's image "
                f"(0x{load_addr:08X}..0x{load_addr + len(body):08X}) - "
                "was the binary linked for the other slot?")
    return None


def build_image(body, version, slot, private_key):
    """Return header (0x200 bytes) + body, signed with private_key."""
    if slot not in SLOT_BASE:
        raise ValueError("slot must be 'A' or 'B'")
    if not 8 <= len(body) <= MAX_BODY:
        raise ValueError(f"body size {len(body)} outside 8..{MAX_BODY}")
    if not 0 <= version <= 0xFFFFFFFF:
        raise ValueError("version must fit in 32 bits")
    load_addr = SLOT_BASE[slot] + HEADER_AREA
    fields = struct.pack("<6I8x", MAGIC, HEADER_VERSION, version, load_addr, len(body), 0)
    signed = fields + hashlib.sha512(body).digest()          # 0x60 bytes
    assert len(signed) == SIGNED_LEN
    sig = private_key.sign(signed)                            # RFC 8032 Ed25519
    header = (signed + sig).ljust(HEADER_AREA, b"\xff")
    return header + body


def parse_header(img):
    if len(img) < FIELDS_LEN:
        raise ValueError("image shorter than a header")
    magic, hver, version, load_addr, body_size, flags = struct.unpack_from("<6I", img, 0)
    slot = next((s for s, b in SLOT_BASE.items() if b + HEADER_AREA == load_addr), None)
    return {
        "magic": magic, "header_version": hver, "fw_version": version,
        "load_addr": load_addr, "body_size": body_size, "flags": flags,
        "slot": slot, "body_sha512": img[0x20:0x60], "signature": img[0x60:0xA0],
    }


def verify_image(img, public_key):
    """Mirror of verify_image() in core/verify.c. Returns (ok, reason)."""
    try:
        h = parse_header(img)
    except ValueError as e:
        return False, str(e)
    if h["magic"] != MAGIC:
        return False, "MAGIC"
    if h["header_version"] != HEADER_VERSION:
        return False, "HDR_VERSION"
    if h["slot"] is None:
        return False, "LOAD_ADDR"
    if not 8 <= h["body_size"] <= MAX_BODY or len(img) < HEADER_AREA + h["body_size"]:
        return False, "SIZE"
    try:
        public_key.verify(h["signature"], img[:SIGNED_LEN])
    except InvalidSignature:
        return False, "SIGNATURE"
    body = img[HEADER_AREA:HEADER_AREA + h["body_size"]]
    if hashlib.sha512(body).digest() != h["body_sha512"]:
        return False, "HASH"
    return True, "OK"
