# Setting up a new Rev P3 board

Boards arrive from the factory blank. Everything goes in over the USB-C port,
with the board on a desk and nothing else connected; no FT232H or other
programmer is needed. USB powers the board.

Status: written from the design and simulation, not yet tried on a real
board. Take the first one slowly, and all the way through, before starting
on the rest.

You need a computer with a USB cable, a microSD card (see step 5), and for
the first board a multimeter.

## 1. Build the two files

    cd rp2040
    make BOARD=p3               # build/p3/difnif_usb.uf2: the USB chip's firmware
    cd ../verilog
    make uf2 BOARD=p3           # build/p3/difnif-p3.uf2: the FPGA image

[rp2040.md](rp2040.md) and the [README](../README.md) list the tools each
needs.

## 2. Check the board before giving it power

Look for solder bridges, and chips fitted the wrong way round. Then check with
the meter that neither supply is shorted to ground:

| Supply | Measure between |
|---|---|
| 3.3 V | J2 pin 8 and J2 pin 6 (ground) |
| 5 V | each outer leg of U4 and TP5 (ground) |

(U4's outer legs are the 5 V input and the 3.3 V output, so this covers both.)

## 3. Load the USB chip

1. Plug the board into the computer. The RP2040's flash is blank, so it should
   start in its built-in loader, as a drive called `RPI-RP2`. If it doesn't,
   unplug it, hold the BOOT button (SW1, beside the USB port) and plug it in
   again.
2. On the first board, measure the supplies: 3.3 V at J2 pin 8, and on U5's
   outer legs about 5 V on one and 1.2 V on the other. If one is wrong, or
   anything gets hot, unplug it.
3. Copy `difnif_usb.uf2` onto the drive. The board restarts as a drive called
   `DIFNIF`. The USB chip's LED blinks slowly, because the FPGA is still blank.

## 4. Load the FPGA

Copy `difnif-p3.uf2` onto `DIFNIF`. The LED flickers for a few seconds, then
stays on: the FPGA is running. If it doesn't, `INFO.TXT` on the drive says why,
and you can simply copy the file again.

## 5. Add the SD card

1. Use a card marked SDHC or SDXC, which means 4 GB or more. (A 2 GB card may
   work too, but some follow version 1 of the SD standard, which this board
   doesn't support.) Format it and put the disk image on it as `disk0.img`;
   [sd-card.md](sd-card.md) has the steps. A card reader is about ten times as
   fast as the board's USB port.
2. Put the card in the board's socket, J3. After a second or two it appears on
   the computer as a second drive.
3. Eject that drive, which gives the card back to the FPGA. Then open the
   serial port and press a key:

       screen /dev/cu.usbmodem*

   The log should say `SD card ready`, and where it found `disk0.img`. Ctrl-A
   then K leaves `screen`.

## 6. Fit it in the PS/2

1. Unplug the USB cable, and switch the PS/2 off.
2. Screw the board to its sled,
   [difnif_PS2_drive_sled_p3.STL](../mech/difnif_PS2_drive_sled_p3.STL), with
   the screws loose until the edge connector is plugged in. Use a washer under
   a small screw head: the holes are 3.7 mm.
3. **In the Model 70, check the orientation first.** Its drive socket isn't
   keyed, and the board fitted upside down puts +12 V on signal pins. The
   component side faces the same way as the side of the IBM drive's board that
   faces the drive casing. The 55SX's socket is keyed.
4. The first start gives error 165 (configuration changed): run the Reference
   Diskette's automatic configuration.
5. Test it with [tools/copytest](../tools/copytest/) (`TEST.BAT`, or
   `FOREVER.BAT` overnight) before trusting it with anything important.

## Later

- **A new FPGA image:** switch the PS/2 off, plug in USB, and repeat step 4.
- **New firmware for the USB chip:** hold BOOT while plugging in USB, with the
  PS/2 off, and repeat step 3. The loader is part of the RP2040 itself, so a
  bad update can't remove it.
- **Copying disk images over USB:** see [rp2040.md](rp2040.md). Eject the card
  before switching the PS/2 on.
- **If the USB loader won't program the FPGA:** fit a 2x4 header at J2 and use
  an FT232H, as the [README](../README.md) describes for Rev P2. USB powers the
  board meanwhile.
