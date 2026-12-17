"""Відпал розміщення під дротяні доріжки: мінімум перемичок зверху, потім довжина."""
import sys
import os
import json
import math
import random

_argv = sys.argv
sys.argv = [sys.argv[0]]
exec(open(os.environ.get('ROUTER', '/home/claude/wire_route.py')).read().split("if __name__ == '__main__':")[0])
sys.argv = _argv
SEED = int(os.environ.get('SEED', 1))
ITERS = int(os.environ.get('ITERS', 1500))
OUT = os.environ.get('OUT', f'/tmp/wo_{SEED}.json')
random.seed(SEED)
NETLIST = list(NETS)


def valid(pl):
    pos, bodies = positions(pl)
    seen = set()
    for ref in parts:
        for p in pos[ref].values():
            if p in seen or not (0 <= p[0] < NC and 0 <= p[1] < NR):
                return False
            seen.add(p)
    refs = [r for r in parts if parts[r] != 'PAD']
    for i in range(len(refs)):
        a = bodies[refs[i]]
        if a[0] < -0.75 or a[1] < -0.75 or a[2] > NC - 0.25 or a[3] > NR - 0.25:
            if parts[refs[i]] != 'ESP':
                return False
        for j in range(i + 1, len(refs)):
            b = bodies[refs[j]]
            if min(a[2], b[2]) - max(a[0], b[0]) > -0.1 and min(a[3], b[3]) - max(a[1], b[1]) > -0.1:
                return False
        # чужі виводи під корпусом
        for k in parts:
            if k == refs[i]:
                continue
            for p in pos[k].values():
                if a[0] < p[0] < a[2] and a[1] < p[1] < a[3]:
                    return False
    e = bodies['A1']
    r = pl['A1'][2]
    if not ((r == 2 and e[1] <= 0.3) or (r == 0 and e[3] >= NR - 1.3)):
        return False
    if e[0] < -0.75 or e[2] > NC - 0.25:
        return False
    # контакти зовнішніх дротів — не в сусідніх отворах (місце для пайки дроту, зазор на платі ЛУТ)
    py = sorted(pl[k][1] for k in parts if parts[k] == 'PAD')
    if any(b_ - a_ < 2 for a_, b_ in zip(py, py[1:])):
        return False
    # ДМРВ і ЕБУ — поруч
    if pl['PEC'][1] != pl['PDM'][1] + 2:
        return False
    return True


def evaluate(pl, orders):
    best = None
    for o in orders:
        r = route_adapt(pl, o, passes=3)
        if r is None:
            return None
        s = score(r)
        if best is None or s < best[0]:
            best = (s, r['order'], r)
    return best


pl = dict(PLACE)
assert valid(pl), 'start invalid'
order = sorted(NETLIST, key=lambda n: -len(NETS[n]))
cur = evaluate(pl, [order] + [random.sample(NETLIST, len(NETLIST)) for _ in range(4)])
cur_s, order = cur[0], cur[1]
best_s, best_pl, best_o = cur_s, dict(pl), order
print('start', cur_s, cur[2]['jumps'], cur[2]['length'], flush=True)
T0, T1 = float(os.environ.get('T0', 300)), 5.0
movable = [r for r in parts]
for it in range(ITERS):
    T = T0 * (T1 / T0) ** (it / ITERS)
    new = dict(pl)
    ref = random.choice(movable)
    ox, oy, r = new[ref]
    k = parts[ref]
    if k == 'PAD':
        dy = random.choice([-2, -1, 1, 2])
        new[ref] = (0, oy + dy, 0)
        if ref in ('PDM', 'PEC'):
            new['PDM'] = (0, pl['PDM'][1] + dy, 0)
            new['PEC'] = (0, pl['PEC'][1] + dy, 0)
    elif k == 'ESP':
        m = random.random()
        if m < 0.8:
            new[ref] = (ox + random.randint(-2, 2), oy + random.choice([-1, 0, 1]), r)
        else:
            new[ref] = (ox, oy, r)
    else:
        m = random.random()
        if m < 0.65:
            new[ref] = (ox + random.randint(-3, 3), oy + random.randint(-3, 3), r)
        elif m < 0.9:
            new[ref] = (ox, oy, random.randint(0, 3))
        else:
            new[ref] = (random.randint(0, NC - 1), random.randint(0, NR - 1), random.randint(0, 3))
    if random.random() < 0.1:   # обмін двох резисторів
        a, b = random.sample([x for x in parts if parts[x] == 'R'], 2)
        new[a], new[b] = pl[b], pl[a]
    if not valid(new):
        continue
    ev = evaluate(new, [order, random.sample(NETLIST, len(NETLIST))])
    if ev is None:
        continue
    s = ev[0]
    if s <= cur_s or random.random() < math.exp(-(s - cur_s) / T):
        pl, cur_s, order = new, s, ev[1]
        if s < best_s:
            best_s, best_pl, best_o = s, dict(pl), order
            json.dump(dict(place={k: list(v) for k, v in best_pl.items()}, order=best_o, score=best_s,
                           fails=ev[2]['fails'], jumps=ev[2]['jumps'], length=ev[2]['length']),
                      open(OUT, 'w'), ensure_ascii=False)
            print(it, 'best', s, 'jumps', ev[2]['jumps'], 'len', ev[2]['length'], flush=True)
print('done', best_s)
