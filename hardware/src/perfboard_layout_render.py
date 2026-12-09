"""Креслення оптимізованого компонування макетної плати (схема v0.12)."""
import json
import sys
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.patches import Rectangle
from matplotlib.backends.backend_pdf import PdfPages

src = open('/home/claude/layout_opt.py').read()
_argv = sys.argv; sys.argv = ['x']
exec(src.split('# ---------- початковий стан')[0])
sys.argv = _argv

STATE = json.load(open(sys.argv[1]))['state']
OUTBASE = sys.argv[2]
VER = sys.argv[3]
st = {k: tuple(v) for k, v in STATE.items()}
COLS = 'ABCDEFGHIJKLMNOPQRSTUVWX'


def hole(p):
    return f'{COLS[p[0]]}{p[1] + 1}'


segs, pos, bodies = segs_for(st)
c, det = cost(st, True)

LABEL = {'A1': 'A1  ESP32 DevKitC V4\n(на гніздах 2×19)', 'A2': 'A2  ADS1115', 'A3': 'A3  MCP4725',
         'U1': 'U1  DC-DC\n12→5 В', 'X1a': 'X1:1–3', 'X2': 'X2 (MAP)', 'X1b': 'X1:4–6',
         'R1': 'R1 22к', 'R2': 'R2 33к', 'R3': 'R3 22к', 'R4': 'R4 33к', 'R5': 'R5 22к',
         'R6': 'R6 4,7к', 'R7': 'R7 10к', 'R8': 'R8 1к', 'VD1': 'VD1 1N5819', 'JP2': 'JP2'}
COLOR = {'ESP': '#dfe9f5', 'ADS': '#e6f2e6', 'MCP': '#f5ecdf', 'U': '#f0e6f5', 'T': '#d9d9d9',
         'R': '#fbe3c8', 'D': '#cfcfcf', 'JP': '#fff3c4'}
NETCOL = {'+12V': '#b00000', 'GND': '#000000', '+5V': '#ff3030', '+3V3': '#ff9900', 'SDA': '#1f77b4',
          'SCL': '#17becf', 'MAP_IN': '#2ca02c', 'MAP': '#2ca02c', 'REF_IN': '#9467bd', 'REF': '#9467bd',
          'RPM_IN': '#8c564b', 'RPM_MID': '#8c564b', 'RPM': '#d62728', 'DAC_OUT': '#e377c2',
          'G19_R': '#e377c2', 'G19': '#e377c2'}
NETNAME = {'+12V': '+12V (через F1 на дроті)', 'GND': 'GND', '+5V': '+5V', '+3V3': '+3V3', 'SDA': 'SDA', 'SCL': 'SCL',
           'MAP_IN': 'MAP вхід', 'MAP': 'MAP → A0', 'REF_IN': 'ДМРВ вхід', 'REF': 'ДМРВ → A1',
           'RPM_IN': 'RPM вхід', 'RPM_MID': 'R5–R6', 'RPM': 'RPM → IO34', 'DAC_OUT': 'ЦАП → R8',
           'G19_R': 'R8 → JP2', 'G19': 'G19 вихід'}
TERM = {'X1a': {'1': '1 +12В', '2': '2 н/п', '3': '3 GND'}, 'X2': {'1': '1 +5V', '2': '2 GND', '3': '3 MAP'},
        'X1b': {'1': '4 RPM', '2': '5 ДМРВ', '3': '6 G19'}}
ESPNAME = {f'L{i+1}': n for i, n in enumerate(J2)}
ESPNAME.update({f'R{i+1}': n for i, n in enumerate(J3)})
used = {(r, p) for pl in NETS.values() for (r, p) in pl}


def draw(ax):
    ax.set_xlim(-1.8, NC + 1.5)
    ax.set_ylim(NR + 0.8, -2.0)
    ax.set_aspect('equal')
    ax.axis('off')
    ax.add_patch(Rectangle((-0.6, -0.6), NC + 0.2, NR + 0.2, fc='#f4f0e6', ec='#8a7a55', lw=1.5))
    for i in range(NC):
        ax.text(i, -1.2, COLS[i], ha='center', va='center', fontsize=6.5, color='#666')
    for j in range(NR):
        ax.text(-1.2, j, str(j + 1), ha='center', va='center', fontsize=6.5, color='#666')
    ax.scatter([i for i in range(NC) for j in range(NR)], [j for i in range(NC) for j in range(NR)],
               s=5, c='#c9bfa6', zorder=1)
    for ref, kind in parts.items():
        bb = bodies[ref]
        ax.add_patch(Rectangle((bb[0], bb[1]), bb[2] - bb[0], bb[3] - bb[1], fc=COLOR[kind], ec='#555',
                               lw=0.9, zorder=2, alpha=0.9))
        cx, cy = (bb[0] + bb[2]) / 2, (bb[1] + bb[3]) / 2
        small = kind in ('R', 'D', 'JP')
        if small:
            horiz = (bb[2] - bb[0]) > (bb[3] - bb[1])
            if horiz:
                ax.text(cx, bb[1] - 0.1, LABEL[ref], ha='center', va='bottom', fontsize=6.6, zorder=6)
            else:
                ax.text(bb[2] + 0.15, cy, LABEL[ref].replace(' ', '\n', 1), ha='left', va='center', fontsize=6.6, zorder=6)
        else:
            ax.text(cx, cy, LABEL[ref], ha='center', va='center', fontsize=8, zorder=6)
        for pn, (x, y) in pos[ref].items():
            on = (ref, pn) in used
            ax.add_patch(Rectangle((x - 0.28, y - 0.28), 0.56, 0.56, fc='#c8a24a' if on else '#e8d9b0',
                                   ec='#6b5520', lw=0.6, zorder=4))
            if kind == 'ESP' and on:
                ax.text(x + (0.45 if pn.startswith('L') == (st['A1'][2] == 0) else -0.45), y, ESPNAME[pn],
                        ha='left' if pn.startswith('L') == (st['A1'][2] == 0) else 'right', va='center', fontsize=6, zorder=6)
            elif kind in ('ADS', 'MCP'):
                ax.text(x + 0.35, y + 0.35, pn.replace('GND2', 'GND'), ha='left', va='top', fontsize=5.4, rotation=-60, zorder=6)
            elif kind == 'U':
                ax.text(x, y + 0.45, pn, ha='center', va='top', fontsize=5.6, zorder=6)
            elif kind == 'T':
                ax.text(x, y - 0.45, TERM[ref][pn], ha='center', va='bottom', fontsize=5.6, zorder=6)
            elif kind == 'D':
                ax.text(x, y + 0.45, pn, ha='center', va='top', fontsize=5.6, zorder=6)
    for net, a, b in segs:
        ax.plot([a[0], b[0]], [a[1], b[1]], '-', color=NETCOL[net], lw=1.5 if net != 'GND' else 1.1,
                alpha=0.9, zorder=5, solid_capstyle='round')


with PdfPages(f'{OUTBASE}.pdf') as pdf:
    fig = plt.figure(figsize=(11.69, 16.54))
    ax = fig.add_axes([0.04, 0.17, 0.92, 0.79])
    draw(ax)
    fig.text(0.04, 0.975, f'ДМРВ — компонування на макетній платі 7×9 см (24×30, крок 2,54 мм), {VER} — за схемою v0.12',
             fontsize=13, weight='bold')
    fig.text(0.04, 0.958, f'Оптимізовано на мінімум перетинів перемичок: перетинів — {det["crossings"]}, '
             f'перемичок через чужі отвори — {det["through_pins"]}, сумарна довжина ≈ {det["length"] * 2.54 / 10:.0f} см',
             fontsize=10)
    seen, handles = set(), []
    for net in NETS:
        if NETCOL[net] in seen:
            continue
        seen.add(NETCOL[net])
        handles.append(plt.Line2D([0], [0], color=NETCOL[net], lw=2.5, label=NETNAME[net]))
    fig.legend(handles=handles, loc='lower left', bbox_to_anchor=(0.04, 0.095), ncol=5, fontsize=8.5, frameon=False)
    fig.text(0.04, 0.012,
             'Вигляд з боку компонентів. Кожна лінія — одна перемичка між двома отворами (див. таблицю на с. 2).\n'
             'Перемички — ізольованим дротом з боку компонентів; паяння знизу. Під ESP32 деталей немає, перемички під нею — допустимі.\n'
             'Крок рядів ESP32 DevKitC V4 (оригінал) — 25,4 мм (10 отворів). Порядок виводів MCP4725 — за фото модуля; ADS1115 — звірити.\n'
             'На модулі MCP4725 (живлення +5V) випаяти підтяжки SDA/SCL. F1 0,5 А — на дроті +12 В. X1:2 не підключається. JP2 — розімкнено до стенду.\n'
             'Контури модулів орієнтовні — перед паянням прикласти модулі до плати.',
             fontsize=9, va='bottom')
    pdf.savefig(fig)
    fig.savefig(f'{OUTBASE}.png', dpi=110)
    plt.close(fig)

    fig = plt.figure(figsize=(11.69, 16.54))
    fig.text(0.05, 0.965, 'Таблиця перемичок (кожен рядок — один дріт між двома отворами)', fontsize=13, weight='bold')
    rev = {}
    for ref in parts:
        for pn, p in pos[ref].items():
            nm = ESPNAME[pn] if parts[ref] == 'ESP' else pn.replace('GND2', 'GND')
            rev[p] = f'{ref}.{nm}'
    y = 0.935
    k = 0
    for net in NETS:
        rows = [(a, b) for (n, a, b) in segs if n == net]
        fig.text(0.05, y, NETNAME[net], fontsize=10, weight='bold', color=NETCOL[net])
        for a, b in rows:
            k += 1
            fig.text(0.27, y, f'{k:2d}.  {rev[a]} [{hole(a)}]  —  {rev[b]} [{hole(b)}]', fontsize=9.5, family='DejaVu Sans Mono')
            y -= 0.0146
        y -= 0.004
    y -= 0.01
    fig.text(0.05, y, 'Розміщення', fontsize=11, weight='bold')
    y -= 0.02
    for ref in parts:
        ps = pos[ref]
        if parts[ref] == 'ESP':
            txt = f'J2: {hole(ps["L1"])} (3V3) … {hole(ps["L19"])} (5V);  J3: {hole(ps["R1"])} (GND) … {hole(ps["R19"])} (CLK)'
        else:
            txt = ', '.join(f'{pn.replace("GND2", "GND")}={hole(p)}' for pn, p in ps.items())
        fig.text(0.05, y, ref, fontsize=9.5, weight='bold')
        fig.text(0.11, y, f'{LABEL[ref].replace(chr(10), " ")}:  {txt}', fontsize=8.8)
        y -= 0.0146
    pdf.savefig(fig)
    plt.close(fig)
print(det)
