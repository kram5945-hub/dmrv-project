// g19_output.h — вихід імітації G19 через зовнішній ЦАП MCP4725 (I²C, 12 біт; схема v0.9,
// актуальна v0.12: живлення +5V, вихід через R8 і JP2). Опорну див. MCP4725_VREF_MV у config.h.
// У цій версії вихід — безпечне значення або стендовий тест (команда "dac"). Вихід НЕ підключати до ЕБУ до
// перевірки на стенді.
// Стартове значення — з налаштувань (за замовчуванням G19_SAFE_MV = 0,35 В: сигнал датчика при
// незапущеному двигуні). В EEPROM ЦАП пишеться лише за явною дією власника (requestEepromWrite).
#pragma once
#include <Arduino.h>
#include <Wire.h>

namespace g19 {

// Шукає MCP4725 (MCP4725_ADDR_1, потім MCP4725_ADDR_2), читає його EEPROM і встановлює
// на виході стартове значення start_mv (лише регістр ЦАП; EEPROM не змінюється).
// Викликати одразу після Wire.begin().
bool begin(TwoWire& wire, uint16_t start_mv);
bool present();
uint8_t address();                   // 0, якщо не знайдено

uint16_t startMillivolts();
void setStartMillivolts(uint16_t mv);   // нове стартове значення (лише RAM; NVS — у settings)
// EEPROM ЦАП: значення, яке MCP4725 видає одразу після ввімкнення живлення.
uint16_t eepromMillivolts();            // 0 — не прочитано
bool eepromMatchesStart();              // EEPROM = стартове значення (і звичайний режим, не power-down)
// Явна дія власника: записати стартове значення в EEPROM (виконає цикл двигуна; запис EEPROM
// триває до ~50 мс — цикл на цей час зупиняється, тому лише вручну). Якщо там уже воно — не пише.
void requestEepromWrite();
bool eepromBusy();                      // запит ще не виконано
bool eepromLastFailed();

// Запити з будь-якої задачі (Serial, веб). Самі на шину I²C не ходять: значення
// записує в ЦАП цикл двигуна (sampler, ядро 1) через service() — так у циклу G19
// немає конкурентів на шині й він не чекає на мережу чи веб.
bool setTestMillivolts(uint16_t mv); // приблизна напруга на виході ЦАП, без калібрування; false — тест недоступний
bool toSafe();                       // повернути стартове значення
bool active();                       // true — виставлено тестове значення (не безпечне)
uint16_t lastMillivolts();           // останнє фактично записане в ЦАП значення

// Викликає лише цикл двигуна, щоциклу: застосовує запит, якщо він є.
void service();

// Програмний байпас. setBypass — запит з будь-якої задачі (веб, Serial); виконує цикл двигуна.
// Поки байпас увімкнено, тестові значення (dac) і запис EEPROM не приймаються.
void setBypass(bool on);
bool bypassRequested();
bool bypassActive();                 // цикл двигуна зараз у режимі байпасу
void setBypassActive(bool on);       // лише цикл двигуна
bool writeDirect(uint16_t mv);       // лише цикл двигуна: одразу в регістр ЦАП
bool lastWriteFailed();              // остання спроба запису в ЦАП завершилась помилкою I²C


}  // namespace g19
