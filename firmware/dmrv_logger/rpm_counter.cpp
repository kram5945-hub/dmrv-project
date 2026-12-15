#include "rpm_counter.h"
#include "config.h"
#include "esp_timer.h"

namespace rpm {
namespace {

constexpr uint8_t RING = 16;   // зберігає до 15 інтервалів
static_assert(RPM_AVG_INTERVALS >= 1 && RPM_AVG_INTERVALS < RING, "RPM_AVG_INTERVALS має бути 1..15");

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
volatile uint32_t s_ring[RING];
volatile uint8_t  s_head = 0;      // куди буде записано наступну мітку
volatile uint8_t  s_filled = 0;    // скільки міток у кільці
volatile uint32_t s_last = 0;
volatile uint32_t s_total = 0;
volatile uint32_t s_rejected = 0;

void IRAM_ATTR onPulse() {
  const uint32_t now = static_cast<uint32_t>(esp_timer_get_time());
  portENTER_CRITICAL_ISR(&s_mux);
  if (s_filled > 0) {
    const uint32_t gap = now - s_last;
    if (gap < RPM_MIN_PULSE_GAP_US) {
      s_rejected = s_rejected + 1;
      portEXIT_CRITICAL_ISR(&s_mux);
      return;
    }
    if (gap > RPM_TIMEOUT_US) s_filled = 0;   // після зупинки не усереднювати через паузу
  }
  s_ring[s_head] = now;
  s_head = (s_head + 1) % RING;
  if (s_filled < RING) s_filled = s_filled + 1;
  s_last = now;
  s_total = s_total + 1;
  portEXIT_CRITICAL_ISR(&s_mux);
}

}  // namespace

void begin(uint8_t pin, int edge) {
  pinMode(pin, INPUT);   // підтяжки немає: рівень формує зовнішній каскад узгодження
  attachInterrupt(digitalPinToInterrupt(pin), onPulse, edge);
}

Snapshot read() {
  Snapshot s{0, 0, 0};
  const uint32_t now = static_cast<uint32_t>(esp_timer_get_time());
  portENTER_CRITICAL(&s_mux);
  const uint8_t filled = s_filled;
  const uint8_t head = s_head;
  const uint32_t last = s_last;
  s.total_pulses = s_total;
  s.rejected_pulses = s_rejected;
  uint8_t intervals = 0;
  uint32_t stamps[RING];
  if (filled >= 2) {
    intervals = (filled - 1 < RPM_AVG_INTERVALS) ? filled - 1 : RPM_AVG_INTERVALS;
    const uint8_t newest_idx = (head + RING - 1) % RING;
    for (uint8_t k = 0; k <= intervals; k++) stamps[k] = s_ring[(newest_idx + RING - intervals + k) % RING];
  }
  portEXIT_CRITICAL(&s_mux);

  if (intervals == 0) return s;
  if (now - last > RPM_TIMEOUT_US) return s;   // імпульсів давно не було

  // Пропущені й зайві імпульси (лог з авто 15.12.2026: на рівному ХХ період 1,25–1,67× і 0,65–0,9×
  // від медіани). Загальний час вікна T точний, неточна лише кількість інтервалів у ньому.
  // Тому кількість рахуємо як round(T / медіана інтервалів): пропущений імпульс (інтервал ≈2×)
  // і зайвий (два коротких) не зсувають середній період, поки більшість інтервалів справжні.
  uint32_t iv[RING];
  for (uint8_t k = 0; k < intervals; k++) iv[k] = stamps[k + 1] - stamps[k];
  for (uint8_t a = 1; a < intervals; a++) {   // сортування вставками, до 15 елементів
    const uint32_t v = iv[a];
    int8_t b = a - 1;
    while (b >= 0 && iv[b] > v) { iv[b + 1] = iv[b]; b--; }
    iv[b + 1] = v;
  }
  const uint32_t med = iv[intervals / 2];
  const uint32_t span = stamps[intervals] - stamps[0];
  uint32_t n = med ? (span + med / 2) / med : intervals;
  if (n < 1) n = 1;
  s.avg_period_us = span / n;
  return s;
}

float periodToHz(uint32_t period_us) {
  return period_us ? 1e6f / static_cast<float>(period_us) : 0.0f;
}

float periodToRpm(uint32_t period_us, float pulses_per_rev) {
  if (!period_us || pulses_per_rev <= 0.0f) return 0.0f;
  return 60e6f / (static_cast<float>(period_us) * pulses_per_rev);
}

}  // namespace rpm
