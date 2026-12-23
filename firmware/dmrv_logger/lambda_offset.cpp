// lambda_offset.cpp — див. lambda_offset.h.
#include "lambda_offset.h"
#include "sampler.h"
#include "config.h"
#include <Preferences.h>

namespace lamoff {
namespace {
// П. 16.4 (23.12.2026): поправка стала в межах поїздки. Діє значення з NVS на момент старту (s_applied);
// оцінки з відсічок поїздки (до TRIP_N) накопичуються, і лише на зупиненому двигуні їхня медіана
// входить у збережене значення ковзним середнім — для НАСТУПНОГО запуску.
volatile int16_t s_applied = 0;
int16_t s_saved_mv = 0;
constexpr uint8_t TRIP_N = 16;
volatile int16_t s_trip[TRIP_N];
volatile uint8_t s_trip_n = 0, s_trip_head = 0;
volatile uint32_t s_updates = 0;
// ядро 1
uint32_t s_cut_since = 0;
bool s_in_cut = false;
float s_buf[LAMOFF_BUF];
uint8_t s_n = 0;

void finishCut() {
  if (s_n >= LAMOFF_MIN_SAMPLES) {
    for (uint8_t a = 1; a < s_n; a++) {   // вставками, до LAMOFF_BUF елементів
      const float v = s_buf[a];
      int8_t b = a - 1;
      while (b >= 0 && s_buf[b] > v) { s_buf[b + 1] = s_buf[b]; b--; }
      s_buf[b + 1] = v;
    }
    float est = LAMOFF_TARGET_V - s_buf[s_n / 2];
    if (est > LAMOFF_MAX_V) est = LAMOFF_MAX_V;
    if (est < -LAMOFF_MAX_V) est = -LAMOFF_MAX_V;
    s_trip[s_trip_head] = static_cast<int16_t>(lroundf(est * 1000.0f));
    s_trip_head = (s_trip_head + 1) % TRIP_N;
    if (s_trip_n < TRIP_N) s_trip_n = s_trip_n + 1;
    s_updates = s_updates + 1;
  }
  s_n = 0;
}
}  // namespace

void begin() {
  Preferences p;
  if (p.begin("dmrv", true)) {
    s_applied = p.getShort("lamoff", 0);
    p.end();
  }
  s_saved_mv = s_applied;
}

void onSample(float rpm, float kpa, float lam_v, uint32_t now_ms) {
  const bool cut = rpm > LAMOFF_CUT_RPM && kpa >= 0 && kpa < LAMOFF_CUT_KPA;
  if (!cut) {
    if (s_in_cut) finishCut();
    s_in_cut = false;
    s_cut_since = 0;
    return;
  }
  if (!s_cut_since) s_cut_since = now_ms ? now_ms : 1;
  if (now_ms - s_cut_since < LAMOFF_CUT_MS) return;   // відсічка ще не встоялась
  s_in_cut = true;
  if (lam_v < -9.0f) return;
  if (s_n < LAMOFF_BUF) s_buf[s_n++] = lam_v;
  else finishCut();   // буфер повний — оцінка, і далі накопичуємо заново
}

void service(uint32_t now_ms) {
  (void)now_ms;
  const uint8_t n = s_trip_n;
  if (!n || sampler::engineRunning()) return;   // лише на зупиненому двигуні
  int16_t v[TRIP_N];
  for (uint8_t k = 0; k < n; k++) v[k] = s_trip[k];
  s_trip_n = 0;
  s_trip_head = 0;
  for (uint8_t a = 1; a < n; a++) {
    const int16_t x = v[a];
    int8_t b = a - 1;
    while (b >= 0 && v[b] > x) { v[b + 1] = v[b]; b--; }
    v[b + 1] = x;
  }
  const int16_t med = v[n / 2];
  const int16_t nv = static_cast<int16_t>(lroundf(s_saved_mv + LAMOFF_ALPHA * (med - s_saved_mv)));
  if (abs(nv - s_saved_mv) < 2) return;   // практично без змін — flash не чіпаємо
  sampler::NvsMark nvs_mark;   // запис у flash зупиняє кеш обох ядер — рахуємо вплив на цикл G19
  Preferences p;
  if (p.begin("dmrv", false)) {
    p.putShort("lamoff", nv);
    p.end();
    s_saved_mv = nv;
  }
}

int16_t currentMv() { return s_applied; }
uint32_t updates() { return s_updates; }

}  // namespace lamoff
