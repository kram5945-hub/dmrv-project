// g19_output.h — вихід імітації G19 (етап 3). У версії 0.1 лише стендовий тест DAC.
// Вихід НЕ підключати до ЕБУ: безпечний стан, діапазон і вихідний каскад ще не визначені.
#pragma once
#include <Arduino.h>

namespace g19 {

void begin();                       // вивід DAC у високоомному стані (нічого не подає)
bool setTestMillivolts(uint16_t mv); // приблизна напруга на виводі DAC, без калібрування
void off();                         // повернути вивід у високоомний стан
bool active();
uint16_t lastMillivolts();

}  // namespace g19
