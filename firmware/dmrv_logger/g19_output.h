// g19_output.h — вихід імітації G19 через зовнішній ЦАП MCP4725 (I²C, 12 біт; схема v0.9).
// У цій версії лише стендовий тест (команда "dac"). Вихід НЕ підключати до ЕБУ:
// безпечний стан, діапазон і вихідний каскад ще не перевірені.
#pragma once
#include <Arduino.h>
#include <Wire.h>

namespace g19 {

// Шукає MCP4725 (MCP4725_ADDR_1, потім MCP4725_ADDR_2) і переводить у режим вимкнення
// (вихід через 500 кОм на масу — нічого не подає). Викликати після Wire.begin().
bool begin(TwoWire& wire);
bool present();
uint8_t address();                   // 0, якщо не знайдено

bool setTestMillivolts(uint16_t mv); // приблизна напруга на виході ЦАП, без калібрування
bool off();                          // знову режим вимкнення
bool active();
uint16_t lastMillivolts();

}  // namespace g19
