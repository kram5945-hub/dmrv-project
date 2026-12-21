// lambda_offset.cpp — див. lambda_offset.h.
#include "lambda_offset.h"
#include "sampler.h"
#include "config.h"
#include <Preferences.h>

namespace lamoff {
namespace {
volatile int16_t s_off_mv = 0;
int16_t s_saved_mv = 0;
volatile bool s_dirty = false;
uint32_t s_last_save = 0;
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
    const float med = s_buf[s_n / 2];
    float est = LAMOFF_TARGET_V - med;
    if (est > LAMOFF_MAX_V) est = LAMOFF_MAX_V;
    if (est < -LAMOFF_MAX_V) est = -LAMOFF_MAX_V;
    const float cur = s_off_mv / 1000.0f;
    const float nv = cur + LAMOFF_ALPHA * (est - cur);
    s_off_mv = static_cast<int16_t>(lroundf(nv * 1000.0f));
    s_dirty = true;
    s_updates = s_updates + 1;
  }
  s_n = 0;
}
}  // namespace

void begin() {
  Preferences p;
  if (p.begin("dmrv", true)) {
    s_off_mv = p.getShort("lamoff", 0);
    p.end();
  }
  s_saved_mv = s_off_mv;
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
  if (!s_dirty || now_ms - s_last_save < LAMOFF_SAVE_MS) return;
  s_dirty = false;
  const int16_t v = s_off_mv;
  if (abs(v - s_saved_mv) < 2) return;   // практично без змін — flash не чіпаємо
  s_last_save = now_ms;
  sampler::NvsMark nvs_mark;   // запис у flash зупиняє кеш обох ядер — рахуємо вплив на цикл G19
  Preferences p;
  if (p.begin("dmrv", false)) {
    p.putShort("lamoff", v);
    p.end();
    s_saved_mv = v;
  }
}

int16_t currentMv() { return s_off_mv; }
uint32_t updates() { return s_updates; }

}  // namespace lamoff
