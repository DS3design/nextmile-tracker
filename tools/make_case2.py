"""Laser-cut layered case for the CrowPanel Advance 7" (Next Mile Tracker 2.0), 3 mm basswood/plywood.

Outputs case2/nextmile_case2_sheetN.svg plus single-piece files in case2/pieces.
Red hairlines = cut, black fills = engrave. Board dimensions: 180 x 107 mm face from Don's
tape photos (+/-1 mm — test in cardboard first), 25.4 mm internal depth spec (3/4" behind the
board for the rear plugs + wires, 1/4" for the screen/PCB stack).

Unlike the original's floating pocket, this board is one rigid assembly bolted at its own
corner holes; the case adds a bolted frame around it and an open cable channel at the top.
"""
import os
import math
from shapely.geometry import box, Point, Polygon
from shapely.affinity import rotate, translate
import make_case as mc  # reuse rrect/kerf/path_of/text_path/trace/write/pack/centered

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..')
T = mc.T           # 3.0 mm sheets
KERF = mc.KERF
CUT, ENG = mc.CUT, mc.ENG
rrect, kerf = mc.rrect, mc.kerf

# ---- board (measured from tape photos, +/-1 mm) ----
PCB_W, PCB_H = 180.0, 107.0
VIEW_W, VIEW_H = 154.0, 92.0            # active area of the 7" 800x480 panel
VIEW_X = (PCB_W - VIEW_W) / 2           # centered on the glass
VIEW_Y = (PCB_H - VIEW_H) / 2
# NOTE: the board mounts rotated 180 deg in the case (screen inversion) so the
# microSD slot ends up on the TOP edge where the stand feet can't block it.
# All positions below are already in flipped (case) coordinates.
USB_Y, USB_W = 62.0, 16.0               # USB-C on the left edge, lower-middle after the flip
CONN_X0, CONN_X1 = 62.0, 128.0          # connector zone lands on the bottom edge after the flip
CONN_UP = 7.0                           # plugs overhang the PCB's bottom edge by about this much
BOOT_Y, RST_Y = 52.0, 41.0              # BOOT/RESET buttons on the right edge after the flip (BOOT above RESET; ±5mm slots cover tape-read error)
MIC_Y = 22.0                            # microphone on the right edge after the flip (±4mm slot)
TF_X, TF_W = 154.0, 18.0                # microSD slot on the top edge after the flip (measured 154-172mm from the left)
LED_X0, LED_Y = 85.0, 14.0              # charge/power LEDs beside the BAT connector after the flip
# GY-2561 niche: merged into the pocket cavity in the bottom band (clear of the
# connector overhang zone), facing forward through a window in the front plate.
LIGHT_NX, LIGHT_NY = 30.0, 112.0        # niche corner — right of the engraved logo, left of the plug overhang zone, overlapping the board cavity 3mm so sensor wires route inside
LIGHT_NW, LIGHT_NH = 22.0, 10.0         # niche size (module ~15x21mm, wires drop into the cavity)
HOLE_INSET, HOLE_D = 5.0, 3.3           # PCB corner mounting holes, M3 clearance

# ---- case ----
SIDE, TOP, BOTTOM = 8.0, 8.0, 18.0
R = 4.0
CLEAR = 0.8
BOLT_D, BOLT_INSET = 3.3, 5.0
OUT_W, OUT_H = SIDE + PCB_W + SIDE, TOP + PCB_H + BOTTOM
BX, BY = SIDE, TOP
TILT = 20
POCKETS = 5                              # 15 mm behind the board — Don built the case at 8 layers total
STACK = T * (3 + POCKETS) + 0.3          # front + bezel + pockets + back


def bolts():
    return [Point(x, y).buffer(BOLT_D / 2, 32) for x in (BOLT_INSET, OUT_W - BOLT_INSET)
            for y in (BOLT_INSET, OUT_H - BOLT_INSET)]


def pcb_holes():
    """The board's own corner holes pass through every layer so M3 screws can pin it."""
    return [Point(BX + HOLE_INSET, BY + HOLE_INSET).buffer(HOLE_D / 2, 32),
            Point(BX + PCB_W - HOLE_INSET, BY + HOLE_INSET).buffer(HOLE_D / 2, 32),
            Point(BX + HOLE_INSET, BY + PCB_H - HOLE_INSET).buffer(HOLE_D / 2, 32),
            Point(BX + PCB_W - HOLE_INSET, BY + PCB_H - HOLE_INSET).buffer(HOLE_D / 2, 32)]


def plate(inner=None, extra=()):
    shape = rrect(0, 0, OUT_W, OUT_H, R)
    for b in bolts():
        shape = shape.difference(b)
    if inner is not None:
        shape = shape.difference(inner)
    for e in extra:
        shape = shape.difference(e)
    return kerf(shape)


def pocket_shape():
    """Board outline plus downward overhang room for the bottom-edge plugs and the
    light-sensor niche — one connected cavity so no layer breaks into floating pieces.
    The niche overlaps the board cavity by 3 mm so the sensor's wires route inside."""
    pcb = box(BX - CLEAR, BY - CLEAR, BX + PCB_W + CLEAR, BY + PCB_H + CLEAR)
    over = box(BX + CONN_X0, BY + PCB_H, BX + CONN_X1, BY + PCB_H + CONN_UP)
    niche = box(BX + LIGHT_NX, LIGHT_NY, BX + LIGHT_NX + LIGHT_NW, LIGHT_NY + LIGHT_NH)
    return pcb.union(over).union(niche)


def usb_notch():
    """Cable channel through the left edge of the pocket layers only — the plug runs
    parallel to the layers at board height, so it never intersects the front, bezel
    or back plates and those faces stay clean."""
    return box(-1, BY + USB_Y - USB_W / 2, BX + 1, BY + USB_Y + USB_W / 2)


# No pinholes for BOOT/RESET or the mic: holes enclosed in the side wall can't reach
# the buttons (they sit on the board, not under the wall) and offer no sound path,
# and opening them to the edge would re-split every pocket layer into floating pieces.
# Flashing/erasing uses USB auto-reset, and no firmware feature uses the mic.


# No external microSD access: any edge opening cuts a pocket ring once, and two cuts
# (USB + SD) would split every pocket layer into two floating pieces. The card is
# installed during assembly and preloaded; personal photos upload over WiFi instead.


def light_niche():
    """Sensor cavity behind the front-plate window — same footprint the pocket union carries."""
    return box(BX + LIGHT_NX, LIGHT_NY, BX + LIGHT_NX + LIGHT_NW, LIGHT_NY + LIGHT_NH)


def light_window():
    """Small aperture in the front plate the sensor reads room light through."""
    return rrect(BX + LIGHT_NX + 4, LIGHT_NY + 4, LIGHT_NW - 8, 5, 2)


def parts():
    P = []
    nm = os.path.join(ROOT, 'assets', 'nextmile_logo.png')
    ds3 = os.path.join(ROOT, 'assets', 'ds3design_logo.png')
    dark = lambda a: (a[..., 3] > 128) & (a[..., :3].max(axis=2) < 110)
    opaque = lambda a: a[..., 3] > 110

    # 1 front: screen window; logo + text engraved in the bottom band
    window = rrect(BX + VIEW_X, BY + VIEW_Y, VIEW_W, VIEW_H, 1.5)
    band_y = BY + PCB_H + 2
    eng = [mc.trace(nm, dark, SIDE + 1, band_y - 1, 26, BOTTOM - 2),
           mc.text_path('NEXT MILE TRACKER 2.0', OUT_W / 2 + 14, band_y + 6.5, 4.8),
           mc.text_path('PACEGIVING 2026', OUT_W / 2 + 14, band_y + 13.0, 4.3)]
    P.append(('1 FRONT', plate(window, [light_window()]), eng))

    # 2 bezel: 4 mm lip presses on the glass border and keeps the screen seated;
    # niche passes through so the sensor sits flush behind the front window
    lip = 4.0
    glass = rrect(BX + lip, BY + lip, PCB_W - 2 * lip, PCB_H - 2 * lip, 2.0)
    P.append(('2 BEZEL', plate(glass, [light_niche(), *pcb_holes()]), []))

    # 3..9 pocket: the board itself plus plug overhang, USB cable channel,
    # and the light-sensor niche merged into the cavity
    pcb = pocket_shape()
    for i in range(POCKETS):
        P.append((f'{3 + i} POCKET', plate(pcb, [usb_notch(), *pcb_holes()]), []))

    # back: vents, DS3design logo.
    # No external wire holes: LED strip, light sensor, speaker and buzzer all
    # live inside the pocket. Board corner holes are only in the inner layers
    # so nothing but the 4 case bolts shows outside.
    vc = BX + PCB_W / 2
    vents = [rrect(vc - 30 + i * 12, BY + PCB_H / 2 - 11, 3, 22, 1.5) for i in range(6)]
    eng = [mc.trace(ds3, opaque, OUT_W / 2 - 22, BY + PCB_H - 14, 44, 12)]
    leds = [Point(BX + LED_X0 + i * 6, BY + LED_Y).buffer(1.5, 24) for i in range(2)]  # charge LEDs shine through
    buzz = [Point(BX + 118 + i * 5, BY + 97).buffer(1.5, 24) for i in range(4)]         # buzzer sound holes (flipped)
    P.append((f'{3 + POCKETS} BACK', plate(None, [*leds, *buzz, *vents]), eng))

    # stand feet: exact zigzag clamp foot from case_b.svg (jaw walls sit at 20 deg
    # from vertical, leaning the case TILT degrees back). The clamp opening is
    # widened from its original 17 mm grip for sheets of 3 mm basswood by sliding
    # the second jaw outward along x (perpendicular width gain = slide*cos(20deg)).
    # Sized for a friction fit at the *measured* stack thickness — nominal 3 mm
    # basswood measures ~2.8 mm, so 8 sheets clamp at 22.9 mm, 7 at 20.2 mm.
    FOOT_WIDEN = 6.31  # 8 sheets: 17.0 + 6.31*cos(20deg) = 22.9 mm opening
    foot = foot_geom(FOOT_WIDEN)
    P.append(('STAND FOOT x2', foot, []))
    P.append(('STAND FOOT x2', foot, []))
    return P


def foot_geom(widen):
    foot = Polygon([
        (0, 2.54), (13.96, 0), (10.20, 10.34),
        (26.17 + widen, 16.15), (29.94 + widen, 5.82),
        (50.00 + widen, 8.54), (52.00 + widen, 20.54), (0, 20.54)])
    return kerf(foot)


def main():
    os.makedirs(os.path.join(ROOT, 'case2'), exist_ok=True)
    sheets = mc.pack(parts())
    for i, sheet in enumerate(sheets, 1):
        dst = os.path.join(ROOT, 'case2', f'nextmile_case2_sheet{i}.svg')
        mc.write(sheet, dst)
        print('wrote', dst, [n for n, *_ in sheet])
    P = parts()
    feet = [p for n, p, _ in P if n.startswith('STAND FOOT')]
    singles = [(n, [p], e) for n, p, e in P if not n.startswith('STAND FOOT')]
    singles.append(('STAND FEET x4', feet * 2, []))
    # same foot clamped for 7 sheets (20.2 mm opening)
    singles.append(('STAND FEET 7-SHEET x4', [foot_geom(3.41)] * 4, []))
    os.makedirs(os.path.join(ROOT, 'case2', 'pieces'), exist_ok=True)
    for name, polys, eng in singles:
        slug = name.lower().replace(' ', '_').replace('/', '_')
        if len(polys) > 1:  # lay duplicates out in a grid; a single row overflows the bed
            cols = math.ceil(math.sqrt(len(polys)))
            gap = 3.0
            pw = polys[0].bounds[2] - polys[0].bounds[0]
            ph = polys[0].bounds[3] - polys[0].bounds[1]
            rows = math.ceil(len(polys) / cols)
            ox, oy = (mc.BED - cols * pw - (cols - 1) * gap) / 2, (mc.BED - rows * ph - (rows - 1) * gap) / 2
            lay = [(name, p, eng,
                    ox + (i % cols) * (pw + gap) - p.bounds[0],
                    oy + (i // cols) * (ph + gap) - p.bounds[1]) for i, p in enumerate(polys)]
        else:
            lay = mc.centered(name, polys, eng)
        mc.write(lay, os.path.join(ROOT, 'case2', 'pieces', f'{slug}.svg'), mc.BED)
    print('wrote', len(singles), 'single-piece files in case2/pieces')
    print(f'case {OUT_W:.0f} x {OUT_H:.0f} x {T * (3 + POCKETS):.0f} mm, {3 + POCKETS} layers')


if __name__ == '__main__':
    main()
