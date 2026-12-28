#!/usr/bin/env python3
"""
Assembly files for the DifNif 72-pin boards: BOM and placement, and for
Rev P3 the Gerber and drill files too.

  tools/make_assembly.py       Rev P2, into pcb_formfactor/fab/
  tools/make_assembly.py p3    Rev P3, into pcb_p3/fab/

Writes, in that folder:
  <name>-BOM.csv        grouped parts list with manufacturer part numbers
  <name>-positions.csv  placement (centroid) file for the surface-mount parts
  <name>.zip            Rev P3 only: Gerber and drill files

Part numbers come from the schematic: an MPN field, or else the Mouser order
code (the digits before the first dash are Mouser's manufacturer prefix, the
rest is almost the manufacturer part number). Parts with neither get the
generic entry below. Anything that needs a human check says so in "Notes".

Surface-mount parts are for the assembler. Through-hole parts are listed as
"Customer" to fit by hand (or "Not fitted"); the edge-connector fingers (J1),
mounting holes and test points are not parts and are left out.

Rev P3's files are only written if KiCad's design rule check of the board
finds nothing. Fill the ground pours (B in KiCad) and save before running it.

Needs KiCad's kicad-cli.

Copyright (c) 2026 thenetworkinglab
SPDX-License-Identifier: CERN-OHL-S-2.0 OR GPL-2.0-or-later
"""

import csv
import os
import re
import subprocess
import sys
import tempfile
import zipfile
import xml.etree.ElementTree as ET

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
P3 = sys.argv[1:] == ["p3"]
if sys.argv[1:] not in ([], ["p2"], ["p3"]):
    sys.exit("usage: tools/make_assembly.py [p2|p3]")
BOARD_DIR = os.path.join(REPO, "pcb_p3" if P3 else "pcb_formfactor")
FAB = os.path.join(BOARD_DIR, "fab")
PREFIX = "DifNif-RevP3" if P3 else "DifNifFormFactor-RevP2"
KICAD_CLI = os.environ.get("KICAD_CLI", "/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli")

MOUSER_MFR = {
    "187": "Samsung Electro-Mechanics",
    "520": "ECS Inc.",
    "579": "Microchip Technology",
    "595": "Texas Instruments",
    "603": "Yageo",
    "621": "Diodes Incorporated",
    "757": "Toshiba",
    "771": "Nexperia",
    "798": "Hirose",
    "810": "TDK",
    "842": "Lattice Semiconductor",
}

# Where Mouser's code isn't exactly the manufacturer part number
MPN_FIX = {
    "798-DM3AT-SF-PEJM540": ("DM3AT-SF-PEJM5(40)", "Check: Mouser code ends in 40, Hirose's packaging variant"),
    "757-74LCX07FTAE": ("74LCX07FT", "Check: Mouser code adds a packaging suffix (AE)"),
    "579-26VF080A-104I/SN": ("SST26VF080A-104I/SN", ""),
    "520-ECS-2333-100-BNT": ("ECS-2333-100-BN-TR", "Check: 10 MHz 3.3 V oscillator, 3.2 x 2.5 mm; Mouser code drops the -TR punctuation"),
}

# Parts the schematic gives no order code for
GENERIC = {
    "0.1uF": ("Samsung Electro-Mechanics", "CL10B104KB8NNNC",
              "Any 0.1 uF X7R 0603 rated 16 V or more is fine"),
    "LED0": ("", "", "Any 0603 LED (e.g. green); 470 ohm from 3.3 V"),
    "LED1": ("", "", "Any 0603 LED (e.g. green); 470 ohm from 3.3 V"),
}

# The same for Rev P3's new parts, by value and package size
YAGEO = lambda code: ("Yageo", "RC0603FR-07" + code, "")
P3_GENERIC = {
    ("0.1uF", "0603"): GENERIC["0.1uF"],
    ("1uF", "0603"): ("TDK", "CGA3E1X7R1C105K080AC", ""),
    ("4.7uF", "0805"): ("Samsung Electro-Mechanics", "CL21A475KAQNNNE", ""),
    ("15pF", "0603"): ("Samsung Electro-Mechanics", "CL10C150JB8NNNC",
                       "Crystal load: must be C0G/NP0, 5% or better"),
    ("LED0", "0603"): ("Lite-On", "LTST-C190GKT", "Any green 0603 LED is fine"),
    ("LED1", "0603"): ("Lite-On", "LTST-C190GKT", "Any green 0603 LED is fine"),
    ("GRN", "0603"): ("Lite-On", "LTST-C190GKT", "Any green 0603 LED is fine"),
    ("27", "0603"): YAGEO("27RL"),
    ("33", "0603"): YAGEO("33RL"),
    ("220", "0603"): YAGEO("220RL"),
    ("330", "0603"): YAGEO("330RL"),
    ("1K", "0603"): YAGEO("1KL"),
    ("5.1K", "0603"): YAGEO("5K1L"),
    ("10K", "0603"): YAGEO("10KL"),
    ("15K", "0603"): YAGEO("15KL"),
}

# Rev P3's MPN fields: manufacturer, the order code where it isn't the MPN
# field itself, description, notes
P3_MPN = {
    "SN74CBTLV3257PWR": ("Texas Instruments", None, "Quad 2:1 bus switch, TSSOP-16", ""),
    "TYPE-C-31-M-12": ("Korean Hroparts Elec (HRO)", None, "USB-C receptacle, USB 2.0, 16-pin", "LCSC C165948"),
    "B3U-1000P": ("Omron", None, "Tactile switch, 2-pin SMD", ""),
    "USBLC6-2SC6": ("STMicroelectronics", None, "USB ESD protection, SOT-23-6", ""),
    "LM66100DCKR": ("Texas Instruments", None, "Ideal diode, SC-70-6", ""),
    "RP2040": ("Raspberry Pi", "SC0914(7)", "Microcontroller RP2040, QFN-56",
               "SC0914(13) is the same chip on a larger reel"),
    "W25Q16JVSSIQ": ("Winbond", None, "SPI flash 16 Mbit, SOIC-8 208 mil (RP2040 firmware)", 
                     "Listed as obsolete by Digi-Key but still stocked. W25Q32JVSSIQ, W25Q64JVSSIQ or "
                     "W25Q128JVSIQ (same package and pinout) can replace it"),
    "ABM8-272-T3": ("Abracon", None, "Crystal 12 MHz, 10 pF, 3.2 x 2.5 mm", "Do not substitute without asking"),
    "APS6404L-3SQR-SN": ("AP Memory", None, "QSPI PSRAM 64 Mbit 3.3 V, SOIC-8 150 mil", "3.3 V part (-3SQR)"),
}
if P3:
    MPN_FIX["810-CGA3E1X7R1C105AC"] = ("CGA3E1X7R1C105K080AC", "")

DESCRIPTION = {
    "U1": "FPGA, iCE40 HX4K, TQFP-144",
    "U2": "SPI flash 8 Mbit, SOIC-8 (FPGA configuration)",
    "U3": "Reset supervisor 2.93 V, SOT-23",
    "U4": "LDO 3.3 V, SOT-223",
    "U5": "LDO 1.2 V, SOT-223",
    "U6": "Dual-supply octal transceiver, TSSOP-24",
    "U11": "Hex open-drain buffer, TSSOP-14",
    "U12": "Quad tri-state buffer, TSSOP-14",
    "D1": "LED, 0603",
    "D3": "Schottky diode 1 A 100 V, SOD-123F",
    "J3": "microSD socket",
    "X1": "Oscillator 10 MHz",
}

# Hand-fitted through-hole parts
THT = {
    "J2": ("2x4 pin header, 2.54 mm", "FPGA flash programming header"),
    "J4": ("2x10 pin header, 2.54 mm", "Logic analyzer header (HP pod)"),
    "U13": ("2x 1x24 female socket strips, 2.54 mm, rows 15.24 mm apart", "Socket for the Teensy 4.1 (Teensy fitted separately)"),
}
NOT_PARTS = re.compile(r"^(J1|H\d+|TP\d+)$")   # edge fingers, mounting holes, test points
if P3:
    THT = {
        "J7": ("1x2 pin header, 2.54 mm", "Optional: for a front-panel activity LED"),
        "J2": ("2x4 pin header, 2.54 mm", "Leave empty: spare FPGA flash programming header"),
        "J6": ("1x5 pin header, 2.54 mm", "Leave empty: RP2040 debug (SWD) header"),
    }
NOT_FITTED = ("J2", "J6") if P3 else ()

GERBER_LAYERS = "F.Cu,B.Cu,F.Paste,B.Paste,F.Silkscreen,B.Silkscreen,F.Mask,B.Mask,Edge.Cuts"


def run(args):
    r = subprocess.run(args, capture_output=True, text=True)
    if r.returncode:
        sys.exit("%s failed:\n%s%s" % (" ".join(args[:3]), r.stdout, r.stderr))


def refkey(ref):
    m = re.match(r"([A-Z]+)(\d+)", ref)
    return (m.group(1), int(m.group(2)))


def make_gerbers():
    """Rev P3: check the board, then zip its Gerber and drill files."""
    board = os.path.join(BOARD_DIR, "DifNif.kicad_pcb")
    with tempfile.TemporaryDirectory() as tmp:
        run([KICAD_CLI, "pcb", "drc", "--severity-all", "--schematic-parity",
             "--exit-code-violations", "-o", os.path.join(tmp, "drc.rpt"), board])
        out = os.path.join(tmp, "fab")
        os.mkdir(out)
        run([KICAD_CLI, "pcb", "export", "gerbers", "--no-protel-ext", "--subtract-soldermask",
             "-l", GERBER_LAYERS, "-o", out, board])
        run([KICAD_CLI, "pcb", "export", "drill", "--excellon-separate-th", "--excellon-oval-format",
             "route", "-o", out + os.sep, board])
        files = sorted(f for f in os.listdir(out) if f.endswith((".gbr", ".drl")))
        if len(files) != 11:
            sys.exit("expected 9 Gerber and 2 drill files, got: " + " ".join(files))
        name = os.path.join(FAB, PREFIX + ".zip")
        with zipfile.ZipFile(name, "w", zipfile.ZIP_DEFLATED) as z:
            for f in files:
                z.write(os.path.join(out, f), f)
    print("Wrote", os.path.relpath(name, REPO))


def main():
    os.makedirs(FAB, exist_ok=True)
    if P3:
        make_gerbers()
    with tempfile.TemporaryDirectory() as tmp:
        net = os.path.join(tmp, "netlist.xml")
        run([KICAD_CLI, "sch", "export", "netlist", "--format", "kicadxml", "-o", net,
             os.path.join(BOARD_DIR, "DifNif.kicad_sch")])
        pos = os.path.join(tmp, "pos.csv")
        run([KICAD_CLI, "pcb", "export", "pos", "--format", "csv", "--units", "mm",
             "--side", "both", "--smd-only", "--exclude-dnp", "-o", pos,
             os.path.join(BOARD_DIR, "DifNif.kicad_pcb")])
        comps = {}
        for c in ET.parse(net).getroot().iter("comp"):
            f = {x.get("name"): (x.text or "") for x in c.iter("field")}
            comps[c.get("ref")] = (c.findtext("value"), (c.findtext("footprint") or "").split(":")[-1], f.get("Mouser", ""), f.get("MPN", ""))
        placed = list(csv.DictReader(open(pos)))

    smd_refs = {row["Ref"] for row in placed}

    # ---- BOM, grouped by part ----
    groups = {}
    for ref, (value, fp, mouser, mpn_field) in comps.items():
        if NOT_PARTS.match(ref):
            continue
        if ref in THT:
            desc, note = THT[ref]
            key = ("THT", ref)
            groups[key] = {"refs": [ref], "mfr": "", "mpn": "", "value": value, "fp": fp,
                           "desc": desc, "type": "THT", "by": "Not fitted" if ref in NOT_FITTED else "Customer", "notes": note, "mouser": ""}
            continue
        if ref not in smd_refs:
            sys.exit("%s is not in the placement file: check its footprint type" % ref)
        notes = desc = ""
        size = "0805" if "2012" in fp else "0603" if "1608" in fp else ""
        if P3 and mpn_field:
            mfr, code, desc, notes = P3_MPN[mpn_field]
            mpn = code or mpn_field
        elif mouser:
            prefix, _, rest = mouser.partition("-")
            mfr = MOUSER_MFR.get(prefix, "")
            mpn, notes = MPN_FIX.get(mouser, (rest, ""))
            if not mfr:
                notes = ("Check: unknown Mouser prefix %s. " % prefix) + notes
        elif P3 and (value, size) in P3_GENERIC:
            mfr, mpn, notes = P3_GENERIC[value, size]
        elif not P3 and value in GENERIC:
            mfr, mpn, notes = GENERIC[value]
        else:
            sys.exit("%s (%s) has no part number and no generic entry" % (ref, value))
        # Generic parts group by what they are, not the schematic's label
        group_value = "LED" if value in ("LED0", "LED1") or (P3 and value == "GRN") else value
        # (Rev P3 uses two footprint names for the same 0603 parts)
        key = ("SMD", mfr, mpn) if P3 else ("SMD", mfr, mpn, group_value, fp)
        g = groups.setdefault(key, {"refs": [], "mfr": mfr, "mpn": mpn, "value": group_value, "fp": fp,
                                    "desc": desc, "type": "SMD", "by": "Assembler", "notes": notes,
                                    "mouser": mouser})
        g["mouser"] = g["mouser"] or mouser
        g["refs"].append(ref)

    rows = []
    for g in groups.values():
        g["refs"].sort(key=refkey)
        first = g["refs"][0]
        if not g["desc"]:
            g["desc"] = DESCRIPTION.get(first) or DESCRIPTION.get(
                {"U7": "U6", "U8": "U6", "U9": "U6", "U10": "U6", "U14": "U6"}.get(first, ""), "")
            if not g["desc"]:
                kind = {"C": "Capacitor", "R": "Resistor", "D": "LED"}.get(refkey(first)[0], "")
                size = "0805" if "2012" in g["fp"] else "0603" if "1608" in g["fp"] else ""
                g["desc"] = ("%s %s %s" % (kind, g["value"], size)).strip()
        rows.append(g)
    rows.sort(key=lambda g: (g["type"] != "SMD", refkey(g["refs"][0])))

    bom = os.path.join(FAB, PREFIX + "-BOM.csv")
    with open(bom, "w", newline="") as fh:
        w = csv.writer(fh)
        w.writerow(["Item", "Qty", "Designators", "Manufacturer", "Manufacturer Part Number",
                    "Description", "Value", "Footprint", "Type", "Fitted by", "Mouser", "Notes"])
        for i, g in enumerate(rows, 1):
            w.writerow([i, len(g["refs"]), " ".join(g["refs"]), g["mfr"], g["mpn"], g["desc"],
                        g["value"], g["fp"], g["type"], g["by"], g["mouser"], g["notes"]])

    # ---- Placement, in the column names assembly houses expect ----
    place = os.path.join(FAB, PREFIX + "-positions.csv")
    with open(place, "w", newline="") as fh:
        w = csv.writer(fh)
        w.writerow(["Designator", "Mid X", "Mid Y", "Layer", "Rotation", "Value", "Package"])
        for row in sorted(placed, key=lambda r: refkey(r["Ref"])):
            w.writerow([row["Ref"], "%.4fmm" % float(row["PosX"]), "%.4fmm" % float(row["PosY"]),
                        "Top" if row["Side"] == "top" else "Bottom", row["Rot"], row["Val"], row["Package"]])

    n_smd = sum(len(g["refs"]) for g in rows if g["type"] == "SMD")
    print("BOM: %d lines, %d SMD parts, %d hand-fitted" % (len(rows), n_smd, len(THT)))
    print("Placement: %d parts" % len(placed))
    print("Wrote", os.path.relpath(bom, REPO), "and", os.path.relpath(place, REPO))
    checks = [g for g in rows if g["notes"].startswith("Check")]
    for g in checks:
        print("  check:", g["mpn"], "-", g["notes"])


if __name__ == "__main__":
    main()
