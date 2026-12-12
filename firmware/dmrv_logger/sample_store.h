// sample_store.h — формат одного запису та маленький RAM-пакет (не повний буфер
// сесії!). Живлення зникає разом із запалюванням миттєво, тому дані тут лежать
// лише ту мить, доки не скинуті у flash (див. capture_control.h).
#pragma once
#include <Arduino.h>
#include "config.h"

// Один запис. Зберігаються лише сирі значення, усе інше рахується при експорті.
// Канали ADS1115 читаються послідовно, тому моменти вимірювання MAP і ДМРВ різні:
// t_us — початок перетворення MAP, t_us + ref_dt_us — початок перетворення ДМРВ.
// Лямбда (A2) читається рідше (LAMBDA_POLL_MS) і після них; у кожному записі — останнє значення.
struct __attribute__((packed)) Sample {
  uint32_t t_us;           // мкс від старту плати, початок перетворення MAP (обрізано до 32 біт)
  uint32_t rpm_period_us;  // середній період імпульсів RPM, мкс; 0 = сигналу немає
  int16_t  map_adc;        // сире значення ADS1115, канал MAP
  int16_t  ref_adc;        // сире значення ADS1115, канал навчального ДМРВ
  uint16_t ref_dt_us;      // зсув початку перетворення ДМРВ відносно MAP, мкс (65535 = більше)
  uint8_t  flags;          // FLAG_* з config.h
  uint8_t  mode;           // мітка режиму, задана оператором
  int16_t  lambda_adc;     // сире значення ADS1115, канал лямбда-зонда (A2, PGA ±2,048 В); останнє опитування
};
static_assert(sizeof(Sample) == 18, "Sample має бути 18 байт");

// Поля, що не змінюються впродовж одного файлу логу — пишуться в заголовок один раз.
struct CaptureFixedMeta {
  uint16_t period_ms = 0;
  float    map_divider_ratio = 1.0f;
  float    ref_divider_ratio = 1.0f;
  float    ads_fsr_v = 0.0f;
  float    rpm_pulses_per_rev = 0.0f;
  // Лямбда: діапазон PGA каналу A2 і період опитування. 0 — лямбда в цьому файлі не записувалась
  // (вимкнена в config.h або старий файл формату 3, без цього поля).
  float    lambda_fsr_v = 0.0f;
  uint16_t lambda_poll_ms = 0;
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
