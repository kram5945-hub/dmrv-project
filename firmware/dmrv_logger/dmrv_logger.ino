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
// Веб: точка доступу DigiMAP, http://192.168.4.1/ (вдома — http://digimap.local/)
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
#include "fw_version.h"
#include "pc_link.h"
#include "net_diag.h"
#include "boot_info.h"
#include "lambda_offset.h"
#include "online_learn.h"
#include <esp_system.h>

namespace {

Ads1115 g_ads;
bool g_ads_ok = false;
bool g_flash_ok = false;

bool g_live = false;
uint32_t g_last_live = 0;
bool g_pc = false;          // "pc on": рядки @L для програми на ПК
uint32_t g_last_pc = 0;

char g_line[64];
size_t g_line_len = 0;

void printHelp() {
  Serial.println(F(
      "# Commands:\n"
      "#   status          logging, storage, counters, G19 cycle\n"
      "#   cycle reset     reset G19 cycle statistics (max duration and lateness)\n"
      "#   stop            pause: close the current file cleanly\n"
      "#   start           resume logging (new file)\n"
      "#   period N        sample period, ms (4..1000), only while paused\n"
      "#   mode N          mode tag 0..255 for the next rows\n"
      "#   live            on/off: current values 5 times per second\n"
      "#   pc on|off       PC program stream: @L {json} lines; pc info - @I {json}; pc map N - @M {json}\n"
      "#   pc fast on|off  every sample (@S csv lines, ~200/s), scales first as @H {json}\n"
      "#   pc problems     board errors and warnings (as on the web page) as @P {json}, ASCII only\n"
      "#   dump            CSV of the last closed file\n"
      "#   dump N          CSV of file N\n"
      "#   list            stored files\n"
      "#   del N | delall  delete file N / all closed files\n"
      "#   format YES      format internal flash (erases ALL logs; only if storage is corrupted)\n"
      "#   dac MV | dac off  bench test of the G19 output (MCP4725); off - start value\n"
      "#   bypass on|off   software bypass: G19 output follows the MAF input (MAP and lambda not logged)\n"
      "#   dac start MV    G19 start value (saved); dac eeprom - write it to the DAC EEPROM\n"
      "# Web: connect to Wi-Fi DigiMAP and open http://192.168.4.1/ (at home: http://digimap.local/)"));
}

void printStatus() {
  Serial.printf("# fw %s, ADS1115 %s, %s %s\n", fwFull(), g_ads_ok ? "OK" : "NOT FOUND",
                flash::isSd() ? "microSD" : "flash", flash::mounted() ? "OK" : "MISSING/ERROR");
  if (capture::active()) {
    Serial.printf("# logging: RUNNING, file %u, %lu rows, %.0f s, max_cycle_us=%lu\n",
                  capture::currentFileIndex(), static_cast<unsigned long>(capture::currentFileRecords()),
                  capture::currentFileElapsedMs() / 1000.0f,
                  static_cast<unsigned long>(capture::currentFileMaxCycleUs()));
    Serial.printf("# log queue: max %lu of %u rows (%.1f s at the current period)\n",
                  static_cast<unsigned long>(capture::queueMax()), static_cast<unsigned>(CAPTURE_QUEUE_LEN),
                  capture::queueMax() * sampler::periodMs() / 1000.0f);
    if (capture::droppedTotal())
      Serial.printf("# WARNING: dropped because the queue was full: %lu rows\n",
                    static_cast<unsigned long>(capture::droppedTotal()));
  } else if (!capture::allowed()) {
    Serial.println("# logging: BLOCKED (ADS1115 did not initialise at boot)");
  } else {
    Serial.println("# logging: PAUSED");
  }
  Serial.printf("# period %u ms (%.0f Hz), mode=%u\n", sampler::periodMs(), 1000.0f / sampler::periodMs(),
                sampler::mode());
  Serial.printf("# %s: free %llu of %llu KB, files %u\n", flash::isSd() ? "microSD" : "flash",
                static_cast<unsigned long long>(flash::freeBytes() / 1024),
                static_cast<unsigned long long>(flash::totalBytes() / 1024), flash::fileCount());
  const rpm::Snapshot r = rpm::read();
  Serial.printf("# RPM: pulses %lu, rejected as noise %lu, filter resyncs %lu\n",
                static_cast<unsigned long>(r.total_pulses), static_cast<unsigned long>(r.rejected_pulses),
                static_cast<unsigned long>(r.resyncs));
  Serial.printf("# free heap: %u bytes\n", static_cast<unsigned>(ESP.getFreeHeap()));
  if (g19::active()) Serial.printf("# DAC test: %u mV (nominal)\n", g19::lastMillivolts());
  if (g19::present() && g19::lastWriteFailed()) Serial.println("# WARNING: last DAC write - I2C error");
  if (g19::present())
    Serial.printf("# G19: start %u mV, DAC EEPROM %u mV%s\n", g19::startMillivolts(), g19::eepromMillivolts(),
                  g19::eepromMatchesStart() ? "" : " - differs (dac eeprom)");
  const sampler::Stats cs = sampler::stats();
  Serial.printf("# G19 cycle (core 1): %lu cycles, max work %lu us, max start lateness %lu us, "
                "late (>%lu us) %lu\n",
                static_cast<unsigned long>(cs.cycles), static_cast<unsigned long>(cs.max_cycle_us),
                static_cast<unsigned long>(cs.max_late_us), static_cast<unsigned long>(SAMPLER_LATE_US),
                static_cast<unsigned long>(cs.late_cycles));
  Serial.printf("# NVS writes %lu; cycles during them %lu: max work %lu us, max lateness %lu us, late %lu\n",
                static_cast<unsigned long>(cs.nvs_writes), static_cast<unsigned long>(cs.nvs_cycles),
                static_cast<unsigned long>(cs.nvs_max_cycle_us), static_cast<unsigned long>(cs.nvs_max_late_us),
                static_cast<unsigned long>(cs.nvs_late_cycles));
  if (g19::bypassActive())
    Serial.printf("# BYPASS: G19 = MAF input; loops %lu, max gap between DAC writes %lu us, "
                  "A1 read errors %lu, ADS1115 lost continuous mode %lu\n", static_cast<unsigned long>(cs.bypass_loops),
                  static_cast<unsigned long>(cs.bypass_max_gap_us), static_cast<unsigned long>(cs.bypass_read_errors),
                  static_cast<unsigned long>(cs.bypass_cfg_lost));
  Serial.printf("# ADS1115: retries %lu, of them failed %lu\n", static_cast<unsigned long>(cs.ads_retries),
                static_cast<unsigned long>(cs.ads_retry_failed));
  Serial.print("# online learn: ");   // крок 4: стан, причини пропуску кадрів, записи в NVS
  olearn::printJson(Serial, false);
  Serial.println();
  Serial.printf("# lambda (A2): %s, reads %lu, errors %lu\n", settings::lambdaOn() ? "connected" : "off",
                static_cast<unsigned long>(cs.lambda_reads), static_cast<unsigned long>(cs.lambda_errors));
  if (web::running() && web::apOn()) Serial.printf("# web: http://%s/ (SSID %s)\n", web::apIp(), AP_SSID);
  else if (web::running()) Serial.println("# Wi-Fi: home network mode (BOOT - access point); web via " NET_HOSTNAME_STR ".local");
}

void dumpFile(uint16_t index) {
  if (index == flash::currentOpenIndex()) {
    Serial.println("# this file is still being written. First 'stop', then 'dump'");
    return;
  }
  flash::Reader r;
  if (!r.open(index)) {
    Serial.printf("# file %u not found or corrupted\n", index);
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
  } else if (!strcmp(cmd, "g19map")) {   // G19 з робочої карти: g19map on|off
    if (arg && (!strcmp(arg, "on") || !strcmp(arg, "off"))) {
      const char* why = nullptr;
      if (!sampler::setG19Map(!strcmp(arg, "on"), &why)) { Serial.printf("# g19map not changed: %s\n", why); return; }
    }
    Serial.printf("# g19map %s (saved); cycles from map %lu, fallback (MAF input) %lu\n",
                  g19::mapRequested() ? "on: G19 = work map, fallback = MAF input" : "off",
                  static_cast<unsigned long>(g19::mapCycles()), static_cast<unsigned long>(g19::mapFallbackCycles()));
  } else if (!strcmp(cmd, "bypass")) {
    if (!g19::present()) { Serial.println("# MCP4725 not found"); return; }
    if (arg && (!strcmp(arg, "on") || !strcmp(arg, "off"))) {
      const char* why = nullptr;
      if (!sampler::setBypass(!strcmp(arg, "on"), &why)) { Serial.printf("# bypass not changed: %s\n", why); return; }
      Serial.printf("# bypass %s (saved)\n", g19::bypassRequested() ? "on: G19 = MAF input, MAP and lambda not logged"
                                                                         : "off: output = start value");
    } else {
      Serial.printf("# bypass now %s; bypass on | bypass off\n", g19::bypassRequested() ? "on" : "off");
    }
  } else if (!strcmp(cmd, "cycle")) {
    if (arg && !strcmp(arg, "reset")) {
      sampler::resetStats();
      Serial.println("# G19 cycle statistics reset");
    } else {
      Serial.println("# cycle reset - reset G19 cycle statistics");
    }
  } else if (!strcmp(cmd, "start")) {
    capture::start(&Serial);
  } else if (!strcmp(cmd, "stop")) {
    capture::stop(&Serial);
  } else if (!strcmp(cmd, "period")) {
    if (!arg) { Serial.printf("# period = %u ms\n", sampler::periodMs()); return; }
    if (capture::active()) { Serial.println("# stop first (period is fixed for the whole file)"); return; }
    if (!parseUint(arg, MIN_PERIOD_MS, MAX_PERIOD_MS, v) || !sampler::setPeriodMs(static_cast<uint16_t>(v))) {
      Serial.printf("# error: period %u..%u ms\n", MIN_PERIOD_MS, MAX_PERIOD_MS);
      return;
    }
    Serial.printf("# period = %u ms\n", sampler::periodMs());
  } else if (!strcmp(cmd, "mode")) {
    if (arg) {
      if (!parseUint(arg, 0, 255, v)) { Serial.println("# error: mode 0..255"); return; }
      sampler::setMode(static_cast<uint8_t>(v));
    }
    Serial.printf("# mode = %u\n", sampler::mode());
  } else if (!strcmp(cmd, "live")) {
    g_live = arg ? strcmp(arg, "off") != 0 : !g_live;
    if (g_live) pc::setFast(false);
    Serial.printf("# live %s\n", g_live ? "on" : "off");
  } else if (!strcmp(cmd, "pc") && !settings::pcUsbOn()) {
    Serial.println("# pc link is off: on the board settings page tick 'PC program' and choose Cable");
  } else if (!strcmp(cmd, "pc")) {
    // Програма на ПК (tools/pc/). Лише читання.
    if (arg && !strcmp(arg, "info")) {
      Serial.print("@I ");
      pc::printInfo(Serial);
      Serial.println();
    } else if (arg && !strcmp(arg, "problems")) {
      // Перелік «Помилки й попередження» для програми на ПК; швидкий потік не вимикає.
      Serial.print("@P ");
      web::printProblemsJson(Serial);
      Serial.println();
    } else if (arg && !strcmp(arg, "fast")) {
      char* a2 = strtok(nullptr, " \t");
      const bool on = a2 ? strcmp(a2, "off") != 0 : !pc::fast();
      if (on) {
        g_pc = false;
        g_live = false;   // текстові рядки заважали б розбору
        Serial.print("@H ");
        pc::printFastHeader(Serial);
        Serial.println();
      }
      pc::setFast(on);
      Serial.printf("# pc fast %s\n", pc::fast() ? "on" : "off");
    } else if (arg && !strcmp(arg, "learn")) {
      // Онлайн-навчання (крок 4): pc learn [on|off|cells|reset|restore|mask HEX64] → відповідь @N {json}.
      char* a2 = strtok(nullptr, " \t");
      bool cells = false;
      if (a2 && !strcmp(a2, "on")) olearn::setOn(true);
      else if (a2 && !strcmp(a2, "off")) olearn::setOn(false);
      else if (a2 && !strcmp(a2, "cells")) cells = true;
      else if (a2 && !strcmp(a2, "reset")) olearn::resetCounters();
      else if (a2 && !strcmp(a2, "restore")) {
        if (!olearn::restorePrevious()) { Serial.println("# error: no previous work map version"); return; }
      } else if (a2 && !strcmp(a2, "mask")) {
        if (!olearn::setMaskHex(strtok(nullptr, " \t"))) { Serial.println("# error: pc learn mask HEX64"); return; }
      } else if (a2) { Serial.println("# error: pc learn [on|off|cells|reset|restore|mask HEX64]"); return; }
      Serial.print("@N ");
      olearn::printJson(Serial, cells);
      Serial.println();
    } else if (arg && !strcmp(arg, "map")) {
      char* a2 = strtok(nullptr, " \t");
      if (!a2 || !parseUint(a2, 0, 2, v) || v == 1) {
        Serial.println("# error: pc map N, N = 0 (collected) or 2 (work); map 1 no longer exists");
        return;
      }
      Serial.print("@M ");
      web::printMapJson(Serial, static_cast<uint8_t>(v));
      Serial.println();
    } else {
      g_pc = arg ? strcmp(arg, "off") != 0 : !g_pc;
      if (g_pc) { g_live = false; pc::setFast(false); }   // текстовий live заважав би розбору
      Serial.printf("# pc %s\n", g_pc ? "on" : "off");
    }
  } else if (!strcmp(cmd, "dump")) {
    g_live = false;
    g_pc = false;
    pc::setFast(false);
    if (arg) {
      if (!parseUint(arg, 1, 60000, v)) { Serial.println("# error: dump N, N = 1..60000"); return; }
      dumpFile(static_cast<uint16_t>(v));
    } else if (const uint16_t idx = flash::lastClosedIndex()) {
      dumpFile(idx);
    } else {
      Serial.println("# no closed files (the current one is still being written - 'stop' closes it)");
    }
  } else if (!strcmp(cmd, "list")) {
    flash::list(Serial);
  } else if (!strcmp(cmd, "del")) {
    if (!parseUint(arg, 1, 60000, v)) { Serial.println("# error: del N"); return; }
    Serial.println(flash::remove(static_cast<uint16_t>(v)) ? "# deleted" : "# not found or still being written");
  } else if (!strcmp(cmd, "delall")) {
    Serial.println(flash::removeAll() ? "# closed files deleted" : "# delete error");
  } else if (!strcmp(cmd, "format")) {
    if (!arg || strcmp(arg, "YES") != 0) {
      Serial.println("# formatting erases ALL logs. To confirm: format YES");
      return;
    }
    if (capture::active()) { Serial.println("# stop first"); return; }
    g_flash_ok = flash::format();
    web::setStatusRefs(g_ads_ok, g_flash_ok);
    Serial.println(g_flash_ok ? "# flash formatted. Restart the board or 'start'"
                              : "# FORMAT ERROR");
  } else if (!strcmp(cmd, "dac")) {
    if (!g19::present()) { Serial.println("# MCP4725 not found (addresses 0x60/0x62)"); return; }
    if (arg && !strcmp(arg, "start")) {       // dac start MV — нове стартове значення (NVS)
      const char* num = strtok(nullptr, " \t");
      if (!parseUint(num, G19_START_MIN_MV, G19_START_MAX_MV, v)) {
        Serial.printf("# start value now %u mV; change: dac start %u..%u\n", g19::startMillivolts(),
                      G19_START_MIN_MV, G19_START_MAX_MV);
        return;
      }
      settings::Net n = settings::get();
      n.g19_start_mv = static_cast<uint16_t>(v);
      settings::set(n);
      g19::setStartMillivolts(n.g19_start_mv);
      if (!g19::active()) g19::toSafe();
      Serial.printf("# G19 start value: %u mV (saved). DAC EEPROM %u mV%s\n", n.g19_start_mv,
                    g19::eepromMillivolts(), g19::eepromMatchesStart() ? "" : " - write: dac eeprom");
      return;
    }
    if (arg && !strcmp(arg, "eeprom")) {      // явна дія: стартове значення в EEPROM ЦАП
      g19::requestEepromWrite();
      for (int i = 0; i < 40 && g19::eepromBusy(); i++) delay(10);
      if (g19::eepromBusy()) Serial.println("# DAC EEPROM write still in progress, check status");
      else if (g19::eepromLastFailed()) Serial.println("# DAC EEPROM WRITE ERROR");
      else Serial.printf("# DAC EEPROM: %u mV (at power-up)\n", g19::eepromMillivolts());
      return;
    }
    if (!DAC_TEST_ENABLED) { Serial.println("# DAC test disabled in config.h"); return; }
    if (arg && !strcmp(arg, "off")) {
      g19::toSafe();
      Serial.printf("# G19 output: start %u mV (written by the engine cycle; errors in status)\n",
                    g19::startMillivolts());
      return;
    }
    if (!parseUint(arg, 0, MCP4725_VREF_MV, v)) {
      Serial.printf("# error: dac 0..%u | dac off | dac start MV | dac eeprom\n", MCP4725_VREF_MV);
      return;
    }
    if (!g19::setTestMillivolts(static_cast<uint16_t>(v))) { Serial.println("# DAC test unavailable"); return; }
    Serial.printf("# MCP4725 ~%ld mV (nominal, reference %u mV, uncalibrated). DO NOT connect to the ECU!\n", v,
                  MCP4725_VREF_MV);
  } else {
    Serial.printf("# unknown command '%s', see help\n", cmd);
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
  const bool was_ap = web::apOn();
  const bool on = web::setWifi(!was_ap);
  if (on && was_ap) Serial.println("# BOOT button: home network not set - access point stays on");
  else if (on) Serial.printf("# BOOT button: access point %s on (home network off)\n", AP_SSID);
  else Serial.println("# BOOT button: home network mode, access point off");
}

// Сервіси: Serial, кнопка BOOT, веб, домашня мережа, світлодіод, live.
// Окрема задача на ядрі 0 — на ядрі 1 працює лише цикл двигуна (sampler).
void svcTask(void*) {
  for (;;) {
    boot_info::stage(boot_info::ST_SERIAL);
    pollSerial();
    boot_info::stage(boot_info::ST_BOOTBTN);
    pollBootButton();
    boot_info::stage(boot_info::ST_WEB);
    web::loop();
    boot_info::stage(boot_info::ST_NET);
    home_net::loop();
    boot_info::stage(boot_info::ST_LED);
    // Ті самі помилки й попередження, що в блоці на веб-сторінці (перевірка раз на STATUS_LED_CHECK_MS).
    static uint32_t led_check_ms = 0;
    static bool led_err = false;
    if (millis() - led_check_ms >= STATUS_LED_CHECK_MS) { led_check_ms = millis(); led_err = web::hasProblems(); }
    // Синій світлодіод — стан ТОЧКИ ДОСТУПУ DigiMAP (баг 17.12.2026: після #73 BOOT вимикає лише точку
    // доступу, плата лишається в домашній мережі, а світлодіод слідкував за Wi-Fi загалом і далі горів).
    status_led::update(web::running() && web::apOn(), led_err, g19::bypassActive());
    boot_info::stage(boot_info::ST_MAP);
    map16::service(millis(), !g19::bypassActive(), sampler::engineRunning());   // у байпасі у flash не пишемо
    netdiag::tick(millis());
    boot_info::tick(millis());
    boot_info::stage(boot_info::ST_LAMBDA);
    lamoff::service(millis());
    boot_info::stage(boot_info::ST_LEARN);
    olearn::service(millis());
    boot_info::stage(boot_info::ST_PC);
    if (!settings::pcUsbOn() && (g_pc || pc::fast() || pc::allocated())) {   // перемикач кабелю вимкнули
      g_pc = false;
      pc::release();
      Serial.println("# pc link off (web settings)");
    }

    if (g_live && millis() - g_last_live >= LIVE_INTERVAL_MS) {
      g_last_live = millis();
      Sample s;
      if (sampler::latest(s)) csv::printLive(Serial, currentFixedMeta(), s);
    }
    if (g_pc && millis() - g_last_pc >= PC_INTERVAL_MS) {
      g_last_pc = millis();
      static char pc_line[400];
      const size_t n = pc::liveJson(pc_line, sizeof(pc_line));
      Serial.print("@L ");
      Serial.write(reinterpret_cast<const uint8_t*>(pc_line), n);
      Serial.print('\n');
    }
    vTaskDelay(1);
  }
}

void setup() {
  boot_info::begin();   // першим: причина перезапуску й дані попереднього запуску з пам'яті RTC
  status_led::begin();
  if (BOOT_BUTTON_ENABLED) pinMode(PIN_BOOT_BUTTON, INPUT_PULLUP);
  // Пріоритет — робота з двигуном. Тому спершу лише те, що потрібно циклу G19:
  // налаштування (стартове значення G19), шина I²C, стартова напруга на виході (до цього
  // MCP4725 видає значення зі своєї EEPROM — його власник записує явною дією), ADS1115, вхід RPM —
  // і одразу старт циклу. Serial, flash, логи, мережа — після нього.
  settings::begin();   // NVS: стартове значення G19 потрібне вже тут (кілька мс)
  lamoff::begin();     // збережена поправка зсуву лямбди (NVS)
  Wire.begin(static_cast<int>(PIN_I2C_SDA), static_cast<int>(PIN_I2C_SCL), I2C_CLOCK_HZ);
  Wire.setTimeOut(5);
  // Issue #98, п. 1: після програмного перезапуску (сторожовий таймер, panic, оновлення) з увімкненим
  // байпасом ЦАП живлення не втрачав і видає робочу напругу — стартову не пишемо, інакше провал G19.
  // Після ввімкнення живлення ЦАП і так стартує зі своєї EEPROM — тоді пишемо, як раніше.
  const bool keep_g19 = (settings::get().bypass_on || settings::get().g19_map_on) &&
                        boot_info::reason() != ESP_RST_POWERON;
  const bool dac_ok = g19::begin(Wire, settings::get().g19_start_mv, keep_g19);
  // Байпас (заводська схема) зберігається: якщо був увімкнений — цикл одразу стартує в ньому.
  // Якщо ЦАП при старті не відповів, цикл двигуна шукатиме його знову й увімкне байпас, щойно знайде.
  if (g19::present() && settings::get().bypass_on) g19::setBypass(true);
  if (settings::get().g19_map_on) g19::setMapMode(true);   // G19 з робочої карти — запам'ятований стан
  g_ads_ok = g_ads.begin(Wire, ADS1115_ADDR);
  rpm::begin(PIN_RPM, RPM_EDGE);
  map16::begin();   // збережена карта /map (NVS, кілька мс) — до старту циклу, що її заповнює
  olearn::begin();  // маска «не змінювати», черга кадрів онлайн-навчання
  const bool sampler_ok = sampler::begin(&g_ads);

  Serial.begin(SERIAL_BAUD);
  delay(300);
  Serial.printf("\n# " PROJECT_NAME " %s\n", fwFull());
  Serial.printf("# boot #%lu since power-on, reset reason: %s", static_cast<unsigned long>(boot_info::bootCount()),
                boot_info::reasonEn());
  if (boot_info::wdtTasks()[0]) Serial.printf(" (running: %s)", boot_info::wdtTasks());
  if (boot_info::prevKnown()) Serial.printf(", previous run lasted %lu s", static_cast<unsigned long>(boot_info::prevUptimeS()));
  Serial.println();
  if (dac_ok)
    Serial.printf("# MCP4725 (G19 output) found: 0x%02X, start %u mV; DAC EEPROM %u mV%s\n",
                  g19::address(), g19::startMillivolts(), g19::eepromMillivolts(),
                  g19::eepromMatchesStart() ? "" : " - DIFFERS, write: dac eeprom");
  else Serial.println("# MCP4725 (G19 output) not found - DAC test unavailable; data logging not affected");
  if (!g_ads_ok) Serial.println("# WARNING: ADS1115 not responding. Check power, SDA/SCL, address");
  if (!sampler_ok) Serial.println("# ERROR: failed to create the sampling task");

  g_flash_ok = flash::begin();
  if (flash::autoFormatted()) Serial.println("# log storage was empty - formatted automatically");
  if (!g_flash_ok && flash::isSd())
    Serial.println("# WARNING: no microSD card or it is unreadable - logging stopped (G19 keeps working); "
                   "the board will look for the card every few seconds");
  else if (!g_flash_ok)
    Serial.println("# WARNING: log storage corrupted and NOT formatted automatically (to keep the logs). "
                   "Use the web page button or 'format YES'. Also check the Partition Scheme");

  // Файл відкривається вже після старту циклу (пріоритет — вихід G19), тож перші
  // ~сотні мс після ввімкнення в лог не потрапляють.
  // Без ADS1115 запис заблоковано: CSV з невалідними даними не створюється.
  const bool log_on = settings::get().log_on;
  if (capture::begin(g_ads_ok, log_on)) {
    Serial.printf("# logging started, file %u\n", capture::currentFileIndex());
  } else if (g_ads_ok && !log_on) {
    Serial.println("# logging disabled in settings (web: Settings -> Log recording)");
  } else if (!g_ads_ok) {
    Serial.println("# logging BLOCKED: ADS1115 did not initialise. Live/status still work");
  } else if (!g_flash_ok) {
    Serial.println("# logging not started: log storage unavailable (see above)");
  } else {
    Serial.println("# WARNING: failed to open a log file (no space?)");
  }

  web::setStatusRefs(g_ads_ok, g_flash_ok);
  home_net::begin();
  web::begin();
  if (WEB_ENABLED) nas::begin();
  if (WEB_ENABLED) Serial.printf("# web: http://%s/ (SSID %s, password %s)\n", web::apIp(), AP_SSID, AP_PASSWORD);

  if (g_flash_ok) flash::list(Serial);
  if (xTaskCreatePinnedToCore(svcTask, "svc", SVC_TASK_STACK, nullptr, SVC_TASK_PRIORITY, nullptr, 0) != pdPASS)
    Serial.println("# ERROR: failed to create the services task (web, Serial)");
  Serial.println("# ready. help - command list");
}

// Arduino loop() (ядро 1) нічого не робить: сервіси — у svcTask на ядрі 0.
void loop() {
  vTaskDelay(portMAX_DELAY);
}
