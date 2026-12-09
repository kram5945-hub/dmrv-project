import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.patches import Rectangle, FancyBboxPatch
from matplotlib.backends.backend_pdf import PdfPages

NC, NR = 24, 30          # отвори: колонки A..X, рядки 1..30
COLS = 'ABCDEFGHIJKLMNOPQRSTUVWX'


def hole(c, r):
    return f'{COLS[c]}{r + 1}'


# ---------------- компоненти ----------------
# pins: name -> (col,row);  body: (c0, r0, c1, r1) у координатах отворів
comps = {}


def comp(ref, label, pins, body, color='#eee'):
    comps[ref] = dict(label=label, pins=pins, body=body, color=color)


# ESP32 DevKitC V4: J2 — колонка B, J3 — колонка L (крок рядів 25,4 мм = 10 отворів)
j2 = ['3V3', 'EN', 'VP', 'VN', 'IO34', 'IO35', 'IO32', 'IO33', 'IO25', 'IO26', 'IO27',
      'IO14', 'IO12', 'GND', 'IO13', 'D2', 'D3', 'CMD', '5V']
j3 = ['GND', 'IO23', 'IO22', 'TX', 'RX', 'IO21', 'GND', 'IO19', 'IO18', 'IO5', 'IO17',
      'IO16', 'IO4', 'IO0', 'IO2', 'IO15', 'D1', 'D0', 'CLK']
esp_pins = {}
for i, n in enumerate(j2):
    esp_pins[f'J2.{i+1} {n}'] = (1, 10 + i)
for i, n in enumerate(j3):
    esp_pins[f'J3.{i+1} {n}'] = (11, 10 + i)
comp('A1', 'A1  ESP32 DevKitC V4\n(на гніздах 2×19)\nUSB — до краю плати', esp_pins, (0.4, 7.9, 11.6, 29.3), '#dfe9f5')

ads_names = ['VDD', 'GND', 'SCL', 'SDA', 'ADDR', 'ALRT', 'A0', 'A1', 'A2', 'A3']
comp('A2', 'A2  ADS1115 (гребінка 1×10)', {n: (13 + i, 1) for i, n in enumerate(ads_names)},
     (12.5, 0.5, 23.4, 7.2), '#e6f2e6')

mcp_names = ['GND', 'VCC', 'SDA', 'SCL', 'GND2', 'OUT']
comp('A3', 'A3  MCP4725 (гребінка 1×6)', {n: (13 + i, 10) for i, n in enumerate(mcp_names)},
     (12.5, 9.5, 19.4, 13.6), '#f5ecdf')

comp('U1', 'U1  DC-DC\n12–15 → 5 В', {'IN+': (1, 4), 'IN-': (1, 6), 'OUT+': (7, 4), 'OUT-': (7, 6)},
     (0.5, 3.4, 7.5, 6.6), '#f0e6f5')

comp('JP2', 'JP2', {'1': (20, 15), '2': (20, 16)}, (19.6, 14.6, 20.4, 16.4), '#fff3c4')

comp('X1a', 'X1:1–3\nклемник', {'1': (1, 1), '2': (3, 1), '3': (5, 1)}, (0.3, -0.2, 5.7, 1.6), '#d9d9d9')
comp('X2', 'X2\nклемник\n(MAP)', {'1': (23, 10), '2': (23, 12), '3': (23, 14)}, (21.0, 9.3, 23.6, 14.7), '#d9d9d9')
comp('X1b', 'X1:4–6\nклемник', {'4': (23, 18), '5': (23, 20), '6': (23, 22)}, (21.0, 17.3, 23.6, 22.7), '#d9d9d9')


def res_h(ref, label, r, c0=13):
    comp(ref, label, {'a': (c0, r), 'b': (c0 + 4, r)}, (c0 + 0.9, r - 0.35, c0 + 3.1, r + 0.35), '#fbe3c8')


def res_v(ref, label, c, r0):
    comp(ref, label, {'a': (c, r0), 'b': (c, r0 + 4)}, (c - 0.35, r0 + 0.9, c + 0.35, r0 + 3.1), '#fbe3c8')


res_h('R1', 'R1 22к', 17)
res_h('R2', 'R2 33к', 19)
res_h('R3', 'R3 22к', 21)
res_h('R4', 'R4 33к', 23)
res_h('R5', 'R5 22к', 25)
res_h('R6', 'R6 4,7к', 27)
comp('R8', 'R8 1к', {'a': (14, 15), 'b': (18, 15)}, (14.9, 14.65, 17.1, 15.35), '#fbe3c8')
res_v('R7', 'R7\n10к', 20, 23)
comp('VD1', 'VD1\n1N5819', {'A': (19, 22), 'K': (19, 18)}, (18.65, 18.9, 19.35, 21.1), '#cfcfcf')

# ---------------- кола ----------------
nets = [
    ('+12V (через F1 на дроті)', '#c00000', [('X1a', '1'), ('U1', 'IN+')]),
    ('+5V', '#ff4040', [('U1', 'OUT+'), ('A3', 'VCC'), ('A1', 'J2.19 5V'), ('X2', '1')]),
    ('+3V3', '#ff9900', [('A1', 'J2.1 3V3'), ('A2', 'VDD'), ('VD1', 'K')]),
    ('GND', '#000000', [('X1a', '3'), ('U1', 'IN-'), ('U1', 'OUT-'), ('A1', 'J2.14 GND'), ('A1', 'J3.1 GND'),
                        ('A2', 'GND'), ('A2', 'ADDR'), ('A2', 'A2'), ('A2', 'A3'),
                        ('A3', 'GND'), ('A3', 'GND2'), ('X2', '2'),
                        ('R2', 'b'), ('R4', 'b'), ('R7', 'b')]),
    ('SDA', '#1f77b4', [('A1', 'J3.6 IO21'), ('A2', 'SDA'), ('A3', 'SDA')]),
    ('SCL', '#17becf', [('A1', 'J3.3 IO22'), ('A2', 'SCL'), ('A3', 'SCL')]),
    ('MAP вхід', '#2ca02c', [('X2', '3'), ('R1', 'a')]),
    ('MAP → A0', '#2ca02c', [('R1', 'b'), ('R2', 'a'), ('A2', 'A0')]),
    ('ДМРВ вхід', '#9467bd', [('X1b', '5'), ('R3', 'a')]),
    ('ДМРВ → A1', '#9467bd', [('R3', 'b'), ('R4', 'a'), ('A2', 'A1')]),
    ('RPM вхід', '#8c564b', [('X1b', '4'), ('R5', 'a')]),
    ('R5–R6', '#8c564b', [('R5', 'b'), ('R6', 'a')]),
    ('RPM → IO34', '#d62728', [('R6', 'b'), ('R7', 'a'), ('VD1', 'A'), ('A1', 'J2.5 IO34')]),
    ('ЦАП → R8', '#e377c2', [('A3', 'OUT'), ('R8', 'a')]),
    ('R8 → JP2', '#e377c2', [('R8', 'b'), ('JP2', '1')]),
    ('G19 вихід', '#e377c2', [('JP2', '2'), ('X1b', '6')]),
]

used = {(r, p) for _, _, pins in nets for (r, p) in pins}


def pin_xy(ref, p):
    return comps[ref]['pins'][p]


# ---------------- малювання ----------------
def draw_board(ax):
    ax.set_xlim(-1.8, NC + 0.8)
    ax.set_ylim(NR + 0.8, -2.6)
    ax.set_aspect('equal')
    ax.axis('off')
    ax.add_patch(Rectangle((-0.6, -0.6), NC + 0.2, NR + 0.2, fc='#f4f0e6', ec='#8a7a55', lw=1.5))
    for c in range(NC):
        ax.text(c, -1.2, COLS[c], ha='center', va='center', fontsize=6.5, color='#666')
    for r in range(NR):
        ax.text(-1.2, r, str(r + 1), ha='center', va='center', fontsize=6.5, color='#666')
    xs = [c for c in range(NC) for r in range(NR)]
    ys = [r for c in range(NC) for r in range(NR)]
    ax.scatter(xs, ys, s=5, c='#c9bfa6', zorder=1)

    for ref, cp in comps.items():
        c0, r0, c1, r1 = cp['body']
        ax.add_patch(Rectangle((c0, r0), c1 - c0, r1 - r0, fc=cp['color'], ec='#555', lw=0.9, zorder=2, alpha=0.9))
        cx, cy = (c0 + c1) / 2, (r0 + r1) / 2
        fs = 7.5 if ref.startswith(('R', 'VD', 'JP')) else 8.5
        if ref.startswith('R') and ref != 'R7':
            ax.text(cx, r0 - 0.15, cp['label'], ha='center', va='bottom', fontsize=6.8, zorder=6)
        elif ref in ('R7', 'VD1', 'JP2'):
            ax.text(c1 + 0.12, cy, cp['label'], ha='left', va='center', fontsize=6.8, zorder=6)
        else:
            ax.text(cx, cy + (1.2 if ref in ('A2', 'A3') else 0), cp['label'], ha='center', va='center', fontsize=fs, zorder=6)
        for pn, (c, r) in cp['pins'].items():
            on = (ref, pn) in used
            ax.add_patch(Rectangle((c - 0.28, r - 0.28), 0.56, 0.56,
                                   fc='#c8a24a' if on else '#e8d9b0', ec='#6b5520', lw=0.6, zorder=4))
            if ref in ('A1',):
                short = pn.split(' ')[1]
                if on:
                    if c == 1:
                        ax.text(c + 0.5, r, short, ha='left', va='center', fontsize=6, zorder=6, color='#123')
                    else:
                        ax.text(c - 0.5, r, short, ha='right', va='center', fontsize=6, zorder=6, color='#123')
            elif ref in ('A2', 'A3'):
                ax.text(c, r + 0.55, pn, ha='center', va='top', fontsize=5.6, rotation=90, zorder=6)
            elif ref in ('U1',):
                ax.text(c + (0.45 if c < 4 else -0.45), r, pn, ha='left' if c < 4 else 'right', va='center', fontsize=6, zorder=6)
            elif ref in ('X1a', 'X2', 'X1b', 'JP2'):
                pass

    # підписи контактів клемників
    for (c, r), t in [((1, 1), '1 +12В'), ((3, 1), '2 н/п'), ((5, 1), '3 GND')]:
        ax.text(c, -0.85, t, ha='center', va='center', fontsize=6, zorder=6)
    for (c, r), t in [((23, 10), '1 +5V'), ((23, 12), '2 GND'), ((23, 14), '3 MAP'),
                      ((23, 18), '4 RPM'), ((23, 20), '5 ДМРВ'), ((23, 22), '6 G19')]:
        ax.text(c + 0.5, r, t, ha='left', va='center', fontsize=6, zorder=6)


def draw_nets(ax):
    for name, col, pins in nets:
        pts = [pin_xy(*p) for p in pins]
        # ланцюжок за найближчим сусідом
        rest = pts[1:]
        chain = [pts[0]]
        while rest:
            last = chain[-1]
            nxt = min(rest, key=lambda q: abs(q[0] - last[0]) + abs(q[1] - last[1]))
            rest.remove(nxt)
            chain.append(nxt)
        xs, ys = zip(*chain)
        ax.plot(xs, ys, '-', color=col, lw=1.3 if name != 'GND' else 1.0,
                alpha=0.85, zorder=5, solid_capstyle='round')


with PdfPages('/home/claude/out/DMRV board layout v1.1.pdf') as pdf:
    fig = plt.figure(figsize=(11.69, 16.54))  # A3 портрет
    ax = fig.add_axes([0.04, 0.16, 0.92, 0.80])
    draw_board(ax)
    draw_nets(ax)
    fig.text(0.04, 0.975, 'ДМРВ — компонування на макетній платі 7×9 см (24×30 отворів, крок 2,54 мм), v1.1 — за схемою v0.12',
             fontsize=13, weight='bold')
    handles = []
    seen = set()
    for name, col, _ in nets:
        if col in seen and name not in ('GND',):
            continue
        seen.add(col)
        handles.append(plt.Line2D([0], [0], color=col, lw=2, label=name))
    fig.legend(handles=handles, loc='lower left', bbox_to_anchor=(0.04, 0.085), ncol=4, fontsize=8.5, frameon=False)
    fig.text(0.04, 0.015,
             'Вигляд з боку компонентів. Лінії — з\'єднання за колами (порядок дротів довільний у межах кола); прокладати дротами з нижнього боку.\n'
             'Модулі A1–A3 — на гніздових гребінках; під ESP32 нічого не ставити. Контури модулів орієнтовні — перевірити, що модулі не заважають один одному.\n'
             'Крок рядів ESP32 DevKitC V4 (оригінал) — 25,4 мм (10 отворів); у клонів буває 22,86 мм (9 отворів) — тоді J3 на колонку K.\n'
             'Порядок виводів MCP4725 — за фото модуля користувача (GND, VCC, SDA, SCL, GND, OUT); ADS1115 — за типовим модулем, звірити.\n'
             'На модулі MCP4725 (живлення +5V) випаяти підтяжки SDA/SCL — інакше 5 В на GPIO ESP32. X1:2 не підключається.\n'
             'F1 0,5 А — у тримачі на дроті +12 В до X1:1. JP2 — розімкнено до перевірки на стенді.',
             fontsize=9, va='bottom')
    pdf.savefig(fig)
    fig.savefig('/home/claude/out/DMRV board layout v1.1.png', dpi=110)
    plt.close(fig)

    # ---- сторінка 2: таблиця монтажу ----
    fig = plt.figure(figsize=(11.69, 16.54))
    fig.text(0.05, 0.965, 'Таблиця монтажу (з\'єднати всі отвори в кожному рядку)', fontsize=13, weight='bold')
    rows = []
    for name, col, pins in nets:
        items = []
        for ref, p in pins:
            c, r = pin_xy(ref, p)
            pn = p.split(' ')[-1] if ref == 'A1' else p
            items.append(f'{ref}.{pn} [{hole(c, r)}]')
        rows.append((name, col, items))
    y = 0.93
    for name, col, items in rows:
        fig.text(0.05, y, name, fontsize=10, weight='bold', color=col)
        # перенос довгого списку
        line, lines = '', []
        for it in items:
            if len(line) + len(it) > 95:
                lines.append(line)
                line = ''
            line += ('  —  ' if line else '') + it
        lines.append(line)
        for ln in lines:
            fig.text(0.26, y, ln, fontsize=9.5, family='DejaVu Sans Mono')
            y -= 0.018
        y -= 0.008
    y -= 0.01
    fig.text(0.05, y, 'Розміщення компонентів', fontsize=11, weight='bold')
    y -= 0.022
    for ref, cp in comps.items():
        hs = ', '.join(f'{(p.split(" ")[-1] if ref == "A1" else p)}={hole(*xy)}'
                       for p, xy in cp['pins'].items() if ref != 'A1')
        if ref == 'A1':
            hs = 'J2: B11 (3V3) … B29 (5V);  J3: L11 (GND) … L29 (CLK)'
        lab = cp['label'].replace('\n', ' ')
        fig.text(0.05, y, f'{ref}', fontsize=9.5, weight='bold')
        fig.text(0.11, y, f'{lab}:  {hs}', fontsize=9)
        y -= 0.018
    pdf.savefig(fig)
    plt.close(fig)
print('ok')
