import schemdraw
import schemdraw.elements as elm

elm.style(elm.STYLE_IEC)
schemdraw.config(fontsize=13.8, unit=2.0, lw=1.6, inches_per_unit=0.25)

F_NOTE = dict(fontsize=12.6, color='#a33')
F_BUS = dict(fontsize=13.8, color='#0b4f9c')

Y5, Y33, YSDA, YSCL = 24.0, 22.5, 21.0, 19.5
XR_END = 60.0


def gnd(d, at):
    d += elm.Ground().at(at)


def conn(d, at, name, side='left'):
    d += elm.Dot(open=True).at(at)
    off = -0.3 if side == 'left' else 0.3
    d += elm.Label().at((at[0] + off, at[1])).label(
        name, fontsize=13.2, halign='right' if side == 'left' else 'left')


def up_to(d, p, y):
    d += elm.Line().at(p).toy(y)
    d += elm.Dot()


def title(d, ic, w, h, text):
    c = ic.center
    d += elm.Label().at((c[0], c[1] - h / 2 - 1.6)).label(text, fontsize=13.8, valign='top')


with schemdraw.Drawing(show=False) as d:
    d.config(bgcolor='white', margin=1.5)

    d += elm.Label().at((-16, 40)).label(
        'ДМРВ — повна схема підключення, v2.8 (за схемою v0.25)', fontsize=16.1, halign='left')

    # ---------- Живлення ----------
    conn(d, (0, 36.5), 'X1:3  маса датчиків ЕБУ — ЧОРНИЙ')
    d += elm.Line().at((0, 36.5)).right().length(1.2)
    gnd(d, d.here)

    conn(d, (0, 32), 'X1:1  +12 В, клема 15 — ЧЕРВОНИЙ')
    d += elm.Fuse().at((0, 32)).right().label('F1\n0,5 А')
    d += elm.Line().right().length(1.0)
    u1 = elm.Ic(pins=[elm.IcPin(name='VIN', side='left'),
                      elm.IcPin(name='GND', side='bottom'),
                      elm.IcPin(name='VOUT', side='right')],
                size=(6.0, 3.0), pinfontsize=11).anchor('VIN')
    d += u1
    c = u1.center
    d += elm.Label().at((c[0], c[1] + 1.9)).label('U1  DC-DC MP1584EN (HW-133A), 5,0 В', fontsize=10.9, valign='bottom')
    gnd(d, u1.GND)

    vl = elm.Line().at(u1.VOUT).right().length(3.0)
    d += vl
    d += elm.Line().at(vl.end).toy(Y5)
    d += elm.Dot()
    d += elm.Label().at((vl.end[0] + 1.0, 30.5)).label(
        '+5V — лише від U1 (окреме живлення 12 В).\nОпорні 5 В ЕБУ не використовуються; X1:2 не підключається.',
        halign='left', **F_NOTE)

    # ---------- Шини ----------
    d += elm.Line().at((2.0, Y5)).tox(XR_END)
    d += elm.Label().at((XR_END + 0.3, Y5)).label('+5V', halign='left', **F_BUS)
    for y, n in [(Y33, '+3V3'), (YSDA, 'SDA'), (YSCL, 'SCL')]:
        d += elm.Line().at((20.0, y)).tox(XR_END)
        d += elm.Label().at((XR_END + 0.3, y)).label(n, halign='left', **F_BUS)

    # ---------- Модулі ----------
    ads = elm.Ic(pins=[elm.IcPin(name='VDD', side='top', slot='1/3'),
                       elm.IcPin(name='SDA', side='top', slot='2/3'),
                       elm.IcPin(name='SCL', side='top', slot='3/3'),
                       elm.IcPin(name='A0', side='left', slot='3/4'),
                       elm.IcPin(name='A1', side='left', slot='2/4'),
                       elm.IcPin(name='GND', side='bottom', slot='1/4'),
                       elm.IcPin(name='ADDR', side='bottom', slot='2/4'),
                       elm.IcPin(name='A2', side='bottom', slot='3/4'),
                       elm.IcPin(name='A3', side='bottom', slot='4/4')],
                 size=(8.0, 6.0), pinfontsize=12).anchor('center').at((26, 10))
    d += ads
    title(d, ads, 5, 6, 'A2  ADS1115\n(0x48)')

    esp = elm.Ic(pins=[elm.IcPin(name='VIN', side='top', slot='1/4'),
                       elm.IcPin(name='3V3', side='top', slot='2/4'),
                       elm.IcPin(name='D21', side='top', slot='3/4'),
                       elm.IcPin(name='D22', side='top', slot='4/4'),
                       elm.IcPin(name='GND', side='bottom', slot='1/2'),
                       elm.IcPin(name='D34', side='bottom', slot='2/2')],
                 size=(7.0, 6.0), pinfontsize=12).anchor('center').at((40, 10))
    d += esp
    title(d, esp, 7, 6, 'A1  ESP32 DevKit V1\n(30 виводів)')

    mcp = elm.Ic(pins=[elm.IcPin(name='VCC', side='top', slot='1/3'),
                       elm.IcPin(name='SDA', side='top', slot='2/3'),
                       elm.IcPin(name='SCL', side='top', slot='3/3'),
                       elm.IcPin(name='GND', side='bottom', slot='1/2'),
                       elm.IcPin(name='GND ', side='bottom', slot='2/2'),
                       elm.IcPin(name='OUT', side='right')],
                 size=(5.0, 6.0), pinfontsize=12).anchor('center').at((53, 10))
    d += mcp
    title(d, mcp, 5, 6, 'A3  MCP4725\n(0x60/0x62)')

    # підключення до шин
    up_to(d, ads.VDD, Y33)
    up_to(d, ads.SDA, YSDA)
    up_to(d, ads.SCL, YSCL)
    up_to(d, esp['VIN'], Y5)
    up_to(d, esp['3V3'], Y33)
    up_to(d, esp.D21, YSDA)
    up_to(d, esp.D22, YSCL)
    up_to(d, mcp.VCC, Y5)
    up_to(d, mcp.SDA, YSDA)
    up_to(d, mcp.SCL, YSCL)
    for p in (ads.GND, ads.ADDR, esp.GND, mcp.GND):
        gnd(d, p)

    # ---------- Датчик MAP ----------
    conn(d, (0, 18.4), 'X2:C  +5 В датчика MAP (Delphi 16137039) — ФІОЛЕТОВИЙ')
    d += elm.Line().at((0, 18.4)).tox(2.0)
    d += elm.Line().toy(Y5)
    d += elm.Dot()
    conn(d, (0, 17.2), 'X2:A  маса датчика MAP — КОРИЧНЕВИЙ')
    d += elm.Line().at((0, 17.2)).tox(1.0)
    gnd(d, d.here)
    conn(d, (0, 16.0), 'X2:B  сигнал датчика MAP — ПОМАРАНЧЕВИЙ')
    d += elm.Line().at((0, 16.0)).right().length(2.6)
    d += elm.Resistor().right().label('R1\n47 кОм*')
    d += elm.Dot()
    n1 = d.here
    d += elm.Resistor().at(n1).down().label('R2\n100 кОм*', loc='bottom')
    gnd(d, d.here)
    l1 = elm.Line().at(n1).right().length(2.0)
    d += l1
    d += elm.Wire('|-').at(l1.end).to(ads.A0)

    # ---------- Навчальний ДМРВ ----------
    conn(d, (0, 7.0), 'X1:5  вихід безконтактного ДМРВ — ЖОВТИЙ\n(провід ДМРВ→ЕБУ розрізано: від ДМРВ)')
    d += elm.Line().at((0, 7.0)).right().length(1.3)
    d += elm.Dot()
    dm = d.here
    d += elm.Line().at(dm).up().length(2.4)
    d += elm.Label().at((dm[0], dm[1] + 2.45)).label('→ SA1:1 (байпас)', fontsize=11.5, color='#0b4f9c', valign='bottom')
    d += elm.Line().at(dm).right().length(1.3)
    d += elm.Resistor().right().label('R3\n47 кОм*')
    d += elm.Dot()
    n2 = d.here
    d += elm.Resistor().at(n2).down().label('R4\n100 кОм*', loc='bottom')
    gnd(d, d.here)
    l2 = elm.Line().at(n2).right().length(2.0)
    d += l2
    d += elm.Wire('|-').at(l2.end).to(ads.A1)

    # ---------- RPM ----------
    yr = -4.0
    conn(d, (0, yr), 'X1:4  сигнал ЕБУ → комутатор — ЗЕЛЕНИЙ\n(відвід, ≤15 В)')
    d += elm.Line().at((0, yr)).right().length(2.6)
    d += elm.Resistor().right().label('R5\n20 кОм*')
    d += elm.Line().right().length(2.4)
    d += elm.Resistor().right().label('R6\n4,7 кОм*')
    d += elm.Dot()
    n3 = d.here
    d += elm.Resistor().at(n3).down().label('R7\n47 кОм*', loc='bottom')
    gnd(d, d.here)
    l3 = elm.Line().at(n3).tox(33.0)
    d += l3
    k = l3.end
    d += elm.Dot().at(k)
    d += elm.Diode().at(k).up().label('VD1\n1N5819', loc='bottom')
    d += elm.Line().toy(Y33)
    d += elm.Dot()
    d += elm.Wire('-|').at(k).to(esp.D34)

    # ---------- Лямбда-зонд (диференційний вхід A2 − A3) ----------
    for yl, cname, rn, pin in ((-9.0, 'X1:7  сигнал лямбда-зонда — БІЛИЙ\n(відвід, провід не розрізати)', 'R9', ads.A2),):
        conn(d, (0, yl), cname)
        d += elm.Line().at((0, yl)).right().length(2.6)
        rr = elm.Resistor().right().label(f'{rn}\n10 кОм')
        d += rr
        px_, py_ = pin
        d += elm.Line().at(rr.end).tox(px_)
        d += elm.Line().toy(py_)
    d += elm.Label().at((0.5, -11.2)).label(
        'λ: ADS1115 міряє A2 відносно маси плати (X1:3); A3 не підключається.\n'
        'Дроти нагрівача зонда (зазвичай два білі) не підключаються. Лінія λ перетинає лінію RPM без з\'єднання.',
        halign='left', **F_NOTE)

    # ---------- microSD (навісний монтаж, v0.25) ----------
    bx0, bx1, by0, by1 = 60.0, 64.0, -12.0, -4.0
    for (xa, ya), (xb, yb) in (((bx0, by0), (bx1, by0)), ((bx1, by0), (bx1, by1)), ((bx1, by1), (bx0, by1)), ((bx0, by1), (bx0, by0))):
        d += elm.Line().at((xa, ya)).to((xb, yb))
    d += elm.Label().at(((bx0 + bx1) / 2, by0 - 0.4)).label('A4  міні-модуль microSD (SPI)\nнавісний монтаж', fontsize=13.8, valign='top')
    for k, (pin, lab) in enumerate((('VCC', '+5V — A1 «VIN», отвір C35'), ('GND', 'GND — A1 «GND», отвір D25'),
                                    ('CS', 'A1 «D4», отвір G25'), ('SCK', 'A1 «D18», отвір K25'),
                                    ('MOSI', 'A1 «D23», отвір Q25'), ('MISO', 'A1 «D19», отвір L25'))):
        yy = by1 - 0.9 - k * 1.25
        d += elm.Label().at((bx0 + 0.3, yy)).label(pin, loc='right', fontsize=12, halign='left')
        d += elm.Line().at((bx0, yy)).left().length(1.4).linestyle('--')
        d += elm.Label().at(d.here).label(lab, loc='left', fontsize=11, color='#0040c0')
    d += elm.Label().at((44.0, -15.2)).label(
        'A4 паяти дротами до ніжок гнізда A1 з боку доріжок (бік з написами); розводку v7.2 не змінювати.\n'
        'VCC — від +5V (VIN): стабілізатор 3,3 В є на модулі. CS — GPIO4 (D4). Порядок виводів звірити з написами модуля.', halign='left', **F_NOTE)

    # ---------- Вихід G19 ----------
    d += elm.Line().at(mcp.OUT).right().length(0.8)
    d += elm.Resistor().right().label('R8\n1 кОм*')
    r8e = d.here
    X = r8e[0] + 2.6
    y0 = r8e[1]
    t3, t1, cc = (X, y0), (X, y0 + 3.0), (X + 2.4, y0 + 1.5)
    d += elm.Line().at(r8e).to(t3)
    for p in (t1, t3, cc):
        d += elm.Dot(open=True, radius=0.12).at(p)
    d += elm.Line().at(cc).to((X + 0.45, y0 + 1.55)).linewidth(2.2)
    d += elm.Label().at((X - 0.15, y0 - 0.25)).label('3', fontsize=10.3, halign='right', valign='top')
    d += elm.Label().at((X - 0.15, y0 + 3.25)).label('1', fontsize=10.3, halign='right', valign='bottom')
    d += elm.Label().at((cc[0] + 0.1, cc[1] + 0.35)).label('2', fontsize=10.3, halign='left')
    d += elm.Label().at((X + 2.2, y0 - 1.6)).label('SA1  ON-OFF-ON', fontsize=11.5)
    lb = elm.Line().at(t1).left().length(3.4)
    d += lb
    d += elm.Label().at((X - 0.7, lb.end[1] + 0.25)).label('ДМРВ (X1:5)', fontsize=11.5, color='#0b4f9c', valign='bottom', halign='right')
    la = elm.Line().at(cc).right().length(1.2)
    d += la
    conn(d, la.end, 'X1:6  → вхід G19 ЕБУ — СИНІЙ', side='right')

    for ext in ('svg', 'pdf'):
        d.save(f'/home/claude/out/DMRV wiring v2.8 print.{ext}')
    d.save('/home/claude/out/DMRV wiring v2.8 print.png', dpi=110)
print('ok')
