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

void update(bool wifi_on, bool error, bool bypass) {
  if (!STATUS_LED_ENABLED) return;
  if (!error && bypass) {
    // Байпас: рівномірне повільне блимання — не плутається ні з постійним світлом, ні з серією помилки.
    const bool flash = (millis() / STATUS_LED_BYPASS_MS) % 2 == 0;
    set(flash ? !wifi_on : wifi_on);
    return;
  }
  if (!error) { set(wifi_on); return; }
  // Помилка: серія з 3 коротких спалахів, потім пауза. Спалах — зміна стану відносно
  // основного (Wi-Fi): при Wi-Fi світлодіод горить і тричі гасне, без Wi-Fi — не горить
  // і тричі спалахує. У паузі видно стан Wi-Fi.
  const uint32_t burst = 3 * 2 * STATUS_LED_BLINK_MS;
  const uint32_t phase = millis() % (burst + STATUS_LED_PAUSE_MS);
  const bool flash = phase < burst && (phase / STATUS_LED_BLINK_MS) % 2 == 0;
  set(flash ? !wifi_on : wifi_on);
}

}  // namespace status_led
