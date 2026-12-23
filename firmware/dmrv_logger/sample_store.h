// sample_store.h — формат одного запису та маленький RAM-пакет (не повний буфер
// сесії!). Живлення зникає разом із запалюванням миттєво, тому дані тут лежать
// лише ту мить, доки не скинуті у flash (див. capture_control.h).
#pragma once
#include <Arduino.h>
#include "config.h"

// Один запис. Зберігаються лише сирі значення, усе інше рахується при експорті.
// Канали ADS1115 читаються послідовно, тому моменти вимірювання MAP і ДМРВ різні:
// t_us — початок перетворення MAP, t_us + ref_dt_us — початок перетворення ДМРВ.
struct __attribute__((packed)) Sample {
  uint32_t t_us;           // мкс від старту плати, молодші 32 біти (повний час — Reader::timeUs())
  uint32_t rpm_period_us;  // середній період імпульсів RPM, мкс; 0 = сигналу немає
  int16_t  map_adc;        // сире значення ADS1115, канал MAP
  int16_t  ref_adc;        // сире значення ADS1115, канал навчального ДМРВ
  uint16_t ref_dt_us;      // зсув початку перетворення ДМРВ відносно MAP, мкс (65535 = більше)
  uint8_t  flags;          // FLAG_* з config.h
  uint8_t  mode;           // мітка режиму, задана оператором
  int16_t  lambda_adc;     // лямбда (A2, PGA ±2,048 В), лише в рядку, де було опитування; інакше LAMBDA_NONE
  // Крок 2 (21.12.2026), у кінці запису — файли з записом 18 байт читаються як раніше (поля «невідомо»).
  uint16_t g19_code;       // код MCP4725 (0–4095), записаний у цьому циклі; G19_CODE_NONE — ЦАП немає / невідомо
  uint8_t  ecu_src;        // що бачить ЕБУ: 1 — рідний ДМРВ (SA1=1), 3 — ЦАП (SA1=3), 0 — невідомо (перемикач у вебі)
  int16_t  lambda_off_mv;  // поточна поправка зсуву лямбди, мВ (lambda_offset.h); LAMOFF_NONE — невідомо
  uint8_t  phase;          // фаза двигуна з обертів (власник 21.12.2026): PHASE_STOP..PHASE_RUN; PHASE_NONE — невідомо
};
static_assert(sizeof(Sample) == 24, "Sample має бути 24 байти");
constexpr size_t  SAMPLE_SIZE_V5_18 = 18;       // запис формату 5 до 21.12.2026 (без g19_code, ecu_src, lambda_off_mv)
constexpr size_t  SAMPLE_SIZE_V5_23 = 23;       // запис 21.12.2026 без phase
constexpr uint8_t PHASE_STOP = 0, PHASE_CRANK = 1, PHASE_TRANS = 2, PHASE_RUN = 3, PHASE_NONE = 0xFF;
constexpr uint16_t G19_CODE_NONE = 0xFFFF;
constexpr int16_t  LAMOFF_NONE = INT16_MIN;
constexpr size_t  SAMPLE_SIZE_V3 = 16;        // запис форматів 3–4 (без лямбди)
constexpr int16_t LAMBDA_NONE = INT16_MIN;    // у цьому рядку лямбду не вимірювали
constexpr int16_t MAP_NONE = INT16_MIN;       // ДАД не вимірювали: запис зроблено в програмному байпасі

// Поля, що не змінюються впродовж одного файлу логу — пишуться в заголовок один раз.
struct CaptureFixedMeta {
  uint16_t period_ms = 0;
  float    map_divider_ratio = 1.0f;
  float    ref_divider_ratio = 1.0f;
  float    ads_fsr_v = 0.0f;
  float    rpm_pulses_per_rev = 0.0f;
  // Лямбда: 0 — у файлі не записувалась (вимкнено в налаштуваннях або старий формат).
  float    lambda_fsr_v = 0.0f;
  uint16_t lambda_poll_ms = 0;
  float    lambda_rich_v = 0.0f;
  // CRC-32 робочої карти на момент відкриття файлу (map16::workCrc); 0 — порожня або старий файл.
  uint32_t work_crc = 0;
  bool     work_crc_known = false;   // false — файл старішої прошивки, поля в ньому немає
  // Запуск плати, під час якого писався файл (boot_info.h; 17.12.2026): причина перезапуску перед ним.
  bool     boot_known = false;       // false — файл старішої прошивки
  uint8_t  boot_reason = 0;          // esp_reset_reason_t
  bool     boot_prev_known = false;  // false — перед цим зникало живлення (або перший запуск)
  uint32_t boot_count = 0;           // номер запуску від увімкнення живлення
  uint32_t boot_prev_s = 0;          // скільки працювала до перезапуску, с
  char     boot_wdt[32] = "";        // задачі на ядрах при спрацюванні сторожового таймера
  // Онлайн-навчання на момент відкриття файлу (крок 4): у полі reserved розширення 3 — біт 0 «відомо»,
  // біт 1 «увімкнено», біти 4–7 — збереження, хв. Старі файли — 0 (невідомо).
  uint16_t ol_info = 0;
};

// Підсумкові лічильники файлу. Достовірні (stats_known=true), лише якщо файл
// закрито штатно (є футер у кінці). Якщо живлення зникло посеред запису —
// stats_known=false, а count порахований із фактичного розміру файлу.
struct CaptureStats {
  uint32_t count = 0;
  uint32_t overruns = 0;
  uint32_t ads_errors = 0;
  uint32_t max_cycle_us = 0;
  bool     stats_known = false;
  // П. 14 (21.12.2026): відкинуто імпульсів обертів за час файлу (футер v2); старі файли — невідомо.
  uint32_t rejected_pulses = 0;
  bool     rejected_known = false;
  // П. 16.2 (23.12.2026, футер v3): цикли довші за CAPTURE_STALL_US за час файлу (усі, не лише записані рядки).
  uint32_t stalls = 0, stalls_nvs = 0, stall_max_us = 0, stall_max_row = 0;
  bool     stalls_known = false;
  // Тривалість за часовими мітками першого й останнього запису (не з файлу —
  // рахується при читанні). Кількість×період не годиться: без RPM запис рідший.
  uint32_t duration_ms = 0;
};

CaptureFixedMeta currentFixedMeta();   // з поточної конфігурації і sampler::periodMs()

// Маленький пакет у RAM між двома скиданнями на flash. НЕ повний буфер сесії:
// щойно заповнюється (або минає FORCE_FLUSH_INTERVAL_MS) — capture_control
// скидає його на flash і очищає.
namespace batch {

constexpr size_t CAPACITY = WRITE_BATCH_RECORDS;

void clear();
bool push(const Sample& s);   // false — пакет уже був повний, нічого не додано
size_t count();
const Sample* data();

}  // namespace batch
