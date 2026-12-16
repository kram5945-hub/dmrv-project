// pc_link.h — дані для програми на ПК (Digifant MAP для macOS, tools/pc/).
// Завдання власника 16.12.2026: програма на ПК «як у VanKo», підключення і по Wi-Fi, і кабелем.
// Обидва канали віддають ОДНАКОВИЙ JSON (числа, не текст для людини):
//  - Wi-Fi: GET /pc/info, /pc/live, /map.json?m=N (як і сторінка /map);
//  - кабель (Serial): команда "pc on" — рядки "@L {...}" PC_INTERVAL_MS; "pc info" — "@I {...}";
//    "pc map N" — "@M {...}" (той самий JSON, що /map.json?m=N). Решта рядків Serial (# ...) — як раніше.
// Лише читання: нічого на платі не змінює, на цикл G19 (ядро 1) не впливає.
#pragma once
#include <Arduino.h>
#include "sample_store.h"

namespace pc {

// Поточні значення одним рядком JSON (без \n). Повертає довжину.
size_t liveJson(char* buf, size_t n);
// Довідка: прошивка, осі сітки 16×16, базова карта VanKo (мВ), шкала ДАД.
void printInfo(Print& out);

// Швидкий потік кабелем ("pc fast on"): кожен запис циклу — рядок
//   @S seq,t_us,rpm_period_us,map_adc,ref_adc,lambda_adc,flags,mode,g19_mv
// цілі числа, сирі значення АЦП; порожньо — не вимірювали (лямбда — лише в опитаних рядках, ДАД — у байпасі).
// seq росте на кожен запис; пропуск у seq — записи втрачено (черга переповнилась). Шкали — рядком @H {json}
// при вмиканні. Окрема задача на ядрі 0: веб, NAS і картка на потік не впливають.
void begin();                  // черга й задача передачі; після Serial.begin
void tap(const Sample& s);     // з циклу (ядро 1): лише кладе в чергу, коли потік увімкнено, ніколи не чекає
void setFast(bool on);
bool fast();
void printFastHeader(Print& out);

}  // namespace pc
