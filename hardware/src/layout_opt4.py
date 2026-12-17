"""Оптимізація компонування макетної плати ДМРВ (схема v0.12): мінімум перетинів перемичок.
Відпал (simulated annealing) за положеннями й поворотами деталей на сітці 24×30."""
import math
import random
import json
import sys

import os
NC, NR = int(os.environ.get('NC', 18)), int(os.environ.get('NR', 24))
SEED = int(sys.argv[1]) if len(sys.argv) > 1 else 1
ITERS = int(sys.argv[2]) if len(sys.argv) > 2 else 60000
random.seed(SEED)

# ---------- посадкові місця: виводи і корпус (відносно опорної точки, до повороту) ----------
FP = {}
FP['R'] = dict(pins={'a': (0, 0), 'b': (4, 0)}, body=(0.9, -0.4, 3.1, 0.4))
FP['D'] = dict(pins={'A': (0, 0), 'K': (4, 0)}, body=(0.9, -0.4, 3.1, 0.4))
FP['JP'] = dict(pins={'1': (0, 0), '2': (0, 1)}, body=(-0.45, -0.45, 0.45, 1.45))
FP['U'] = dict(pins={'IN+': (0, 0), 'IN-': (0, 3), 'OUT+': (6, 0), 'OUT-': (6, 3)}, body=(-0.5, -0.5, 6.5, 3.5))
FP['ADS'] = dict(pins={n: (i, 0) for i, n in enumerate(['VDD', 'GND', 'SCL', 'SDA', 'ADDR', 'ALRT', 'A0', 'A1', 'A2', 'A3'])},
                 body=(-0.6, -0.5, 10.4, 6.2))
FP['MCP'] = dict(pins={n: (i, 0) for i, n in enumerate(['GND', 'VCC', 'SDA', 'SCL', 'GND2', 'OUT'])},
                 body=(-0.6, -0.5, 6.6, 5.5))
# клемник 3×5,08 мм: виводи через 2 отвори, корпус виходить "назовні" (вісь -x до повороту)
# SA1: тумблер ON-OFF-ON, 3 виводи з кроком 2 отвори (≈5 мм), 1 — ДМРВ, 2 — спільний (до ЕБУ), 3 — ЦАП
FP['SW'] = dict(pins={'1': (0, 0), '2': (2, 0), '3': (4, 0)}, body=(-0.8, -1.4, 4.8, 1.4))
FP['T'] = dict(pins={'1': (0, 0), '2': (0, 2), '3': (0, 4)}, body=(-2.1, -1.0, 0.9, 5.0))  # вхід дроту з боку +x

# ESP32 DevKit V1, 30 виводів (WROOM-32), вид з боку деталей, антена вгорі, USB унизу; ряди через 25,4 мм (за замовчуванням)
J2 = ['EN', 'VP', 'VN', 'D34', 'D35', 'D32', 'D33', 'D25', 'D26', 'D27', 'D14', 'D12', 'D13', 'GND', 'VIN']
J3 = ['D23', 'D22', 'TX0', 'RX0', 'D21', 'D19', 'D18', 'D5', 'TX2', 'RX2', 'D4', 'D2', 'D15', 'GND', '3V3']
ROWW = int(os.environ.get('ROWW', 10))
esp_pins = {}
for i, n in enumerate(J2):
    esp_pins[f'L{i+1}'] = (0, i)
for i, n in enumerate(J3):
    esp_pins[f'R{i+1}'] = (ROWW, i)
# корпус 51,5×28,3 мм: антена ≈2,5 кроку за L1, USB ≈3,8 кроку за L15
FP['ESP'] = dict(pins=esp_pins, body=(-0.6 - (10 - ROWW) * 0.0, -2.5, ROWW + 0.6, 17.8))

parts = {
    'A1': 'ESP', 'A2': 'ADS', 'A3': 'MCP', 'U1': 'U',
    'R1': 'R', 'R2': 'R', 'R3': 'R', 'R4': 'R', 'R5': 'R', 'R6': 'R', 'R7': 'R', 'R8': 'R',
    'VD1': 'D', 'SA1': 'SW',
}

NETS = {
    'GND': [('U1', 'IN-'), ('U1', 'OUT-'), ('A1', 'L14'),
            ('A2', 'GND'), ('A2', 'ADDR'), ('A2', 'A2'), ('A2', 'A3'), ('A3', 'GND'), ('A3', 'GND2'),
            ('R2', 'b'), ('R4', 'b'), ('R7', 'b')],
    '+5V': [('U1', 'OUT+'), ('A1', 'L15'), ('A3', 'VCC')],
    '+3V3': [('A1', 'R15'), ('A2', 'VDD'), ('VD1', 'K')],
    'SDA': [('A1', 'R5'), ('A2', 'SDA'), ('A3', 'SDA')],
    'SCL': [('A1', 'R2'), ('A2', 'SCL'), ('A3', 'SCL')],
    'MAP': [('R1', 'b'), ('R2', 'a'), ('A2', 'A0')],
    'REF': [('R3', 'b'), ('R4', 'a'), ('A2', 'A1')],
    'DMRV': [('SA1', '1'), ('R3', 'a')],
    'RPM_MID': [('R5', 'b'), ('R6', 'a')],
    'RPM': [('R6', 'b'), ('R7', 'a'), ('VD1', 'A'), ('A1', 'L4')],
    'DAC_OUT': [('A3', 'OUT'), ('R8', 'a')],
    'G19_R': [('R8', 'b'), ('SA1', '3')],
}
# Зовнішні дроти: припаюються у вільний отвір поруч із ніжкою і з'єднуються з нею краплею припою.
EXT = [
    ('+12 В (через F1)', 'U1', 'IN+'),
    ('Маса датчиків ЕБУ', 'U1', 'IN-'),
    ('MAP: +5 В', 'U1', 'OUT+'),
    ('MAP: маса', 'U1', 'OUT-'),
    ('MAP: сигнал', 'R1', 'a'),
    ('ДМРВ: сигнал', 'SA1', '1'),
    ('RPM', 'R5', 'a'),
    ('G19 → ЕБУ', 'SA1', '2'),
]


NBR = ((1, 0), (-1, 0), (0, 1), (0, -1), (2, 0), (-2, 0), (0, 2), (0, -2))  # 2 — через проміжний отвір


def rot(p, r):
    x, y = p
    for _ in range(r):
        x, y = -y, x
    return x, y


def place(ref, st):
    kind = parts[ref]
    ox, oy, r = st[ref]
    f = FP[kind]
    pins = {}
    for n, p in f['pins'].items():
        dx, dy = rot(p, r)
        pins[n] = (ox + dx, oy + dy)
    b = f['body']
    corners = [rot((b[0], b[1]), r), rot((b[2], b[3]), r), rot((b[0], b[3]), r), rot((b[2], b[1]), r)]
    xs = [ox + c[0] for c in corners]
    ys = [oy + c[1] for c in corners]
    return pins, (min(xs), min(ys), max(xs), max(ys))


def terminal_ok(ref, st):
    """Клемник — уздовж краю, вхід дроту назовні: r0 правий край, r1 низ, r2 лівий, r3 верх."""
    ox, oy, r = st[ref]
    return {0: ox == NC - 1, 1: oy == NR - 1, 2: ox == 0, 3: oy == 0}[r]


def usb_ok(st):
    """Роз'єм USB ESP32 — на краю плати, перед ним нічого."""
    pins, bb = place('A1', st)
    r = st['A1'][2]
    return (r == 0 and bb[3] >= NR - 1.0) or (r == 2 and bb[1] <= 0.0)


PIN_NET = {(r, p): net for net, pl in NETS.items() for (r, p) in pl}


def _pd(a, b, c):
    bx, by = c[0] - b[0], c[1] - b[1]
    L = bx * bx + by * by
    t = 0 if L == 0 else max(0.0, min(1.0, ((a[0] - b[0]) * bx + (a[1] - b[1]) * by) / L))
    return math.hypot(a[0] - b[0] - t * bx, a[1] - b[1] - t * by)


def _sd(p, q, r, s):
    return min(_pd(p, r, s), _pd(q, r, s), _pd(r, p, q), _pd(s, p, q))


ST_ROT = {}


def segs_for(st):
    ST_ROT['SA1'] = st['SA1'][2]
    pos = {}
    bodies = {}
    for ref in parts:
        p, bb = place(ref, st)
        pos[ref] = p
        bodies[ref] = bb
    segs = []
    allp = [(pos[r][p], PIN_NET.get((r, p))) for r in parts for p in pos[r]]
    for net, pl in NETS.items():
        pts = [pos[r][p] for r, p in pl]
        foreign = [q for q, nn in allp if nn != net]
        # MST (Прим) за евклідовою відстанню
        inT = [0]
        rest = list(range(1, len(pts)))
        while rest:
            best = None
            for i in inT:
                for j in rest:
                    d = math.dist(pts[i], pts[j])
                    d += 15 * sum(1 for q in foreign if q not in (pts[i], pts[j]) and _pd(q, pts[i], pts[j]) < 0.45)
                    if best is None or d < best[0]:
                        best = (d, i, j)
            _, i, j = best
            segs.append((net, pts[i], pts[j]))
            inT.append(j)
            rest.remove(j)
    return segs, pos, bodies


def ccw(a, b, c):
    return (c[1] - a[1]) * (b[0] - a[0]) - (b[1] - a[1]) * (c[0] - a[0])


def cross(s, t):
    a, b = s
    c, d = t
    d1, d2, d3, d4 = ccw(a, b, c), ccw(a, b, d), ccw(c, d, a), ccw(c, d, b)
    if d1 == 0 and d2 == 0:      # колінеарні — накладання по довжині теж погано
        ax = (a[0], b[0]) if a[0] != b[0] else (a[1], b[1])
        cx = (c[0], d[0]) if a[0] != b[0] else (c[1], d[1])
        return min(max(ax), max(cx)) - max(min(ax), min(cx)) > 1e-9
    if a in (c, d) or b in (c, d):
        return False
    return (d1 * d2 < 0) and (d3 * d4 < 0)


def seg_hits_pin(seg, pins_all):
    """Перемичка, що проходить точно через чужий вивід, — теж погано."""
    (a, b) = seg[1], seg[2]
    n = 0
    for (p, net) in pins_all:
        if net == seg[0] or p in (a, b):
            continue
        # колінеарність і належність відрізку
        if abs(ccw(a, b, p)) < 1e-9 and min(a[0], b[0]) - 1e-9 <= p[0] <= max(a[0], b[0]) + 1e-9 \
                and min(a[1], b[1]) - 1e-9 <= p[1] <= max(a[1], b[1]) + 1e-9:
            n += 1
    return n




UNDER = ('R', 'D')


def choose_ext(pos, bodies):
    occ = {p for r in parts for p in pos[r].values()}
    out = []
    # SA1: дроти ДМРВ і ЕБУ — паралельно, з одного боку тумблера, через отвір (відступ 2)
    sa = {}
    for (lab, r_, p_) in EXT:
        if r_ == 'SA1':
            sa[p_] = pos['SA1'][p_]
    sa_q = {}
    if sa:
        best_s = None
        for side in (1, -1):
            dd = rot((0, 2 * side), ST_ROT.get('SA1', 0))
            qs_ = {k: (v[0] + dd[0], v[1] + dd[1]) for k, v in sa.items()}
            mids = [(v[0] + dd[0] // 2, v[1] + dd[1] // 2) for v in sa.values()]
            if any(not (0 <= q[0] < NC and 0 <= q[1] < NR) or q in occ for q in qs_.values()):
                continue
            if any(m in occ for m in mids):
                continue
            if any(any(bb[0] < q[0] < bb[2] and bb[1] < q[1] < bb[3] for bb in bodies.values()) for q in qs_.values()):
                continue
            de = sum(min(q[0], NC - 1 - q[0], q[1], NR - 1 - q[1]) for q in qs_.values())
            if best_s is None or de < best_s[0]:
                best_s = (de, qs_)
        if best_s:
            sa_q = best_s[1]
            occ.update(sa_q.values())
    for (lab, r_, p_) in EXT:
        x, y = pos[r_][p_]
        if r_ == 'SA1':
            out.append(sa_q.get(p_))
            continue
        best = None
        for (dx, dy) in NBR:
            q = (x + dx, y + dy)
            if not (0 <= q[0] < NC and 0 <= q[1] < NR) or q in occ:
                continue
            if any(bb[0] < q[0] < bb[2] and bb[1] < q[1] < bb[3] for bb in bodies.values()):
                continue
            if abs(dx) + abs(dy) == 2 and (x + dx // 2, y + dy // 2) in occ:
                continue
            dedge = min(q[0], NC - 1 - q[0], q[1], NR - 1 - q[1]) + (5 if abs(dx) + abs(dy) == 2 else 0)
            if best is None or dedge < best[0]:
                best = (dedge, q)
        q = best[1] if best else None
        if q:
            occ.add(q)
        out.append(q)
    return out


def esp_inner(pos):
    xs = [p[0] for p in pos['A1'].values()]
    ys = [p[1] for p in pos['A1'].values()]
    return (min(xs) + 0.6, min(ys) - 0.4, max(xs) - 0.6, max(ys) + 0.4)


def inside(bb, z):
    return bb[0] >= z[0] and bb[1] >= z[1] and bb[2] <= z[2] and bb[3] <= z[3]


def cost(st, detail=False):
    segs, pos, bodies = segs_for(st)
    zin = esp_inner(pos)
    pen = 0.0
    # межі плати та перекриття корпусів
    refs = list(parts)
    for ref in refs:
        bb = bodies[ref]
        for (x, y) in pos[ref].values():
            if not (0 <= x < NC and 0 <= y < NR):
                pen += 50
        if parts[ref] == 'T':
            if not terminal_ok(ref, st):
                pen += 40
            if bb[0] < -0.95 or bb[1] < -0.95 or bb[2] > NC - 0.05 or bb[3] > NR - 0.05:
                pen += 20
        elif ref == 'A1':
            if not usb_ok(st):
                pen += 40
            if bb[0] < -0.75 or bb[1] < -0.75 or bb[2] > NC - 0.25 or bb[3] > NR - 0.25:
                pen += 20
        elif bb[0] < -0.7 or bb[1] < -0.7 or bb[2] > NC - 0.3 or bb[3] > NR - 0.3:
            pen += 20
    for i in range(len(refs)):
        for j in range(i + 1, len(refs)):
            a, b = bodies[refs[i]], bodies[refs[j]]
            ox = min(a[2], b[2]) - max(a[0], b[0])
            oy = min(a[3], b[3]) - max(a[1], b[1])
            if ox > -0.15 and oy > -0.15:
                pair = {refs[i], refs[j]}
                other = (pair - {'A1'}).pop() if 'A1' in pair else None
                if other and parts[other] in UNDER and inside(bodies[other], zin):
                    pass
                else:
                    pen += 30 + 5 * (ox + oy)
            # чужі виводи під корпусом
        for jref in refs:
            if jref == refs[i]:
                continue
            bb = bodies[refs[i]]
            for (x, y) in pos[jref].values():
                if bb[0] < x < bb[2] and bb[1] < y < bb[3]:
                    if refs[i] == 'A1' and parts[jref] in UNDER and inside(bodies[jref], zin):
                        continue
                    pen += 30
    # усі виводи в різних отворах
    seen = set()
    for ref in refs:
        for p in pos[ref].values():
            if p in seen:
                pen += 50
            seen.add(p)
    occupied = set()
    for ref in refs:
        for p in pos[ref].values():
            occupied.add(p)
    ext_pen = 0.0
    qs = choose_ext(pos, bodies)
    for (lab, r_, p_), q in zip(EXT, qs):
        x, y = pos[r_][p_]
        if q is None:
            pen += 25
            q = (x, y)
        elif math.dist(q, (x, y)) > 1.5:
            ext_pen += 3
        ext_pen += min(q[0], NC - 1 - q[0], q[1], NR - 1 - q[1])
    qd = dict(zip([e[0] for e in EXT], qs))
    if qd.get('ДМРВ: сигнал') and qd.get('G19 → ЕБУ'):
        ext_pen += 0
    nx = 0
    for i in range(len(segs)):
        for j in range(i + 1, len(segs)):
            if segs[i][0] != segs[j][0] and cross((segs[i][1], segs[i][2]), (segs[j][1], segs[j][2])):
                nx += 1
    pins_all = [(pos[r][p], PIN_NET.get((r, p))) for r in refs for p in pos[r]]
    hit = sum(seg_hits_pin(s, pins_all) for s in segs)
    near = 0
    for i in range(len(segs)):
        a_ = segs[i]
        for j in range(i + 1, len(segs)):
            b_ = segs[j]
            if a_[0] == b_[0] or ({a_[1], a_[2]} & {b_[1], b_[2]}):
                continue
            if cross((a_[1], a_[2]), (b_[1], b_[2])):
                continue
            if _sd(a_[1], a_[2], b_[1], b_[2]) < 0.6:
                near += 1
    nearpin = 0
    for s_ in segs:
        for p_, net_ in pins_all:
            if net_ == s_[0] or p_ in (s_[1], s_[2]):
                continue
            if _pd(p_, s_[1], s_[2]) < 0.45:
                nearpin += 1
    length = sum(math.dist(s[1], s[2]) for s in segs)
    c = 1000 * pen + 150 * nx + 120 * hit + 45 * near + 35 * nearpin + length + 2 * ext_pen
    if detail:
        return c, dict(pen=pen, crossings=nx, through_pins=hit, near_pairs=near, near_pins=nearpin, length=round(length, 1), ext_edge=round(ext_pen, 1))
    return c


# ---------- початковий стан: випадковий ----------
st = {'A1': (0, 2, 0)}
for r_ in parts:
    if r_ != 'A1':
        st[r_] = (random.randint(0, NC - 1), random.randint(0, NR - 1), random.randint(0, 3))
import os
if os.environ.get('HAND'):
    st.update({'A1': (0, 8, 0), 'A2': (19, 8, 1), 'A3': (19, 20, 1), 'U1': (0, 1, 0), 'SA1': (9, 1, 0)})
FIX = set(os.environ.get('FIX', '').split(',')) - {''}
if os.environ.get('INIT'):
    st = {k: tuple(v) for k, v in json.load(open(os.environ['INIT']))['state'].items()}
if os.environ.get('T0'):
    pass
print('start', cost(st, True)[1])

cur = cost(st)
best, best_st = cur, dict(st)
T0, T1 = float(os.environ.get('T0', 400.0)), 2.0
refs = [r_ for r_ in parts if r_ not in FIX]
for it in range(ITERS):
    T = T0 * (T1 / T0) ** (it / ITERS)
    ref = random.choice(refs)
    save = dict(st)
    old = st[ref]
    m = random.random()
    if ref == 'A1':
        # ESP32: зсув колонки/рядків і поворот на 0 або 180° (USB до краю)
        if random.random() < 0.5:
            st[ref] = (old[0] + random.randint(-2, 2), old[1] + random.randint(-2, 2), old[2])
        else:
            st[ref] = (random.randint(0, NC - 11), random.randint(3, max(3, NR - 18)), random.choice([0, 2]))
            if st[ref][2] == 2:
                st[ref] = (st[ref][0] + ROWW, st[ref][1] + 14, 2)
    elif m < 0.6:
        st[ref] = (old[0] + random.randint(-3, 3), old[1] + random.randint(-3, 3), old[2])
    elif m < 0.8:
        st[ref] = (old[0], old[1], random.randint(0, 3))
    else:
        st[ref] = (random.randint(0, NC - 1), random.randint(0, NR - 1), random.randint(0, 3))
    # обмін місцями двох однотипних деталей
    if random.random() < 0.08:
        a, b = random.sample([r for r in refs if parts[r] == 'R'], 2)
        st[a], st[b] = st[b], st[a]
    new = cost(st)
    if new <= cur or random.random() < math.exp((cur - new) / T):
        cur = new
        if new < best:
            best, best_st = new, dict(st)
            if it % 50 == 0 or True:
                json.dump(dict(state=best_st, detail=None), open(f'/tmp/lay4_{NC}x{NR}_{SEED}.json', 'w'))
    else:
        st = save

c, d = cost(best_st, True)
print('best', d)
json.dump(dict(state=best_st, detail=d), open(f'/tmp/lay4_{NC}x{NR}_{SEED}.json', 'w'))
