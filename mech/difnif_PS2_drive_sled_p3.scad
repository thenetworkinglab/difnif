// The PS/2 drive sled for Rev P3: difnif_PS2_drive_sled.STL with pockets
// for the pins that stick out of the back of the board. It still fits
// Rev P2, whose pins use the groove and the dish the sled already has.
//
//   openscad --export-format binstl -o difnif_PS2_drive_sled_p3.STL difnif_PS2_drive_sled_p3.scad
//
// The back of the board lies on the sled's flat face, y = 0. A point (X, Y)
// in KiCad's board editor is at x = 135.6 - Y, z = 258.2 - X here.
//
// This file is part of a fork of DifNif; CERN-OHL-S-2.0.

depth = 3;      // the crossbar is 7.6 mm thick; pins stick out about 1.5 mm
edge = 68;      // the crossbar's edge under the USB port is at z = 69.2

// A pocket from the crossbar's edge up to z = to
module pocket(x0, x1, to)
    translate([x0, -1, edge]) cube([x1 - x0, depth + 1, to - edge]);

difference() {
    import("difnif_PS2_drive_sled.STL");
    pocket(65.3, 77.9, 77.2);   // J5, the USB port's tabs and pegs
    pocket(82.1, 88.6, 73.2);   // J7, front-panel LED
    pocket(37.7, 42.7, 81.9);   // J6, SWD (not normally fitted)
}
