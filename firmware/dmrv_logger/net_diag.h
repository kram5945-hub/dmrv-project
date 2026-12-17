// net_diag.h — лічильники мережі й пам'яті для сторінки налаштувань (прохання власника 17.12.2026:
// плата «зависала» — пінг є, а веб не відповідав ні вдома, ні через точку доступу; лікувала лише перешивка).
// Видно, що закінчується: з'єднання TCP (лише 16), сокети (16), пам'ять; плюс сигнал і причина перезапуску.
// Лише читання. Опитування раз на NETDIAG_PERIOD_MS із задачі сервісів (ядро 0).
#pragma once
#include <Arduino.h>

namespace netdiag {

struct Info {
  uint8_t tcp_active = 0;    // з'єднання TCP, що займають місце (з ліміту CONFIG_LWIP_MAX_ACTIVE_TCP)
  uint8_t tcp_closing = 0;   // з них — у закритті (чекають підтвердження іншої сторони)
  uint8_t tcp_tw = 0;        // TIME_WAIT (місця не займають, звільняються самі)
  uint8_t sockets = 0;       // відкриті сокети (з CONFIG_LWIP_MAX_SOCKETS)
  uint32_t heap = 0, heap_min = 0, heap_big = 0;   // байти: вільно, мінімум з моменту старту, найбільший шматок
};

void tick(uint32_t now_ms);   // із svc: раз на NETDIAG_PERIOD_MS перераховує й оновлює максимуми
Info current();
Info peak();                  // максимуми з моменту старту (heap — мінімум)
uint8_t tcpMax();
uint8_t socketsMax();
const char* resetReason();    // причина останнього перезапуску, українською
bool nearLimit();             // з'єднань або сокетів залишилось ≤ NETDIAG_WARN_LEFT

}  // namespace netdiag
