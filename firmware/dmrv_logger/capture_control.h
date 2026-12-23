// capture_control.h — безперервне логування у flash.
// Логування стартує саме при ввімкненні плати (= запалювання), без жодної команди.
// Записи скидаються на flash пакетами; файл автоматично змінюється на новий
// кожні CAPTURE_FILE_DURATION_MS; найстаріші файли видаляються, коли бракує місця.
#pragma once
#include <Arduino.h>
#include "sample_store.h"

namespace capture {

// Відкриває перший файл (викликати ДО sampler::begin). Якщо ads_ok == false, логування
// заборонене до перезавантаження: CSV без валідних даних ADS1115 не створюється.
// open_file=false — запис вимкнено в налаштуваннях: усе готове, але файл не відкривається
// (стан як після «Пауза»; увімкнути — start()).
bool begin(bool ads_ok, bool open_file = true);
// Викликається із задачі збору щоцикл. measure_us — тривалість вимірювання в цьому циклі.
void onSample(const Sample& s, uint32_t measure_us, bool nvs = false);   // nvs — цикл збігся із записом у NVS

bool allowed();                  // false — ADS1115 не ініціалізувався, запис заблоковано
bool active();                   // true — логування йде, false — пауза
bool start(Print* out);          // продовжити після паузи (новий файл)
void stop(Print* out);           // пауза: штатно закрити поточний файл

uint16_t currentFileIndex();     // 0, якщо на паузі
uint32_t currentFileRecords();
uint32_t currentFileElapsedMs();
uint32_t currentFileMaxCycleUs();
uint32_t queueMax();
// Файли цього запуску, відкриті без реального часу: fn(номер, millis() відкриття, ctx); список очищується.
void forEachUntimed(void (*fn)(uint16_t idx, uint32_t open_ms, void* ctx), void* ctx);             // найбільше записів у черзі з моменту старту (з CAPTURE_QUEUE_LEN)
uint32_t droppedTotal();         // записів, відкинутих через повну чергу, з моменту старту
uint32_t currentFileOverruns();  // запізнень циклу в поточному файлі
uint32_t currentFileAdsErrors(); // помилок читання ADS1115 у поточному файлі
bool userPaused();               // пауза поставлена користувачем (stop), а не через помилку

}  // namespace capture
