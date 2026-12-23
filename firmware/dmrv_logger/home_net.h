// home_net.h — підключення до домашньої мережі (замість власної точки доступу, крок 5),
// ім'я digimap.local (mDNS) і реальний час (NTP). Режим радіо обирає web (кнопка BOOT);
// цей модуль підключається й повторює спроби, коли вибрано домашню мережу.
#pragma once
#include <Arduino.h>

namespace home_net {

void begin();          // до web::begin(): ім'я хоста, часовий пояс
void radioOn();        // викликає web, коли вмикає Wi-Fi: підключитися до домашньої мережі
void apply();          // після зміни налаштувань: перепідключитися
void loop();           // стан підключення, mDNS, синхронізація часу

bool connected();      // підключено до домашньої мережі
const char* ip();      // IP у домашній мережі ("" — не підключено)
const char* ssid();    // назва домашньої мережі з налаштувань
bool timeSynced();
void beforeModeChange();   // web перед зміною режиму Wi-Fi: зупинити mDNS (п. 16.1)
void setTimeFromClient(int64_t epoch_ms);   // час із браузера телефона (режим точки доступу), якщо свого немає     // реальний час відомий
bool mdnsOn();         // digimap.local зараз працює

// Реальний час (мс від 1970) у місцевий текст за strftime-шаблоном; false — немає часу.
bool formatLocal(int64_t epoch_ms, const char* fmt, char* buf, size_t len);

}  // namespace home_net
