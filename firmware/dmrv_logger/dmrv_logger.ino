// dmrv_logger.ino — прошивка збору навчальних даних проєкту ДМРВ (Audi 80 B4 ABK, Digifant).
// Етап 1 із ТЗ: синхронний запис MAP / RPM / сигналу безконтактного ДМРВ у постійну
// пам'ять ESP32 і вивантаження в CSV. На ЕБУ нічого не подається.
//
// Живлення плати — від запалювання. Логування стартує саме при ввімкненні і пише
// одразу у flash пакетами, тож вимкнення запалювання втрачає не більше ~1 с даних.
// Коли бракує місця, найстаріші файли видаляються автоматично.
//
// Плата: ESP32 Dev Module (ESP32 DevKit V1, 30 виводів, ESP-WROOM-32).
// Partition Scheme: "Minimal SPIFFS (1.9MB APP with OTA/128KB SPIFFS)" з 16.12.2026 (логи на microSD;
// перехід — один раз через USB, див. README). LittleFS (розділ spiffs) — лише якщо LOG_STORAGE_SD = false.
// Serial Monitor: 921600 бод, закінчення рядка — "Newline" або "Both NL & CR".
// Веб: точка доступу DMRV-logger, http://192.168.4.1/
// Команди Serial: help.

#include <Wire.h>
#include "config.h"
#include "ads1115.h"
#include "rpm_counter.h"
#include "sample_store.h"
#include "sampler.h"
#include "flash_store.h"
#include "csv_export.h"
#include "g19_output.h"
#include "capture_control.h"
#include "web_server.h"
#include "status_led.h"
#include "settings.h"
#include "home_net.h"
#include "nas_upload.h"
#include "map16.h"

namespace {

Ads1115 g_ads;
bool g_ads_ok = false;
bool g_flash_ok = false;

bool g_live = false;
uint32_t g_last_live = 0;

char g_line[64];
size_t g_line_len = 0;

void printHelp() {
  Serial.println(F(
      "# Команди:\n"
      "#   status          стан логування, flash, лічильники, цикл G19\n"
      "#   cycle reset     скинути статистику циклу G19 (макс. тривалість і запізнення)\n"
      "#   stop            пауза: штатно закрити поточний файл\n"
      "#   start           продовжити логування (новий файл)\n"
      "#   period N        період вибірки, мс (4..1000), лише на паузі\n"
      "#   mode N          мітка режиму 0..255 для наступних записів\n"
      "#   live            увімк./вимк. поточні значення 5 разів на секунду\n"
      "#   dump            CSV останнього закритого файлу\n"
      "#   dump N          CSV файлу N\n"
      "#   list            збережені файли\n"
      "#   del N | delall  видалити файл N / усі закриті файли\n"
      "#   format YES      відформатувати flash (стирає ВСІ логи; лише якщо пам'ять пошкоджена)\n"
      "#   dac MV | dac off  стендовий тест виходу G19 (MCP4725); off — стартове значення\n"
      "#   bypass on|off   програмний байпас: вихід G19 повторює вхід ДМРВ (ДАД і лямбда не пишуться)\n"
      "#   dac start MV    стартове значення G19 (зберігається); dac eeprom — записати його в EEPROM ЦАП\n"
      "# Веб: підключіться до Wi-Fi DMRV-logger і відкрийте http://192.168.4.1/"));
}

void printStatus() {
  Serial.printf("# fw %s, ADS1115 %s, %s %s\n", FW_VERSION, g_ads_ok ? "OK" : "НЕ ЗНАЙДЕНО",
                flash::isSd() ? "microSD" : "flash", flash::mounted() ? "OK" : "НЕМАЄ/ПОМИЛКА");
  if (capture::active()) {
    Serial.printf("# логування: ЙДЕ, файл %u, %lu записів, %.0f с, max_cycle_us=%lu\n",
                  capture::currentFileIndex(), static_cast<unsigned long>(capture::currentFileRecords()),
                  capture::currentFileElapsedMs() / 1000.0f,
                  static_cast<unsigned long>(capture::currentFileMaxCycleUs()));
    if (capture::droppedTotal())
      Serial.printf("# УВАГА: відкинуто через повну чергу: %lu записів\n",
                    static_cast<unsigned long>(capture::droppedTotal()));
  } else if (!capture::allowed()) {
    Serial.println("# логування: ЗАБЛОКОВАНО (ADS1115 не ініціалізувався при старті)");
  } else {
    Serial.println("# логування: ПАУЗА");
  }
  Serial.printf("# період %u мс (%.0f Гц), mode=%u\n", sampler::periodMs(), 1000.0f / sampler::periodMs(),
                sampler::mode());
  Serial.printf("# %s: вільно %llu з %llu КБ, файлів %u\n", flash::isSd() ? "microSD" : "flash",
                static_cast<unsigned long long>(flash::freeBytes() / 1024),
                static_cast<unsigned long long>(flash::totalBytes() / 1024), flash::fileCount());
  const rpm::Snapshot r = rpm::read();
  Serial.printf("# RPM: імпульсів %lu, відкинуто як завади %lu\n",
                static_cast<unsigned long>(r.total_pulses), static_cast<unsigned long>(r.rejected_pulses));
  Serial.printf("# вільна купа: %u байт\n", static_cast<unsigned>(ESP.getFreeHeap()));
  if (g19::active()) Serial.printf("# DAC тест: %u мВ (номінально)\n", g19::lastMillivolts());
  if (g19::present() && g19::lastWriteFailed()) Serial.println("# УВАГА: останній запис у ЦАП — помилка I2C");
  if (g19::present())
    Serial.printf("# G19: стартове %u мВ, у EEPROM ЦАП %u мВ%s\n", g19::startMillivolts(), g19::eepromMillivolts(),
                  g19::eepromMatchesStart() ? "" : " — відрізняється (dac eeprom)");
  const sampler::Stats cs = sampler::stats();
  Serial.printf("# цикл G19 (ядро 1): %lu циклів, макс. робота %lu мкс, макс. запізнення старту %lu мкс, "
                "запізнілих (>%lu мкс) %lu\n",
                static_cast<unsigned long>(cs.cycles), static_cast<unsigned long>(cs.max_cycle_us),
                static_cast<unsigned long>(cs.max_late_us), static_cast<unsigned long>(SAMPLER_LATE_US),
                static_cast<unsigned long>(cs.late_cycles));
  if (g19::bypassActive())
    Serial.printf("# БАЙПАС: G19 = вхід ДМРВ; ітерацій %lu, макс. проміжок між записами в ЦАП %lu мкс, "
                  "помилок читання A1 %lu\n", static_cast<unsigned long>(cs.bypass_loops),
                  static_cast<unsigned long>(cs.bypass_max_gap_us), static_cast<unsigned long>(cs.bypass_read_errors));
  Serial.printf("# ADS1115: повторних спроб %lu, з них невдалих %lu\n", static_cast<unsigned long>(cs.ads_retries),
                static_cast<unsigned long>(cs.ads_retry_failed));
  Serial.printf("# лямбда (A2): %s, звернень %lu, помилок %lu\n", settings::lambdaOn() ? "підключено" : "вимкнено",
                static_cast<unsigned long>(cs.lambda_reads), static_cast<unsigned long>(cs.lambda_errors));
  if (web::running() && web::apOn()) Serial.printf("# веб: http://%s/ (SSID %s)\n", web::apIp(), AP_SSID);
  else if (web::running()) Serial.println("# точка доступу вимкнена кнопкою BOOT; веб — через домашню мережу (dmrv.local)");
  else if (web::autoOff()) Serial.println("# Wi-Fi вимкнено (не було підключень); увімкнути — кнопка BOOT");
  else if (WEB_ENABLED) Serial.println("# Wi-Fi вимкнено кнопкою BOOT");
}

void dumpFile(uint16_t index) {
  if (index == flash::currentOpenIndex()) {
    Serial.println("# цей файл ще пишеться. Спершу 'stop', потім 'dump'");
    return;
  }
  flash::Reader r;
  if (!r.open(index)) {
    Serial.printf("# файл %u не знайдено або пошкоджений\n", index);
    return;
  }
  char src[16];
  snprintf(src, sizeof(src), "flash:%u", index);
  csv::printBegin(Serial, r.fixedMeta(), r.stats(), src);
  Sample s;
  uint32_t rows = 0;
  while (r.next(s)) {
    csv::printRow(Serial, r.fixedMeta(), s, r.timeUs());
    rows++;
  }
  csv::printEnd(Serial, rows);
}

bool parseUint(const char* s, long lo, long hi, long& out) {
  if (!s || !*s) return false;
  char* end = nullptr;
  const long v = strtol(s, &end, 10);
  if (*end != '\0' || v < lo || v > hi) return false;
  out = v;
  return true;
}

void handleCommand(char* line) {
  char* cmd = strtok(line, " \t");
  if (!cmd) return;
  char* arg = strtok(nullptr, " \t");
  long v = 0;

  if (!strcmp(cmd, "help") || !strcmp(cmd, "?")) {
    printHelp();
  } else if (!strcmp(cmd, "status")) {
    printStatus();
  } else if (!strcmp(cmd, "bypass")) {
    if (!g19::present()) { Serial.println("# MCP4725 не знайдено"); return; }
    if (arg && (!strcmp(arg, "on") || !strcmp(arg, "off"))) {
      const char* why = nullptr;
      if (!sampler::setBypass(!strcmp(arg, "on"), &why)) { Serial.printf("# байпас не змінено: %s\n", why); return; }
      Serial.printf("# байпас %s (збережено)\n", g19::bypassRequested() ? "увімкнено: G19 = вхід ДМРВ, ДАД і лямбда не пишуться"
                                                                         : "вимкнено: вихід — стартове значення");
    } else {
      Serial.printf("# байпас зараз %s; bypass on | bypass off\n", g19::bypassRequested() ? "увімкнено" : "вимкнено");
    }
  } else if (!strcmp(cmd, "cycle")) {
    if (arg && !strcmp(arg, "reset")) {
      sampler::resetStats();
      Serial.println("# статистику циклу G19 скинуто");
    } else {
      Serial.println("# cycle reset — скинути статистику циклу G19");
    }
  } else if (!strcmp(cmd, "start")) {
    capture::start(&Serial);
  } else if (!strcmp(cmd, "stop")) {
    capture::stop(&Serial);
  } else if (!strcmp(cmd, "period")) {
    if (!arg) { Serial.printf("# period = %u мс\n", sampler::periodMs()); return; }
    if (capture::active()) { Serial.println("# спершу stop (період фіксується на весь файл)"); return; }
    if (!parseUint(arg, MIN_PERIOD_MS, MAX_PERIOD_MS, v) || !sampler::setPeriodMs(static_cast<uint16_t>(v))) {
      Serial.printf("# помилка: період %u..%u мс\n", MIN_PERIOD_MS, MAX_PERIOD_MS);
      return;
    }
    Serial.printf("# period = %u мс\n", sampler::periodMs());
  } else if (!strcmp(cmd, "mode")) {
    if (arg) {
      if (!parseUint(arg, 0, 255, v)) { Serial.println("# помилка: mode 0..255"); return; }
      sampler::setMode(static_cast<uint8_t>(v));
    }
    Serial.printf("# mode = %u\n", sampler::mode());
  } else if (!strcmp(cmd, "live")) {
    g_live = arg ? strcmp(arg, "off") != 0 : !g_live;
    Serial.printf("# live %s\n", g_live ? "увімкнено" : "вимкнено");
  } else if (!strcmp(cmd, "dump")) {
    g_live = false;
    if (arg) {
      if (!parseUint(arg, 1, 999, v)) { Serial.println("# помилка: dump N, N = 1..999"); return; }
      dumpFile(static_cast<uint16_t>(v));
    } else if (const uint16_t idx = flash::lastClosedIndex()) {
      dumpFile(idx);
    } else {
      Serial.println("# немає закритих файлів (поточний ще пишеться — 'stop' його закриє)");
    }
  } else if (!strcmp(cmd, "list")) {
    flash::list(Serial);
  } else if (!strcmp(cmd, "del")) {
    if (!parseUint(arg, 1, 999, v)) { Serial.println("# помилка: del N"); return; }
    Serial.println(flash::remove(static_cast<uint16_t>(v)) ? "# видалено" : "# не знайдено або ще пишеться");
  } else if (!strcmp(cmd, "delall")) {
    Serial.println(flash::removeAll() ? "# закриті файли видалено" : "# помилка видалення");
  } else if (!strcmp(cmd, "format")) {
    if (!arg || strcmp(arg, "YES") != 0) {
      Serial.println("# форматування стирає ВСІ логи. Для підтвердження: format YES");
      return;
    }
    if (capture::active()) { Serial.println("# спершу stop"); return; }
    g_flash_ok = flash::format();
    web::setStatusRefs(g_ads_ok, g_flash_ok);
    Serial.println(g_flash_ok ? "# flash відформатовано. Перезапустіть плату або 'start'"
                              : "# ПОМИЛКА форматування");
  } else if (!strcmp(cmd, "dac")) {
    if (!g19::present()) { Serial.println("# MCP4725 не знайдено (адреси 0x60/0x62)"); return; }
    if (arg && !strcmp(arg, "start")) {       // dac start MV — нове стартове значення (NVS)
      const char* num = strtok(nullptr, " \t");
      if (!parseUint(num, G19_START_MIN_MV, G19_START_MAX_MV, v)) {
        Serial.printf("# стартове зараз %u мВ; змінити: dac start %u..%u\n", g19::startMillivolts(),
                      G19_START_MIN_MV, G19_START_MAX_MV);
        return;
      }
      settings::Net n = settings::get();
      n.g19_start_mv = static_cast<uint16_t>(v);
      settings::set(n);
      g19::setStartMillivolts(n.g19_start_mv);
      if (!g19::active()) g19::toSafe();
      Serial.printf("# стартове значення G19: %u мВ (збережено). У EEPROM ЦАП %u мВ%s\n", n.g19_start_mv,
                    g19::eepromMillivolts(), g19::eepromMatchesStart() ? "" : " — записати: dac eeprom");
      return;
    }
    if (arg && !strcmp(arg, "eeprom")) {      // явна дія: стартове значення в EEPROM ЦАП
      g19::requestEepromWrite();
      for (int i = 0; i < 40 && g19::eepromBusy(); i++) delay(10);
      if (g19::eepromBusy()) Serial.println("# запис у EEPROM ЦАП ще виконується, перевірте status");
      else if (g19::eepromLastFailed()) Serial.println("# ПОМИЛКА запису в EEPROM ЦАП");
      else Serial.printf("# EEPROM ЦАП: %u мВ (після ввімкнення живлення)\n", g19::eepromMillivolts());
      return;
    }
    if (!DAC_TEST_ENABLED) { Serial.println("# тест DAC вимкнений у config.h"); return; }
    if (arg && !strcmp(arg, "off")) {
      g19::toSafe();
      Serial.printf("# вихід G19: стартові %u мВ (запише цикл двигуна; помилку видно в status)\n",
                    g19::startMillivolts());
      return;
    }
    if (!parseUint(arg, 0, MCP4725_VREF_MV, v)) {
      Serial.printf("# помилка: dac 0..%u | dac off | dac start MV | dac eeprom\n", MCP4725_VREF_MV);
      return;
    }
    if (!g19::setTestMillivolts(static_cast<uint16_t>(v))) { Serial.println("# тест DAC недоступний"); return; }
    Serial.printf("# MCP4725 ~%ld мВ (номінально, опорна %u мВ, без калібрування). НЕ підключати до ЕБУ!\n", v,
                  MCP4725_VREF_MV);
  } else {
    Serial.printf("# невідома команда '%s', див. help\n", cmd);
  }
}

void pollSerial() {
  while (Serial.available()) {
    const char c = static_cast<char>(Serial.read());
    if (c == '\r' || c == '\n') {
      if (g_line_len) {
        g_line[g_line_len] = '\0';
        handleCommand(g_line);
        g_line_len = 0;
      }
    } else if (g_line_len < sizeof(g_line) - 1) {
      g_line[g_line_len++] = c;
    }
  }
}

}  // namespace

// Кнопка BOOT: коротке натискання перемикає Wi-Fi. Брязкіт контактів відсіюється:
// стан має протриматися BUTTON_DEBOUNCE_MS.
void pollBootButton() {
  if (!BOOT_BUTTON_ENABLED) return;
  static bool stable_pressed = false;
  static bool last_raw = false;
  static uint32_t changed_ms = 0;
  const bool raw = digitalRead(PIN_BOOT_BUTTON) == LOW;
  const uint32_t now = millis();
  if (raw != last_raw) { last_raw = raw; changed_ms = now; return; }
  if (raw == stable_pressed || now - changed_ms < BUTTON_DEBOUNCE_MS) return;
  stable_pressed = raw;
  if (!stable_pressed) return;   // дія — на натискання, не на відпускання
  const bool on = web::setWifi(!web::apOn());
  if (on) Serial.println("# кнопка BOOT: точку доступу DMRV-logger увімкнено");
  else if (web::running()) Serial.println("# кнопка BOOT: точку доступу вимкнено; домашня мережа і dmrv.local працюють");
  else Serial.println("# кнопка BOOT: Wi-Fi вимкнено");
}

// Сервіси: Serial, кнопка BOOT, веб, домашня мережа, світлодіод, live.
// Окрема задача на ядрі 0 — на ядрі 1 працює лише цикл двигуна (sampler).
void svcTask(void*) {
  for (;;) {
    pollSerial();
    pollBootButton();
    web::loop();
    home_net::loop();
    // Ті самі помилки й попередження, що в блоці на веб-сторінці (перевірка раз на STATUS_LED_CHECK_MS).
    static uint32_t led_check_ms = 0;
    static bool led_err = false;
    if (millis() - led_check_ms >= STATUS_LED_CHECK_MS) { led_check_ms = millis(); led_err = web::hasProblems(); }
    status_led::update(web::running(), led_err, g19::bypassActive());
    map16::service(millis(), !g19::bypassActive());   // у байпасі у flash не пишемо

    if (g_live && millis() - g_last_live >= LIVE_INTERVAL_MS) {
      g_last_live = millis();
      Sample s;
      if (sampler::latest(s)) csv::printLive(Serial, currentFixedMeta(), s);
    }
    vTaskDelay(1);
  }
}

void setup() {
  status_led::begin();
  if (BOOT_BUTTON_ENABLED) pinMode(PIN_BOOT_BUTTON, INPUT_PULLUP);
  // Пріоритет — робота з двигуном. Тому спершу лише те, що потрібно циклу G19:
  // налаштування (стартове значення G19), шина I²C, стартова напруга на виході (до цього
  // MCP4725 видає значення зі своєї EEPROM — його власник записує явною дією), ADS1115, вхід RPM —
  // і одразу старт циклу. Serial, flash, логи, мережа — після нього.
  settings::begin();   // NVS: стартове значення G19 потрібне вже тут (кілька мс)
  Wire.begin(static_cast<int>(PIN_I2C_SDA), static_cast<int>(PIN_I2C_SCL), I2C_CLOCK_HZ);
  Wire.setTimeOut(5);
  const bool dac_ok = g19::begin(Wire, settings::get().g19_start_mv);
  // Байпас (заводська схема) зберігається: якщо був увімкнений — цикл одразу стартує в ньому.
  // Якщо ЦАП при старті не відповів, цикл двигуна шукатиме його знову й увімкне байпас, щойно знайде.
  if (g19::present() && settings::get().bypass_on) g19::setBypass(true);
  g_ads_ok = g_ads.begin(Wire, ADS1115_ADDR);
  rpm::begin(PIN_RPM, RPM_EDGE);
  map16::begin();   // збережена карта /map (NVS, кілька мс) — до старту циклу, що її заповнює
  const bool sampler_ok = sampler::begin(&g_ads);

  Serial.begin(SERIAL_BAUD);
  delay(300);
  Serial.printf("\n# DMRV logger %s\n", FW_VERSION);
  if (dac_ok)
    Serial.printf("# MCP4725 (вихід G19) знайдено: 0x%02X, стартове %u мВ; у EEPROM ЦАП %u мВ%s\n",
                  g19::address(), g19::startMillivolts(), g19::eepromMillivolts(),
                  g19::eepromMatchesStart() ? "" : " — ВІДРІЗНЯЄТЬСЯ, записати: dac eeprom");
  else Serial.println("# MCP4725 (вихід G19) не знайдено — тест DAC недоступний; на збір даних не впливає");
  if (!g_ads_ok) Serial.println("# УВАГА: ADS1115 не відповідає. Перевірте живлення, SDA/SCL, адресу");
  if (!sampler_ok) Serial.println("# ПОМИЛКА: не вдалося створити задачу збору");

  g_flash_ok = flash::begin();
  if (flash::autoFormatted()) Serial.println("# пам'ять для логів була порожня — відформатовано автоматично");
  if (!g_flash_ok && flash::isSd())
    Serial.println("# УВАГА: картки microSD немає або вона не читається — запис логів зупинено (G19 працює); "
                   "плата шукатиме картку кожні кілька секунд");
  else if (!g_flash_ok)
    Serial.println("# УВАГА: пам'ять для логів пошкоджена і НЕ форматується автоматично, щоб не стерти логи. "
                   "Кнопка на веб-сторінці або 'format YES'. Також перевірте Partition Scheme");

  // Файл відкривається вже після старту циклу (пріоритет — вихід G19), тож перші
  // ~сотні мс після ввімкнення в лог не потрапляють.
  // Без ADS1115 запис заблоковано: CSV з невалідними даними не створюється.
  const bool log_on = settings::get().log_on;
  if (capture::begin(g_ads_ok, log_on)) {
    Serial.printf("# логування почато, файл %u\n", capture::currentFileIndex());
  } else if (g_ads_ok && !log_on) {
    Serial.println("# запис логів вимкнено в налаштуваннях (веб: Налаштування → Запис логів)");
  } else if (!g_ads_ok) {
    Serial.println("# логування ЗАБЛОКОВАНО: ADS1115 не ініціалізувався. Live/status працюють");
  } else if (!g_flash_ok) {
    Serial.println("# логування не почато: пам'ять для логів недоступна (див. вище)");
  } else {
    Serial.println("# УВАГА: не вдалося відкрити файл логу (місце на flash?)");
  }

  web::setStatusRefs(g_ads_ok, g_flash_ok);
  home_net::begin();
  web::begin();
  if (WEB_ENABLED) nas::begin();
  if (WEB_ENABLED) Serial.printf("# веб: http://%s/ (SSID %s, пароль %s)\n", web::apIp(), AP_SSID, AP_PASSWORD);

  if (g_flash_ok) flash::list(Serial);
  if (xTaskCreatePinnedToCore(svcTask, "svc", SVC_TASK_STACK, nullptr, SVC_TASK_PRIORITY, nullptr, 0) != pdPASS)
    Serial.println("# ПОМИЛКА: не вдалося створити задачу сервісів (веб, Serial)");
  Serial.println("# готово. help — список команд");
}

// Arduino loop() (ядро 1) нічого не робить: сервіси — у svcTask на ядрі 0.
void loop() {
  vTaskDelay(portMAX_DELAY);
}
