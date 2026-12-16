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
  WiFi.setAutoReconnect(true);
  WiFi.begin(n.sta_ssid, n.sta_pass);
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
  WiFi.disconnect(false, true);
  const bool sta = settings::staConfigured();
  // Точку доступу, вимкнену кнопкою BOOT, не вмикаємо назад (без домашньої мережі — лише точка доступу).
  const bool ap = (m & WIFI_AP) || !sta;
  WiFi.mode(sta ? (ap ? WIFI_AP_STA : WIFI_STA) : WIFI_AP);
  if (sta) radioOn();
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
    if (n.mdns_on && !g_mdns && MDNS.begin(NET_HOSTNAME)) {
      MDNS.addService("http", "tcp", WEB_PORT);
      g_mdns = true;
    }
    if (n.ntp_on && !g_ntp_started) {
      configTzTime(NET_TZ, NET_NTP1, NET_NTP2);
      g_ntp_started = true;
    }
    Serial.printf("# домашня мережа %s: %s%s%s%s\n", g_ssid, g_ip, g_mdns ? ", http://" : "",
                  g_mdns ? NET_HOSTNAME : "", g_mdns ? ".local/" : "");
  } else if (!c && g_connected) {
    g_ip[0] = 0;
    if (g_mdns) { MDNS.end(); g_mdns = false; }
    Serial.println("# домашня мережа: відключено");
  }
  g_connected = c;

  // Перша синхронізація часу: дописати час початку для файлу, що пишеться зараз
  // (наступні файли отримають час уже при відкритті — flash::openNewCapture).
  if (!g_synced) {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    if (tv.tv_sec >= 1700000000) {
      g_synced = true;
      const int64_t now_ms = static_cast<int64_t>(tv.tv_sec) * 1000 + tv.tv_usec / 1000;
      const uint16_t idx = capture::currentFileIndex();
      if (idx) flash::setStartEpochMs(idx, now_ms - capture::currentFileElapsedMs());
      char buf[24];
      formatLocal(now_ms, "%Y-%m-%d %H:%M:%S", buf, sizeof(buf));
      Serial.printf("# час синхронізовано: %s\n", buf);
    }
  }
}

bool connected() { return g_connected; }
const char* ip() { return g_ip; }
const char* ssid() { return g_ssid; }
bool timeSynced() { return g_synced; }
bool mdnsOn() { return g_mdns; }

bool formatLocal(int64_t epoch_ms, const char* fmt, char* buf, size_t len) {
  if (epoch_ms <= 0 || !buf || !len) return false;
  const time_t t = static_cast<time_t>(epoch_ms / 1000);
  struct tm tmv;
  localtime_r(&t, &tmv);
  return strftime(buf, len, fmt, &tmv) > 0;
}

}  // namespace home_net
