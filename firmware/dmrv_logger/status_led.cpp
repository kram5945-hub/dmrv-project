#include "status_led.h"
#include "config.h"

namespace status_led {

namespace {
int8_t s_level = -1;  // останній записаний рівень; -1 — ще не записано

void set(bool on) {
  const int8_t lvl = on ? 1 : 0;
  if (lvl == s_level) return;
  s_level = lvl;
  digitalWrite(PIN_STATUS_LED, (on == STATUS_LED_ACTIVE_HIGH) ? HIGH : LOW);
}
}  // namespace

void begin() {
  if (!STATUS_LED_ENABLED) return;
  pinMode(PIN_STATUS_LED, OUTPUT);
  set(false);
}

void update(bool wifi_on, bool error) {
  if (!STATUS_LED_ENABLED) return;
  if (error) set((millis() / STATUS_LED_BLINK_MS) % 2 == 0);
  else set(wifi_on);
}

}  // namespace status_led
