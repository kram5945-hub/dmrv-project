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

// Ядро 1, кожен запис циклу двигуна. ok=false — канал ДАД або ДМРВ не прочитався.
void onSample(float rpm, float map_v, float ref_v, bool ok, uint32_t now_ms);

// Ядро 0 (svc): зберегти в NVS, якщо були зміни і минуло MAP16_SAVE_MS. allow_save=false — не писати.
void service(uint32_t now_ms, bool allow_save);

// Копія карти для вебу. cur_r/cur_c — комірка, в якій двигун зараз (-1 — немає).
void snapshot(Cell out[MAP16_N][MAP16_N], int8_t& cur_r, int8_t& cur_c);

void reset();   // очистити й одразу зберегти (лише дія власника)

uint16_t vankoMv(uint8_t r, uint8_t c);   // базова карта VanKo, мВ на виході
float rowKpa(uint8_t r);                  // тиск рядка (шкала VanKo)
float rowMapV(uint8_t r);                 // наша напруга ДАД рядка (орієнтовна шкала MAP_KPA_EST_*)
uint32_t savedCount();                    // скільки разів збережено з моменту старту
bool saveFailed();                        // останнє збереження не вдалося

}  // namespace map16
