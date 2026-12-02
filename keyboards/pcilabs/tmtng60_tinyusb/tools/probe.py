#!/usr/bin/env python3
"""Read identity and the CRC-checked settings snapshot from a TMTNG60 GD32."""

import argparse
import binascii
import secrets
import struct
import sys
from pathlib import Path

import hid

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "pcilabs_common/dapboot/util"))
from dapboot_update import exchange, identify, open_device, parse_uid


def snapshot(handle):
    header = bytes((0x13, 1, secrets.randbelow(256)))
    result = bytearray()
    metadata = None
    for index in range(256):
        prefix = header + bytes((index,))
        reply = exchange(handle, prefix, prefix, 1500)
        size, crc = struct.unpack_from("<HH", reply, 4)
        if metadata is None:
            metadata = size, crc
        if metadata != (size, crc) or size == 0:
            raise RuntimeError("Settings snapshot changed during the transfer")
        result.extend(reply[8:])
        if len(result) >= size:
            result = result[:size]
            if binascii.crc_hqx(result, 0xFFFF) != crc:
                raise RuntimeError("Settings snapshot CRC mismatch")
            return bytes(result)
    raise RuntimeError("Incomplete settings snapshot")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--uid", required=True, type=parse_uid)
    parser.add_argument("--snapshot", type=Path)
    parser.add_argument("--enter-dfu", action="store_true", help="Request a reset into dapboot after reading the snapshot")
    args = parser.parse_args()
    serial = "SAIKOU" + args.uid.hex().upper()
    devices = [d for d in hid.enumerate(0x0727, 0x0727)
               if d["usage_page"] == 0xFF60 and d["usage"] == 0x61
               and d["product_string"] == "tmtng60_moon_gd32" and d["serial_number"] == serial]
    if len(devices) != 1:
        raise SystemExit(f"Expected one RawHID interface for {serial}, found {len(devices)}")

    handle = open_device(hid, devices[0]["path"])
    try:
        if identify(handle) != args.uid:
            raise RuntimeError("Board UID mismatch")
        hello = bytes((0x12, 1, secrets.randbelow(256)))
        reply = exchange(handle, hello, hello, 1500)
        if reply[3] != 2 or reply[16:28] != args.uid or reply[28:30] != b"TM":
            raise RuntimeError("Invalid protocol hello")
        data = snapshot(handle)
        if args.snapshot:
            args.snapshot.write_bytes(data)
        print(f"{serial}, board {reply[3]}, firmware {'.'.join(map(str, reply[5:8]))}, {len(data)} settings bytes")
        if args.enter_dfu:
            handle.write(b"\x00\x04" + bytes(31))
    finally:
        handle.close()


if __name__ == "__main__":
    main()
