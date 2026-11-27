# SPDX-License-Identifier: GPL-2.0-or-later
"""Identify a TMTNG60 GD32, or inspect and install its embedded DapBoot image."""

import argparse
import secrets
import struct
import time

VID, PID = 0x0727, 0x0727
USAGE_PAGE, USAGE = 0xFF60, 0x61
REPORT_ID, VERSION = 0x10, 1
STATUS, INSTALL = 1, 2
MAGIC = b"TBL1"
REPORT_SIZE = 32
SAIKOU_QMK_PRODUCT = "tmtng60_moon_gd32"
SAIKOU_PRODUCT = "Saikou Restore"
LEGACY_PRODUCT = "Tmtng Rewritten"
IDENTITY_ID, TMTNG60_MODEL = 0x11, 0x60
STATUS_NAMES = {
    0: "ready",
    1: "already installed",
    2: "embedded image failed validation",
    3: "unexpected Flash or SRAM density",
    4: "Flash is protected or option bytes are invalid",
    5: "Flash erase, write or verification failed",
    6: "installed and verified",
    7: "embedded image changed since confirmation",
    8: "factory UID does not match the selected board",
}



def exchange(handle, data, header, timeout_ms):
    written = handle.write(bytes(1) + data.ljust(REPORT_SIZE, bytes(1)))  # Unnumbered HID report.
    if written not in (REPORT_SIZE, REPORT_SIZE + 1):
        raise RuntimeError(f"Short HID write ({written} bytes)")

    deadline = time.monotonic() + timeout_ms / 1000
    while (remaining := deadline - time.monotonic()) > 0:
        wire = bytes(handle.read(REPORT_SIZE + 1, max(1, int(remaining * 1000))))
        if len(wire) == REPORT_SIZE + 1 and wire[0] == 0:
            wire = wire[1:]
        if len(wire) == REPORT_SIZE and wire.startswith(header):
            return wire
    raise RuntimeError("No matching HID reply")


def request(handle, command, crc=0, uid=b"", timeout_ms=3000):
    token = secrets.randbelow(256)
    header = bytes((REPORT_ID, VERSION, command, token)) + MAGIC
    data = header + bytes(4) + struct.pack("<I", crc) + bytes(4) + uid
    wire = exchange(handle, data, header, timeout_ms)
    wanted, current = struct.unpack_from("<II", wire, 12)
    return wire[8], wanted, current, struct.unpack_from("<III", wire, 20)


def identify(handle):
    command = bytes((IDENTITY_ID, VERSION, secrets.randbelow(256)))
    reply = exchange(handle, command, command + bytes((TMTNG60_MODEL,)), 1000)
    uid = reply[4:16]
    if uid in (bytes(12), bytes((255,)) * 12):
        raise RuntimeError("Invalid factory UID")
    return uid


def parse_uid(value):
    normalized = value.strip().upper().removeprefix("SAIKOU")
    if len(normalized) != 24 or any(ch not in "0123456789ABCDEF" for ch in normalized):
        raise argparse.ArgumentTypeError("Expected a 24-digit hexadecimal UID, optionally prefixed with SAIKOU")
    uid = bytes.fromhex(normalized)
    if uid in (bytes(12), bytes((255,)) * 12):
        raise argparse.ArgumentTypeError("Invalid factory UID")
    return uid


def open_device(hid, path):
    if hasattr(hid, "Device"):  # MSYS2's ctypes HIDAPI binding.
        return hid.Device(path=path)
    handle = hid.device()  # PyPI's hidapi binding.
    handle.open_path(path)
    return handle


def report_settings(checksums):
    legacy, calibration, native = checksums
    print(f"CRC32: legacy settings {legacy:08x}, Hall calibration {calibration:08x}, native settings {native:08x}", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--list", action="store_true", help="list matching keyboard interfaces")
    parser.add_argument("--device", type=int, metavar="N", help="select the device number from --list")
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--identify", action="store_true", help="read the factory UID from normal or service QMK")
    action.add_argument("--install", action="store_true", help="confirm and install the embedded image")
    parser.add_argument("--expect-uid", type=parse_uid, help="expected factory UID of the TMTNG60 board")
    args = parser.parse_args()
    try:
        import hid
    except (ImportError, OSError) as exc:
        parser.exit(1, f"HIDAPI unavailable ({exc}); install the Python hidapi package\n")

    try:
        devices = [d for d in hid.enumerate(VID, PID)
                   if d["usage_page"] == USAGE_PAGE and d["usage"] == USAGE]
        if args.list or args.device is None and len(devices) != 1:
            for index, device in enumerate(devices, 1):
                print(f"{index}: {device['product_string']} ({device['serial_number']}) {device['path']!r}")
            if not devices:
                raise RuntimeError("No supported TMTNG Raw HID interface found")
            if args.list:
                return
            raise RuntimeError("Multiple keyboards found; select one with --device")
        number = 1 if args.device is None else args.device
        if not 1 <= number <= len(devices):
            raise RuntimeError("Device number is out of range")

        device = devices[number - 1]
        is_saikou = device["product_string"] == SAIKOU_QMK_PRODUCT
        product = SAIKOU_PRODUCT if is_saikou else LEGACY_PRODUCT
        if not is_saikou and (args.identify or args.expect_uid is not None):
            raise RuntimeError("This operation requires a TMTNG60 GD32 with factory UID support")
        if is_saikou and args.install and args.expect_uid is None:
            raise RuntimeError("Specify --expect-uid using the serial number of the intended DapBoot")
        print(f"{device['product_string']} ({device['serial_number']})", flush=True)
        handle = open_device(hid, device["path"])
        try:
            if is_saikou:
                uid = identify(handle)
                print(f"Factory UID: {uid.hex().upper()}", flush=True)
                if args.expect_uid is not None and args.expect_uid != uid:
                    raise RuntimeError("Factory UID does not match the expected board")
                if args.identify:
                    return
            status, wanted, current, settings_before = request(handle, STATUS)
            print(f"{STATUS_NAMES.get(status, status)}. Current CRC32 {current:08x}, image {wanted:08x}", flush=True)
            if is_saikou and status in (0, 1):
                report_settings(settings_before)
            if status == 1:
                return
            if status != 0:
                raise RuntimeError("Preflight refused installation")
            if not args.install:
                return
            answer = input(f"Type {product} to replace DapBoot at 0x08000000: ")
            if answer != product:
                raise RuntimeError("Installation cancelled")
            status, wanted, current, settings_after = request(handle, INSTALL, wanted, uid=args.expect_uid or b"", timeout_ms=15000)
            print(f"{STATUS_NAMES.get(status, status)}. Read-back CRC32 {current:08x}", flush=True)
            if status not in (1, 6) or current != wanted:
                raise RuntimeError("Installation did not verify")
            if is_saikou:
                report_settings(settings_after)
                if settings_before != settings_after:
                    raise RuntimeError("A settings or calibration checksum changed during the installation")
                print("Settings and calibration checksums unchanged")
        finally:
            handle.close()
    except (OSError, TypeError, RuntimeError, EOFError) as exc:
        parser.exit(1, f"{exc}\n")


if __name__ == "__main__":
    main()
