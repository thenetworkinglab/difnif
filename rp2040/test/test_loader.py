#!/usr/bin/env python3
"""
Tests for the USB chip's firmware that need no hardware (make test):

  * loading an image into a model of the flash: in order, shuffled with
    repeats and other files' sectors mixed in, twice over, interrupted and
    then repeated, and each way it can fail
  * the drive's made-up filesystem, checked by reading it here and with
    fsck_msdos (macOS) or fsck.fat (Linux) if there is one; neither mounts it

Copyright (c) 2026 thenetworkinglab
SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later
"""

import os
import random
import shutil
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.join(HERE, "..", "build")
EXE = os.path.join(BUILD, "test_loader")
sys.path.insert(0, os.path.join(HERE, "..", "..", "tools"))
import bin2uf2  # noqa: E402

CASES = ("inorder shuffled twice interrupted noanswer protected stuckbusy "
         "badbit unpowered nostart wrongfile").split()
failed = []


def check(ok, what):
    print("%s: %s" % ("ok  " if ok else "FAIL", what))
    if not ok:
        failed.append(what)


def path(name):
    return os.path.join(BUILD, name)


def loads():
    rnd = random.Random(1)
    for size in (135260, 1024 * 1024):          # today's images, and a full flash
        image = b"\x7e\xaa\x99\x7e" + rnd.randbytes(size - 4)
        open(path("t.bin"), "wb").write(image)
        open(path("t.uf2"), "wb").write(bin2uf2.convert(image))
        for case in CASES:
            r = subprocess.run([EXE, "load", path("t.uf2"), path("t.bin"), case],
                               capture_output=True, text=True)
            print((r.stdout + r.stderr).rstrip())
            check(r.returncode == 0, "%d KB, %s" % (size // 1024, case))
    for what, data in (("not an iCE40 image", b"UF2\n" * 100),
                       ("too big", b"\x7e\xaa\x99\x7e" + bytes(1024 * 1024))):
        try:
            bin2uf2.convert(data)
            check(False, "bin2uf2 refuses: " + what)
        except ValueError:
            check(True, "bin2uf2 refuses: " + what)


def drive():
    img = path("drive.img")
    subprocess.run([EXE, "drive", img], check=True)
    d = open(img, "rb").read()
    bps, spc, rsv, nfat, nroot, total = struct.unpack_from("<HBHBHH", d, 11)
    fatlen, = struct.unpack_from("<H", d, 22)
    root = (rsv + nfat * fatlen) * bps
    data = root + nroot * 32
    clusters = (total * bps - data) // (spc * bps)
    check(total * bps == len(d), "drive size")
    check(4085 <= clusters < 65525, "FAT16 has %d clusters" % clusters)
    check((clusters + 2) * 2 <= fatlen * bps, "the FAT is long enough")
    fats = [d[(rsv + i * fatlen) * bps:][:fatlen * bps] for i in range(nfat)]
    check(fats[0] == fats[1], "both FATs the same")
    e = d[root + 32:root + 64]
    first, size = struct.unpack_from("<HI", e, 26)
    text = d[data + (first - 2) * spc * bps:][:size]
    check(e[:11] == b"INFO    TXT" and text == b"No image loaded since power-on.", "INFO.TXT reads back")
    for tool in (["fsck_msdos", "-n"], ["fsck.fat", "-n"]):
        exe = shutil.which(tool[0]) or shutil.which(tool[0], path="/sbin:/usr/sbin")
        if exe:
            r = subprocess.run([exe] + tool[1:] + [img], capture_output=True, text=True)
            if r.returncode:
                print(r.stdout + r.stderr)
            check(r.returncode == 0, tool[0])


loads()
drive()
print("%d failed" % len(failed) if failed else "all passed")
sys.exit(bool(failed))
