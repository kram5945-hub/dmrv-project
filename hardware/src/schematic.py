import schemdraw
import schemdraw.elements as elm

elm.style(elm.STYLE_IEC)
schemdraw.config(fontsize=11, unit=2.2, lw=1.1)

F_NET = dict(fontsize=10, color='#0b4f9c')
F_NOTE = dict(fontsize=9, color='#a33')


def gnd(d, at):
    d += elm.Ground().at(at)


def net(d, at, name, side='right'):
    d += elm.Label().at(at).label(name, loc=side, **F_NET)


def conn(d, at, name, side='left'):
    d += elm.Dot(open=True).at(at)
    off = -0.3 if side == 'left' else 0.3
    d += elm.Label().at((at[0] + off, at[1])).label(
        name, fontsize=10, halign='right' if side == 'left' else 'left')


def header(d, xy, text):
    d += elm.Label().at(xy).label(text, fontsize=13, halign='left')


def ic_title(d, ic, h, text, dy=0.3):
    c = ic.center
    d += elm.Label().at((c[0], c[1] + h / 2 + dy)).label(text, fontsize=10, valign='bottom')


def note(d, xy, text):
    d += elm.Label().at(xy).label(text, halign='left', **F_NOTE)


with schemdraw.Drawing(show=False) as d:
    d.config(bgcolor='white', margin=1.5)

    # ===== 1. Живлення =====
    header(d, (0, 2.6), '1. Живлення')
    conn(d, (0, 0), 'X1:1  +12 В (окреме живлення)')
    d += elm.Fuse().at((0, 0)).right().label('F1\n0,5 А')
    d += elm.Line().right().length(1.0)
    u1 = elm.Ic(pins=[elm.IcPin(name='VIN', side='left'),
                      elm.IcPin(name='GND', side='bottom'),
                      elm.IcPin(name='VOUT', side='right')],
                size=(3.4, 2.0)).anchor('VIN')
    d += u1
    ic_title(d, u1, 2.0, 'U1  DC-DC\n12–15 В → 5 В, ≥1 А')
    gnd(d, u1.GND)
    d += elm.Line().at(u1.VOUT).right().length(1.2)
    dc_out = d.here

    dcl = elm.Line().at(dc_out).right().length(1.0)
    d += dcl
    d += elm.Dot().at(dcl.end)
    v5 = dcl.end
    d += elm.Vdd().at(v5).label('+5V', fontsize=10)
    d += elm.Line().at(v5).right().length(1.5)
    net(d, d.here, '→ A1 «5V»')
    note(d, (0, -2.6),
         '+5V — лише від U1 (окреме живлення 12 В через перетворювач).\n'
         'Опорні 5 В ЕБУ не використовуються; X1:2 не підключається.')
    conn(d, (0, -5.0), 'X1:3  маса датчиків ЕБУ')
    d += elm.Line().at((0, -5.0)).right().length(1.2)
    gnd(d, d.here)

    # ===== 2. ESP32 =====
    ex, ey = 31, -1.0
    header(d, (ex - 6, 2.6), '2. Контролер')
    a1 = elm.Ic(pins=[elm.IcPin(name='5V', side='left', slot='3/3'),
                      elm.IcPin(name='3V3', side='left', slot='2/3'),
                      elm.IcPin(name='GND', side='left', slot='1/3'),
                      elm.IcPin(name='GPIO21 (SDA)', side='right', slot='3/3'),
                      elm.IcPin(name='GPIO22 (SCL)', side='right', slot='2/3'),
                      elm.IcPin(name='GPIO34 (RPM)', side='right', slot='1/3')],
                size=(5.6, 4.4)).anchor('center').at((ex, ey))
    d += a1
    ic_title(d, a1, 4.4, 'A1  ESP32 DevKitC V4 (ESP32-WROOM-32E)')
    d += elm.Line().at(a1['5V']).left().length(0.8)
    net(d, d.here, '+5V', 'left')
    d += elm.Line().at(a1['3V3']).left().length(0.8)
    net(d, d.here, '+3V3 (вихід стабілізатора плати)', 'left')
    d += elm.Line().at(a1['GND']).left().length(0.8)
    gnd(d, d.here)
    for pin, n in [('GPIO21 (SDA)', 'SDA'), ('GPIO22 (SCL)', 'SCL'),
                   ('GPIO34 (RPM)', 'RPM')]:
        d += elm.Line().at(a1[pin]).right().length(0.8)
        net(d, d.here, n)

    # ===== 3. ADS1115 =====
    ax, ay = 31, -12.5
    header(d, (ax - 6, ay + 4.0), '3. Зовнішній АЦП')
    a2 = elm.Ic(pins=[elm.IcPin(name='VDD', side='left', slot='4/4'),
                      elm.IcPin(name='GND', side='left', slot='3/4'),
                      elm.IcPin(name='ADDR', side='left', slot='2/4'),
                      elm.IcPin(name='ALRT', side='left', slot='1/4'),
                      elm.IcPin(name='SDA', side='right', slot='6/6'),
                      elm.IcPin(name='SCL', side='right', slot='5/6'),
                      elm.IcPin(name='A0', side='right', slot='4/6'),
                      elm.IcPin(name='A1', side='right', slot='3/6'),
                      elm.IcPin(name='A2', side='right', slot='2/6'),
                      elm.IcPin(name='A3', side='right', slot='1/6')],
                size=(4.0, 5.0)).anchor('center').at((ax, ay))
    d += a2
    ic_title(d, a2, 5.0, 'A2  модуль ADS1115')
    d += elm.Line().at(a2.VDD).left().length(0.8)
    net(d, d.here, '+3V3', 'left')
    d += elm.Line().at(a2.GND).left().length(0.8)
    gnd(d, d.here)
    d += elm.Line().at(a2.ADDR).left().length(0.8)
    net(d, d.here, 'GND', 'left')
    d += elm.Line().at(a2.ALRT).left().length(0.8)
    net(d, d.here, 'н/п', 'left')
    for pin, n in [('SDA', 'SDA'), ('SCL', 'SCL'), ('A0', 'MAP'), ('A1', 'REF'),
                   ('A2', 'GND (не використ.)'), ('A3', 'GND (не використ.)')]:
        d += elm.Line().at(a2[pin]).right().length(0.8)
        net(d, d.here, n)
    note(d, (ax - 6, ay - 4.2),
         'ADDR → GND: адреса I²C 0x48.\n'
         'Модуль живиться від +3V3, тому його підтяжки I²C\n'
         'не подають 5 В на GPIO ESP32.')

    # ===== 4/5. Аналогові входи: лише дільник =====
    def divider(x0, y0, title, cname, ra, rb, out):
        global d
        header(d, (x0, y0 + 2.6), title)
        conn(d, (x0, y0), cname)
        d += elm.Resistor().at((x0, y0)).right().label(f'{ra}\n22 кОм*')
        d += elm.Dot()
        n1 = d.here
        d += elm.Resistor().down().label(f'{rb}\n33 кОм*', loc='bottom')
        gnd(d, d.here)
        d += elm.Line().at(n1).right().length(2.0)
        net(d, d.here, out)

    mx, my = 0, -14
    divider(mx, my, '4. Вхід MAP (AUTLOG AS4954)', 'X2:3  вихід MAP',
            'R1', 'R2', '→ A2 «A0» (MAP)')
    conn(d, (mx, my - 4.2), 'X2:1  живлення MAP')
    d += elm.Line().at((mx, my - 4.2)).right().length(1.2)
    net(d, d.here, '+5V')
    conn(d, (mx, my - 5.4), 'X2:2  маса MAP')
    d += elm.Line().at((mx, my - 5.4)).right().length(1.2)
    gnd(d, d.here)

    divider(0, -25, '5. Вхід навчального сигналу (безконтактний ДМРВ)',
            'X1:5  сигнал ДМРВ\n(паралельно, до ЕБУ\nне розривати)',
            'R3', 'R4', '→ A2 «A1» (REF)')

    # ===== 6. RPM: лише дільник =====
    px, py = 0, -34
    header(d, (px, py + 4.2), '6. Вхід RPM (сигнал керування комутатором, 4 імп./оберт)')
    conn(d, (px, py), 'X1:4  RPM\n(≤15 В, з запасом)')
    d += elm.Resistor().at((px, py)).right().label('R5\n22 кОм*')
    d += elm.Resistor().right().label('R6\n4,7 кОм*')
    d += elm.Dot()
    q = d.here
    d += elm.Resistor().down().label('R7\n10 кОм*', loc='bottom')
    gnd(d, d.here)
    d += elm.Line().at(q).right().length(2.4)
    d += elm.Dot()
    k = d.here
    d += elm.Diode().at(k).up().label('VD1\n1N5819', loc='bottom')
    d += elm.Vdd().label('+3V3', fontsize=10)
    d += elm.Line().at(k).right().length(2.0)
    net(d, d.here, 'RPM → A1 «GPIO34»')
    note(d, (px + 12, py - 1.6),
         'Коефіцієнт 10/(22+4,7+10) = 0,27:\n'
         'низький рівень 0,5 В → 0,14 В; 10 В → 2,7 В; 12 В → 3,3 В —\n'
         'імпульси впевнено читаються й при прокручуванні стартером.\n'
         'Вище ≈13 В VD1 (Шотткі) обмежує напругу на GPIO34 ≈3,5–3,6 В;\n'
         'струм через VD1 обмежують R5+R6 (при 15 В < 0,1 мА).')

    # ===== 7. Вихід G19 (лише стенд) =====
    ox, oy = 27, -26
    header(d, (ox - 2, oy + 4.0), '7. Вихідний каскад G19 (ЛИШЕ СТЕНД)')
    a3 = elm.Ic(pins=[elm.IcPin(name='GND', side='left', slot='5/5'),
                      elm.IcPin(name='VCC', side='left', slot='4/5'),
                      elm.IcPin(name='SDA', side='left', slot='3/5'),
                      elm.IcPin(name='SCL', side='left', slot='2/5'),
                      elm.IcPin(name='GND ', side='left', slot='1/5'),
                      elm.IcPin(name='OUT', side='right', slot='3/5')],
                size=(3.6, 4.0)).anchor('center').at((ox + 3.0, oy))
    d += a3
    ic_title(d, a3, 4.0, 'A3  модуль MCP4725 (ЦАП 12 біт, I²C)')
    for pin, n in [('VCC', '+5V'), ('SDA', 'SDA'), ('SCL', 'SCL'), ('GND ', 'GND')]:
        d += elm.Line().at(a3[pin]).left().length(1.2)
        net(d, d.here, n, 'left')
    d += elm.Line().at(a3.GND).left().length(2.8)
    gnd(d, d.here)
    d += elm.Line().at(a3.OUT).right().length(0.6)
    d += elm.Resistor().right().label('R8\n1 кОм*')
    d += elm.Switch().right().label('JP2\nрозімкнено', loc='top')
    conn(d, d.here, 'X1:6  вихід G19 → ЕБУ', side='right')
    note(d, (ox - 2, oy - 3.6),
         'A3 на спільній шині I²C з ADS1115. Виводи — як на модулі: GND, VCC, SDA, SCL, GND, OUT.\n'
         'Адреса — перемичкою ADDR на модулі (не замикати): 0x60, з MCP4725A1 — 0x62. Конфлікту з 0x48 немає.\n'
         'Живлення +5V: вихід 0–5 В — покриває 0,35–4,71 В ДМРВ.\n'
         'ОБОВ\'ЯЗКОВО: випаяти підтяжки SDA/SCL на модулі MCP4725 (інакше 5 В на GPIO ESP32).\n'
         'Рівень «1» I²C = 3,3 В < 0,7·VDD = 3,5 В — поза специфікацією; перевірити на стенді.\n'
         'JP2 не замикати до перевірки виходу на стенді (ТЗ, «Режим 3»).')

    # ===== Примітки =====
    d += elm.Label().at((25, -33)).label(
        'Примітки\n'
        '1. * — попередні номінали.\n'
        '    R1/R2, R3/R4: 5 В на вході → 3,0 В на вході АЦП (≤ живлення ADS1115 3,3 В).\n'
        '    ДМРВ (виміряно 0,35–4,71 В) → 0,21–2,83 В на A1. Навантаження лінії ДМРВ 55 кОм —\n'
        '    перевірити, що сигнал на ЕБУ не змінюється (до/після підключення).\n'
        '2. Конденсаторів немає; єдиний діод — VD1 на вході RPM. Немає захисту від\n'
        '    переплутаної полярності живлення; фільтрацію шуму виконує прошивка.\n'
        '3. Усі маси — одна точка: маса датчиків ЕБУ (X1:3), не кузов.\n'
        '4. GPIO21 (SDA), GPIO22 (SCL), GPIO34 (RPM) збігаються з config.h прошивки. DAC ESP32 (GPIO25) не використовується.\n'
        '5. G42 до схеми не підключається; його штатна проводка не змінюється.\n'
        '6. Схема попередня; на стенді й на автомобілі не перевірена.',
        halign='left', fontsize=10)

    for ext in ('svg', 'pdf'):
        d.save(f'/home/claude/out/DMRV schema v0.13.{ext}')
    d.save('/home/claude/out/DMRV schema v0.13.png', dpi=110)
print('ok')
