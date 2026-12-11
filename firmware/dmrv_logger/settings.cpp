#include "settings.h"
#include <Preferences.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace settings {
namespace {

Net g_net{};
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
  Preferences p;
  if (p.begin("dmrv", true)) {   // лише читання; простір ще може не існувати
    readStr(p, "sta_ssid", n.sta_ssid, sizeof(n.sta_ssid));
    readStr(p, "sta_pass", n.sta_pass, sizeof(n.sta_pass));
    readStr(p, "ftp_host", n.ftp_host, sizeof(n.ftp_host));
    n.ftp_port = p.getUShort("ftp_port", 21);
    readStr(p, "ftp_user", n.ftp_user, sizeof(n.ftp_user));
    readStr(p, "ftp_pass", n.ftp_pass, sizeof(n.ftp_pass));
    readStr(p, "ftp_dir", n.ftp_dir, sizeof(n.ftp_dir));
    n.upload_on = p.getBool("upload_on", true);
    p.end();
  }
  lock();
  g_net = n;
  unlock();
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
    p.putString("ftp_host", n.ftp_host);
    p.putUShort("ftp_port", n.ftp_port);
    p.putString("ftp_user", n.ftp_user);
    p.putString("ftp_pass", n.ftp_pass);
    p.putString("ftp_dir", n.ftp_dir);
    p.putBool("upload_on", n.upload_on);
    p.end();
  }
  lock();
  g_net = n;
  unlock();
}

bool staConfigured() {
  lock();
  const bool r = g_net.sta_ssid[0] != 0;
  unlock();
  return r;
}

bool ftpConfigured() {
  lock();
  const bool r = g_net.ftp_host[0] != 0 && g_net.ftp_user[0] != 0;
  unlock();
  return r;
}

}  // namespace settings
