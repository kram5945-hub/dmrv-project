// lambda_offset.h — програмна поправка зсуву лямбди (власник 19.12.2026, крок 2 п. 16а).
// Вузький зонд читається заниженим (≈0,1 В у логах 18.12: різниця мас зонда й плати; дроти не міняються).
// На відсічці палива (оберти > LAMOFF_CUT_RPM і тиск < LAMOFF_CUT_KPA довше LAMOFF_CUT_MS) медіана lambda_v
// має бути LAMOFF_TARGET_V; зсув = ціль − медіана (у межах ±LAMOFF_MAX_V), ковзне середнє, зберігається в NVS.
// Поки відсічки не було — останній збережений. Застосовується до lambda_rich і показу у вебі; у лозі lambda_v
// лишається сирою, а поточний зсув — у колонці lambda_offset_mv. Поправка середня: зсув мас залежить від струму.
#pragma once
#include <Arduino.h>

namespace lamoff {

void begin();                                    // прочитати збережений зсув (NVS)
// Ядро 1, кожен цикл: rpm, тиск (кПа за шкалою MAP_KPA_EST_*; < 0 — немає), lam_v (< -9 — у цьому рядку
// лямбду не міряли). Лише пам'ять, без flash.
void onSample(float rpm, float kpa, float lam_v, uint32_t now_ms);
void service(uint32_t now_ms);                   // svc: зберегти в NVS, якщо змінився (не частіше LAMOFF_SAVE_MS)
int16_t currentMv();                             // поточний зсув, мВ (додається до сирого значення)
uint32_t updates();                              // скільки разів оновлено з моменту старту

}  // namespace lamoff
