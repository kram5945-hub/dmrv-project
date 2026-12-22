// web_server.h — точка доступу Wi-Fi + сторінка для перегляду, запуску
// та завантаження логів із телефону. Ніяк не впливає на ЕБУ чи вихід G19.
#pragma once
#include <Arduino.h>

namespace web {

void begin();   // піднімає точку доступу і HTTP-сервер (якщо WEB_ENABLED)
void loop();     // викликати в головному циклі щокадру; неблокуюче для коротких запитів

const char* apIp();   // "192.168.4.1" для показу в Serial/статусі
bool running();       // точка доступу і веб-сервер працюють
bool setWifi(bool on); // true — точка доступу, false — домашня мережа (крок 5, без перезапуску); повертає apOn().
                       // З налаштованою домашньою мережею вимикається лише точка доступу (веб — через digimap.local).
bool apOn();           // точка доступу DigiMAP увімкнена
bool hasProblems();   // є хоч одна помилка/попередження з блоку «Помилки й попередження»

// Викликати з setup() одразу після перевірки ADS1115 і LittleFS,
// щоб головна сторінка показувала актуальний статус.
void setStatusRefs(bool ads_ok, bool flash_ok);

// JSON карти m (0 зібрана, 2 робоча), як /map.json. Лише із задачі сервісів (svc).
// learn_cells: для m = 2 — і 256 комірок навчання (програма, Serial); сторінка просить лише коли треба.
void printMapJson(Print& out, uint8_t m, bool learn_cells = true);
// Помилки й попередження (той самий перелік, що на головній сторінці й для світлодіода) для програми на ПК:
// {"p":[{"l":"bad|warn|muted","t":"текст"}]}. Лише ASCII: не-ASCII символи як \uXXXX (у Serial — лише латиниця).
void printProblemsJson(Print& out);

}  // namespace web
