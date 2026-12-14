#!/usr/bin/env python3
"""
Підставки під модулі ДМРВ, що одним краєм висять у повітрі (v1, 14.12.2026).

За розводкою v7.2 на одному ряду пінів сидять:
  A2 ADS1115 — 10 пінів D18…M18, вільний край у бік рядів 11–17 (з іншого боку ESP32)
  A3 MCP4725 — 6 пінів X26…C'26

Підставка — планка під вільним краєм модуля:
  - стоїть на макетці (з боку деталей), модуль лягає зверху на площадку 3 мм;
  - бортик зовні не дає модулю з'їхати з площадки;
  - знизу посередині виріз-арка, щоб планка не тиснула на виводи й краплі припою;
  - на корпус dmrv-case не впливає: висота ~12 мм, над платою в корпусі 33 мм.
Кріплення: краплею клею або шматком двостороннього скотчу на ніжки
(або без нічого, якщо висота точно в нуль і модуль притискає планку).

Запуск: pip install manifold3d trimesh numpy; python3 dmrv_supports.py
Усі розміри в мм. ЗАМІРЯТИ й поправити GAP_H для кожного модуля.
"""
import os
import numpy as np
import manifold3d as m3d
import trimesh

# ---------------- ПАРАМЕТРИ ----------------
# GAP_H — від верху макетки до НИЗУ плати модуля біля вільного краю.
# За замовчуванням 11,0 = гніздо PBS 8,5 + пластик штирів 2,5 (НЕ ЗАМІРЯНО).
# EDGE_L — довжина вільного краю модуля (типові розміри, НЕ ЗАМІРЯНО).
MODULES = {
    "ads1115": dict(GAP_H=11.0, EDGE_L=28.0, BASE_IN=5.0),
    "mcp4725": dict(GAP_H=11.0, EDGE_L=18.0, BASE_IN=5.0),
}
PRELOAD = 0.0        # +0,1…0,2 — планка трохи вища, модуль її притискає (тримається без клею)
END_CLEAR = 1.5      # планка коротша за край модуля з кожного боку
SHELF = 3.0          # площадка під модулем (скільки модуля лежить на планці)
LIP_W, LIP_H = 1.2, 1.2   # бортик зовні краю (нижче товщини плати модуля 1,6)
LIP_GAP = 0.3        # зазор між краєм модуля і бортиком
# BASE_IN — ніжка: на скільки заходить під модуль від його краю (менше 3,5 не робити);
# зменшити, якщо під модулем біля краю стоїть деталь (напр. R7 під MCP4725)
FOOT_L = 5.0         # довжина ніжок на кінцях
ARCH_H = 3.0         # висота вирізу знизу посередині (0 = без вирізу)
# -------------------------------------------

M = m3d.Manifold
CS = m3d.CrossSection


def support(gap_h, edge_l, base_in):
    BASE_IN = base_in
    h = gap_h + PRELOAD
    L = edge_l - 2 * END_CLEAR
    # профіль (u, v): u=0 — край модуля, модуль при u<0; v — висота від макетки
    u_out = LIP_GAP + LIP_W
    prof = CS([[(-BASE_IN, 0.0), (u_out, 0.0), (u_out, h + LIP_H), (LIP_GAP, h + LIP_H),
                (LIP_GAP, h), (-SHELF, h), (-SHELF, h - 1.0), (-BASE_IN, 2.5)]]) if BASE_IN > SHELF + 0.4 else \
        CS([[(-BASE_IN, 0.0), (u_out, 0.0), (u_out, h + LIP_H), (LIP_GAP, h + LIP_H), (LIP_GAP, h), (-BASE_IN, h)]])
    # витягнути вздовж X: (u, v, w) -> (w, u, v)
    body = M.extrude(prof, L).rotate((90, 0, 0)).rotate((0, 0, 90))
    if ARCH_H > 0 and L > 2 * FOOT_L + 2:
        win = M.cube((L - 2 * FOOT_L, BASE_IN + u_out + 2, ARCH_H)).translate(
            (FOOT_L, -BASE_IN - 1, -0.01))
        body = body - win
    return body


def to_trimesh(man):
    mesh = man.to_mesh()
    return trimesh.Trimesh(vertices=np.asarray(mesh.vert_properties)[:, :3],
                           faces=np.asarray(mesh.tri_verts), process=True)


if __name__ == "__main__":
    out = os.path.dirname(os.path.abspath(__file__))
    for name, p in MODULES.items():
        tm = to_trimesh(support(p["GAP_H"], p["EDGE_L"], p["BASE_IN"]))
        fn = os.path.join(out, f"dmrv_support_{name}.stl")
        tm.export(fn)
        print(f"{name}: watertight={tm.is_watertight} bbox={np.round(tm.extents, 2)} "
              f"volume={tm.volume:.0f} mm3 -> {os.path.basename(fn)}")
