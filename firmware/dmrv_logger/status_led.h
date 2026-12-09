// status_led.h — синій світлодіод плати (PIN_STATUS_LED).
//   блимає  — є помилка (ADS1115 не відповідає, пам'ять недоступна, файл логу не відкрився);
//   горить  — Wi-Fi увімкнено, помилок немає;
//   не горить — Wi-Fi вимкнено, помилок немає.
// Червоний світлодіод DevKitC — індикатор живлення, прошивкою не керується.
#pragma once
#include <Arduino.h>

namespace status_led {

void begin();
// Викликати з loop(): сам рахує час блимання.
void update(bool wifi_on, bool error);

}  // namespace status_led
