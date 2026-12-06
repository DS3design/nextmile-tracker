// Next Mile Tracker 2.0 (CrowPanel Advance 7") — assembled layered case, 3 mm sheets.
// Mirrors tools/make_case2.py exactly: same dimensions, same layer stack.
// Units mm, y-down SVG coordinates converted to y-up for OpenSCAD.
// View: front of case faces +Z. Exploded view: set EXPLODE > 0.

T = 3.0;
EXPLODE = 0;      // mm of extra spacing between layers for an exploded view

// ---- board (measured from tape photos, +/-1 mm) ----
PCB_W = 180.0; PCB_H = 107.0;
VIEW_W = 154.0; VIEW_H = 92.0;
VIEW_X = (PCB_W - VIEW_W) / 2;      // 13
VIEW_Y = (PCB_H - VIEW_H) / 2;      // 7.5
// board mounts rotated 180 deg in the case: microSD ends up on the TOP edge,
// USB-C on the left edge, BOOT/RESET/MIC on the right edge, plug zone at bottom.
USB_Y = 62.0; USB_W = 16.0;
CONN_X0 = 62.0; CONN_X1 = 128.0; CONN_UP = 7.0;
BOOT_Y = 52.0; RST_Y = 41.0; MIC_Y = 22.0;
TF_X = 154.0; TF_W = 18.0;
LED_X0 = 85.0; LED_Y = 14.0;
// GY-2561 niche merged into the pocket cavity in the bottom band, facing forward
// through a window in the front plate (left of the plug overhang zone)
LIGHT_NX = 26.0; LIGHT_NY = 118.0; LIGHT_NW = 22.0; LIGHT_NH = 10.0;
HOLE_INSET = 5.0; HOLE_D = 3.3;

// ---- case ----
SIDE = 8.0; TOP = 8.0; BOTTOM = 18.0;
R = 4.0;
CLEAR = 0.8;
BOLT_D = 3.3; BOLT_INSET = 5.0;
OUT_W = SIDE + PCB_W + SIDE;        // 196
OUT_H = TOP + PCB_H + BOTTOM;       // 133
BX = SIDE; BY = TOP;
TILT = 15;
POCKETS = 7;
NLAYERS = 3 + POCKETS;              // front, bezel, 7 pockets, back
STACK = T * NLAYERS + 0.3;

module rrect2d(x, y, w, h, r) {
  translate([x, y]) hull()
    for (px = [r, w - r], py = [r, h - r])
      translate([px, py]) circle(r = r, $fn = 64);
}

module bolt_holes() {
  for (x = [BOLT_INSET, OUT_W - BOLT_INSET], y = [BOLT_INSET, OUT_H - BOLT_INSET])
    translate([x, OUT_H - y]) circle(d = BOLT_D, $fn = 32);
}

module pcb_holes() {
  for (x = [BX + HOLE_INSET, BX + PCB_W - HOLE_INSET],
       y = [BY + HOLE_INSET, BY + PCB_H - HOLE_INSET])
    translate([x, OUT_H - y]) circle(d = HOLE_D, $fn = 32);
}

module plate2d() {
  difference() {
    rrect2d(0, 0, OUT_W, OUT_H, R);
    bolt_holes();
    children();
  }
}

// shared pocket-layer cut set: cavity (board + plug overhang + sensor niche),
// USB notch, BOOT/RESET/MIC pinholes. Exactly ONE edge opening (USB) per layer —
// every extra edge opening cuts the frame ring again and leaves floating pieces.
module pocket_cuts() {
  // cavity: board + plug overhang below the bottom edge + sensor niche
  translate([BX - CLEAR, OUT_H - (BY + PCB_H + CLEAR)])
    square([PCB_W + 2 * CLEAR, PCB_H + 2 * CLEAR]);
  translate([BX + CONN_X0, OUT_H - (BY + PCB_H + CONN_UP)])
    square([CONN_X1 - CONN_X0, CONN_UP]);
  translate([BX + LIGHT_NX, OUT_H - (LIGHT_NY + LIGHT_NH)])
    square([LIGHT_NW, LIGHT_NH]);
  // USB notch on the left edge
  translate([-1, OUT_H - (BY + USB_Y + USB_W / 2)])
    square([BX + 2, USB_W]);
  // BOOT/RESET pinholes + mic sound hole: capsules inside the right side wall,
  // never reaching either edge so the frame stays one connected piece
  for (y = [RST_Y, BOOT_Y])
    translate([OUT_W - SIDE / 2 - 1.6, OUT_H - (BY + y + 5)])
      rrect2d(0, 0, 3.2, 10, 1.6);
  translate([OUT_W - SIDE / 2 - 1.6, OUT_H - (BY + MIC_Y + 2)])
    rrect2d(0, 0, 3.2, 4, 1.6);
  pcb_holes();
}

// ---- z order: back at 0, pockets above, bezel, front on top ----
ZB  = 0;
ZP0 = ZB + T;                       // pocket 9 nearest the back ... pocket 3 below bezel
ZBE = ZP0 + POCKETS * T;
ZF  = ZBE + T;
function zz(z) = z + floor(z / T) * EXPLODE;

// 1 FRONT: screen window
wx = BX + VIEW_X; wy = BY + VIEW_Y;
translate([0, 0, zz(ZF)])
  linear_extrude(T)
    plate2d() {
      translate([wx, OUT_H - wy - VIEW_H]) rrect2d(0, 0, VIEW_W, VIEW_H, 1.5);
      // light-sensor window — GY-2561 reads room light through this
      translate([BX + LIGHT_NX + 4, OUT_H - (LIGHT_NY + 4 + 5)])
        rrect2d(0, 0, LIGHT_NW - 8, 5, 2);
      // USB notch passes through the front too
      translate([-1, OUT_H - (BY + USB_Y + USB_W / 2)])
        square([BX + 2, USB_W]);
    }

// 2 BEZEL: 4 mm lip on the glass border; sensor niche passes through it
lip = 4.0;
translate([0, 0, zz(ZBE)])
  linear_extrude(T)
    plate2d() {
      translate([BX + lip, OUT_H - (BY + PCB_H - lip)])
        rrect2d(0, 0, PCB_W - 2 * lip, PCB_H - 2 * lip, 2.0);
      translate([BX + LIGHT_NX, OUT_H - (LIGHT_NY + LIGHT_NH)])
        square([LIGHT_NW, LIGHT_NH]);
      translate([-1, OUT_H - (BY + USB_Y + USB_W / 2)])
        square([BX + 2, USB_W]);
      pcb_holes();
    }

// 3..9 POCKET layers
for (i = [0 : POCKETS - 1])
  translate([0, 0, zz(ZBE - (i + 1) * T)])
    linear_extrude(T)
      plate2d()
        pocket_cuts();

// BACK: vents, LED shine holes, buzzer holes.
// No external wire holes — strip, sensor, speaker, buzzer all live inside.
// No pcb holes here or on the front plate: nothing but the case bolts shows.
vc = BX + PCB_W / 2;
translate([0, 0, zz(ZB)])
  linear_extrude(T)
    plate2d() {
      // USB notch passes through the back too; the microSD card is internal
      // (installed at assembly) so there is no top slot anywhere
      translate([-1, OUT_H - (BY + USB_Y + USB_W / 2)])
        square([BX + 2, USB_W]);
      // charge/power LED shine-through holes
      for (i = [0:1])
        translate([BX + LED_X0 + i * 6, OUT_H - (BY + LED_Y)])
          circle(d = 3.0, $fn = 24);
      // buzzer sound holes
      for (i = [0:3])
        translate([BX + 118 + i * 5, OUT_H - (BY + 97)])
          circle(d = 3.0, $fn = 24);
      // vents
      for (i = [0:5])
        translate([vc - 30 + i * 12, OUT_H - (BY + PCB_H / 2 - 11 + 22)])
          rrect2d(0, 0, 3, 22, 1.5);
    }

// ---- stand feet (x2) ----
module foot() {
  difference() {
    polygon([[0, 0], [52, 0], [52, 4], [42, 20], [16, 20], [0, 6]]);
    translate([27, 8]) rotate([0, 0, -TILT])
      translate([-STACK / 2, 0]) square([STACK, 34]);
  }
}
// feet installed: each is 4 laser-cut layers stacked and glued; the notch grips
// the case's bottom edge (rotated upright so the slot spans the case thickness,
// leaning TILT degrees back). EXPLODE drops them away from the case.
for (sx = [25, OUT_W - 25 - 12])
  translate([sx, -14.72 - EXPLODE * 2, 39.16])
    rotate([15, 0, 0]) rotate([0, 90, 0])
      for (i = [0:3])
        translate([0, 0, i * T]) linear_extrude(T) foot();

echo(str("case ", OUT_W, " x ", OUT_H, " x ", T * NLAYERS, " mm, ", NLAYERS, " layers"));
