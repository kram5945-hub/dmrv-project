"""Розводка макетної плати «доріжками» з одножильного дроту (знизу), лише горизонтально/вертикально.
Правило: між доріжками різних кіл — щонайменше один вільний отвір (не сусідні по горизонталі/вертикалі).
Де розвести не вдається — ізольована перемичка зверху (стрибок по прямій)."""
import heapq
import math
import json
import os
import random
import sys

exec(open('/home/claude/layout_opt4.py').read().split('# ---------- початковий стан')[0].split('PIN_NET =')[0]
     .replace("NC, NR = int(os.environ.get('NC', 18)), int(os.environ.get('NR', 24))", 'NC, NR = int(os.environ.get("WNC", 34)), int(os.environ.get("WNR", 32))'))

FP['PAD'] = dict(pins={'1': (0, 0)}, body=(-0.4, -0.4, 0.4, 0.4))
# DC-DC U1: модуль на MP1584EN (HW-133A~F), вид зверху: вхід ліворуч, вихід праворуч, «−» угорі, «+» унизу;
# кожен контакт — 2 отвори (внутрішньо з'єднані), контакти розставлено по сітці 2,54 мм (перевірено фото на макетці)
FP['U'] = dict(pins={'IN-': (0, 0), 'IN-2': (0, 1), 'IN+': (0, 6), 'IN+2': (0, 5),
                     'OUT-': (8, 0), 'OUT-2': (8, 1), 'OUT+': (8, 6), 'OUT+2': (8, 5)},
               body=(-0.45, -0.45, 8.45, 6.45))
TWIN = {('U1', 'IN-2'): ('U1', 'IN-'), ('U1', 'IN+2'): ('U1', 'IN+'),
        ('U1', 'OUT-2'): ('U1', 'OUT-'), ('U1', 'OUT+2'): ('U1', 'OUT+')}
PADS = {  # зовнішні дроти: окремі отвори-контакти на лівому краю
    'P12': ('+12 В (через F1)', 1), 'PGE': ('Маса датчиків ЕБУ', 4), 'PM5': ('MAP: +5 В (контакт C)', 6),
    'PMS': ('MAP: сигнал (контакт B)', 8), 'PMG': ('MAP: маса (контакт A)', 10), 'PDM': ('ДМРВ: сигнал', 16),
    'PEC': ('G19 → ЕБУ', 18), 'PRP': ('RPM', 27),
    'PLS': ('λ: сигнал зонда', 20),
}
parts = dict(parts)
parts['R9'] = 'R'
for k in PADS:
    parts[k] = 'PAD'

PLACE = json.load(open(os.environ['START']))['place'] if os.environ.get('START') else {
    'A1': (33, 18, 2), 'A2': (19, 8, 1), 'A3': (19, 20, 1), 'U1': (3, 1, 0),
    'SA1': (3, 16, 1),
    'R1': (2, 8, 0), 'R2': (7, 8, 1), 'R3': (6, 16, 0), 'R4': (11, 16, 1),
    'R5': (2, 27, 0), 'R6': (7, 27, 0), 'R7': (12, 27, 1), 'VD1': (14, 28, 0), 'R8': (12, 22, 2),
}
PLACE = {k: tuple(v) for k, v in PLACE.items()}
for k, (_, y) in PADS.items():
    PLACE.setdefault(k, (0, y, 0))

NETS = {
    'GND': [('U1', 'IN-'), ('U1', 'OUT-'), ('PGE', '1'), ('PMG', '1'), ('A1', 'R14'),
            ('A2', 'GND'), ('A2', 'ADDR'), ('A3', 'GND'),   # A2/A3 ADS1115 не підключені; другий GND MCP4725 — внутрішньо (v0.17)
            ('R2', 'b'), ('R4', 'b'), ('R7', 'b')],
    '+12V': [('P12', '1'), ('U1', 'IN+')],
    '+5V': [('U1', 'OUT+'), ('A1', 'L15'), ('A3', 'VCC'), ('PM5', '1')],
    '+3V3': [('A1', 'R15'), ('A2', 'VDD'), ('VD1', 'K')],
    'SDA': [('A1', 'R5'), ('A2', 'SDA'), ('A3', 'SDA')],
    'SCL': [('A1', 'R2'), ('A2', 'SCL'), ('A3', 'SCL')],
    'MAP_IN': [('PMS', '1'), ('R1', 'a')],
    'MAP': [('R1', 'b'), ('R2', 'a'), ('A2', 'A0')],
    'REF': [('R3', 'b'), ('R4', 'a'), ('A2', 'A1')],
    'DMRV': [('PDM', '1'), ('SA1', '1'), ('R3', 'a')],
    'ECU': [('PEC', '1'), ('SA1', '2')],
    'RPM_IN': [('PRP', '1'), ('R5', 'a')],
    'RPM_MID': [('R5', 'b'), ('R6', 'a')],
    'RPM': [('R6', 'b'), ('R7', 'a'), ('VD1', 'A'), ('A1', 'L4')],
    'DAC_OUT': [('A3', 'OUT'), ('R8', 'a')],
    'G19_R': [('R8', 'b'), ('SA1', '3')],
    'LAM_IN': [('PLS', '1'), ('R9', 'a')],
    'LAM': [('R9', 'b'), ('A2', 'A2')],
}

DIRS = [(1, 0), (-1, 0), (0, 1), (0, -1)]
JUMP_MIN, JUMP_MAX, JUMP_COST, BEND = 2, 7, 400, 2
ADJ_PEN = 4   # доріжки впритул дозволені (рішення власника), але з штрафом — лише де потрібно
ESC_PEN = 0
# Перемички — ізольований дріт ЗНИЗУ (поверх доріжок): зверху лише деталі й гнізда.
JUMP_BOTTOM = True


def positions(place):
    pos, bodies = {}, {}
    for ref in parts:
        st_ = {ref: place[ref]}
        p_, bb = place_fn(ref, st_)
        pos[ref], bodies[ref] = p_, bb
    return pos, bodies


def place_fn(ref, st_):
    kind = parts[ref]
    ox, oy, r = st_[ref]
    f = FP[kind]
    pins = {}
    for n, p in f['pins'].items():
        dx, dy = rot(p, r)
        pins[n] = (ox + dx, oy + dy)
    b = f['body']
    cs = [rot((b[0], b[1]), r), rot((b[2], b[3]), r), rot((b[0], b[3]), r), rot((b[2], b[1]), r)]
    xs = [ox + c[0] for c in cs]
    ys = [oy + c[1] for c in cs]
    return pins, (min(xs), min(ys), max(xs), max(ys))


def route(place, order, rnd=None):
    pos, bodies = positions(place)
    owner = {}
    for ref in parts:
        for pn, p in pos[ref].items():
            if p in owner:
                return None
            owner[p] = 'NC'
    for net, pl in NETS.items():
        for (r_, p_) in pl:
            owner[pos[r_][p_]] = net
    for (r_, p_), main in TWIN.items():
        owner[pos[r_][p_]] = owner[pos[main[0]][main[1]]]
    for p in owner:
        if not (0 <= p[0] < NC and 0 <= p[1] < NR):
            return None
    pinset = set(owner)
    undermod = set()
    for ref_, k_ in parts.items():
        if k_ in ('ESP', 'ADS', 'MCP', 'U'):
            bb = bodies[ref_]
            for x_ in range(int(math.floor(bb[0])), int(math.ceil(bb[2])) + 1):
                for y_ in range(int(math.floor(bb[1])), int(math.ceil(bb[3])) + 1):
                    if bb[0] - 0.3 < x_ < bb[2] + 0.3 and bb[1] - 0.3 < y_ < bb[3] + 0.3:
                        undermod.add((x_, y_))

    def ok(c, net):
        if not (0 <= c[0] < NC and 0 <= c[1] < NR):
            return False
        o = owner.get(c)
        if o is not None and o != net:
            return False
        if o == net:
            return True
        for d in DIRS:   # поруч із чужим виводом (у т. ч. незадіяним) — ні; поруч із чужою доріжкою — можна
            q = (c[0] + d[0], c[1] + d[1])
            if q in pinset and owner.get(q) != net:
                return False
        return True

    # штраф за займання виходів ще не розведених чужих виводів (щоб не замуровувати їх)
    esc = {}
    for net_, pl_ in NETS.items():
        for (r_, p_) in pl_:
            p = pos[r_][p_]
            for d in DIRS:
                e = (p[0] + d[0], p[1] + d[1])
                if e in owner:
                    continue
                for c2 in [e] + [(e[0] + dd[0], e[1] + dd[1]) for dd in DIRS]:
                    esc.setdefault(c2, set()).add(net_)
    routed = set()
    failed_nets = []
    traces = {n: [] for n in NETS}   # (a, b) суміжні клітинки — дріт знизу
    jumps = {n: [] for n in NETS}    # (a, b) — ізольована перемичка зверху
    fails = 0
    total = 0
    for net in order:
        routed_mark = routed.add
        terms = [pos[r_][p_] for (r_, p_) in NETS[net]]
        tree = {terms[0]}
        rest = set(terms[1:]) - tree
        while rest:
            # мульти-джерельний A*
            pq = []
            best = {}
            for s in tree:
                for di in range(4):
                    best[(s, di)] = 0
                    heapq.heappush(pq, (min(abs(s[0] - t[0]) + abs(s[1] - t[1]) for t in rest), 0, s, di, None))
            prev = {}
            found = None
            while pq:
                f_, g, c, di, _ = heapq.heappop(pq)
                if best.get((c, di), 1e9) < g:
                    continue
                if c in rest:
                    found = (c, di)
                    break
                for nd, d in enumerate(DIRS):
                    for L in [1] + list(range(JUMP_MIN, JUMP_MAX + 1)):
                        n_ = (c[0] + d[0] * L, c[1] + d[1] * L)
                        if not ok(n_, net):
                            continue
                        if L > 1 and any((c[0] + d[0] * k, c[1] + d[1] * k) in pinset for k in range(1, L)):
                            break   # ізольована перемичка знизу не лягає на пайки чужих виводів
                        if L == 1:
                            cost = 1 + (BEND if nd != di and c not in tree else 0)
                            if owner.get(n_) != net:
                                cost += ADJ_PEN * sum(1 for dd in DIRS if owner.get((n_[0] + dd[0], n_[1] + dd[1])) not in (None, net))
                            if n_ in esc and any(m != net and m not in routed for m in esc[n_]):
                                cost += ESC_PEN
                        else:
                            if c not in tree and owner.get(c) != net and False:
                                pass
                            cost = JUMP_COST + L
                        # не заходити у чужий вивід/клітинку (ok вже перевірив); кінцеві точки стрибка — вільні
                        ng = g + cost
                        key = (n_, nd)
                        if ng < best.get(key, 1e9):
                            best[key] = ng
                            prev[key] = ((c, di), L)
                            h = min(abs(n_[0] - t[0]) + abs(n_[1] - t[1]) for t in rest)
                            heapq.heappush(pq, (ng + h, ng, n_, nd, None))
            if not found:
                fails += 1
                failed_nets.append(net)
                rest.pop()
                continue
            # відновити шлях
            key = found
            path = []
            while key in prev:
                (pk, L) = prev[key]
                path.append((pk[0], key[0], L))
                key = pk
            for a, b, L in path:
                owner[a] = net
                owner[b] = net
                if L == 1:
                    traces[net].append((a, b))
                    total += 1
                else:
                    jumps[net].append((a, b))
                    total += L
                tree.add(a)
                tree.add(b)
            rest.discard(found[0])
            tree.add(found[0])
        routed.add(net)
    nj = sum(len(v) for v in jumps.values())
    adj = 0
    for c_, o_ in owner.items():
        if c_ in pinset:
            continue
        for dd in DIRS[:2] + DIRS[2:]:
            q_ = (c_[0] + dd[0], c_[1] + dd[1])
            o2 = owner.get(q_)
            if o2 is not None and o2 != o_:
                adj += 1
    return dict(fails=fails, jumps=nj, length=total, traces=traces, jumpers=jumps, pos=pos, bodies=bodies,
                failed=failed_nets, order=list(order), adj=adj)


def route_adapt(place, order, passes=6):
    """Повторна розводка: кола, що не розвелися, переносяться на початок черги."""
    best = None
    order = list(order)
    for _ in range(passes):
        r = route(place, order)
        if r is None:
            return None
        if best is None or score(r) < score(best):
            best = r
        if not r['failed']:
            break
        f = [n for n in order if n in set(r['failed'])]
        order = f + [n for n in order if n not in set(r['failed'])]
    return best


def score(r):
    return r['fails'] * 10000 + r['jumps'] * 1000 + r['length'] + 3 * r.get('adj', 0)


if __name__ == '__main__':
    tries = int(os.environ.get('TRIES', 300))
    random.seed(int(os.environ.get('SEED', 1)))
    best = None
    nets = list(NETS)
    base = sorted(nets, key=lambda n: -len(NETS[n]))
    for t in range(tries):
        order = base[:] if t == 0 else random.sample(nets, len(nets))
        r = route_adapt(PLACE, order)
        if r is None:
            print('placement invalid')
            break
        if best is None or score(r) < score(best[0]):
            best = (r, order)
            print(t, 'fails', r['fails'], 'jumps', r['jumps'], 'len', r['length'], flush=True)
    r, order = best
    order = r['order']
    out = os.environ.get('OUT', '/tmp/wr_best.json')
    json.dump(dict(place={k: list(v) for k, v in PLACE.items()}, order=order,
                   fails=r['fails'], jumps=r['jumps'], length=r['length']), open(out, 'w'), ensure_ascii=False)


def route_nego(place, iters=40, jump_cost=60, seed=0):
    """Узгоджена розводка (PathFinder): конфлікти спершу дозволені зі штрафом, що зростає."""
    rng = random.Random(seed)
    pos, bodies = positions(place)
    fixed = {}
    for ref in parts:
        for pn, p in pos[ref].items():
            fixed[p] = 'NC'
    for net, pl in NETS.items():
        for (r_, p_) in pl:
            fixed[pos[r_][p_]] = net
    hard = {}   # клітинки, заборонені для кола (чужий вивід або сусід чужого виводу)

    def hard_bad(c, net):
        if not (0 <= c[0] < NC and 0 <= c[1] < NR):
            return True
        o = fixed.get(c)
        if o is not None and o != net:
            return True
        if o == net:
            return False
        for d in DIRS:
            o2 = fixed.get((c[0] + d[0], c[1] + d[1]))
            if o2 is not None and o2 != net:
                return True
        return False

    hist = {}
    usage = {}          # клітинка -> {коло: кількість}
    paths = {n: ([], []) for n in NETS}   # (кроки, стрибки)

    def add(net, cells, sign):
        for c in cells:
            d = usage.setdefault(c, {})
            d[net] = d.get(net, 0) + sign
            if d[net] <= 0:
                del d[net]

    def cells_of(net):
        s = set()
        for a, b in paths[net][0] + paths[net][1]:
            s.add(a)
            s.add(b)
        return {c for c in s if c not in fixed}

    def conflict(c, net):
        k = sum(1 for n in usage.get(c, {}) if n != net)
        for d in DIRS:
            k += sum(1 for n in usage.get((c[0] + d[0], c[1] + d[1]), {}) if n != net)
        return k

    pres = 0.5
    order = sorted(NETS, key=lambda n: -len(NETS[n]))
    for it in range(iters):
        rng.shuffle(order)
        for net in order:
            add(net, cells_of(net), -1)
            terms = [pos[r_][p_] for (r_, p_) in NETS[net]]
            tree = {terms[0]}
            rest = set(terms[1:]) - tree
            steps, jumps = [], []
            while rest:
                pq = []
                best = {}
                for s in tree:
                    best[(s, -1)] = 0
                    heapq.heappush(pq, (0, 0, s, -1))
                prev = {}
                found = None
                while pq:
                    f_, g, c, di = heapq.heappop(pq)
                    if best.get((c, di), 1e18) < g:
                        continue
                    if c in rest:
                        found = (c, di)
                        break
                    for nd, d in enumerate(DIRS):
                        for L in [1] + list(range(JUMP_MIN, JUMP_MAX + 1)):
                            n_ = (c[0] + d[0] * L, c[1] + d[1] * L)
                            if hard_bad(n_, net):
                                continue
                            cc = 1 + hist.get(n_, 0) + pres * conflict(n_, net) * 10
                            if L == 1:
                                cost = cc + (BEND if (di != -1 and nd != di) else 0)
                            else:
                                cost = cc + jump_cost + L
                            ng = g + cost
                            key = (n_, nd)
                            if ng < best.get(key, 1e18):
                                best[key] = ng
                                prev[key] = ((c, di), L)
                                h = min(abs(n_[0] - t[0]) + abs(n_[1] - t[1]) for t in rest)
                                heapq.heappush(pq, (ng + h, ng, n_, nd))
                if not found:
                    rest.pop()
                    continue
                key = found
                while key in prev:
                    (pk, L) = prev[key]
                    (steps if L == 1 else jumps).append((pk[0], key[0]))
                    tree.add(pk[0])
                    tree.add(key[0])
                    key = pk
                rest.discard(found[0])
                tree.add(found[0])
            paths[net] = (steps, jumps)
            add(net, cells_of(net), +1)
        # конфлікти
        nconf = 0
        for c, d in usage.items():
            nets_here = set(d)
            for dd in DIRS:
                nets_here |= set(usage.get((c[0] + dd[0], c[1] + dd[1]), {}))
            if len(nets_here) > 1:
                nconf += 1
                hist[c] = hist.get(c, 0) + 1.0
        if nconf == 0:
            break
        pres *= 1.6
    traces = {n: paths[n][0] for n in NETS}
    jmp = {n: paths[n][1] for n in NETS}
    nj = sum(len(v) for v in jmp.values())
    length = sum(len(v) for v in traces.values()) + sum(abs(a[0] - b[0]) + abs(a[1] - b[1]) for v in jmp.values() for a, b in v)
    return dict(fails=nconf, jumps=nj, length=length, traces=traces, jumpers=jmp, pos=pos, bodies=bodies, iters=it + 1)
