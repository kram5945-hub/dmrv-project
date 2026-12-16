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
    ic_title(d, u1, 2.0, 'U1  DC-DC MP1584EN\n(модуль HW-133A), вихід 5,0 В')
    gnd(d, u1.GND)
    d += elm.Line().at(u1.VOUT).right().length(1.2)
    dc_out = d.here

    dcl = elm.Line().at(dc_out).right().length(1.0)
    d += dcl
    d += elm.Dot().at(dcl.end)
    v5 = dcl.end
    d += elm.Vdd().at(v5).label('+5V', fontsize=10)
    d += elm.Line().at(v5).right().length(1.5)
    net(d, d.here, '→ A1 «VIN»')
    note(d, (0, -2.6),
         '+5V — лише від U1 (окреме живлення 12 В через перетворювач).\n'
         'Опорні 5 В ЕБУ не використовуються; X1:2 не підключається.')
    conn(d, (0, -5.0), 'X1:3  маса датчиків ЕБУ')
    d += elm.Line().at((0, -5.0)).right().length(1.2)
    gnd(d, d.here)

    # ===== 2. ESP32 =====
    ex, ey = 31, -1.0
    header(d, (ex - 6, 3.9), '2. Контролер')
    a1 = elm.Ic(pins=[elm.IcPin(name='VIN', side='left', slot='3/3'),
                      elm.IcPin(name='3V3', side='left', slot='2/3'),
                      elm.IcPin(name='GND', side='left', slot='1/3'),
                      elm.IcPin(name='D21 (SDA)', side='right', slot='7/7'),
                      elm.IcPin(name='D22 (SCL)', side='right', slot='6/7'),
                      elm.IcPin(name='D34 (RPM)', side='right', slot='5/7'),
                      elm.IcPin(name='D18 (SCK)', side='right', slot='4/7'),
                      elm.IcPin(name='D19 (MISO)', side='right', slot='3/7'),
                      elm.IcPin(name='D23 (MOSI)', side='right', slot='2/7'),
                      elm.IcPin(name='D4 (SD CS)', side='right', slot='1/7')],
                size=(5.6, 6.4)).anchor('center').at((ex, ey))
    d += a1
    ic_title(d, a1, 6.4, 'A1  ESP32 DevKit V1, 30 виводів (ESP-WROOM-32)')
    d += elm.Line().at(a1['VIN']).left().length(0.8)
    net(d, d.here, '+5V', 'left')
    d += elm.Line().at(a1['3V3']).left().length(0.8)
    net(d, d.here, '+3V3 (вихід стабілізатора плати)', 'left')
    d += elm.Line().at(a1['GND']).left().length(0.8)
    gnd(d, d.here)
    for pin, n in [('D21 (SDA)', 'SDA'), ('D22 (SCL)', 'SCL'),
                   ('D34 (RPM)', 'RPM'), ('D18 (SCK)', 'SD_SCK'), ('D19 (MISO)', 'SD_MISO'),
                   ('D23 (MOSI)', 'SD_MOSI'), ('D4 (SD CS)', 'SD_CS')]:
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
                   ('A2', 'λ (R9)'), ('A3', 'н/п (не використ.)')]:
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
        d += elm.Resistor().at((x0, y0)).right().label(f'{ra}\n47 кОм*')
        d += elm.Dot()
        n1 = d.here
        d += elm.Resistor().down().label(f'{rb}\n100 кОм*', loc='bottom')
        gnd(d, d.here)
        d += elm.Line().at(n1).right().length(2.0)
        net(d, d.here, out)

    mx, my = 0, -14
    divider(mx, my, '4. Вхід MAP (Delphi / GM 16137039)', 'X2:B  сигнал MAP',
            'R1', 'R2', '→ A2 «A0» (MAP)')
    conn(d, (mx, my - 4.2), 'X2:C  живлення MAP +5 В')
    d += elm.Line().at((mx, my - 4.2)).right().length(1.2)
    net(d, d.here, '+5V')
    conn(d, (mx, my - 5.4), 'X2:A  маса MAP')
    d += elm.Line().at((mx, my - 5.4)).right().length(1.2)
    gnd(d, d.here)

    divider(0, -25, '5. Вхід сигналу безконтактного ДМРВ (також байпас через SA1)',
            'X1:5  сигнал ДМРВ\n(провід ДМРВ→ЕБУ розрізано:\nвід ДМРВ сюди, до ЕБУ — X1:6)',
            'R3', 'R4', '→ A2 «A1» (REF)')

    # ===== 6. RPM: лише дільник =====
    px, py = 0, -34
    header(d, (px, py + 4.2), '6. Вхід RPM (сигнал керування комутатором)')
    conn(d, (px, py), 'X1:4  RPM\n(≤15 В, з запасом)')
    d += elm.Resistor().at((px, py)).right().label('R5\n20 кОм*')
    d += elm.Resistor().right().label('R6\n4,7 кОм*')
    d += elm.Dot()
    q = d.here
    d += elm.Resistor().down().label('R7\n47 кОм*', loc='bottom')
    gnd(d, d.here)
    d += elm.Line().at(q).right().length(2.4)
    d += elm.Dot()
    k = d.here
    d += elm.Diode().at(k).up().label('VD1\n1N5819', loc='bottom')
    d += elm.Vdd().label('+3V3', fontsize=10)
    d += elm.Line().at(k).right().length(2.0)
    net(d, d.here, 'RPM → A1 «D34»')
    note(d, (px + 12, py - 1.6),
         'Коефіцієнт 47/(20+4,7+47) = 0,66 — працює з імпульсами і 5 В, і 12 В:\n'
         'низький рівень 0,5 В → 0,33 В; 4 В → 2,6 В; 5 В → 3,3 В (поріг GPIO 2,5 В).\n'
         'Вище ≈5,5 В VD1 (Шотткі) обмежує напругу на GPIO34 ≈3,5–3,6 В;\n'
         'струм через VD1 обмежують R5+R6 (12 В — 0,27 мА, 15 В — 0,39 мА).\n'
         '2 імп. на оберт колінвала: RPM = 30 × f (перевірено на авто з KME Nevo 11.12.2026).')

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
    for pin, n in [('VCC', '+5V'), ('SDA', 'SDA'), ('SCL', 'SCL'), ('GND ', 'н/п (GND на модулі)')]:
        d += elm.Line().at(a3[pin]).left().length(1.2)
        net(d, d.here, n, 'left')
    d += elm.Line().at(a3.GND).left().length(2.8)
    gnd(d, d.here)
    d += elm.Line().at(a3.OUT).right().length(0.6)
    r8 = elm.Resistor().right().label('R8\n1 кОм*')
    d += r8
    X = r8.end[0] + 1.4
    y0 = r8.end[1]
    t3 = (X, y0)
    t1 = (X, y0 + 1.8)
    cc = (X + 2.4, y0 + 0.9)
    d += elm.Line().at(r8.end).to(t3)
    for p in (t1, t3, cc):
        d += elm.Dot(open=True, radius=0.12).at(p)
    d += elm.Line().at(cc).to((X + 0.45, y0 + 0.95)).linewidth(1.6)      # важіль у середньому положенні
    d += elm.Label().at((X - 0.15, y0 - 0.25)).label('3', fontsize=9, halign='right', valign='top')
    d += elm.Label().at((X - 0.15, y0 + 2.05)).label('1', fontsize=9, halign='right', valign='bottom')
    d += elm.Label().at((cc[0] + 0.1, cc[1] + 0.35)).label('2', fontsize=9, halign='left')
    d += elm.Label().at((X + 1.2, y0 + 2.6)).label('SA1  ON-OFF-ON', fontsize=10)
    lb = elm.Line().at(t1).left().length(2.2)
    d += lb
    net(d, lb.end, 'ДМРВ (X1:5)', 'left')
    la = elm.Line().at(cc).right().length(1.2)
    d += la
    conn(d, la.end, 'X1:6  → вхід G19 ЕБУ', side='right')
    note(d, (ox - 2, oy - 3.6),
         'A3 на спільній шині I²C з ADS1115. Виводи — як на модулі: GND, VCC, SDA, SCL, GND, OUT.\n'
         'Адреса — перемичкою ADDR на модулі (не замикати): 0x60, з MCP4725A1 — 0x62. Конфлікту з 0x48 немає.\n'
         'Живлення +5V: вихід 0–5 В — покриває 0,35–4,71 В ДМРВ.\n'
         'ОБОВ\'ЯЗКОВО: випаяти підтяжки SDA/SCL на модулі MCP4725 (інакше 5 В на GPIO ESP32).\n'
         'Рівень «1» I²C = 3,3 В < 0,7·VDD = 3,5 В — поза специфікацією; перевірити на стенді.\n'
         'SA1 (тумблер ON-OFF-ON): 1 — ДМРВ → ЕБУ напряму (байпас); середнє — ЕБУ від\'єднано;\n'
         '3 — ЦАП → ЕБУ. До перевірки виходу на стенді — лише 1 або середнє (ТЗ, «Режим 3»).\n'
         'Перемикати лише при заглушеному двигуні.')

    # ===== 7. Лямбда-зонд: диференційний вхід =====
    lx, ly = 0, -44
    header(d, (lx, ly + 2.6), '8. Вхід лямбда-зонда (штатний, вузькосмуговий, 3 дроти)')
    conn(d, (lx, ly), 'X1:7  сигнал лямбди\n(відгалуження, провід не розрізати)')
    d += elm.Resistor().at((lx, ly)).right().label('R9\n10 кОм')
    d += elm.Line().right().length(1.2)
    net(d, d.here, 'λ → A2 «A2»')
    note(d, (lx, ly - 2.0),
         'Вимір A2 відносно маси плати (одна точка — X1:3), PGA ±2,048 В: сигнал зонда 0,1–0,9 В.\n'
         'Окремий опорний дріт до маси двигуна не прокладається (рішення власника 12.12.2026).\n'
         'Вхідний опір ADS1115 ≥ 4,9 МОм — штатний сигнал на ЕБУ не навантажується.\n'
         'R9 обмежує струм у вхід ADS1115 при замиканні на +12 В нагрівача (≤ 1,2 мА).\n'
         'Дроти нагрівача зонда (зазвичай два білі) до схеми не підключаються.')

    # ===== 9. microSD (навісний монтаж) =====
    sx, sy = 31, -53
    header(d, (sx - 6, sy + 4.4), '9. Модуль microSD — логи (навісний монтаж, SPI)')
    a4 = elm.Ic(pins=[elm.IcPin(name='3V3', side='left', slot='2/2'),
                      elm.IcPin(name='GND', side='left', slot='1/2'),
                      elm.IcPin(name='CS', side='right', slot='4/4'),
                      elm.IcPin(name='SCK', side='right', slot='3/4'),
                      elm.IcPin(name='MOSI', side='right', slot='2/4'),
                      elm.IcPin(name='MISO', side='right', slot='1/4')],
                size=(4.0, 4.0)).anchor('center').at((sx, sy))
    d += a4
    ic_title(d, a4, 4.0, 'A4  міні-модуль microSD SPI (без стабілізатора, живлення 3,3 В)')
    d += elm.Line().at(a4['3V3']).left().length(0.8)
    net(d, d.here, '+3V3 (A1 «3V3»)', 'left')
    d += elm.Line().at(a4.GND).left().length(0.8)
    gnd(d, d.here)
    for pin, n in [('CS', 'SD_CS → A1 «D4»'), ('SCK', 'SD_SCK → A1 «D18»'),
                   ('MOSI', 'SD_MOSI → A1 «D23»'), ('MISO', 'SD_MISO → A1 «D19»')]:
        d += elm.Line().at(a4[pin]).right().length(0.8)
        net(d, d.here, n)
    note(d, (sx - 6, sy - 3.2),
         'Навісний монтаж дротами до ніжок гнізд A1 з боку доріжок; розводка v7.2 не змінюється.\n'
         'Живлення — вивід «3V3» модуля від +3V3 ESP32 (вивід 3V3). На модулі немає стабілізатора: вивід 3V3 іде\n'
         'прямо на картку. НЕ ПІДКЛЮЧАТИ ДО +5V — картка згорить. Перетворювача рівнів немає — сигнали 3,3 В від ESP32\n'
         'ідуть на картку напряму. CS — GPIO4 (GPIO5 не використовується — рішення власника 14.12.2026).\n'
         'Порядок виводів на модулі (за написами, 16.12.2026): 3V3, CS, MOSI, CLK (SCK), MISO, GND.')

    # ===== Примітки =====
    d += elm.Label().at((25, -35.5)).label(
        'Примітки\n'
        '1. * — попередні номінали.\n'
        '    R1/R2, R3/R4 = 47 кОм / 100 кОм (з наявних номіналів; 33 кОм немає). Коефіцієнт 0,680.\n'
        '    MAP: атмосфера 4,7 В → 3,20 В; максимум датчика 5 В → 3,40 В (у межах VDD+0,3 В ADS1115; вище 1 бар\n'
        '    атмосферний двигун не дає). ДМРВ 0,35–4,71 В → 0,24–3,20 В на A1. Навантаження лінії ДМРВ 147 кОм —\n'
        '    перевірити, що сигнал на ЕБУ не змінюється (до/після підключення).\n'
        '    R5/R7 = 20 кОм / 47 кОм (амплітуда сигналу RPM не виміряна — дільник під 5 і 12 В).\n'
        '    R9 = 10 кОм — захисний резистор входу лямбда-зонда.\n'
        '2. Конденсаторів немає; єдиний діод — VD1 на вході RPM. Немає захисту від\n'
        '    переплутаної полярності живлення; фільтрацію шуму виконує прошивка.\n'
        '3. Усі маси — одна точка: маса датчиків ЕБУ (X1:3), не кузов.\n'
        '4. D21 = GPIO21 (SDA), D22 = GPIO22 (SCL), D34 = GPIO34 (RPM) — збігаються з config.h прошивки.\n    +5V — на вивід VIN. DAC ESP32 (GPIO25) не використовується.\n'
        '5. G42 до схеми не підключається; його штатна проводка не змінюється. JP2 замінено тумблером SA1.\n'
        '6. U1 — регульований модуль: ДО підключення плати виставити підстроювальним резистором 5,0 В на виході\n    (без навантаження, від 12 В) і перевірити мультиметром.\n'
        '7. Другий GND MCP4725 не підключається (з\'єднаний на самому модулі). A3 і ALRT ADS1115 не підключаються.\n    A4 microSD — навісний монтаж поверх плати v7.2, SPI: D18 SCK, D19 MISO, D23 MOSI, D4 CS; живлення від +3V3 ESP32 (не +5V!).\n'
        '8. Датчик MAP — Delphi 16137039 (AS4954 виключено з проєкту 10.12.2026). Розпіновка підтверджена:\n    A — маса, B — сигнал, C — +5 В. Не плутати C і B — датчик виходить з ладу.\n'
        '9. Схема попередня. Входи RPM і MAP перевірено на авто 11.12.2026; решта на стенді й на авто не перевірена.',
        halign='left', fontsize=10)

    for ext in ('svg', 'pdf'):
        d.save(f'/home/claude/out/DMRV schema v0.26.{ext}')
    d.save('/home/claude/out/DMRV schema v0.26.png', dpi=110)
print('ok')
