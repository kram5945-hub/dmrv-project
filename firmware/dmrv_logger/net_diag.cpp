// net_diag.cpp — див. net_diag.h.
#include "net_diag.h"
#include "config.h"
#include <fcntl.h>
#include <esp_system.h>
#include "lwip/sockets.h"
#include "lwip/tcpip.h"
#include "lwip/priv/tcp_priv.h"

namespace netdiag {
namespace {
Info s_cur, s_peak;
bool s_have = false;
uint32_t s_last_ms = 0;
bool s_warned = false;

void measure(Info& x) {
  // З'єднання TCP: обхід списків lwIP під блокуванням ядра TCP/IP (CONFIG_LWIP_TCPIP_CORE_LOCKING=y).
  uint8_t act = 0, clo = 0, tw = 0;
  LOCK_TCPIP_CORE();
  for (const tcp_pcb* p = tcp_active_pcbs; p; p = p->next) {
    act++;
    if (p->state > ESTABLISHED) clo++;
  }
  for (const tcp_pcb* p = tcp_tw_pcbs; p; p = p->next) tw++;
  UNLOCK_TCPIP_CORE();
  x.tcp_active = act;
  x.tcp_closing = clo;
  x.tcp_tw = tw;
  // Сокети: номер зайнятий, якщо fcntl на ньому не повертає помилку.
  uint8_t so = 0;
  for (int fd = LWIP_SOCKET_OFFSET; fd < LWIP_SOCKET_OFFSET + CONFIG_LWIP_MAX_SOCKETS; fd++)
    if (lwip_fcntl(fd, F_GETFL, 0) >= 0) so++;
  x.sockets = so;
  x.heap = ESP.getFreeHeap();
  x.heap_min = ESP.getMinFreeHeap();
  x.heap_big = ESP.getMaxAllocHeap();
}
}  // namespace

uint8_t tcpMax() { return CONFIG_LWIP_MAX_ACTIVE_TCP; }
uint8_t socketsMax() { return CONFIG_LWIP_MAX_SOCKETS; }

void tick(uint32_t now_ms) {
  if (s_have && now_ms - s_last_ms < NETDIAG_PERIOD_MS) return;
  s_last_ms = now_ms;
  Info x;
  measure(x);
  s_cur = x;
  if (!s_have) { s_peak = x; s_have = true; }
  if (x.tcp_active > s_peak.tcp_active) s_peak.tcp_active = x.tcp_active;
  if (x.tcp_closing > s_peak.tcp_closing) s_peak.tcp_closing = x.tcp_closing;
  if (x.tcp_tw > s_peak.tcp_tw) s_peak.tcp_tw = x.tcp_tw;
  if (x.sockets > s_peak.sockets) s_peak.sockets = x.sockets;
  s_peak.heap_min = x.heap_min;
  if (x.heap_big < s_peak.heap_big) s_peak.heap_big = x.heap_big;
  // У Serial — один рядок, коли ліміт майже вичерпано (і знову, лише після повернення до норми).
  const bool near = nearLimit();
  if (near && !s_warned)
    Serial.printf("# net: nearly out of connections - tcp %u/%u (closing %u), sockets %u/%u, heap %lu\n",
                  x.tcp_active, tcpMax(), x.tcp_closing, x.sockets, socketsMax(),
                  static_cast<unsigned long>(x.heap));
  s_warned = near;
}

Info current() { return s_cur; }
Info peak() { return s_peak; }

bool nearLimit() {
  return s_have && (s_cur.tcp_active + NETDIAG_WARN_LEFT >= tcpMax() ||
                    s_cur.sockets + NETDIAG_WARN_LEFT >= socketsMax());
}

const char* resetReason() {
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:  return "увімкнення живлення";
    case ESP_RST_EXT:      return "кнопка EN / зовнішній сигнал";
    case ESP_RST_SW:       return "програмний (оновлення, команда)";
    case ESP_RST_PANIC:    return "збій прошивки (panic)";
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:      return "сторожовий таймер";
    case ESP_RST_BROWNOUT: return "просідання живлення (brownout)";
    case ESP_RST_DEEPSLEEP: return "вихід зі сну";
    default:               return "невідома";
  }
}

}  // namespace netdiag
