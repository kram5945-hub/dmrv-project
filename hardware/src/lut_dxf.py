"""DXF друкованої плати для лазера: вигляд з боку МІДІ, 1:1, мм.
Шари: OUTLINE — контур плати; COPPER — контури міді (що залишається); DRILL — отвори реального діаметра.
Запуск: python3 lut_dxf.py state.json OUT VER"""
import sys, os, runpy
import ezdxf
from shapely.geometry import LineString, Point, Polygon, box
from shapely.ops import unary_union
from shapely import affinity
from matplotlib.textpath import TextPath
from matplotlib.transforms import Affine2D

state, OUT, VER = sys.argv[1:4]
os.environ.setdefault('ROUTER', '/home/claude/wire_route_v8.py'); sys.argv = ['lut_pcb.py', state, '/tmp/_lut_tmp', VER]
G = runpy.run_path('lut_pcb.py')
xy, SEGS, pin_kind, pos = G['xy'], G['SEGS'], G['pin_kind'], G['pos']
TRACE, TW, PAD, DRILL = G['TRACE'], G['TW'], G['PAD'], G['DRILL']
OX, OY, BW, BH = G['OX'], G['OY'], G['BW'], G['BH']
jump_holes, TEXTBOX, TEXT, TEXT_SIZE = G['jump_holes'], G['TEXTBOX'], G['TEXT'], G['TEXT_SIZE']
M = True   # вигляд з боку міді (як с. 3 PDF)
R = 32     # точність дуг
shapes, centers, drills = [], [], []
for net, a, b in SEGS:
    shapes.append(LineString([xy(a, M), xy(b, M)]).buffer(TRACE.get(net, TW) / 2, R))
for p, (ref, pn, kind) in pin_kind.items():
    x, y = xy(p, M); d = PAD[kind]
    ov = G['oval_dir'](p, ref, kind)
    if ov == 'x':
        shapes.append(LineString([(x - 0.45, y), (x + 0.45, y)]).buffer(d / 2, R))
    elif ov == 'y':
        shapes.append(LineString([(x, y - 0.45), (x, y + 0.45)]).buffer(d / 2, R))
    else:
        shapes.append(Point(x, y).buffer(d / 2, R))
    centers.append((x, y)); drills.append((x, y, DRILL[kind]))
for p in jump_holes:
    if p in pin_kind: continue
    x, y = xy(p, M)
    shapes.append(Point(x, y).buffer(1.0, R)); centers.append((x, y)); drills.append((x, y, 1.0))
for ref, pn in (('A1', 'L1'), ('A2', 'VDD'), ('A3', 'GND')):
    x, y = xy(pos[ref][pn], M)
    shapes.append(box(x - 1.1, y - 1.1, x + 1.1, y + 1.1))
# напис у міді (з боку міді читається прямо)
tx, ty, tw_, th_ = TEXTBOX
tx = OX + BW - (tx - OX) - tw_
tp = TextPath((0, 0), TEXT, size=TEXT_SIZE, prop=dict(family='DejaVu Sans', weight='bold'))
bb = tp.get_extents()
tr = Affine2D().translate(-bb.x0, -bb.y0).scale(1, -1).translate(tx, ty + th_)
glyphs = None
for poly in tr.transform_path(tp).to_polygons():
    if len(poly) < 3: continue
    pg = Polygon(poly).buffer(0)
    glyphs = pg if glyphs is None else glyphs.symmetric_difference(pg)
if glyphs is not None: shapes.append(glyphs)
copper = unary_union(shapes)
copper = copper.difference(unary_union([Point(x, y).buffer(0.3, R) for x, y in centers]))   # керна для свердла
outline = box(OX, OY, OX + BW, OY + BH)
copper = copper.intersection(outline)
# сторінка (y вниз) → DXF (y вгору), початок у лівому нижньому куті плати; вигляд такий самий, як на с. 3 PDF
def T(g): return affinity.translate(affinity.scale(g, 1, -1, origin=(0, 0)), -OX, OY + BH)
copper, outline = T(copper), T(outline)
doc = ezdxf.new('R2010'); doc.header['$INSUNITS'] = 4; doc.header['$MEASUREMENT'] = 1
for n, c in (('OUTLINE', 1), ('COPPER', 5), ('DRILL', 3)): doc.layers.add(n, color=c)
msp = doc.modelspace()
def ring(coords, layer): msp.add_lwpolyline(list(coords)[:-1], close=True, dxfattribs={'layer': layer})
ring(outline.exterior.coords, 'OUTLINE')
polys = list(copper.geoms) if copper.geom_type == 'MultiPolygon' else [copper]
nring = 0
for pg in polys:
    ring(pg.exterior.coords, 'COPPER'); nring += 1
    for h in pg.interiors: ring(h.coords, 'COPPER'); nring += 1
for x, y, d in drills:
    msp.add_circle((x - OX, OY + BH - y), d / 2, dxfattribs={'layer': 'DRILL'})
doc.saveas(f'{OUT}.dxf')
print('DXF', OUT, 'board %.1f x %.1f mm; copper islands %d, rings %d, holes %d' % (BW, BH, len(polys), nring, len(drills)))
# прев'ю
import matplotlib; matplotlib.use('Agg'); import matplotlib.pyplot as plt
from matplotlib.patches import PathPatch
from matplotlib.path import Path
fig, ax = plt.subplots(figsize=(7, 7.3)); ax.set_aspect('equal'); ax.axis('off')
rem = outline.difference(copper)
for g in (list(rem.geoms) if rem.geom_type == 'MultiPolygon' else [rem]):
    verts, codes = [], []
    for r in [g.exterior] + list(g.interiors):
        c = list(r.coords); verts += c; codes += [Path.MOVETO] + [Path.LINETO] * (len(c) - 2) + [Path.CLOSEPOLY]
    ax.add_patch(PathPatch(Path(verts, codes), fc='#f2c0a0', ec='none'))
for pg in polys:
    ax.plot(*pg.exterior.xy, color='#a04000', lw=0.4)
for x, y, d in drills: ax.add_patch(plt.Circle((x - OX, OY + BH - y), d / 2, fc='none', ec='green', lw=0.4))
ax.plot(*outline.exterior.xy, color='red', lw=0.8)
ax.set_xlim(-3, BW + 3); ax.set_ylim(-3, BH + 3)
ax.set_title(f'{TEXT}: вигляд з боку міді. Заливка — мідь, яку прибрати', fontsize=9)
fig.savefig(f'{OUT}_preview.png', dpi=200, bbox_inches='tight')
