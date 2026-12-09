// g19_output.h — вихід імітації G19 через зовнішній ЦАП MCP4725 (I²C, 12 біт; схема v0.9,
// актуальна v0.12: живлення +5V, вихід через R8 і JP2). Опорну див. MCP4725_VREF_MV у config.h.
// У цій версії лише стендовий тест (команда "dac"). Вихід НЕ підключати до ЕБУ до
// перевірки на стенді.
// Безпечний стан — G19_SAFE_MV (сигнал датчика при незапущеному двигуні, 0,35 В).
#pragma once
#include <Arduino.h>
#include <Wire.h>

namespace g19 {

// Шукає MCP4725 (MCP4725_ADDR_1, потім MCP4725_ADDR_2), за потреби записує безпечне
// значення в його EEPROM і встановлює безпечну напругу на виході.
// Викликати одразу після Wire.begin().
bool begin(TwoWire& wire);
bool present();
uint8_t address();                   // 0, якщо не знайдено
bool eepromUpdated();                // чи довелося перезаписати EEPROM при цьому старті

bool setTestMillivolts(uint16_t mv); // приблизна напруга на виході ЦАП, без калібрування
bool toSafe();                       // повернути безпечну напругу G19_SAFE_MV
bool active();                       // true — виставлено тестове значення (не безпечне)
uint16_t lastMillivolts();

}  // namespace g19
