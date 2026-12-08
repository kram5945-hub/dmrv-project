// web_server.h — точка доступу Wi-Fi + сторінка для перегляду, запуску
// та завантаження логів із телефону. Ніяк не впливає на ЕБУ чи вихід G19.
#pragma once

namespace web {

void begin();   // піднімає точку доступу і HTTP-сервер (якщо WEB_ENABLED)
void loop();     // викликати в головному циклі щокадру; неблокуюче для коротких запитів

const char* apIp();   // "192.168.4.1" для показу в Serial/статусі
bool running();       // точка доступу і веб-сервер працюють
bool autoOff();       // вимкнено автоматично (WIFI_IDLE_OFF_MS без підключень)

// Викликати з setup() одразу після перевірки ADS1115 і LittleFS,
// щоб головна сторінка показувала актуальний статус.
void setStatusRefs(bool ads_ok, bool flash_ok);

}  // namespace web
