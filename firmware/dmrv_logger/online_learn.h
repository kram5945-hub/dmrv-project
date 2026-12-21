// online_learn.h — онлайн-навчання робочої карти на платі (власник 20.12.2026, крок 4).
// Поки ЕБУ працює від рідного ДМРВ (SA1 = 1, ecu_src = 1), плата в сталих режимах порівнює робочу карту
// з рідним ДМРВ і потроху підтягує вузли, біля яких працює двигун. Вимикач у налаштуваннях (типово вимкнено);
// вимкнено — нічого не накопичується, карта не змінюється, у flash нічого не пишеться.
// Ядро 1 (цикл двигуна) лише складає кадри 0,2 с і кладе в чергу; навчання й запис — у задачі svc (ядро 0).
#pragma once
#include <Arduino.h>

namespace olearn {

void begin();   // маска «не змінювати» з NVS, черга кадрів

// Ядро 1, кожен запис основного циклу (не в байпасі). flags — прапорці запису. true — цим записом завершився
// кадр, узятий навчанням (у запис ставиться FLAG_ONLINE_LEARN).
bool onSample(float rpm, float map_v, float ref_v, uint8_t flags, uint32_t now_ms);

// svc: обробити кадри, зберегти карту в NVS (раз на ol_save_min хв, лише при змінах; і коли двигун заглух).
void service(uint32_t now_ms);

bool setOn(bool on);                 // вимикач (NVS); повертає новий стан
bool on();
bool setMaskHex(const char* hex);    // 64 hex-символи: 256 біт, рядок за рядком, біт (r*16+c) — «не змінювати»
void maskHex(char out[65]);
void resetCounters();                // лічильники вузлів «від скидання» (п. 11), у NVS
bool restorePrevious();              // «Повернути попередню версію»

// JSON: {"on":..,"frames":..,"skip":{...},"updates":..,"limit":..,"order":..,"nvs_writes":..,"ver":..,
//        "mask":"hex","backups":[..],"cells":[[upd,trip_mv,total_mv,time_s],...256]}
void printJson(Print& out, bool with_cells);

}  // namespace olearn
