"""Креслення розводки дротяними доріжками: с.1 — вигляд з боку деталей, с.2 — вигляд знизу (дзеркально), с.3 — таблиці."""
import sys
import os
import json
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.patches import Rectangle, Circle
from matplotlib.backends.backend_pdf import PdfPages

sys.argv, _argv = [sys.argv[0]], sys.argv
exec(open(os.environ.get('ROUTER', '/home/claude/wire_route.py')).read().split("if __name__ == '__main__':")[0])
sys.argv = _argv
R = json.load(open(sys.argv[1]))
OUTBASE = sys.argv[2]
VER = sys.argv[3] if len(sys.argv) > 3 else ''
PLACE = {k: tuple(v) for k, v in R['place'].items()}
res = route(PLACE, R['order'])
pos, bodies = res['pos'], res['bodies']

_AB = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ'
ROWL = [_AB[j] if j < 26 else _AB[j - 26] + "'" for j in range(52)]
COLN = [f'{i + 1:02d}' for i in range(60)]


def hole(p):
    return f'{ROWL[p[1]]}{COLN[p[0]]}'


NETCOL = {'GND': '#000000', '+12V': '#8b0000', '+5V': '#d00000', '+3V3': '#e07000', 'SDA': '#0040c0',
          'SCL': '#008080', 'MAP_IN': '#007a00', 'MAP': '#007a00', 'REF': '#7a00a8', 'DMRV': '#7a00a8',
          'ECU': '#c0007a', 'RPM_IN': '#6b3a00', 'RPM_MID': '#6b3a00', 'RPM': '#b0004a', 'DAC_OUT': '#c0007a',
          'G19_R': '#c0007a', 'LAM_IN': '#a08a00', 'LAM': '#a08a00', 'LAMG_IN': '#5a5a5a', 'LAMG': '#5a5a5a'}
NETNAME = {'GND': 'GND (маса)', '+12V': '+12 В', '+5V': '+5V', '+3V3': '+3V3', 'SDA': 'SDA (I²C)', 'SCL': 'SCL (I²C)',
           'MAP_IN': 'MAP вхід → R1', 'MAP': 'MAP → A0', 'REF': 'ДМРВ → A1', 'DMRV': 'ДМРВ вхід → SA1:1, R3',
           'ECU': 'SA1:2 → ЕБУ', 'RPM_IN': 'RPM вхід → R5', 'RPM_MID': 'R5–R6', 'RPM': 'RPM → D34',
           'DAC_OUT': 'ЦАП OUT → R8', 'G19_R': 'R8 → SA1:3', 'LAM_IN': 'λ сигнал → R9', 'LAM': 'R9 → A2 (ADS)',
           'LAMG_IN': 'λ маса двигуна → R10', 'LAMG': 'R10 → A3 (ADS)'}
ESPN = {f'L{i+1}': n for i, n in enumerate(J2)}
ESPN.update({f'R{i+1}': n for i, n in enumerate(J3)})
LABEL = {'R1': 'R1 47к', 'R2': 'R2 100к', 'R3': 'R3 47к', 'R4': 'R4 100к', 'R5': 'R5 20к', 'R6': 'R6 4,7к',
         'R7': 'R7 47к', 'R8': 'R8 1к', 'R9': 'R9 10к', 'R10': 'R10 10к', 'VD1': 'VD1 1N5819'}
PADN = {k: v[0] for k, v in PADS.items()}
# кольори дротів джгута до авто (власник, 15.12.2026)
WIRE_COL = {'P12': ('#e00000', 'червоний'), 'PGE': ('#111111', 'чорний'), 'PRP': ('#00a000', 'зелений'),
            'PLS': ('#ffffff', 'білий'), 'PDM': ('#f0d000', 'жовтий'), 'PEC': ('#1060ff', 'синій'),
            'PMG': ('#7a4a1e', 'коричневий'), 'PMS': ('#ff8c00', 'помаранчевий'), 'PM5': ('#8a2be2', 'фіолетовий')}
PADS_SHORT = {'P12': '+12 В (кл. 15)', 'PGE': 'МАСА ЕБУ', 'PM5': 'MAP C +5', 'PMS': 'MAP B сиг.', 'PMG': 'MAP A GND',
              'PDM': 'ДМРВ', 'PEC': 'ЕБУ G19', 'PRP': 'RPM',
              'PLS': 'λ сигнал', 'PLG': 'λ маса дв.'}


def merge(segs):
    """Зібрати суміжні кроки в прямі відрізки."""
    out = []
    left = set(tuple(sorted(s)) for s in segs)
    adj = {}
    for a, b in left:
        adj.setdefault(a, []).append(b)
        adj.setdefault(b, []).append(a)
    used = set()
    for a, b in sorted(left):
        if (a, b) in used:
            continue
        d = (b[0] - a[0], b[1] - a[1])
        s, e = a, b
        used.add((a, b))
        while True:
            n = (e[0] + d[0], e[1] + d[1])
            k = tuple(sorted((e, n)))
            if k in left and k not in used:
                used.add(k)
                e = n
            else:
                break
        while True:
            n = (s[0] - d[0], s[1] - d[1])
            k = tuple(sorted((s, n)))
            if k in left and k not in used:
                used.add(k)
                s = n
            else:
                break
        out.append((s, e))
    return out


SEGS = {n: merge(v) for n, v in res['traces'].items()}
used_pins = {pos[r_][p_] for pl in NETS.values() for (r_, p_) in pl} | {pos[r_][p_] for (r_, p_) in TWIN}
num = 0
SEGNUM = {}
for net in NETS:
    for s in sorted(SEGS[net], key=lambda s: (s[0][1], s[0][0])):
        num += 1
        SEGNUM[(net, s)] = num
# місця, де доріжка сусідить з доріжкою/виводом іншого кола (дозволено рішенням власника)
_cell = {}
for _n in NETS:
    for _a, _b in res['traces'][_n]:
        _cell[_a] = _n
        _cell[_b] = _n
_tn = {}
for _n, _pl in NETS.items():
    for _r, _p in _pl:
        _tn[pos[_r][_p]] = _n
for (_r, _p), _m in TWIN.items():
    _tn[pos[_r][_p]] = _tn[pos[_m[0]][_m[1]]]
_allp = {p for r_ in parts for p in pos[r_].values()}
ADJ = set()
for _c, _n in _cell.items():
    for _d in DIRS:
        _q = (_c[0] + _d[0], _c[1] + _d[1])
        _m = _cell.get(_q) or _tn.get(_q) or ('NC' if _q in _allp else None)
        if _m and _m != _n:
            ADJ.add(tuple(sorted((_c, _q))))
JNUM = {}
for net in NETS:
    for j in res['jumpers'][net]:
        JNUM[(net, j)] = len(JNUM) + 1


def board(ax, mirror, top):
    X = (lambda x: NC - 1 - x) if mirror else (lambda x: x)
    ax.set_xlim(-6.2 if not mirror else -1.7, NC + 0.1 if not mirror else NC + 4.6)
    ax.set_ylim(NR + 0.3, -1.6)
    ax.set_aspect('equal')
    ax.axis('off')
    ax.add_patch(Rectangle((-0.6, -0.6), NC + 0.2, NR + 0.2, fc='white' if top else '#fbf6e9', ec='black', lw=2))
    for i in range(NC):
        ax.text(X(i), -1.0, COLN[i], ha='center', va='center', fontsize=7, weight='bold', gid='axlab')
    for j in range(NR):
        ax.text(-1.2, j, ROWL[j], ha='center', va='center', fontsize=8, weight='bold', gid='axlab')
    ax.scatter([X(i) for i in range(NC) for j in range(NR)], [j for i in range(NC) for j in range(NR)],
               s=7, c='#aaaaaa', zorder=1)
    # корпуси (зверху — суцільні, знизу — тонкий контур)
    for ref, kind in parts.items():
        if kind == 'PAD':
            continue
        bb = bodies[ref]
        x0, x1 = sorted((X(bb[0]), X(bb[2])))
        fc = {'ESP': '#eef2ff', 'ADS': '#eef6ee', 'MCP': '#f7f0e6', 'U': '#f1ebf6', 'SW': '#fff6d0',
              'R': '#ffffff', 'D': '#e6e6e6'}[kind]
        if top:
            ax.add_patch(Rectangle((x0, bb[1]), x1 - x0, bb[3] - bb[1], fc=fc, ec='black', lw=1.2, zorder=2,
                                   alpha=0.9 if kind not in ('ESP',) else 0.5))
        else:
            ax.add_patch(Rectangle((x0, bb[1]), x1 - x0, bb[3] - bb[1], fc='none', ec='#999999', lw=0.8,
                                   ls=(0, (3, 2)), zorder=2))
        cx, cy = (x0 + x1) / 2, (bb[1] + bb[3]) / 2
        name = {'ESP': 'A1 ESP32 DevKit V1 (30)', 'ADS': 'A2 ADS1115', 'MCP': 'A3 MCP4725', 'U': 'U1 MP1584 → 5,0 В',
                'SW': 'SA1'}.get(kind, LABEL.get(ref, ref))
        vert = (bb[3] - bb[1]) > (bb[2] - bb[0]) and kind in ('R', 'D', 'SW')
        if kind == 'ESP':
            cy = bb[1] + 2.0 if place_usb_top() else bb[3] - 2.0
        ax.text(cx, cy, name, ha='center', va='center', fontsize=8.5 if kind in ('R', 'D') else 10,
                weight='bold', rotation=90 if vert or kind in ('ADS', 'MCP') else 0,
                color='black' if top else '#777777', zorder=6,
                bbox=dict(fc='white', ec='none', alpha=0.6, pad=0.5) if top else None, gid='body')
    # доріжки
    for net, segs in SEGS.items():
        for (a, b) in segs:
            ax.plot([X(a[0]), X(b[0])], [a[1], b[1]], color=NETCOL[net], lw=4.5 if not top else 1.5,
                    alpha=1 if not top else 0.35, solid_capstyle='round', zorder=5)
    # ізольовані перемички — ЗНИЗУ, поверх доріжок (зверху лише деталі й гнізда)
    if not top:
        for (net, (a, b)), k in JNUM.items():
            ax.plot([X(a[0]), X(b[0])], [a[1], b[1]], color='white', lw=7.5, zorder=6.8, solid_capstyle='round')
            ax.plot([X(a[0]), X(b[0])], [a[1], b[1]], color=NETCOL[net], lw=3.2, zorder=6.9,
                    ls=(0, (4, 1.6)), dash_capstyle='round')
            mx, my = (X(a[0]) + X(b[0])) / 2, (a[1] + b[1]) / 2
            ax.text(mx, my, f'П{k}', ha='center', va='center', fontsize=8, weight='bold', zorder=11,
                    bbox=dict(boxstyle='round,pad=0.15', fc='#ffff99', ec='black', lw=0.8))
            for p in (a, b):
                ax.add_patch(Circle((X(p[0]), p[1]), 0.24, fc='white', ec=NETCOL[net], lw=1.8, zorder=7))
    # виводи
    for ref, kind in parts.items():
        for pn, p in pos[ref].items():
            on = p in used_pins
            if kind == 'PAD':
                ax.add_patch(Circle((X(p[0]), p[1]), 0.36, fc='#ffe9a8', ec='black', lw=1.8, zorder=8))
                lx = -1.9 if not mirror else NC + 0.9
                if ref in WIRE_COL:
                    import matplotlib.patheffects as pe
                    xe = -0.75 if not mirror else NC - 0.25
                    ax.plot([X(p[0]), xe], [p[1], p[1]], color=WIRE_COL[ref][0], lw=5, solid_capstyle='round', zorder=7.5,
                            path_effects=[pe.Stroke(linewidth=6.6, foreground='black'), pe.Normal()])
                cname = f' — {WIRE_COL[ref][1]}' if ref in WIRE_COL else ''
                ax.text(lx, p[1], f'{PADS_SHORT[ref]}  ({hole(p)}){cname}', ha='right' if not mirror else 'left', va='center', fontsize=8,
                        weight='bold', zorder=9, bbox=dict(fc='#ffe9a8' if ref != 'PLS' else '#ffd0f0', ec='black' if ref != 'PLS' else '#c00080', lw=0.6 if ref != 'PLS' else 1.6, pad=0.8))
                continue
            ax.add_patch(Rectangle((X(p[0]) - 0.28, p[1] - 0.28), 0.56, 0.56, fc='black' if on else 'white',
                                   ec='black', lw=0.9, zorder=8))
            if kind == 'ESP' and on:
                inner = (p[0] == min(q[0] for q in pos[ref].values()))
                dx = 0.42 if (inner != mirror) else -0.42
                ax.text(X(p[0]) + dx, p[1], ESPN[pn], ha='left' if dx > 0 else 'right', va='center', fontsize=7.5,
                        weight='bold', zorder=9, bbox=dict(fc='white', ec='none', pad=0.2, alpha=0.85))
            elif kind in ('ADS', 'MCP', 'U', 'SW') and on and (ref, pn) not in TWIN and pn != 'GND2' or (kind == 'MCP' and pn == 'GND2'):
                ax.text(X(p[0]) + (-0.4 if not mirror else 0.4), p[1] - 0.05, pn.replace('GND2', 'GND'),
                        ha='right' if not mirror else 'left', va='center', fontsize=6.5, zorder=9,
                        weight='bold', bbox=dict(fc='white', ec='none', pad=0.2, alpha=0.8))
            elif kind == 'D' and pn == 'K' and top:
                a_ = pos[ref]['A']
                ux, uy = (a_[0] - p[0]) / 4, (a_[1] - p[1]) / 4
                cx_, cy_ = X(p[0] + ux * 1.35), p[1] + uy * 1.35
                ax.plot([cx_ - uy * 0.38, cx_ + uy * 0.38], [cy_ - ux * 0.38, cy_ + ux * 0.38], color='black', lw=4,
                        zorder=6, solid_capstyle='butt')
    if not top:
        for (a, b) in ADJ:
            mx, my = (X(a[0]) + X(b[0])) / 2, (a[1] + b[1]) / 2
            if a[0] == b[0]:
                ax.plot([mx - 0.22, mx + 0.22], [my, my], color='#e00000', lw=2.2, zorder=12)
            else:
                ax.plot([mx, mx], [my - 0.22, my + 0.22], color='#e00000', lw=2.2, zorder=12)
        for (net, s), k in SEGNUM.items():
            a, b = s
            mx, my = (X(a[0]) + X(b[0])) / 2, (a[1] + b[1]) / 2
            if (abs(a[0] - b[0]) + abs(a[1] - b[1])) >= 3:
                ax.text(mx, my, str(k), ha='center', va='center', fontsize=6.5, weight='bold', zorder=10,
                        color='black', bbox=dict(boxstyle='circle,pad=0.12', fc='white', ec=NETCOL[net], lw=1))


def reorient(ax, top):
    """Поворот креслення на 90° (без дзеркалення) під маркування макетки власника:
    літери — по горизонталі зліва направо, числа — по вертикалі згори вниз на боці з написами (бік доріжок)."""
    from matplotlib.transforms import Affine2D
    if top:   # бік деталей (без написів): літери справа наліво
        T = Affine2D.from_values(0, 1, -1, 0, NR - 1, 0)      # (x, y) -> (NR-1-y, x)
    else:     # бік з написами = бік доріжок
        T = Affine2D.from_values(0, -1, 1, 0, 0, NC - 1)      # (x, y) -> (y, NC-1-x)
    tr = T + ax.transData
    for a in list(ax.patches) + list(ax.lines):
        a.set_transform(tr)
    for c in ax.collections:
        c.set_offsets(T.transform(c.get_offsets()))
    for t in list(ax.texts):
        if t.get_gid() == 'axlab':
            t.remove()
            continue
        x, y = T.transform(t.get_position())
        t.set_position((x, y))
        if t.get_gid() == 'body':
            t.set_rotation(0 if t.get_rotation() else 90)
        elif t.get_ha() in ('left', 'right'):
            t.set_rotation(90)
            t.set_rotation_mode('anchor')
            if top:
                t.set_ha('left' if t.get_ha() == 'right' else 'right')
    for i in range(NR):
        ax.text(i, -1.1, ROWL[NR - 1 - i] if top else ROWL[i], ha='center', va='center', fontsize=8, weight='bold')
    for j in range(NC):
        ax.text(-1.3, j, COLN[j], ha='center', va='center', fontsize=7, weight='bold')
    ax.set_xlim(-2.2, NR + 0.2)
    ax.set_ylim(NC + 0.4, -10.2)


def place_usb_top():
    return PLACE['A1'][2] == 2


A4 = (8.27, 11.69)
with PdfPages(f'{OUTBASE}.pdf') as pdf:
    for top in (True, False):
        fig = plt.figure(figsize=A4)
        ax = fig.add_axes([0.03, 0.06, 0.94, 0.845])
        ax.set_anchor('N')
        board(ax, mirror=not top, top=top)
        reorient(ax, top)
        t = ('БІК ДЕТАЛЕЙ (без написів)' if top else 'БІК ДОРІЖОК (з написами)')
        fig.text(0.5, 0.975, f'ДМРВ — макетка PY-10×10, {VER} (схема v0.23) — {t}',
                 ha='center', va='top', fontsize=10.5, weight='bold')
        sub = ('Деталі, тумблер і гнізда модулів ставити з боку БЕЗ написів. Літери тут ідуть справа наліво! Доріжки показані блідо.' if top else
               'Тримати макетку написами до себе: літери A…J\' зліва направо, числа 01…35 згори вниз — як на кресленні.\n'
               'Голий луджений дріт 0,5–0,6 мм по рядах отворів (паяти до кожного 2–3-го отвору).')
        fig.text(0.5, 0.952, sub + f'\nОтвір = літера + число, як на макетці (напр. C05). ' +
                 (f'Доріжок {len(SEGNUM)}, перемичок немає. ' + ('Червона рисочка — доріжки різних кіл у сусідніх отворах.' if not top else '') if not JNUM else f'Доріжок {len(SEGNUM)}, ізольованих перемичок знизу {len(JNUM)}.'), ha='center', va='top', fontsize=8.5)
        # легенда кіл
        hs = [plt.Line2D([0], [0], color=NETCOL[n], lw=4, label=NETNAME[n]) for n in NETS]
        fig.legend(handles=hs, loc='lower center', ncol=4, fontsize=7.5, frameon=False, bbox_to_anchor=(0.5, 0.0))
        pdf.savefig(fig)
        fig.savefig(f'{OUTBASE}_{"top" if top else "bottom"}.png', dpi=130)
        plt.close(fig)
    # таблиці
    fig = plt.figure(figsize=A4)
    fig.text(0.05, 0.97, f'Доріжки (усе знизу), {VER}', fontsize=13, weight='bold', va='top')
    y = 0.935
    col = 0
    xs = (0.05, 0.53)
    for net in NETS:
        rows = [(SEGNUM[(net, s)], s) for s in SEGS[net]]
        rows.sort()
        js = [(k, j) for (n, j), k in JNUM.items() if n == net]
        need = 0.018 * (len(rows) + len(js) + 1) + 0.006
        if y - need < 0.03:
            if col == 0:
                col, y = 1, 0.935
            else:
                pdf.savefig(fig)
                plt.close(fig)
                fig = plt.figure(figsize=A4)
                fig.text(0.05, 0.97, f'Доріжки (продовження), {VER}', fontsize=13, weight='bold', va='top')
                col, y = 0, 0.935
        fig.text(xs[col], y, NETNAME[net], fontsize=9.5, weight='bold', color=NETCOL[net])
        y -= 0.018
        for k, (a, b) in rows:
            fig.text(xs[col] + 0.01, y, f'{k:3d}.  {hole(a):>4} — {hole(b):<4}', fontsize=9, family='DejaVu Sans Mono')
            y -= 0.018
        for k, (a, b) in js:
            fig.text(xs[col] + 0.01, y, f'П{k:<2}.  {hole(a):>4} — {hole(b):<4} (знизу, ізольований дріт)',
                     fontsize=9, family='DejaVu Sans Mono', weight='bold')
            y -= 0.018
        y -= 0.006
    pdf.savefig(fig)
    plt.close(fig)
    fig = plt.figure(figsize=A4)
    fig.text(0.05, 0.97, 'Розміщення деталей і зовнішні дроти', fontsize=13, weight='bold', va='top')
    y = 0.93
    for ref in parts:
        ps = pos[ref]
        if parts[ref] == 'PAD':
            continue
        if parts[ref] == 'ESP':
            txt = (f'ряд EN…VIN: {hole(ps["L1"])} (EN) … {hole(ps["L15"])} (VIN); '
                   f'ряд D23…3V3: {hole(ps["R1"])} (D23) … {hole(ps["R15"])} (3V3); USB — за край плати з боку '
                   + ('літери A' if place_usb_top() else "літери J'"))
        else:
            txt = ', '.join(f'{pn.replace("GND2", "GND")}={hole(p)}' for pn, p in ps.items())
        fig.text(0.05, y, ref, fontsize=10, weight='bold')
        fig.text(0.12, y, txt, fontsize=9)
        y -= 0.022
    y -= 0.02
    fig.text(0.05, y, 'Зовнішні дроти (впаяти в отвір-контакт)', fontsize=11, weight='bold')
    y -= 0.025
    for k, (lab, _) in PADS.items():
        fig.text(0.07, y, f'{lab:<22} {hole(pos[k]["1"])}', fontsize=10, family='DejaVu Sans Mono')
        y -= 0.021
    y -= 0.02
    for line in ['Деталі й гнізда — з боку БЕЗ написів; доріжки й пайка — з боку З НАПИСАМИ (літери A…J\', числа 01…35).',
                 'Порядок: резистори, діод, тумблер, гнізда модулів → доріжки з боку написів → перемички → модулі в гнізда.',
                 'Де доріжки різних кіл ідуть у сусідніх отворах (червоні рисочки на виді знизу) — паяти малою краплею, потім продзвонити.',
                 'SA1: 1 — ДМРВ → ЕБУ (байпас); середнє — ЕБУ від\'єднано; 3 — ЦАП → ЕБУ (лише після стенду).',
                 'Перемикати SA1 лише при заглушеному двигуні. F1 0,5 А — на дроті +12 В.',
                 'На MCP4725 випаяти підтяжки SDA/SCL; перемичку ADDR не замикати. Смуга на VD1 — катод.']:
        fig.text(0.05, y, line, fontsize=9.5)
        y -= 0.02
    pdf.savefig(fig)
    plt.close(fig)
print('segs', len(SEGNUM), 'jumpers', len(JNUM), 'fails', res['fails'])
