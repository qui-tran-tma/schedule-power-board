"""Power board enclosure v2: box + cap, FDM printed.

Rebuilt from the original Box-3d.stl / box_cap.stl measurements (interior
90 x 60 x 40, 2 mm walls, 3 mm floor, two 10x10 screw posts, USB-C slot),
plus:
  - 5 mm L-columns at each board corner (replace the old 1.5 mm floor pockets)
  - lid locating lip that drops inside the walls, so the cap cannot slide
  - rectangular cable slot for 6 flat 3 x 1.5 mm cables (replaces the 6x6 square)

Coordinates: interior floor corner at origin, +X towards USB side, +Y towards
relay-terminal side, floor top at z=0.
"""

import build123d as bd
from cad import model

# ---- shell (measured from original STL) ----
IN_X, IN_Y, IN_Z = 90.0, 60.0, 40.0
WALL = 2.0
FLOOR = 3.0
CAP_T = 3.0
CORNER_R = 2.0

POST = 10.0                       # square screw posts in two corners
POSTS = [(0.0, IN_Y - POST), (IN_X - POST, 0.0)]
SCREW_D = 6.0
SCREW_DEPTH = 9.0
SCREWS = [(4.0, 56.0), (86.0, 4.0)]

USB_Y0, USB_W = 27.2, 12.0        # slot in +X wall
USB_Z0, USB_H = 12.4, 6.0

# ---- boards (old pocket outlines = board sizes) ----
RELAY = (10.0, 2.0, 48.0, 43.0)   # x0, y0, length, width
ESP = (62.8, 11.4, 22.2, 37.2)
COL = 5.0                         # column footprint
COL_ARM = 1.6                     # L-arm thickness
COL_H = 8.0
FIT = 0.3                         # board clearance per side

# ---- cable hole in +Y wall (relay terminal side) ----
CABLE_N = 6                       # flat cables, 3 wide x 1.5 thick each
CABLE_W, CABLE_T = 3.0, 1.5
CABLE_GAP = 1.0                   # slack per side
SLOT_W = CABLE_N * CABLE_W + 2 * CABLE_GAP   # one row, side by side: 20 mm
SLOT_H = CABLE_T + 2 * CABLE_GAP             # 3.5 mm
CABLE_X = 34.0
CABLE_Z = 14.0

# ---- lid lip ----
LIP_T = 1.6
LIP_H = 4.0
LIP_GAP = 0.25                    # clearance to wall per side


def rounded_block(x, y, z, r):
    b = bd.Box(x, y, z, align=(bd.Align.MIN, bd.Align.MIN, bd.Align.MIN))
    return bd.fillet(b.edges().filter_by(bd.Axis.Z), r)


def interior_profile():
    """Interior outline minus the screw posts, as a face on z=0."""
    f = bd.Rectangle(IN_X, IN_Y, align=bd.Align.MIN)
    for px, py in POSTS:
        f -= bd.Pos(px, py) * bd.Rectangle(POST, POST, align=bd.Align.MIN)
    return f.faces()[0]


def board_columns(x0, y0, lx, ly):
    """L-shaped columns hugging the four corners of a board."""
    keep_out = bd.Pos(x0 - FIT, y0 - FIT) * bd.Rectangle(
        lx + 2 * FIT, ly + 2 * FIT, align=bd.Align.MIN)
    reach = COL_ARM + FIT
    cols = None
    for cx, sx in ((x0, 1), (x0 + lx, -1)):
        for cy, sy in ((y0, 1), (y0 + ly, -1)):
            ox = cx - reach if sx > 0 else cx + reach - COL
            oy = cy - reach if sy > 0 else cy + reach - COL
            w = h = COL
            # a column ending under 1 mm from a wall leaves an unprintable
            # sliver: grow it into the wall instead
            if 0 < ox < 1.0:
                w, ox = w + ox, 0.0
            if 0 < oy < 1.0:
                h, oy = h + oy, 0.0
            sq = bd.Pos(ox - 0.01, oy - 0.01) * bd.Rectangle(
                w + 0.01, h + 0.01, align=bd.Align.MIN)
            l2d = sq - keep_out
            col = bd.extrude(l2d, COL_H)
            cols = col if cols is None else cols + col
    return cols


def box_body():
    outer = bd.Pos(-WALL, -WALL, -FLOOR) * rounded_block(
        IN_X + 2 * WALL, IN_Y + 2 * WALL, IN_Z + FLOOR, CORNER_R)
    cavity = bd.Box(IN_X, IN_Y, IN_Z + 1, align=(bd.Align.MIN,) * 3)
    body = outer - cavity

    for px, py in POSTS:
        body += bd.Pos(px, py, 0) * bd.Box(
            POST, POST, IN_Z, align=(bd.Align.MIN,) * 3)
    for sx, sy in SCREWS:
        body -= bd.Pos(sx, sy, IN_Z - SCREW_DEPTH) * bd.Cylinder(
            SCREW_D / 2, SCREW_DEPTH + 1, align=(bd.Align.CENTER, bd.Align.CENTER, bd.Align.MIN))

    body += board_columns(*RELAY)
    body += board_columns(*ESP)

    # USB-C slot, +X wall
    body -= bd.Pos(IN_X - 1, USB_Y0, USB_Z0) * bd.Box(
        WALL + 2, USB_W, USB_H, align=(bd.Align.MIN,) * 3)
    # cable hole, +Y wall
    body -= bd.Pos(CABLE_X, IN_Y - 1, CABLE_Z) * bd.Box(
        SLOT_W, WALL + 2, SLOT_H,
        align=(bd.Align.CENTER, bd.Align.MIN, bd.Align.CENTER))

    body.label = "box"
    body.color = "#e8d9a8"
    return body


def cap_body():
    plate = bd.Pos(-WALL, -WALL, IN_Z) * rounded_block(
        IN_X + 2 * WALL, IN_Y + 2 * WALL, CAP_T, CORNER_R)
    plate = bd.fillet(plate.edges().group_by(bd.Axis.Z)[-1], 1.99)

    prof = interior_profile()
    outer = bd.offset(prof, amount=-LIP_GAP, kind=bd.Kind.INTERSECTION)
    inner = bd.offset(prof, amount=-(LIP_GAP + LIP_T), kind=bd.Kind.INTERSECTION)
    ring = outer - inner
    lip = bd.Pos(0, 0, IN_Z - LIP_H) * bd.extrude(ring, LIP_H)
    cap = plate + lip

    for sx, sy in SCREWS:
        cap -= bd.Pos(sx, sy, IN_Z - 1) * bd.Cylinder(
            SCREW_D / 2, CAP_T + 2, align=(bd.Align.CENTER, bd.Align.CENTER, bd.Align.MIN))
    cap.label = "cap"
    cap.color = "#d8c890"
    return cap


@model
def powerboard_box():
    return box_body()


@model
def powerboard_cap():
    return cap_body()


@model
def powerboard_box_cap_upside_down():
    """Cap posed for printing: flat top on the bed, lip up."""
    return bd.Pos(0, 0, IN_Z + CAP_T) * bd.Rot(180, 0, 0) * cap_body()


@model
def powerboard_enclosure():
    box = powerboard_box().shape
    cap = powerboard_cap().shape
    return bd.Compound(children=[box, cap], label="enclosure")


if __name__ == "__main__":
    powerboard_box()
    powerboard_cap()
    powerboard_box_cap_upside_down()
    powerboard_enclosure()
