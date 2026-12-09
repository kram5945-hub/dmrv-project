import schemdraw
import schemdraw.elements as elm

elm.style(elm.STYLE_IEC)
schemdraw.config(fontsize=12, unit=2.0, lw=1.2)

F_NOTE = dict(fontsize=11, color='#a33')
F_BUS = dict(fontsize=12, color='#0b4f9c')

Y5, Y33, YSDA, YSCL = 24.0, 22.5, 21.0, 19.5
XR_END = 68.0


def gnd(d, at):
    d += elm.Ground().at(at)


def conn(d, at, name, side='left'):
    d += elm.Dot(open=True).at(at)
    off = -0.3 if side == 'left' else 0.3
    d += elm.Label().at((at[0] + off, at[1])).label(
        name, fontsize=11.5, halign='right' if side == 'left' else 'left')


def up_to(d, p, y):
    d += elm.Line().at(p).toy(y)
    d += elm.Dot()


def title(d, ic, w, h, text):
    c = ic.center
    d += elm.Label().at((c[0], c[1] - h / 2 - 1.6)).label(text, fontsize=12, valign='top')


with schemdraw.Drawing(show=False) as d:
    d.config(bgcolor='white', margin=1.5)

    d += elm.Label().at((-16, 40)).label(
        'ДМРВ — повна схема підключення, v1.4 (за схемою v0.13)', fontsize=14, halign='left')

    # ---------- Живлення ----------
    conn(d, (0, 36.5), 'X1:3  маса датчиків ЕБУ')
    d += elm.Line().at((0, 36.5)).right().length(1.2)
    gnd(d, d.here)

    conn(d, (0, 32), 'X1:1  +12 В (окреме живлення)')
    d += elm.Fuse().at((0, 32)).right().label('F1\n0,5 А')
    d += elm.Line().right().length(1.0)
    u1 = elm.Ic(pins=[elm.IcPin(name='VIN', side='left'),
                      elm.IcPin(name='GND', side='bottom'),
                      elm.IcPin(name='VOUT', side='right')],
                size=(3.4, 2.0)).anchor('VIN')
    d += u1
    c = u1.center
    d += elm.Label().at((c[0], c[1] + 1.3)).label('U1  DC-DC 12–15 → 5 В, ≥1 А', fontsize=9.5, valign='bottom')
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
        d += elm.Line().at((27.0, y)).tox(XR_END)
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
                 size=(5.0, 6.0)).anchor('center').at((33, 10))
    d += ads
    title(d, ads, 5, 6, 'A2  ADS1115\n(адреса 0x48)')

    esp = elm.Ic(pins=[elm.IcPin(name='5V', side='top', slot='1/4'),
                       elm.IcPin(name='3V3', side='top', slot='2/4'),
                       elm.IcPin(name='IO21', side='top', slot='3/4'),
                       elm.IcPin(name='IO22', side='top', slot='4/4'),
                       elm.IcPin(name='GND', side='bottom', slot='1/2'),
                       elm.IcPin(name='IO34', side='bottom', slot='2/2')],
                 size=(7.0, 6.0)).anchor('center').at((48, 10))
    d += esp
    title(d, esp, 7, 6, 'A1  ESP32 DevKitC V4\n(ESP32-WROOM-32E)')

    mcp = elm.Ic(pins=[elm.IcPin(name='VCC', side='top', slot='1/3'),
                       elm.IcPin(name='SDA', side='top', slot='2/3'),
                       elm.IcPin(name='SCL', side='top', slot='3/3'),
                       elm.IcPin(name='GND', side='bottom', slot='1/2'),
                       elm.IcPin(name='GND ', side='bottom', slot='2/2'),
                       elm.IcPin(name='OUT', side='right')],
                 size=(5.0, 6.0)).anchor('center').at((62, 10))
    d += mcp
    title(d, mcp, 5, 6, 'A3  MCP4725 (виводи: GND,VCC,SDA,SCL,GND,OUT)\n(адреса 0x60/0x62 — перемичкою ADDR)')

    # підключення до шин
    up_to(d, ads.VDD, Y33)
    up_to(d, ads.SDA, YSDA)
    up_to(d, ads.SCL, YSCL)
    up_to(d, esp['5V'], Y5)
    up_to(d, esp['3V3'], Y33)
    up_to(d, esp.IO21, YSDA)
    up_to(d, esp.IO22, YSCL)
    up_to(d, mcp.VCC, Y5)
    up_to(d, mcp.SDA, YSDA)
    up_to(d, mcp.SCL, YSCL)
    for p in (ads.GND, ads.ADDR, ads.A2, ads.A3, esp.GND, mcp.GND, mcp['GND ']):
        gnd(d, p)

    # ---------- Датчик MAP ----------
    conn(d, (0, 18.4), 'X2:1  живлення датчика MAP (AS4954)')
    d += elm.Line().at((0, 18.4)).tox(2.0)
    d += elm.Line().toy(Y5)
    d += elm.Dot()
    conn(d, (0, 17.2), 'X2:2  маса датчика MAP')
    d += elm.Line().at((0, 17.2)).tox(1.0)
    gnd(d, d.here)
    conn(d, (0, 16.0), 'X2:3  вихід датчика MAP')
    d += elm.Line().at((0, 16.0)).right().length(2.6)
    d += elm.Resistor().right().label('R1\n22 кОм*')
    d += elm.Dot()
    n1 = d.here
    d += elm.Resistor().at(n1).down().label('R2\n33 кОм*', loc='bottom')
    gnd(d, d.here)
    l1 = elm.Line().at(n1).right().length(2.0)
    d += l1
    d += elm.Wire('|-').at(l1.end).to(ads.A0)

    # ---------- Навчальний ДМРВ ----------
    conn(d, (0, 7.0), 'X1:5  вихід безконтактного ДМРВ\n(відвід; лінію до ЕБУ не розривати)')
    d += elm.Line().at((0, 7.0)).right().length(2.6)
    d += elm.Resistor().right().label('R3\n22 кОм*')
    d += elm.Dot()
    n2 = d.here
    d += elm.Resistor().at(n2).down().label('R4\n33 кОм*', loc='bottom')
    gnd(d, d.here)
    l2 = elm.Line().at(n2).right().length(2.0)
    d += l2
    d += elm.Wire('|-').at(l2.end).to(ads.A1)

    # ---------- RPM ----------
    yr = -4.0
    conn(d, (0, yr), 'X1:4  сигнал ЕБУ → комутатор\n(відвід, ≤15 В)')
    d += elm.Line().at((0, yr)).right().length(2.6)
    d += elm.Resistor().right().label('R5\n22 кОм*')
    d += elm.Resistor().right().label('R6\n4,7 кОм*')
    d += elm.Dot()
    n3 = d.here
    d += elm.Resistor().at(n3).down().label('R7\n10 кОм*', loc='bottom')
    gnd(d, d.here)
    l3 = elm.Line().at(n3).tox(41.0)
    d += l3
    k = l3.end
    d += elm.Dot().at(k)
    d += elm.Diode().at(k).up().label('VD1\n1N5819', loc='bottom')
    d += elm.Line().toy(Y33)
    d += elm.Dot()
    d += elm.Wire('-|').at(k).to(esp.IO34)

    # ---------- Вихід G19 ----------
    d += elm.Line().at(mcp.OUT).right().length(0.8)
    d += elm.Resistor().right().label('R8\n1 кОм*')
    d += elm.Switch().right().label('JP2\nрозімкнено', loc='top')
    conn(d, d.here, 'X1:6  → вхід G19 ЕБУ', side='right')

    # ---------- Примітки ----------
    d += elm.Label().at((-16, -11)).label(
        'Примітки\n'
        '1. * — попередні номінали; перерахувати після вимірювань (сигнал ДМРВ, AS4954, амплітуда RPM, вхідний опір G19).\n'
        '2. Усі маси — одна точка: маса датчиків ЕБУ (X1:3), не кузов. Конденсаторів у схемі немає; фільтрація — у прошивці.\n'
        '3. Діод VD1 (Шотткі) обмежує напругу на GPIO34 рівнем ≈3,6 В. Захисту від переплутаної полярності живлення немає.\n'
        '4. ADS1115 — від +3V3; MCP4725 — від +5V (вихід 0–5 В). На модулі MCP4725 ОБОВ\'ЯЗКОВО випаяти підтяжки SDA/SCL —\n'
        '    інакше шина I²C підтягується до 5 В і пошкоджує ESP32. Рівень «1» 3,3 В нижче 0,7·VDD MCP4725 — перевірити на стенді.\n'
        '5. JP2 не замикати, доки вихід не перевірено на стенді. Коли JP2 замкнено, вихід безконтактного ДМРВ\n'
        '    від входу G19 ЕБУ від\'єднати — два джерела на одному вході неприпустимі.\n'
        '6. GPIO21/22/34 збігаються з config.h прошивки. ALRT ADS1115 не підключається. G42 до схеми не підключається.\n'
        '7. Схема попередня; на стенді й на автомобілі не перевірена.',
        halign='left', valign='top', fontsize=12)

    for ext in ('svg', 'pdf'):
        d.save(f'/home/claude/out/DMRV wiring v1.4.{ext}')
    d.save('/home/claude/out/DMRV wiring v1.4.png', dpi=110)
print('ok')
