// settings.h — налаштування домашньої мережі й NAS. Зберігаються в NVS плати (Preferences),
// а не в коді: паролі не потрапляють у репозиторій. Змінюються на веб-сторінці /settings.
#pragma once
#include <Arduino.h>

namespace settings {

struct Net {
  bool sta_on;           // підключатися до домашньої мережі
  char sta_ssid[33];     // домашня мережа Wi-Fi; порожньо — не підключатися
  char sta_pass[65];
  bool dhcp;             // true — адреса від роутера; false — вручну (поля нижче)
  char ip[16];
  char gw[16];
  char mask[16];
  char dns[16];
  bool mdns_on;          // ім'я digimap.local
  bool ntp_on;           // реальний час з інтернету
  char ftp_host[64];     // адреса NAS (IP або ім'я)
  uint16_t ftp_port;     // 21
  char ftp_user[33];
  char ftp_pass[65];
  char ftp_dir[96];      // папка на NAS відносно кореня FTP; порожньо — корінь
  bool upload_on;        // відправляти логи на NAS (після успішної відправки файл видаляється з плати)
  bool lambda_on;        // лямбда-зонд підключено (A2 опитується, пишеться в лог, плитка у вебі)
  uint16_t g19_start_mv; // стартове значення виходу G19, мВ (G19_START_MIN_MV..G19_START_MAX_MV)
  bool bypass_on;        // програмний байпас (заводська схема); після перезавантаження вмикається одразу
  bool log_on;           // запис логів у пам'ять плати; false — після ввімкнення плати запис не починається
  bool ap_on;            // точка доступу DigiMAP (кнопка BOOT, власник 16.12.2026); діє й після перезапуску
  // Програма на ПК (рішення власника 17.12.2026): перемикачі у вебі, за замовчуванням вимкнено — без них
  // зв'язок не займає пам'яті й не навантажує плату; так само легко перевірити, чи збої від програми.
  bool pc_usb;           // команди «pc …» по кабелю (Serial)
  bool pc_wifi;          // /pc/live, /pc/info, /pc/problems по Wi-Fi
};

void begin();               // читає з NVS (або значення за замовчуванням); викликати першим у setup()
Net get();                  // копія (безпечно з будь-якої задачі)
void set(const Net& n);     // зберігає в NVS
bool staConfigured();       // підключення до домашньої мережі увімкнено й задано
bool sameNetwork(const Net& a, const Net& b);   // однакові мережеві параметри (без NAS)
bool ftpConfigured();       // задано NAS (адреса й користувач)
bool lambdaOn();            // швидко, без копіювання налаштувань (для циклу двигуна)
bool pcUsbOn();             // швидко: перемикач «Програма на ПК — кабель»
bool pcWifiOn();            // швидко: перемикач «Програма на ПК — Wi-Fi»

}  // namespace settings
