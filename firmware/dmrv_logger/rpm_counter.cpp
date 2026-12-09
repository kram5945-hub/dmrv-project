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
  uint32_t oldest = 0;
  uint8_t intervals = 0;
  if (filled >= 2) {
    intervals = (filled - 1 < RPM_AVG_INTERVALS) ? filled - 1 : RPM_AVG_INTERVALS;
    const uint8_t newest_idx = (head + RING - 1) % RING;
    oldest = s_ring[(newest_idx + RING - intervals) % RING];
  }
  portEXIT_CRITICAL(&s_mux);

  if (intervals == 0) return s;
  if (now - last > RPM_TIMEOUT_US) return s;   // імпульсів давно не було
  s.avg_period_us = (last - oldest) / intervals;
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
