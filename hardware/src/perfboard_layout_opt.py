"""Оптимізація компонування макетної плати ДМРВ (схема v0.12): мінімум перетинів перемичок.
Відпал (simulated annealing) за положеннями й поворотами деталей на сітці 24×30."""
import math
import random
import json
import sys

NC, NR = 24, 30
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
FP['T'] = dict(pins={'1': (0, 0), '2': (0, 2), '3': (0, 4)}, body=(-2.1, -1.0, 0.9, 5.0))  # вхід дроту з боку +x

J2 = ['3V3', 'EN', 'VP', 'VN', 'IO34', 'IO35', 'IO32', 'IO33', 'IO25', 'IO26', 'IO27',
      'IO14', 'IO12', 'GND', 'IO13', 'D2', 'D3', 'CMD', '5V']
J3 = ['GND', 'IO23', 'IO22', 'TX', 'RX', 'IO21', 'GND', 'IO19', 'IO18', 'IO5', 'IO17',
      'IO16', 'IO4', 'IO0', 'IO2', 'IO15', 'D1', 'D0', 'CLK']
esp_pins = {}
for i, n in enumerate(J2):
    esp_pins[f'L{i+1}'] = (0, i)
for i, n in enumerate(J3):
    esp_pins[f'R{i+1}'] = (10, i)
# корпус: антена ~2,1 отвору за L1, USB ~1,3 отвору за L19
FP['ESP'] = dict(pins=esp_pins, body=(-0.6, -2.1, 10.6, 19.3))

parts = {
    'A1': 'ESP', 'A2': 'ADS', 'A3': 'MCP', 'U1': 'U',
    'X1a': 'T', 'X2': 'T', 'X1b': 'T',
    'R1': 'R', 'R2': 'R', 'R3': 'R', 'R4': 'R', 'R5': 'R', 'R6': 'R', 'R7': 'R', 'R8': 'R',
    'VD1': 'D', 'JP2': 'JP',
}

NETS = {
    '+12V': [('X1a', '1'), ('U1', 'IN+')],
    'GND': [('X1a', '3'), ('U1', 'IN-'), ('U1', 'OUT-'), ('A1', 'L14'), ('A1', 'R1'),
            ('A2', 'GND'), ('A2', 'ADDR'), ('A2', 'A2'), ('A2', 'A3'), ('A3', 'GND'), ('A3', 'GND2'),
            ('X2', '2'), ('R2', 'b'), ('R4', 'b'), ('R7', 'b')],
    '+5V': [('U1', 'OUT+'), ('A1', 'L19'), ('A3', 'VCC'), ('X2', '1')],
    '+3V3': [('A1', 'L1'), ('A2', 'VDD'), ('VD1', 'K')],
    'SDA': [('A1', 'R6'), ('A2', 'SDA'), ('A3', 'SDA')],
    'SCL': [('A1', 'R3'), ('A2', 'SCL'), ('A3', 'SCL')],
    'MAP_IN': [('X2', '3'), ('R1', 'a')],
    'MAP': [('R1', 'b'), ('R2', 'a'), ('A2', 'A0')],
    'REF_IN': [('X1b', '2'), ('R3', 'a')],
    'REF': [('R3', 'b'), ('R4', 'a'), ('A2', 'A1')],
    'RPM_IN': [('X1b', '1'), ('R5', 'a')],
    'RPM_MID': [('R5', 'b'), ('R6', 'a')],
    'RPM': [('R6', 'b'), ('R7', 'a'), ('VD1', 'A'), ('A1', 'L5')],
    'DAC_OUT': [('A3', 'OUT'), ('R8', 'a')],
    'G19_R': [('R8', 'b'), ('JP2', '1')],
    'G19': [('JP2', '2'), ('X1b', '3')],
}
# клемник X1a: 1 +12В, 2 н/п, 3 GND; X1b: 1 RPM, 2 ДМРВ, 3 G19 (X1:4–6); X2: 1 +5V, 2 GND, 3 MAP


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


def segs_for(st):
    pos = {}
    bodies = {}
    for ref in parts:
        p, bb = place(ref, st)
        pos[ref] = p
        bodies[ref] = bb
    segs = []
    for net, pl in NETS.items():
        pts = [pos[r][p] for r, p in pl]
        # MST (Прим) за евклідовою відстанню
        inT = [0]
        rest = list(range(1, len(pts)))
        while rest:
            best = None
            for i in inT:
                for j in rest:
                    d = math.dist(pts[i], pts[j])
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


PIN_NET = {(r, p): net for net, pl in NETS.items() for (r, p) in pl}


def cost(st, detail=False):
    segs, pos, bodies = segs_for(st)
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
                pen += 30 + 5 * (ox + oy)
            # чужі виводи під корпусом
        for jref in refs:
            if jref == refs[i]:
                continue
            bb = bodies[refs[i]]
            for (x, y) in pos[jref].values():
                if bb[0] < x < bb[2] and bb[1] < y < bb[3]:
                    pen += 30
    # усі виводи в різних отворах
    seen = set()
    for ref in refs:
        for p in pos[ref].values():
            if p in seen:
                pen += 50
            seen.add(p)
    nx = 0
    for i in range(len(segs)):
        for j in range(i + 1, len(segs)):
            if segs[i][0] != segs[j][0] and cross((segs[i][1], segs[i][2]), (segs[j][1], segs[j][2])):
                nx += 1
    pins_all = [(pos[r][p], PIN_NET.get((r, p))) for r in refs for p in pos[r]]
    hit = sum(seg_hits_pin(s, pins_all) for s in segs)
    length = sum(math.dist(s[1], s[2]) for s in segs)
    c = 1000 * pen + 100 * nx + 120 * hit + length
    if detail:
        return c, dict(pen=pen, crossings=nx, through_pins=hit, length=round(length, 1))
    return c


# ---------- початковий стан: компонування v1.1 ----------
st = {
    'A1': (1, 10, 0), 'A2': (13, 1, 0), 'A3': (13, 10, 0), 'U1': (1, 4, 0),
    'X1a': (1, 0, 3), 'X2': (23, 10, 0), 'X1b': (23, 18, 0),
    'R1': (13, 17, 0), 'R2': (13, 19, 0), 'R3': (13, 21, 0), 'R4': (13, 23, 0),
    'R5': (13, 25, 0), 'R6': (13, 27, 0), 'R7': (20, 23, 1), 'R8': (14, 15, 0),
    'VD1': (19, 22, 3), 'JP2': (20, 15, 0),
}
import os
if os.environ.get('INIT'):
    st = {k: tuple(v) for k, v in json.load(open(os.environ['INIT']))['state'].items()}
if os.environ.get('T0'):
    pass
print('start', cost(st, True)[1])

cur = cost(st)
best, best_st = cur, dict(st)
T0, T1 = float(os.environ.get('T0', 400.0)), 2.0
refs = list(parts)
for it in range(ITERS):
    T = T0 * (T1 / T0) ** (it / ITERS)
    ref = random.choice(refs)
    save = dict(st)
    old = st[ref]
    m = random.random()
    if ref == 'A1':
        # ESP32: зсув колонки/рядків і поворот на 0 або 180° (USB до краю)
        st[ref] = (random.randint(0, 13), random.randint(1, 10), random.choice([0, 2]))
        if st[ref][2] == 2:
            st[ref] = (st[ref][0] + 10, st[ref][1] + 18, 2)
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
    else:
        st = save

c, d = cost(best_st, True)
print('best', d)
json.dump(dict(state=best_st, detail=d), open(f'/tmp/lay_{SEED}.json', 'w'))
