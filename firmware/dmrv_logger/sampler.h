// sampler.h — цикл двигуна (ядро 1, найвищий пріоритет серед задач прошивки).
// Щоцикл опитує ADS1115/RPM, оновлює вихід G19 (g19::service()) і передає запис у
// capture::onSample() (лише черга; у flash пише інша задача на ядрі 0).
// На ядрі 1 більше нічого з прошивки не працює: веб, Wi-Fi, NAS, Serial — на ядрі 0.
// Сама нічого не знає про файли/паузу — цим керує capture_control.
#pragma once
#include <Arduino.h>
#include "ads1115.h"
#include "sample_store.h"

namespace sampler {

bool begin(Ads1115* ads);

bool setPeriodMs(uint16_t ms);   // краще міняти лише коли логування на паузі (capture::active()==false)
uint16_t periodMs();

void setMode(uint8_t mode);
uint8_t mode();

bool latest(Sample& out);   // останнє вимірювання, завжди доступне (і на паузі)

// Статистика циклу з моменту старту або скидання (resetStats).
struct Stats {
  uint32_t cycles = 0;
  uint32_t max_cycle_us = 0;   // найдовша робоча частина циклу: АЦП + RPM + запис у ЦАП
  uint32_t max_late_us = 0;    // найбільше запізнення старту циклу проти розкладу
  uint32_t late_cycles = 0;    // циклів, що почалися пізніше, ніж на SAMPLER_LATE_US
  uint32_t lambda_reads = 0;   // звернень до AIN2 (лямбда); з «Лямбда-зонд підключено: ні» не росте
  uint32_t lambda_errors = 0;
  // Повтор читання ADS1115 (погоджено 16.12.2026: на авто поодинокі збої I²C ~0,05%, ймовірно завади
  // запалювання). Канал не прочитався — одразу ще одна спроба; помилка в лог — лише якщо обидві невдалі.
  uint32_t ads_retries = 0;        // скільки разів знадобилась друга спроба (ДАД, ДМРВ, лямбда)
  uint32_t ads_retry_failed = 0;   // з них друга спроба теж не вдалася
  // Програмний байпас (з моменту старту/скидання):
  uint32_t bypass_loops = 0;       // ітерацій байпасу (раз на ~1 мс)
  uint32_t bypass_max_gap_us = 0;  // найбільший проміжок між записами в ЦАП
  uint32_t bypass_read_errors = 0; // A1 не прочитався
  uint32_t bypass_cfg_lost = 0;    // ADS1115 вийшов із безперервного режиму (скидання) — перезапущено (#98)
  // Цикли, що збіглися із записом у NVS (запис у flash зупиняє кеш обох ядер; 21.12.2026):
  uint32_t nvs_cycles = 0;         // скільки таких циклів
  uint32_t nvs_max_cycle_us = 0;   // найдовша робоча частина серед них
  uint32_t nvs_max_late_us = 0;    // найбільше запізнення серед них
  uint32_t nvs_late_cycles = 0;    // з них запізнилися понад SAMPLER_LATE_US
  uint32_t nvs_writes = 0;         // записів у NVS з моменту старту/скидання
};
Stats stats();
// Позначка «зараз іде запис у NVS» (будь-яка задача): sampler::NvsMark m; перед Preferences на запис.
void nvsBusy(bool on);
struct NvsMark {
  NvsMark() { nvsBusy(true); }
  ~NvsMark() { nvsBusy(false); }
};
bool bypassStale();
bool engineRunning();   // є імпульси обертів (останній запис)

// Увімкнути/вимкнути програмний байпас і зберегти в NVS (після перезавантаження — той самий стан).
// Вимкнення на працюючому двигуні заборонене (вихід упав би на стартове значення):
// повертає false, why — причина.
bool nvsWriteAllowed();   // п. 17.2: двигун стоїть або холостий хід ≥ NVS_IDLE_MS (лише svc)
bool setG19Map(bool on, const char** why = nullptr);   // G19 з робочої карти (NVS); вимкнути — лише на зупиненому двигуні
bool setBypass(bool on, const char** why = nullptr);   // байпас: вхід ДМРВ не читається довше G19_BYPASS_STALE_MS, вихід завмер

// Останнє опитування лямбди для вебу: false — лямбда вимкнена або ще не опитувалась.
// err — останнє опитування не вдалося.
bool lastLambda(int16_t& raw, bool& err);
void resetStats();

}  // namespace sampler
