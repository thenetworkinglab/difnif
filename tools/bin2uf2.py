#!/usr/bin/env python3
"""
Turn an FPGA image into a UF2 file for the DifNif USB drive.

  tools/bin2uf2.py verilog/build/p3/difnif.binm difnif.uf2

Copy the UF2 file onto the DIFNIF drive and the board's USB chip
(rp2040/) writes it to the FPGA's configuration flash. UF2 carries each
piece's address, so it doesn't matter in what order the computer writes it.

Copyright (c) 2026 thenetworkinglab
SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later
"""

import struct
import sys

FAMILY = 0xD1F41CE4         # as in rp2040/loader.h
FLASH_SIZE = 1024 * 1024
PAGE = 256


def convert(image):
    if image[:4] != b"\x7e\xaa\x99\x7e":
        raise ValueError("this isn't an iCE40 image (it doesn't start with 7E AA 99 7E)")
    if len(image) > FLASH_SIZE:
        raise ValueError("the image is bigger than the flash (1 MB)")
    image += b"\xff" * (-len(image) % PAGE)
    n = len(image) // PAGE
    out = bytearray()
    for i in range(n):
        head = struct.pack("<8I", 0x0A324655, 0x9E5D5157, 0x2000, i * PAGE, PAGE, i, n, FAMILY)
        out += head + image[i * PAGE:(i + 1) * PAGE].ljust(476, b"\0") + struct.pack("<I", 0x0AB16F30)
    return bytes(out)


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__.strip())
    with open(sys.argv[1], "rb") as f:
        image = f.read()
    try:
        out = convert(image)
    except ValueError as e:
        sys.exit("%s: %s" % (sys.argv[1], e))
    with open(sys.argv[2], "wb") as f:
        f.write(out)
    print("%s: %d bytes, %d blocks" % (sys.argv[2], len(image), len(out) // 512))


if __name__ == "__main__":
    main()
