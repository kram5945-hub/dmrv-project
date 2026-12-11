// settings.h — налаштування домашньої мережі й NAS. Зберігаються в NVS плати (Preferences),
// а не в коді: паролі не потрапляють у репозиторій. Змінюються на веб-сторінці /settings.
#pragma once
#include <Arduino.h>

namespace settings {

struct Net {
  char sta_ssid[33];     // домашня мережа Wi-Fi; порожньо — не підключатися
  char sta_pass[65];
  char ftp_host[64];     // адреса NAS (IP або ім'я)
  uint16_t ftp_port;     // 21
  char ftp_user[33];
  char ftp_pass[65];
  char ftp_dir[96];      // папка на NAS відносно кореня FTP; порожньо — корінь
  bool upload_on;        // відправляти логи на NAS (після успішної відправки файл видаляється з плати)
};

void begin();               // читає з NVS (або значення за замовчуванням)
Net get();                  // копія (безпечно з будь-якої задачі)
void set(const Net& n);     // зберігає в NVS
bool staConfigured();       // задано домашню мережу
bool ftpConfigured();       // задано NAS (адреса й користувач)

}  // namespace settings
