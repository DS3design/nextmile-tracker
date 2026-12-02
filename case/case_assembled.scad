// Next Mile Tracker (original CYD) — assembled layered case, 3 mm sheets.
// Mirrors tools/make_case.py exactly: same dimensions, same layer stack.
// Units mm, y-down coordinates converted to y-up for OpenSCAD.
// View: front of case faces +Z. Exploded view: set EXPLODE > 0.

T = 3.0;
EXPLODE = 0;      // mm of extra spacing between layers for an exploded view

// ---- board (measured from photos, +/-1 mm) ----
PCB_W = 87.0; PCB_H = 50.5;
GLASS_W = 70.5; GLASS_H = 50.5; GLASS_X = 8.5;
VIEW_W = 58.5; VIEW_H = 44.0;
VIEW_X = GLASS_X + (GLASS_W - VIEW_W) / 2 - 3.4;   // 11.1
USB_Y = PCB_H / 2; USB_W = 15.0;
RST_X = 10.0; RST_Y = 7.0;
LDR_X = 4.2; LDR_Y = 38.1; LDR_W = 3.8; LDR_H = 5.5;
LED_X = 30.0; LED_Y = 37.0;

// ---- case ----
SIDE = 8.0; TOP = 8.0; BOTTOM = 18.0;
SIDE_L = PCB_W + SIDE - 2 * VIEW_X - VIEW_W;       // 14.3
R = 4.0;
CLEAR = 0.6;
BOLT_D = 3.3; BOLT_INSET = 4.2;
OUT_W = SIDE_L + PCB_W + SIDE;                     // 109.3
OUT_H = PCB_H + TOP + BOTTOM;                      // 76.5
BX = SIDE_L; BY = TOP;
TILT = 15;
SPACERS = 2;
NLAYERS = 4 + SPACERS;                             // front, bezel, pocket, spacers, back

// stylus tunnel in layer 4 (first spacer)
PEN_Y = BY + PCB_H + 6.0;
PEN_GAP = 4.0; PEN_D = 3.0; PEN_DEPTH = 70.0; PEN_PINCH = 0.3;
PEN_WALL = 1.2; PEN_SLOT = 0.8;

module rrect2d(x, y, w, h, r) {
  translate([x, y]) hull()
    for (px = [r, w - r], py = [r, h - r])
      translate([px, py]) circle(r = r, $fn = 64);
}

// y in the SVG runs downward; flip to OpenSCAD y-up inside the case outline
module plate2d(inner = false, iw = 0, ih = 0, ix = 0, iy = 0, ir = 1) {
  difference() {
    rrect2d(0, 0, OUT_W, OUT_H, R);
    for (x = [BOLT_INSET, OUT_W - BOLT_INSET], y = [BOLT_INSET, OUT_H - BOLT_INSET])
      translate([x, OUT_H - y]) circle(d = BOLT_D, $fn = 32);
    if (inner)
      translate([ix, OUT_H - iy - ih]) rrect2d(0, 0, iw, ih, ir);
    children();
  }
}

module layer(z, inner = false, iw = 0, ih = 0, ix = 0, iy = 0, ir = 1) {
  translate([0, 0, z])
    linear_extrude(T)
      plate2d(inner, iw, ih, ix, iy, ir)
        children();
}

// z positions: back at 0, front on top (stack from viewer: front .. back)
function zback()  = 0;
function zpock(i) = T * (1 + SPACERS - 1 - i) + T;  // pocket/spacer order below bezel
// simpler explicit ordering: [back, spacer2, spacer1(pen), pocket, bezel, front]
ZB  = 0;
ZS2 = ZB + T;
ZS1 = ZS2 + T;
ZP  = ZS1 + T;
ZBE = ZP + T;
ZF  = ZBE + T;
function zz(z) = z + (z / T) * EXPLODE;

// ---- 1 FRONT: screen window + LDR window ----
wx = BX + VIEW_X; wy = BY + (PCB_H - VIEW_H) / 2;
translate([0, 0, zz(ZF)])
  linear_extrude(T)
    plate2d(true, VIEW_W, VIEW_H, wx, wy, 1.0)
      translate([BX + LDR_X - LDR_W / 2, OUT_H - (BY + LDR_Y + LDR_H / 2)])
        square([LDR_W, LDR_H]);

// ---- 2 BEZEL: holds the display glass ----
gx = BX + GLASS_X - CLEAR; gy = BY - CLEAR;
gw = GLASS_W + 2 * CLEAR; gh = GLASS_H + 2 * CLEAR;
translate([0, 0, zz(ZBE)])
  linear_extrude(T)
    plate2d(true, gw, gh, gx, gy, 0.5)
      translate([BX + LDR_X - LDR_W / 2, OUT_H - (BY + LDR_Y + LDR_H / 2)])
        square([LDR_W, LDR_H]);

// ---- 3 POCKET + spacers: board cavity + USB notch ----
px = BX - CLEAR; py = BY - CLEAR;
pw = PCB_W + 2 * CLEAR; ph = PCB_H + 2 * CLEAR;

module cavity_extra() {
  // USB notch: right edge, centred vertically
  translate([BX + PCB_W - 1, OUT_H - (BY + USB_Y + USB_W / 2)])
    square([OUT_W - (BX + PCB_W - 1) + 1, USB_W]);
}

module pen_tunnel() {
  top = PEN_Y - PEN_GAP / 2; bot = PEN_Y + PEN_GAP / 2;
  mid = PEN_DEPTH / 2;
  a = mid - 11; b = mid - 5; c = mid + 5; d = mid + 11;
  g = top + PEN_D - PEN_PINCH;
  // svg y-down -> flip y
  pts = [[-1, top - 0.6], [0, top - 0.5], [2.5, top], [PEN_DEPTH, top], [PEN_DEPTH, bot],
         [d, bot], [c, g], [b, g], [a, bot], [2.5, bot], [0, bot + 0.5], [-1, bot + 0.6]];
  polygon([for (p = pts) [p[0], OUT_H - p[1]]]);
  translate([a - 3, OUT_H - (bot + PEN_WALL + PEN_SLOT)])
    rrect2d(0, 0, (d + 3) - (a - 3), PEN_SLOT, PEN_SLOT / 2);
}

// pocket
translate([0, 0, zz(ZP)])
  linear_extrude(T)
    plate2d(true, pw, ph, px, py, 0.5)
      cavity_extra();

// spacer 1 (with stylus tunnel)
translate([0, 0, zz(ZS1)])
  linear_extrude(T)
    plate2d(true, pw, ph, px, py, 0.5) {
      cavity_extra();
      pen_tunnel();
    }

// spacer 2
translate([0, 0, zz(ZS2)])
  linear_extrude(T)
    plate2d(true, pw, ph, px, py, 0.5)
      cavity_extra();

// ---- BACK: reset pinhole, LED shine hole, vents ----
translate([0, 0, zz(ZB)])
  linear_extrude(T)
    plate2d(false) {
      // mirrored back view: x flipped
      translate([OUT_W - (BX + RST_X), OUT_H - (BY + RST_Y)])
        circle(d = 2.4, $fn = 24);
      translate([OUT_W - (BX + LED_X), OUT_H - (BY + LED_Y)])
        circle(d = 5.0, $fn = 32);
      vc = OUT_W - (BX + PCB_W / 2);
      for (i = [0:5])
        translate([vc - 25 + i * 10, OUT_H - (BY + 8 + 22)])
          rrect2d(0, 0, 3, 22, 1.5);
    }

// ---- stand feet (x2) leaning the case back TILT degrees ----
STACK = T * NLAYERS + 0.3;
module foot() {
  difference() {
    polygon([[0, 0], [46, 0], [46, 4], [36, 18], [14, 18], [0, 6]]);
    translate([24, 7]) rotate([0, 0, -TILT])
      translate([-STACK / 2, 0]) square([STACK, 30]);
  }
}
// feet installed: each is 4 laser-cut layers stacked and glued; the notch grips
// the case's bottom edge (rotated upright so the slot spans the case thickness,
// leaning TILT degrees back). EXPLODE drops them away from the case.
for (sx = [20, OUT_W - 20 - 12])
  translate([sx, -12.97 - EXPLODE * 2, 30.52])
    rotate([15, 0, 0]) rotate([0, 90, 0])
      for (i = [0:3])
        translate([0, 0, i * T]) linear_extrude(T) foot();

echo(str("case ", OUT_W, " x ", OUT_H, " x ", T * NLAYERS, " mm, ", NLAYERS, " layers"));
