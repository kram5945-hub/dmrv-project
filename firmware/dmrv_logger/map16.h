// map16.h — карта 16×16 «ДАД × оберти → напруга штатного ДМРВ» для сторінки /map.
// Лише перегляд: на вихід G19 не впливає. Сітка — як у VanKo Flow 3.6 (див. MAP16_* у config.h).
// Заповнюється з циклу двигуна (sampler, ядро 1) лише в сталих режимах; у NVS зберігається
// задачею сервісів (ядро 0) не частіше MAP16_SAVE_MS і ніколи — у програмному байпасі.
#pragma once
#include <Arduino.h>
#include "config.h"

namespace map16 {

struct Cell {
  uint16_t mean_mv;   // середня напруга ДМРВ, мВ
  uint16_t min_mv;
  uint16_t max_mv;
  uint16_t n;         // кадрів (до 65535); 0 — комірка порожня
};

void begin();   // читає збережену карту з NVS

// Одна зібрана карта (рішення власника 19.12.2026: стану двигуна в проєкті немає). Номери карт у протоколі:
// 0 — зібрана, 2 — робоча (1 більше немає).
constexpr uint8_t COLLECTED_MAP = 0;
constexpr uint8_t WORK_MAP_ID = 2;

// Ядро 1, кожен запис циклу двигуна. ok=false — канал ДАД або ДМРВ не прочитався. Кадри пишуться, щойно є
// оберти й сталий режим, з перших хвилин після пуску.
void onSample(float rpm, float map_v, float ref_v, bool ok, uint32_t now_ms);

// Після оновлення знайдено зібрану карту старого формату (дві карти) — її скинуто; true, доки не показано.
bool resetNotice();
void resetNoticeShown();

// Ядро 0 (svc): зберегти в NVS, якщо були зміни і минуло MAP16_SAVE_MS. allow_save=false — не писати.
void service(uint32_t now_ms, bool allow_save, bool engine_running = false);

// Копія карти m для вебу. cur_r/cur_c — комірка, в якій двигун зараз (-1 — немає);
// cur_map — 0, коли кадри зараз пишуться (є оберти), інакше -1.
void snapshot(uint8_t m, Cell out[MAP16_N][MAP16_N], int8_t& cur_r, int8_t& cur_c, int8_t& cur_map);

// Спільний робочий буфер 16×16 (2 КБ) для копій карти — ЛИШЕ із задачі сервісів (svc: веб, команди Serial).
// Раніше в кожного місця був свій статичний буфер (три по 2 КБ); оптимізація RAM 17.12.2026.
using CellGrid = Cell[MAP16_N][MAP16_N];
CellGrid& scratch();
// Те саме для мВ робочої карти (512 Б), лише svc.
using MvGrid = uint16_t[MAP16_N][MAP16_N];
MvGrid& scratchMv();

void reset(uint8_t m);   // очистити карту m й одразу зберегти (лише дія власника)

uint16_t vankoMv(uint8_t r, uint8_t c);   // базова карта VanKo, мВ на виході
float rowKpa(uint8_t r);                  // тиск рядка (шкала VanKo)
float rowMapV(uint8_t r);                 // наша напруга ДАД рядка (орієнтовна шкала MAP_KPA_EST_*)
// --- Робоча карта (рішення власника 16.12.2026): окрема третя карта, яку правлять люди (імпорт
// таблиці 16×16). Плата її змінює лише онлайн-навчанням (крок 4, вимикач), зібраної карти не чіпає. Значення — напруга G19 на вході ЕБУ, мВ;
// WORK_EMPTY — комірка не задана. Зараз лише перегляд; згодом — таблиця для виходу G19.
constexpr uint16_t WORK_EMPTY = 0xFFFF;
void workSnapshot(uint16_t out[MAP16_N][MAP16_N]);
bool workSet(const uint16_t in[MAP16_N][MAP16_N]);   // замінити всю й одразу зберегти; false — помилка NVS
bool workSeedFromCollected(uint16_t min_frames);     // зібрана (від min_frames кадрів), решта — VanKo
bool workClear();
// Контрольна сума робочої карти (ідея з логів VanKo — profile_crc): CRC-32 (як zlib) по 512 байтах
// mv[16][16] — uint16 little-endian, рядок за рядком, незадана комірка = 0xFFFF. 0 — карта порожня.
// Пишеться в кожен лог, щоб знати, з якою картою їхали.
uint32_t workCrc();
// Крок 4 (онлайн-навчання; лише задача svc): комірка в RAM, збереження A/B, резервні версії.
uint16_t workCell(uint8_t r, uint8_t c);
uint16_t workBase(uint8_t r, uint8_t c);   // основа, залита власником (п. 16.3)
// Ядро 1 (G19 з робочої карти): білінійна інтерполяція за напругою ДАД і обертами, мВ на вході ЕБУ.
// false — хоч один з вузлів з ненульовою вагою не заданий (тоді — запасне значення).
bool workLookup(float map_v, float rpm, uint16_t& mv);
// Позиція двигуна в сітці так само, як для G19 і навчання: нижній вузол (r0, c0) і частки fr, fc (0..1) до
// наступного рядка / стовпця — вага чотирьох комірок. false — двигун не працює (позиції немає).
void cellPos(float map_v, float rpm, uint8_t& r0, uint8_t& c0, float& fr, float& fc);
bool currentPos(uint8_t& r0, uint8_t& c0, float& fr, float& fc);
void workSetCell(uint8_t r, uint8_t c, uint16_t mv);   // лише RAM; у NVS — workSave()
bool workSave();                                      // у старіший слот A/B (лічильник + 1, CRC-32)
uint32_t workVersion();
uint32_t workSavedCrc();                              // CRC карти, збереженої в NVS (у лозі — саме вона)                               // лічильник версії останнього збереженого слота
uint32_t workSaveCount();                             // скільки разів збережено з моменту старту
bool workBackup(uint32_t epoch_s, const uint16_t* src = nullptr);   // карту (src або поточну) — у резервні
bool workRestorePrevious();                           // найновішу резервну — у робочу (і прибрати з резервних)
void printBackupsJson(Print& out);                    // [{"num":..,"time":..,"crc":".."}]

uint32_t savedCount();                    // скільки разів збережено з моменту старту
bool saveFailed();                        // останнє збереження не вдалося

}  // namespace map16
