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

// Карти: 0 — прогрітий двигун, 1 — холодний. Поки стан «невідомо» — у жодну не пишемо.
constexpr uint8_t WARM_MAP = 0, COLD_MAP = 1;

// Ядро 1, кожен запис циклу двигуна. ok=false — канал ДАД або ДМРВ не прочитався.
// engine_state — engine::State (0 невідомо, 1 холодний, 2 прогрітий).
void onSample(float rpm, float map_v, float ref_v, bool ok, uint8_t engine_state, uint32_t now_ms);

// Ядро 0 (svc): зберегти в NVS, якщо були зміни і минуло MAP16_SAVE_MS. allow_save=false — не писати.
void service(uint32_t now_ms, bool allow_save);

// Копія карти m для вебу. cur_r/cur_c — комірка, в якій двигун зараз (-1 — немає);
// cur_map — у яку карту зараз пишеться (-1 — у жодну: двигун стоїть або стан невідомий).
void snapshot(uint8_t m, Cell out[MAP16_N][MAP16_N], int8_t& cur_r, int8_t& cur_c, int8_t& cur_map);

void reset(uint8_t m);   // очистити карту m й одразу зберегти (лише дія власника)

uint16_t vankoMv(uint8_t r, uint8_t c);   // базова карта VanKo, мВ на виході
float rowKpa(uint8_t r);                  // тиск рядка (шкала VanKo)
float rowMapV(uint8_t r);                 // наша напруга ДАД рядка (орієнтовна шкала MAP_KPA_EST_*)
uint32_t savedCount();                    // скільки разів збережено з моменту старту
bool saveFailed();                        // останнє збереження не вдалося

}  // namespace map16
