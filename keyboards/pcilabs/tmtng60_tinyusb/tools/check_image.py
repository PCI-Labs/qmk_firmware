#!/usr/bin/env python3
"""Verify the GD32 TinyUSB image against the deployed QMK USB descriptors."""

import argparse
import json
from pathlib import Path
import struct
import subprocess


APP_BASE = 0x08002000
APP_END = 0x0801F000
RAM_BASE = 0x20000000
RAM_END = 0x2000C000
DESCRIPTORS = (
    "DeviceDescriptor", "ConfigurationDescriptor",
    "SharedReport", "RawReport", "ConsoleReport",
    "ManufacturerString", "ProductString",
    "xinput_os_string", "xinput_compatible_id", "xinput_properties_descriptor",
)


def require(condition, message):
    if not condition:
        raise SystemExit(message)


def image(elf, nm):
    binary = elf.with_suffix(".bin").read_bytes()
    symbols = {}
    output = subprocess.check_output([nm, "-S", str(elf)], text=True)
    for line in output.splitlines():
        fields = line.split()
        if len(fields) == 4:
            address, length, _, symbol = fields
            symbols[symbol.split(".lto_priv.")[0]] = (int(address, 16), int(length, 16))
    return binary, symbols


def descriptor(binary, symbols, name):
    require(name in symbols, f"Missing descriptor symbol {name}")
    address, length = symbols[name]
    offset = address - APP_BASE
    require(0 <= offset < offset + length <= len(binary), f"Invalid descriptor bounds for {name}")
    return binary[offset:offset + length]


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("candidate", type=Path, help="TinyUSB ELF with its BIN beside it")
    parser.add_argument("--baseline", type=Path, help="compare against a specific QMK ELF and BIN")
    parser.add_argument("--nm", default="arm-none-eabi-nm")
    parser.add_argument("--baremetal", action="store_true", help="also check that the RTOS is absent")
    args = parser.parse_args()
    candidate, new_symbols = image(args.candidate, args.nm)

    require(0 < len(candidate) <= APP_END - APP_BASE, "Image exceeds the dapboot application section")
    stack, reset = struct.unpack_from("<II", candidate)
    require(RAM_BASE < stack <= RAM_END and stack % 8 == 0, "Invalid initial stack pointer")
    require(reset & 1 and APP_BASE <= reset - 1 < APP_BASE + len(candidate), "Invalid reset vector")
    for irq, symbol in ((19, "Vector8C"), (20, "Vector90")):
        entry, = struct.unpack_from("<I", candidate, (16 + irq) * 4)
        require(symbol in new_symbols and entry == new_symbols[symbol][0] | 1, f"Invalid USB IRQ vector {irq}")
    require("usb_lld_start" not in new_symbols, "ChibiOS USB driver is still linked")
    if args.baremetal:
        require(not any(name.startswith(("chSysInit", "chThd", "chSch", "__port_switch"))
                        for name in new_symbols), "ChibiOS RTOS is still linked")
        tick, = struct.unpack_from("<I", candidate, 15 * 4)
        require("SysTick_Handler" in new_symbols and tick == new_symbols["SysTick_Handler"][0] | 1,
                "Invalid bare-metal timebase vector")

    if args.baseline:
        baseline, old_symbols = image(args.baseline, args.nm)
        expected = {name: descriptor(baseline, old_symbols, name) for name in DESCRIPTORS}
    else:
        reference = Path(__file__).resolve().parents[1] / "usb/reference_descriptors.json"
        expected = {name: bytes.fromhex(value) for name, value in json.loads(reference.read_text()).items()}
    for name in DESCRIPTORS:
        require(expected[name] == descriptor(candidate, new_symbols, name), f"Descriptor changed: {name}")
    require(candidate.count(b"TMTNGFW1") == 1, "Missing or duplicate configurator metadata")
    print(f"{len(candidate)} bytes. dapboot vectors, USB IRQs, and all {len(DESCRIPTORS)} descriptors verified.")


if __name__ == "__main__":
    main()
