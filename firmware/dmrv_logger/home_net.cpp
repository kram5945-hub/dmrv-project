#include "home_net.h"
#include "config.h"
#include "settings.h"
#include "flash_store.h"
#include "capture_control.h"
#include <WiFi.h>
#include <ESPmDNS.h>
#include <sys/time.h>
#include <time.h>
#include "esp_sntp.h"

namespace home_net {
namespace {

bool g_connected = false;
bool g_mdns = false;
bool g_ntp_started = false;
bool g_synced = false;
char g_ip[16] = "";
char g_ssid[33] = "";
uint32_t g_last_check_ms = 0;
uint32_t g_last_begin_ms = 0;   // остання спроба підключення (повтор не частіше STA_RETRY_MS)
bool g_mdns_ap = false;         // mDNS запущено для режиму точки доступу

}  // namespace

void begin() {
  WiFi.setHostname(NET_HOSTNAME);
  setenv("TZ", NET_TZ, 1);
  tzset();
  const settings::Net n = settings::get();
  strlcpy(g_ssid, n.sta_ssid, sizeof(g_ssid));
}

void radioOn() {
  const settings::Net n = settings::get();
  strlcpy(g_ssid, n.sta_ssid, sizeof(g_ssid));
  if (!settings::staConfigured()) return;
  // Адреса: від роутера (DHCP) або вручну. 0.0.0.0 повертає DHCP.
  IPAddress ip, gw, mask, dns;
  if (!n.dhcp && ip.fromString(n.ip) && gw.fromString(n.gw) && mask.fromString(n.mask)) {
    if (!dns.fromString(n.dns)) dns = gw;
    WiFi.config(ip, gw, mask, dns);
  } else {
    WiFi.config(IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0), IPAddress(0, 0, 0, 0));
  }
  WiFi.setAutoReconnect(false);   // повтори робимо самі, не частіше STA_RETRY_MS (крок 5)
  WiFi.begin(n.sta_ssid, n.sta_pass);
  g_last_begin_ms = millis();
}

void apply() {
  // Вимкнені служби зупиняємо одразу; увімкнені стартують при наступному підключенні.
  const settings::Net n = settings::get();
  if (g_mdns && !n.mdns_on) { MDNS.end(); g_mdns = false; }
  if (g_ntp_started && !n.ntp_on) { esp_sntp_stop(); g_ntp_started = false; }
  g_connected = false;                     // щоб loop() заново запустив mDNS/NTP після підключення
  const wifi_mode_t m = WiFi.getMode();
  if (m == WIFI_OFF) return;               // радіо вимкнене — застосується при ввімкненні
  if (g_mdns) { MDNS.end(); g_mdns = false; }
  if (m != WIFI_STA) return;               // режим точки доступу — домашня мережа не потрібна
  WiFi.disconnect(false, true);
  if (settings::staConfigured()) radioOn();   // мережу прибрали — web сам перейде на точку доступу
}

void loop() {
  const uint32_t now = millis();
  if (now - g_last_check_ms < 1000) return;
  g_last_check_ms = now;

  const bool c = (WiFi.getMode() & WIFI_STA) && WiFi.status() == WL_CONNECTED;
  if (c && !g_connected) {
    IPAddress a = WiFi.localIP();
    snprintf(g_ip, sizeof(g_ip), "%u.%u.%u.%u", a[0], a[1], a[2], a[3]);
    const settings::Net n = settings::get();
    if (g_mdns) { MDNS.end(); g_mdns = false; }   // могло працювати в режимі точки доступу — заново для мережі
    g_mdns_ap = false;
    if (n.mdns_on && MDNS.begin(NET_HOSTNAME)) {
      MDNS.addService("http", "tcp", WEB_PORT);
      g_mdns = true;
    }
    if (n.ntp_on && !g_ntp_started) {
      configTzTime(NET_TZ, NET_NTP1, NET_NTP2);
      g_ntp_started = true;
    }
    Serial.printf("# home network %s: %s%s%s%s\n", g_ssid, g_ip, g_mdns ? ", http://" : "",
                  g_mdns ? NET_HOSTNAME : "", g_mdns ? ".local/" : "");
  } else if (!c && g_connected) {
    g_ip[0] = 0;
    if (g_mdns) { MDNS.end(); g_mdns = false; }
    Serial.println("# home network: disconnected");
  }
  g_connected = c;
  // Режим точки доступу (власник 23.12.2026): digimap.local має працювати й тут, не лише в домашній мережі.
  {
    const bool ap = WiFi.getMode() == WIFI_AP;
    if (ap && !g_mdns_ap) {
      if (g_mdns) { MDNS.end(); g_mdns = false; }
      if (settings::get().mdns_on && MDNS.begin(NET_HOSTNAME)) {
        MDNS.addService("http", "tcp", WEB_PORT);
        g_mdns = true;
        g_mdns_ap = true;
      }
    } else if (!ap && g_mdns_ap) {
      if (g_mdns) { MDNS.end(); g_mdns = false; }
      g_mdns_ap = false;
    }
  }
  // Режим домашньої мережі без підключення: нова спроба не частіше STA_RETRY_MS (крок 5).
  if (!c && WiFi.getMode() == WIFI_STA && settings::staConfigured() && now - g_last_begin_ms >= STA_RETRY_MS) {
    WiFi.disconnect(false, false);
    radioOn();
  }

  // Перша синхронізація часу (NTP або телефон): дописати час початку всім файлам цього запуску, що ще
  // без часу, — і тому, що пишеться зараз (наступні отримають час уже при відкритті — flash::openNewCapture).
  if (!g_synced) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    if (tv.tv_sec >= 1700000000) {
      g_synced = true;
      const int64_t now_ms = static_cast<int64_t>(tv.tv_sec) * 1000 + tv.tv_usec / 1000;
      const uint32_t now_up = millis();
      struct Ctx { int64_t now_ms; uint32_t now_up; } ctx{now_ms, now_up};
      capture::forEachUntimed([](uint16_t idx, uint32_t open_ms, void* p) {
        const Ctx& c = *static_cast<Ctx*>(p);
        int64_t have = 0;
        if (!flash::startEpochMs(idx, have)) flash::setStartEpochMs(idx, c.now_ms - (c.now_up - open_ms));
      }, &ctx);
      char buf[24];
      formatLocal(now_ms, "%Y-%m-%d %H:%M:%S", buf, sizeof(buf));
      Serial.printf("# time synchronised: %s\n", buf);
    }
  }
}

bool connected() { return g_connected; }
const char* ip() { return g_ip; }
const char* ssid() { return g_ssid; }
bool timeSynced() { return g_synced; }

void beforeModeChange() {
  if (g_mdns) { MDNS.end(); g_mdns = false; }
  g_mdns_ap = false;
  g_connected = false;
}

void setTimeFromClient(int64_t epoch_ms) {
  if (g_synced) return;
  struct timeval tv;
  tv.tv_sec = static_cast<time_t>(epoch_ms / 1000);
  tv.tv_usec = static_cast<suseconds_t>((epoch_ms % 1000) * 1000);
  settimeofday(&tv, nullptr);
  setenv("TZ", NET_TZ, 1);   // місцевий час для назв файлів (у домашній мережі це робить configTzTime)
  tzset();
  Serial.println("# time taken from the phone (no NTP in access point mode)");
}
bool mdnsOn() { return g_mdns; }

bool formatLocal(int64_t epoch_ms, const char* fmt, char* buf, size_t len) {
  if (epoch_ms <= 0 || !buf || !len) return false;
  const time_t t = static_cast<time_t>(epoch_ms / 1000);
  struct tm tmv;
  localtime_r(&t, &tmv);
  return strftime(buf, len, fmt, &tmv) > 0;
}

}  // namespace home_net
