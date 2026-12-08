// capture_control.h — безперервне логування у flash.
// Логування стартує саме при ввімкненні плати (= запалювання), без жодної команди.
// Записи скидаються на flash пакетами; файл автоматично змінюється на новий
// кожні CAPTURE_FILE_DURATION_MS; найстаріші файли видаляються, коли бракує місця.
#pragma once
#include <Arduino.h>
#include "sample_store.h"

namespace capture {

bool begin();                    // відкриває перший файл (викликати ДО sampler::begin)
void onSample(const Sample& s);  // викликається із задачі збору щоцикл

bool active();                   // true — логування йде, false — пауза
bool start(Print* out);          // продовжити після паузи (новий файл)
void stop(Print* out);           // пауза: штатно закрити поточний файл

uint16_t currentFileIndex();     // 0, якщо на паузі
uint32_t currentFileRecords();
uint32_t currentFileElapsedMs();

}  // namespace capture
