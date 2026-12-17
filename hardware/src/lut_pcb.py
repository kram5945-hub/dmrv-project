"""Одношарова друкована плата для ЛУТ за розводкою v6.0 (та сама сітка 2,54 мм, що й на макетці).
Масштаб 1:1, А4. С.1 — мідь для ЛУТ (друкувати як є, без масштабування); с.2 — розміщення деталей і свердління;
с.3 — мідь вигляд з боку міді (для перевірки після травлення)."""
import os
import sys
import json
import math
import matplotlib
matplotlib.use('Agg')
import matplotlib.pyplot as plt
from matplotlib.patches import Circle, Rectangle, PathPatch
from matplotlib.textpath import TextPath
from matplotlib.transforms import Affine2D
from matplotlib.backends.backend_pdf import PdfPages

sys.argv, _argv = [sys.argv[0]], sys.argv
os.environ.setdefault('WNC', '35')
os.environ.setdefault('WNR', '36')
exec(open(os.environ.get('ROUTER', '/home/claude/wire_route_tight.py')).read().split("if __name__ == '__main__':")[0])
sys.argv = _argv
R = json.load(open(sys.argv[1]))
OUT = sys.argv[2]
VER = sys.argv[3]
PL = {k: tuple(v) for k, v in R['place'].items()}
res = route(PL, R['order'])
pos, bodies = res['pos'], res['bodies']

P = 2.54
MARG = 3.0
BW, BH = (NC - 1) * P + 2 * MARG, (NR - 1) * P + 2 * MARG
OX, OY = (210 - BW) / 2, 22.0          # положення плати на аркуші, мм
TRACE = {'+12V': 1.3, '+5V': 1.3, 'GND': 1.3}
TW = 1.0                               # ширина звичайної доріжки, мм
PAD = {'ESP': 1.8, 'ADS': 1.8, 'MCP': 1.8, 'U': 2.0, 'R': 1.9, 'D': 1.9, 'SW': 2.4, 'PAD': 2.4}
DRILL = {'ESP': 1.0, 'ADS': 1.0, 'MCP': 1.0, 'U': 1.0, 'R': 0.8, 'D': 1.0, 'SW': 1.3, 'PAD': 1.2}
MM2PT = 72 / 25.4
_AB = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ'
ROWL = [_AB[j] if j < 26 else _AB[j - 26] + "'" for j in range(52)]


def xy(c, mirror=False):
    x = c[0] if not mirror else (NC - 1 - c[0])
    return OX + MARG + x * P, OY + MARG + c[1] * P


def new_page():
    fig = plt.figure(figsize=(210 / 25.4, 297 / 25.4))
    ax = fig.add_axes([0, 0, 1, 1])
    ax.set_xlim(0, 210)
    ax.set_ylim(297, 0)
    ax.set_aspect('equal')
    ax.axis('off')
    return fig, ax


def mtext(ax, x, y, s, size, mirror, color='black'):
    """Текст у міді: при mirror=True — дзеркальний (після ЛУТ читається правильно на міді)."""
    tp = TextPath((0, 0), s, size=size, prop=dict(family='DejaVu Sans', weight='bold'))
    bb = tp.get_extents()
    tr = Affine2D().translate(-bb.x0, -bb.y0).scale(1, -1)
    if mirror:
        tr = tr.scale(-1, 1).translate(bb.width, 0)
    tr = tr.translate(x, y)
    ax.add_patch(PathPatch(tr.transform_path(tp), fc=color, ec='none'))


def ruler(ax, y):
    ax.plot([20, 120], [y, y], color='black', lw=0.6)
    for i in range(0, 101, 10):
        ax.plot([20 + i, 20 + i], [y, y - (3 if i % 50 == 0 else 1.8)], color='black', lw=0.6)
    ax.text(70, y + 4, 'контроль масштабу: 100 мм (перевірити лінійкою після друку)', ha='center', fontsize=7.5)


SEGS = []
for net in NETS:
    for a, b in res['traces'][net]:
        SEGS.append((net, a, b))
JUMPS = [(net, a, b) for net in NETS for (a, b) in res['jumpers'][net]]
pin_kind = {}
for ref, kind in parts.items():
    for pn, p in pos[ref].items():
        pin_kind[p] = (ref, pn, kind)
jump_holes = {p for (_, a, b) in JUMPS for p in (a, b)}


def oval_dir(p, ref, kind):
    """Овальний майданчик поперек ряду гнізда (більший поясок міді при ручному свердлінні).
    Якщо в сусідньому отворі в напрямку овалу є вивід іншої деталі — майданчик круглий (зазор ≥0,6 мм)."""
    if kind not in ('ESP', 'ADS', 'MCP'):
        return None
    col_x = len({q[0] for q in pos[ref].values()})
    d = 'x' if len({q[1] for q in pos[ref].values()}) > col_x else 'y'
    nb = [(p[0] - 1, p[1]), (p[0] + 1, p[1])] if d == 'x' else [(p[0], p[1] - 1), (p[0], p[1] + 1)]
    if any(q in pin_kind and pin_kind[q][0] != ref for q in nb) or any(q in jump_holes for q in nb):
        return None
    return d


def copper(ax, mirror):
    ax.add_patch(Rectangle((OX, OY), BW, BH, fc='none', ec='black', lw=0.3 * MM2PT / 2.835 * 2.835 / 2.835))
    # кутові мітки контуру плати
    for (cx, cy) in ((OX, OY), (OX + BW, OY), (OX, OY + BH), (OX + BW, OY + BH)):
        ax.plot([cx - 2, cx + 2], [cy, cy], color='black', lw=0.4)
        ax.plot([cx, cx], [cy - 2, cy + 2], color='black', lw=0.4)
    for net, a, b in SEGS:
        (x1, y1), (x2, y2) = xy(a, mirror), xy(b, mirror)
        ax.plot([x1, x2], [y1, y2], color='black', lw=TRACE.get(net, TW) * MM2PT, solid_capstyle='round', zorder=2)
    for p, (ref, pn, kind) in pin_kind.items():
        x, y = xy(p, mirror)
        d = PAD[kind]
        if kind in ('ESP', 'ADS', 'MCP') and pn in ('L1', 'R1', 'VDD', 'GND') and False:
            pass
        ov = oval_dir(p, ref, kind)
        if ov == 'x':
            ax.plot([x - 0.45, x + 0.45], [y, y], color='black', lw=d * MM2PT, solid_capstyle='round', zorder=3)
        elif ov == 'y':
            ax.plot([x, x], [y - 0.45, y + 0.45], color='black', lw=d * MM2PT, solid_capstyle='round', zorder=3)
        else:
            ax.add_patch(Circle((x, y), d / 2, fc='black', ec='none', zorder=3))
        ax.add_patch(Circle((x, y), 0.3, fc='white', ec='none', zorder=4))   # керна для свердла
    for p in jump_holes:
        if p in pin_kind:
            continue
        x, y = xy(p, mirror)
        ax.add_patch(Circle((x, y), 1.0, fc='black', ec='none', zorder=3))
        ax.add_patch(Circle((x, y), 0.3, fc='white', ec='none', zorder=4))
    # квадратні контактні майданчики для першого виводу модулів (орієнтація)
    for ref, pn in (('A1', 'L1'), ('A2', 'VDD'), ('A3', 'GND')):
        x, y = xy(pos[ref][pn], mirror)
        ax.add_patch(Rectangle((x - 1.1, y - 1.1), 2.2, 2.2, fc='black', ec='none', zorder=3.5))
        ax.add_patch(Circle((x, y), 0.3, fc='white', ec='none', zorder=4))
    # підпис у міді — у вільному від міді місці (з зазором ≥1,2 мм)
    tx, ty, tw_, th_ = TEXTBOX
    if mirror:
        tx = OX + BW - (tx - OX) - tw_
    mtext(ax, tx, ty + th_, TEXT, TEXT_SIZE, mirror=not mirror)


# місце для напису в міді: перебрати позиції, де немає міді в межах зазору
TEXT = f'ДМРВ {VER} НИЗ'
TEXT_SIZE = 2.6
_tp = TextPath((0, 0), TEXT, size=TEXT_SIZE, prop=dict(family='DejaVu Sans', weight='bold')).get_extents()
_feat = []
for net, a, b in SEGS:
    _feat.append((xy(a), xy(b), TRACE.get(net, TW) / 2))
for p, (ref, pn, kind) in pin_kind.items():
    _feat.append((xy(p), xy(p), PAD[kind] / 2))
for p in jump_holes:
    _feat.append((xy(p), xy(p), 1.0))


def _dist_rect(px, py, x0, y0, x1, y1):
    dx = max(x0 - px, 0, px - x1)
    dy = max(y0 - py, 0, py - y1)
    return math.hypot(dx, dy)


def _seg_rect_clear(a, b, r, box, clr):
    n = max(2, int(math.dist(a, b) / 0.5))
    for i in range(n + 1):
        px = a[0] + (b[0] - a[0]) * i / n
        py = a[1] + (b[1] - a[1]) * i / n
        if _dist_rect(px, py, *box) < r + clr:
            return False
    return True


TEXTBOX = None
for yy in [OY + BH - 2.0 - k * 1.27 for k in range(0, 60)]:
    for xx in [OX + 2.0 + k * 1.27 for k in range(0, 60)]:
        box = (xx, yy - _tp.height, xx + _tp.width, yy)
        if box[2] > OX + BW - 2 or box[1] < OY + 2:
            continue
        if all(_seg_rect_clear(a, b, r, box, 1.2) for a, b, r in _feat):
            TEXTBOX = (xx, yy - _tp.height, _tp.width, _tp.height)
            break
    if TEXTBOX:
        break
print('text at', TEXTBOX)

# --------------------------- сторінки ---------------------------
LABEL = {'R1': 'R1 47к', 'R2': 'R2 100к', 'R3': 'R3 47к', 'R4': 'R4 100к', 'R5': 'R5 20к', 'R6': 'R6 4,7к',
         'R7': 'R7 47к', 'R8': 'R8 1к', 'R9': 'R9 10к', 'R10': 'R10 10к', 'VD1': 'VD1'}
PADS_SHORT = {'P12': '+12 В', 'PGE': 'МАСА ЕБУ', 'PM5': 'MAP C +5', 'PMS': 'MAP B сиг.', 'PMG': 'MAP A GND',
              'PDM': 'ДМРВ', 'PEC': 'ЕБУ G19', 'PRP': 'RPM',
              'PLS': 'λ сигнал', 'PLG': 'λ маса дв.'}
with PdfPages(f'{OUT}.pdf') as pdf:
    # 1 — для ЛУТ
    fig, ax = new_page()
    ax.text(105, 8, f'ДМРВ — друкована плата для ЛУТ, {VER} (схема v0.23, розводка v7.1) — шар МІДІ',
            ha='center', fontsize=10, weight='bold')
    ax.text(105, 13, 'Друкувати 1:1 («Фактичний розмір», без масштабування), лазерний принтер, максимальна щільність тонера.\n'
            'Прикладати тонером до міді. Напис «НИЗ» на аркуші дзеркальний — на міді він читається правильно.',
            ha='center', va='top', fontsize=7.5)
    copper(ax, mirror=False)
    ruler(ax, OY + BH + 14)
    ax.text(105, OY + BH + 26, f'Розмір плати {BW:.1f} × {BH:.1f} мм. Доріжки 1,0 мм (живлення й маса 1,3 мм), '
            'майданчики 1,8–2,4 мм (гнізда модулів — овальні 1,8×2,7 мм); біла точка — керна для свердла.', ha='center', fontsize=7.5)
    pdf.savefig(fig)
    fig.savefig(f'{OUT}_copper.png', dpi=300)
    plt.close(fig)

    # 2 — розміщення деталей і свердління (вигляд з боку деталей)
    fig, ax = new_page()
    ax.text(105, 8, f'ДМРВ — плата {VER}: вигляд з боку ДЕТАЛЕЙ (мідь просвічує сірим), свердління',
            ha='center', fontsize=10, weight='bold')
    ax.add_patch(Rectangle((OX, OY), BW, BH, fc='white', ec='black', lw=1.2))
    for net, a, b in SEGS:
        (x1, y1), (x2, y2) = xy(a), xy(b)
        ax.plot([x1, x2], [y1, y2], color='#cccccc', lw=TRACE.get(net, TW) * MM2PT, solid_capstyle='round', zorder=1)
    for ref, kind in parts.items():
        if kind == 'PAD':
            continue
        bb = bodies[ref]
        x0, y0 = xy((bb[0], bb[1]))
        x1, y1 = xy((bb[2], bb[3]))
        ax.add_patch(Rectangle((x0, y0), x1 - x0, y1 - y0, fc='none', ec='black', lw=0.9, zorder=3))
        name = {'ESP': 'A1 ESP32 DevKit V1', 'ADS': 'A2 ADS1115', 'MCP': 'A3 MCP4725', 'U': 'U1 MP1584 5 В',
                'SW': 'SA1'}.get(kind, LABEL.get(ref, ref))
        vert = (y1 - y0) > (x1 - x0)
        ax.text((x0 + x1) / 2, (y0 + y1) / 2, name, ha='center', va='center', fontsize=6 if kind in ('R', 'D') else 8,
                rotation=90 if vert else 0, weight='bold', zorder=5,
                bbox=dict(fc='white', ec='none', pad=0.3, alpha=0.8))
    for p, (ref, pn, kind) in pin_kind.items():
        x, y = xy(p)
        ax.add_patch(Circle((x, y), PAD[kind] / 2, fc='white', ec='black', lw=0.5, zorder=4))
        ax.add_patch(Circle((x, y), DRILL[kind] / 2, fc='black', ec='none', zorder=4))
        if kind == 'PAD':
            ax.text(x - 1.8, y, PADS_SHORT[ref], ha='right', va='center', fontsize=6.5, weight='bold')
        if kind == 'D' and pn == 'K':
            ax.text(x, y - 1.6, 'K', ha='center', fontsize=5.5, weight='bold')
    for ji, (net, a, b) in enumerate(JUMPS, 1):
        (x1, y1), (x2, y2) = xy(a), xy(b)
        ax.plot([x1, x2], [y1, y2], color='#0040c0', lw=1.2 * MM2PT, zorder=6)
        ax.text((x1 + x2) / 2, (y1 + y2) / 2 - 1.6, f'перемичка П{ji} (зверху)', ha='center', fontsize=6, color='#0040c0',
                weight='bold', zorder=7)
        for q in (a, b):
            xq, yq = xy(q)
            ax.add_patch(Circle((xq, yq), 0.5, fc='black', ec='none', zorder=7))
    for ref, pn, lab in (('A1', 'L1', 'EN'), ('A1', 'L15', 'VIN'), ('A1', 'R15', '3V3'),
                         ('A2', 'VDD', 'VDD'), ('A3', 'GND', 'GND')):
        x, y = xy(pos[ref][pn])
        ax.text(x + 1.4, y, lab, ha='left', va='center', fontsize=5.5, weight='bold', zorder=8,
                bbox=dict(fc='white', ec='none', pad=0.2))
    ruler(ax, OY + BH + 14)
    holes = {}
    for p, (ref, pn, kind) in pin_kind.items():
        holes[DRILL[kind]] = holes.get(DRILL[kind], 0) + 1
    holes[1.0] = holes.get(1.0, 0) + len([p for p in jump_holes if p not in pin_kind])
    ax.text(20, OY + BH + 26, 'Свердління: ' + ', '.join(f'Ø{d:.1f} мм — {n} отв.' for d, n in sorted(holes.items())) +
            '.\nМодулі — у гнізда PBS; перший вивід модулів — квадратний майданчик на міді. ' + ('Перемичка П1 — дріт зверху.' if len(JUMPS) == 1 else f'Перемички П1–П{len(JUMPS)} — дроти зверху.') + '\n'
            'SA1: 1 — ДМРВ → ЕБУ (байпас), середнє — від\'єднано, 3 — ЦАП → ЕБУ (лише після стенду).\n'
            'Перед установкою: на MCP4725 випаяти підтяжки SDA/SCL; U1 виставити на 5,0 В.',
            ha='left', va='top', fontsize=7.5)
    pdf.savefig(fig)
    fig.savefig(f'{OUT}_parts.png', dpi=150)
    plt.close(fig)

    # 3 — мідь з боку міді (для перевірки після травлення)
    fig, ax = new_page()
    ax.text(105, 8, f'ДМРВ — плата {VER}: МІДЬ, вигляд з боку міді (для перевірки після травлення; НЕ для ЛУТ)',
            ha='center', fontsize=10, weight='bold')
    copper(ax, mirror=True)
    for p, (ref, pn, kind) in pin_kind.items():
        if kind == 'PAD':
            x, y = xy(p, True)
            ax.text(x + 1.8, y, PADS_SHORT[ref], ha='left', va='center', fontsize=6.5, weight='bold', color='#c00000')
    ruler(ax, OY + BH + 14)
    pdf.savefig(fig)
    plt.close(fig)
print('board', round(BW, 1), 'x', round(BH, 1), 'mm; jumps', len(JUMPS), 'segs', len(SEGS))
