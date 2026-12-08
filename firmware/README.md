# firmware/dmrv_logger

Прошивка логера для ESP32 DevKitC V4 (ESP32-WROOM-32E): синхронний запис MAP / RPM /
сигналу безконтактного ДМРВ у flash і завантаження CSV через Wi-Fi.

Стан: **не скомпільовано, не перевірено на платі.** Див. Notion, «Поточний стан і журнал робіт».

## Збірка (Arduino IDE)

- Плата: ESP32 Dev Module
- Ядро: esp32 by Espressif (компіляцію раніше перевіряли на 3.3.13)
- Partition Scheme: Default 4MB with spiffs
- Відкрити `firmware/dmrv_logger/dmrv_logger.ino`

## Використання

- Логування стартує при ввімкненні плати (= запалювання), пише у flash пакетами.
- Wi-Fi: точка доступу `DMRV-logger`, сторінка http://192.168.4.1/
- Serial 921600, команда `help`.
