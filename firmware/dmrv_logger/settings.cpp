#include "settings.h"
#include "config.h"
#include <Preferences.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace settings {
namespace {

Net g_net{};
volatile bool g_lambda_on = false;
volatile bool g_pc_usb = false;
volatile uint8_t g_ecu_src = 0;
volatile bool g_ol_on = false;
volatile bool g_pc_wifi = false;
SemaphoreHandle_t g_mtx = nullptr;

void lock() { if (g_mtx) xSemaphoreTake(g_mtx, portMAX_DELAY); }
void unlock() { if (g_mtx) xSemaphoreGive(g_mtx); }

void readStr(Preferences& p, const char* key, char* dst, size_t n) {
  String v = p.getString(key, "");
  strlcpy(dst, v.c_str(), n);
}

}  // namespace

void begin() {
  if (!g_mtx) g_mtx = xSemaphoreCreateMutex();
  Net n{};
  n.ftp_port = 21;
  n.upload_on = true;
  n.sta_on = true;
  n.dhcp = true;
  n.mdns_on = true;
  n.ntp_on = true;
  n.g19_start_mv = G19_SAFE_MV;
  n.log_on = true;
  n.ap_on = true;
  n.ol_save_min = OL_SAVE_MIN_DEFAULT;
  Preferences p;
  if (p.begin("dmrv", true)) {   // лише читання; простір ще може не існувати
    readStr(p, "sta_ssid", n.sta_ssid, sizeof(n.sta_ssid));
    readStr(p, "sta_pass", n.sta_pass, sizeof(n.sta_pass));
    n.sta_on = p.getBool("sta_on", true);
    n.dhcp = p.getBool("dhcp", true);
    readStr(p, "ip", n.ip, sizeof(n.ip));
    readStr(p, "gw", n.gw, sizeof(n.gw));
    readStr(p, "mask", n.mask, sizeof(n.mask));
    readStr(p, "dns", n.dns, sizeof(n.dns));
    n.mdns_on = p.getBool("mdns_on", true);
    n.ntp_on = p.getBool("ntp_on", true);
    readStr(p, "ftp_host", n.ftp_host, sizeof(n.ftp_host));
    n.ftp_port = p.getUShort("ftp_port", 21);
    readStr(p, "ftp_user", n.ftp_user, sizeof(n.ftp_user));
    readStr(p, "ftp_pass", n.ftp_pass, sizeof(n.ftp_pass));
    readStr(p, "ftp_dir", n.ftp_dir, sizeof(n.ftp_dir));
    n.upload_on = p.getBool("upload_on", true);
    n.lambda_on = p.getBool("lambda_on", false);
    n.g19_start_mv = p.getUShort("g19_start", G19_SAFE_MV);
    n.bypass_on = p.getBool("bypass_on", false);
    n.g19_map_on = p.getBool("g19map", false);
    n.log_on = p.getBool("log_on", true);
    n.ap_on = p.getBool("ap_on", true);
    n.ap_fallback = p.getBool("ap_fb", false);
    n.ecu_src = p.getUChar("ecu_src", 0);
    if (n.ecu_src != 1 && n.ecu_src != 3) n.ecu_src = 0;
    n.ol_on = p.getBool("ol_on", false);
    n.ol_save_min = p.getUChar("ol_save", OL_SAVE_MIN_DEFAULT);
    if (n.ol_save_min < 1 || n.ol_save_min > 10) n.ol_save_min = OL_SAVE_MIN_DEFAULT;
    n.pc_on = p.getBool("pc_on", false);
    n.pc_ch_wifi = p.getBool("pc_ch_wifi", false);
    p.end();
  }
  if (n.g19_start_mv < G19_START_MIN_MV || n.g19_start_mv > G19_START_MAX_MV) n.g19_start_mv = G19_SAFE_MV;
  lock();
  g_net = n;
  unlock();
  g_lambda_on = n.lambda_on;
  g_pc_usb = n.pc_on && !n.pc_ch_wifi;
  g_ecu_src = n.ecu_src;
  g_ol_on = n.ol_on;
  g_pc_wifi = n.pc_on && n.pc_ch_wifi;
}

Net get() {
  lock();
  Net n = g_net;
  unlock();
  return n;
}

void set(const Net& n) {
  Preferences p;
  if (p.begin("dmrv", false)) {
    p.putString("sta_ssid", n.sta_ssid);
    p.putString("sta_pass", n.sta_pass);
    p.putBool("sta_on", n.sta_on);
    p.putBool("dhcp", n.dhcp);
    p.putString("ip", n.ip);
    p.putString("gw", n.gw);
    p.putString("mask", n.mask);
    p.putString("dns", n.dns);
    p.putBool("mdns_on", n.mdns_on);
    p.putBool("ntp_on", n.ntp_on);
    p.putString("ftp_host", n.ftp_host);
    p.putUShort("ftp_port", n.ftp_port);
    p.putString("ftp_user", n.ftp_user);
    p.putString("ftp_pass", n.ftp_pass);
    p.putString("ftp_dir", n.ftp_dir);
    p.putBool("upload_on", n.upload_on);
    p.putBool("lambda_on", n.lambda_on);
    p.putUShort("g19_start", n.g19_start_mv);
    p.putBool("bypass_on", n.bypass_on);
    p.putBool("g19map", n.g19_map_on);
    p.putBool("log_on", n.log_on);
    p.putBool("ap_on", n.ap_on);
    p.putBool("ap_fb", n.ap_fallback);
    p.putUChar("ecu_src", n.ecu_src);
    p.putBool("ol_on", n.ol_on);
    p.putUChar("ol_save", n.ol_save_min);
    p.putBool("pc_on", n.pc_on);
    p.putBool("pc_ch_wifi", n.pc_ch_wifi);
    p.end();
  }
  lock();
  g_net = n;
  unlock();
  g_lambda_on = n.lambda_on;
  g_pc_usb = n.pc_on && !n.pc_ch_wifi;
  g_ecu_src = n.ecu_src;
  g_ol_on = n.ol_on;
  g_pc_wifi = n.pc_on && n.pc_ch_wifi;
}

bool lambdaOn() { return g_lambda_on; }
uint8_t ecuSrc() { return g_ecu_src; }
bool onlineLearnOn() { return g_ol_on; }
bool pcUsbOn() { return g_pc_usb; }
bool pcWifiOn() { return g_pc_wifi; }

bool staConfigured() {
  lock();
  const bool r = g_net.sta_on && g_net.sta_ssid[0] != 0;
  unlock();
  return r;
}

bool sameNetwork(const Net& a, const Net& b) {
  return a.sta_on == b.sta_on && !strcmp(a.sta_ssid, b.sta_ssid) && !strcmp(a.sta_pass, b.sta_pass) &&
         a.dhcp == b.dhcp && !strcmp(a.ip, b.ip) && !strcmp(a.gw, b.gw) && !strcmp(a.mask, b.mask) &&
         !strcmp(a.dns, b.dns) && a.mdns_on == b.mdns_on && a.ntp_on == b.ntp_on;
}

bool ftpConfigured() {
  lock();
  const bool r = g_net.ftp_host[0] != 0 && g_net.ftp_user[0] != 0;
  unlock();
  return r;
}

}  // namespace settings
