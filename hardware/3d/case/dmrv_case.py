#!/usr/bin/env python3
"""
Параметричний корпус для плати ДМРВ (макетка PY 10x10 см, модулі в гніздах).
Версія 3: кришка на 8 прихованих защіпках усередині корпусу, нічого не виступає за габарит.

Запуск:  pip install manifold3d trimesh numpy
         python3 dmrv_case.py            -> STL у тій самій папці
Усі розміри в мм. Змініть параметри нижче й запустіть знову.

Деталі:
  dmrv_case_base.stl    — основа (друкувати дном донизу, без підтримок)
  dmrv_case_lid.stl     — кришка (друкувати верхом донизу, гребенем і защіпками вгору)
  dmrv_case_gasket.stl  — прокладка з TPU (необов'язково, замість гумового шнура 2 мм)

Як закривати: покласти кришку (гребінь у паз) і натиснути по краях до клацання.
Відкривати: підчепити кришку пальцем у виїмці на торці й потягнути вгору
(защіпки знімні: скіс 45° з обох боків зуба).
"""
import os
import numpy as np
import manifold3d as m3d
import trimesh

# ---------------- ПАРАМЕТРИ ----------------
PCB_X, PCB_Y, PCB_T = 100.0, 100.0, 1.6   # макетка 10x10 см
PCB_GAP = 1.5            # зазор між платою і стінкою
HOLE_INSET = 3.5         # центр отвору кріплення від краю плати (ЗАМІРЯТИ)
HOLE_SCREW_PILOT = 2.5   # отвір у стійці під саморіз M3 (або 4.0 під термовставку M3)
STANDOFF_D = 6.5
STANDOFF_H = 6.0         # висота під платою (дроти й пайка знизу)
ABOVE_PCB = 33.0         # місце над платою: тумблер SA1 MTS-103 з важелем ~31 мм (модулі в гніздах ~16 мм)
CABLE_BAY = 14.0         # відсік для дротів і гайки кабельного вводу з боку дротів

WALL = 4.0               # стінка (у ній паз під ущільнення)
FLOOR = 2.4
CORNER_R_IN = 1.0

GROOVE_W, GROOVE_D = 2.0, 2.5     # паз під шнур 2 мм / TPU-прокладку
TONGUE_W, TONGUE_H = 1.2, 1.0     # гребінь кришки
GASKET_W, GASKET_H = 1.8, 2.0     # друкована прокладка TPU

LID_T = 3.0

# приховані защіпки: пружний язичок звисає з кришки вздовж внутрішньої стінки,
# його зуб заскакує під виступ на стінці основи
SNAP_W = 10.0            # ширина язичка
SNAP_T = 1.8             # товщина язичка
SNAP_DROP = 12.0         # на скільки нижче краю основи низ виступу на стінці
RIB_H = 1.0              # виступ на стінці (наскільки зуб заходить під нього)
SNAP_CLEAR = 0.2         # зазор язичка від виступу
SNAP_GAP_V = 0.15        # зазор зуба під виступом, коли кришка сіла
SNAPS_Y = (40.0, 95.0)   # защіпки на довгих стінках: мм від стінки з вводом
SNAPS_X = (20.0, None)   # на коротких стінках: мм від краю (None = симетрично)
PULL_NOTCH = True        # виїмки знизу на торцях кришки, щоб підчепити її пальцем

GLAND_HOLE = 20.3        # кабельний ввід M20x1,5 (джгут 6–12 мм)
USE_GLAND = True

EARS = True              # вушка кріплення в машині (єдине, що виступає за габарит)
EAR_W, EAR_L, EAR_T, EAR_HOLE = 20.0, 12.0, 4.0, 5.5

SWITCH_HOLE = 0.0        # отвір під тумблер SA1 у кришці (6.2 для MTS-103), 0 = нема
SWITCH_POS = (0.0, 0.0)  # зміщення від центру кришки, мм

SEG = 64
# -------------------------------------------

IN_X = PCB_X + 2 * PCB_GAP + CABLE_BAY
IN_Y = PCB_Y + 2 * PCB_GAP
IN_Z = STANDOFF_H + PCB_T + ABOVE_PCB
BASE_H = FLOOR + IN_Z
ZR = BASE_H - SNAP_DROP              # низ виступу на стінці
CS = m3d.CrossSection
M = m3d.Manifold


def rrect(x0, y0, x1, y1, r):
    cs = CS.square((x1 - x0 - 2 * r, y1 - y0 - 2 * r)).translate((x0 + r, y0 + r))
    return cs.offset(r, m3d.JoinType.Round, 2.0, SEG)


def inner_off(d):
    return rrect(-d, -d, IN_X + d, IN_Y + d, CORNER_R_IN + d)


def ext(cs, h, z=0.0):
    return M.extrude(cs, h).translate((0, 0, z))


def cyl(r, h, x, y, z=0.0):
    return M.cylinder(h, r, r, SEG).translate((x, y, z))


def box(x0, y0, z0, x1, y1, z1):
    return M.cube((x1 - x0, y1 - y0, z1 - z0)).translate((x0, y0, z0))


def profile_x(cs2d, length):
    """2D-профіль (u, v) витягнути вздовж X: (u, v, w) -> (w, u, v)."""
    return M.extrude(cs2d, length).rotate((90, 0, 0)).rotate((0, 0, 90))


def teardrop(r):
    c = CS.circle(r, SEG)
    k = r * np.sqrt(2)
    tri = CS([[(-r / np.sqrt(2), r / np.sqrt(2)), (r / np.sqrt(2), r / np.sqrt(2)), (0.0, k)]])
    cap = CS.square((2 * r + 2, 2 * r + 0.6)).translate((-r - 1, -r))
    return (c + tri) ^ cap


# --- защіпки: локальна система x=w (уздовж стінки, центр 0), y=u (від внутрішньої стінки всередину), z
def snap_places():
    pl = []
    for p in SNAPS_Y:
        pl += [("-Y", p), ("+Y", p)]
    a = SNAPS_X[0]
    b = IN_Y - a if SNAPS_X[1] is None else SNAPS_X[1]
    for p in (a, b):
        pl += [("-X", p), ("+X", p)]
    return pl


def place(local, side, pos):
    if side == "-Y":
        return local.translate((pos, 0, 0))
    if side == "+Y":
        return local.rotate((0, 0, 180)).translate((pos, IN_Y, 0))
    if side == "-X":
        return local.rotate((0, 0, -90)).translate((0, pos, 0))
    if side == "+X":
        return local.rotate((0, 0, 90)).translate((IN_X, pos, 0))
    raise ValueError(side)


def rib_local():
    """Виступ на стінці основи: знизу скіс 45° (друк без підтримок, кришка знімається), зверху захід 45°."""
    h = RIB_H
    p = CS([[(-0.6, ZR - h - 0.6), (0.0, ZR - h), (h, ZR), (h, ZR + 0.3),
             (0.0, ZR + 0.3 + h), (-0.6, ZR + 0.9 + h)]])
    return profile_x(p, SNAP_W + 2).translate((-(SNAP_W + 2) / 2, 0, 0))


def snap_local():
    """Язичок кришки в положенні складання (кришка лежить на основі)."""
    h, t, g = RIB_H, SNAP_T, SNAP_GAP_V
    u0 = h + SNAP_CLEAR                          # бік язичка, звернений до стінки
    tip = 0.2                                    # кінчик зуба від стінки
    top = lambda u: ZR - h + u - g               # верх зуба паралельний скосу виступу
    bot_tip = top(tip) - 0.3
    bot_root = bot_tip - (u0 - tip)              # низ зуба — захід 45°
    arm = CS.square((t, BASE_H + 0.5 - (bot_root - 0.6))).translate((u0, bot_root - 0.6))
    nose = CS([[(u0 + 0.01, top(u0)), (tip, top(tip)), (tip, bot_tip), (u0 + 0.01, bot_root)]])
    return profile_x(arm + nose, SNAP_W).translate((-SNAP_W / 2, 0, 0))


def build_base():
    body = ext(inner_off(WALL), BASE_H)
    body = body - ext(inner_off(0), IN_Z + 1, FLOOR)
    groove = inner_off(1.0 + GROOVE_W) - inner_off(1.0)
    body = body - ext(groove, GROOVE_D + 0.01, BASE_H - GROOVE_D)
    # стійки під плату
    x0, y0 = CABLE_BAY + PCB_GAP, PCB_GAP
    for (x, y) in [(x0 + HOLE_INSET, y0 + HOLE_INSET), (x0 + PCB_X - HOLE_INSET, y0 + HOLE_INSET),
                   (x0 + HOLE_INSET, y0 + PCB_Y - HOLE_INSET), (x0 + PCB_X - HOLE_INSET, y0 + PCB_Y - HOLE_INSET)]:
        body = body + cyl(STANDOFF_D / 2, STANDOFF_H + 0.01, x, y, FLOOR - 0.01)
        body = body - cyl(HOLE_SCREW_PILOT / 2, STANDOFF_H + 0.5, x, y, FLOOR + 1.0)
    # виступи під защіпки на внутрішній стінці
    for side, pos in snap_places():
        body = body + place(rib_local(), side, pos)
    # кабельний ввід і місток під стяжку
    if USE_GLAND:
        cy, cz = IN_Y / 2, FLOOR + IN_Z / 2 - 1.5
        body = body - profile_x(teardrop(GLAND_HOLE / 2), WALL + 2).translate((-WALL - 1, cy, cz))
        bx = CABLE_BAY * 0.7
        bridge = box(bx - 2.5, cy - 6, FLOOR - 0.01, bx + 2.5, cy + 6, FLOOR + 5)
        tunnel = box(bx - 2.6, cy - 7, FLOOR + 0.8, bx + 2.6, cy + 7, FLOOR + 3.0)
        body = body + (bridge - tunnel)
    if EARS:
        for side in (-1, 1):
            yb = -WALL if side < 0 else IN_Y + WALL
            ear = rrect(IN_X / 2 - EAR_W / 2, 0, IN_X / 2 + EAR_W / 2, EAR_L + 3, 3)
            ear = ear + CS.square((EAR_W, 3)).translate((IN_X / 2 - EAR_W / 2, 0))
            ear = ear.mirror((0, 1)).translate((0, yb + 1.0)) if side < 0 else ear.translate((0, yb - 1.0))
            e = ext(ear, EAR_T)
            hy = (yb - EAR_L / 2 - 1.0) if side < 0 else (yb + EAR_L / 2 + 1.0)
            body = body + (e - cyl(EAR_HOLE / 2, EAR_T + 1, IN_X / 2, hy, -0.5))
    return body


def build_lid_assembled():
    """Кришка в положенні складання: плита над основою, гребінь і защіпки вниз."""
    lid = ext(inner_off(WALL), LID_T, BASE_H)
    tongue = inner_off(1.0 + GROOVE_W / 2 + TONGUE_W / 2) - inner_off(1.0 + GROOVE_W / 2 - TONGUE_W / 2)
    lid = lid + ext(tongue, TONGUE_H + 0.01, BASE_H - TONGUE_H)
    for side, pos in snap_places():
        lid = lid + place(snap_local(), side, pos)
    if PULL_NOTCH:   # виїмка знизу на торцях, поза ущільненням
        for x0, x1 in ((-WALL - 1, -WALL + 1.2), (IN_X + WALL - 1.2, IN_X + WALL + 1)):
            lid = lid - box(x0, IN_Y / 2 - 9, BASE_H - 0.01, x1, IN_Y / 2 + 9, BASE_H + 1.6)
    if SWITCH_HOLE > 0:
        lid = lid - cyl(SWITCH_HOLE / 2, LID_T + 2, IN_X / 2 + SWITCH_POS[0], IN_Y / 2 + SWITCH_POS[1], BASE_H - 1)
    return lid


def build_lid():
    """Кришка для друку: верх на столі, гребінь і защіпки вгору."""
    return build_lid_assembled().mirror((0, 0, 1)).translate((0, 0, BASE_H + LID_T))


def build_gasket():
    mid = 1.0 + GROOVE_W / 2
    return ext(inner_off(mid + GASKET_W / 2) - inner_off(mid - GASKET_W / 2), GASKET_H)


def to_trimesh(man):
    mesh = man.to_mesh()
    return trimesh.Trimesh(vertices=np.asarray(mesh.vert_properties)[:, :3],
                           faces=np.asarray(mesh.tri_verts), process=True)


def check_fit(base):
    """Перевірка складання: об'єми перетинів (мм³)."""
    la = build_lid_assembled()
    print(f"  основа ∩ кришка (сіла): {(base ^ la).volume():.3f} мм³ (має бути 0)")
    for dz in (0.5, 1.0, 1.5):
        print(f"  кришка вище на {dz} мм: ∩ {(base ^ la.translate((0, 0, dz))).volume():.1f} мм³"
              f" (>0 — зуб іде по виступу, язичок пружинить)")
    print(f"  язички всередині: {RIB_H + SNAP_CLEAR + SNAP_T:.1f} мм від стінки, "
          f"від {ZR - RIB_H - 2.5:.1f} мм до краю {BASE_H:.1f} мм (висота від дна зовні)")


if __name__ == "__main__":
    out = os.path.dirname(os.path.abspath(__file__))
    base, lid = build_base(), build_lid()
    parts = {"dmrv_case_base": base, "dmrv_case_lid": lid, "dmrv_case_gasket": build_gasket()}
    for name, man in parts.items():
        tm = to_trimesh(man)
        tm.export(os.path.join(out, name + ".stl"))
        print(f"{name}: watertight={tm.is_watertight} volume={tm.volume/1000:.1f} cm3 "
              f"bbox={np.round(tm.extents, 1)}")
    print(f"Внутрішній простір: {IN_X:.1f} x {IN_Y:.1f} x {IN_Z:.1f} мм")
    check_fit(base)
