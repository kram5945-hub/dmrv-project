#include "sampler.h"
#include "config.h"
#include "rpm_counter.h"
#include "capture_control.h"
#include "esp_timer.h"

namespace sampler {
namespace {

Ads1115* s_ads = nullptr;
TaskHandle_t s_task = nullptr;
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

volatile uint16_t s_period_ms = DEFAULT_PERIOD_MS;
volatile uint8_t s_mode = 0;

Sample s_latest{};
bool s_has_latest = false;

void taskFn(void*) {
  TickType_t wake = xTaskGetTickCount();
  uint16_t consecutive_late = 0;
  // Лямбда: останнє прочитане значення і чи вдалося останнє опитування.
  int16_t lambda_raw = 0;
  bool lambda_ok = false;
  bool lambda_polled = false;
  int64_t lambda_last_us = 0;

  for (;;) {
    const uint16_t period = s_period_ms;
    const bool on_time = xTaskDelayUntil(&wake, pdMS_TO_TICKS(period)) == pdTRUE;

    Sample s{};
    s.mode = s_mode;

    // Через локальні змінні: на поля packed-структури не можна брати посилання (невирівняний доступ).
    // Час фіксується безпосередньо перед кожним каналом: канали читаються послідовно.
    int16_t map_raw = 0, ref_raw = 0;
    const int64_t t_map = esp_timer_get_time();
    if (!s_ads->readSingle(ADS_CH_MAP, map_raw)) { s.flags |= FLAG_MAP_ADC_ERR; map_raw = 0; }
    const int64_t t_ref = esp_timer_get_time();
    if (!s_ads->readSingle(ADS_CH_REF, ref_raw)) { s.flags |= FLAG_REF_ADC_ERR; ref_raw = 0; }
    s.t_us = static_cast<uint32_t>(t_map);   // відносно старту плати; на запалюванні цього досить
    const int64_t dt = t_ref - t_map;
    s.ref_dt_us = static_cast<uint16_t>(dt > 65535 ? 65535 : dt);
    s.map_adc = map_raw;
    s.ref_adc = ref_raw;

    const rpm::Snapshot r = rpm::read();
    s.rpm_period_us = r.avg_period_us;
    if (!r.avg_period_us) s.flags |= FLAG_RPM_NO_SIGNAL;

    // Лямбда (A2) — раз на LAMBDA_POLL_MS, після MAP і ДМРВ: їхні часові мітки не зсуваються.
    // Власний PGA ±2,048 В лише для цього перетворення.
    if (LAMBDA_ENABLED) {
      if (!lambda_polled || t_map - lambda_last_us >= static_cast<int64_t>(LAMBDA_POLL_MS) * 1000) {
        lambda_polled = true;
        lambda_last_us = t_map;
        int16_t v = 0;
        lambda_ok = s_ads->readSingle(ADS_CH_LAMBDA, v, ADS_PGA_LAMBDA_BITS);
        if (lambda_ok) lambda_raw = v;
      }
      if (lambda_ok) s.lambda_adc = lambda_raw;
      else s.flags |= FLAG_LAMBDA_ERR;   // значення немає, доки наступне опитування не вдасться
    }

    // Тривалість вимірювальної частини циклу (MAP, ДМРВ, RPM і, раз на LAMBDA_POLL_MS, лямбда),
    // без запису у flash.
    // Затримки через запис у flash видно окремо — як FLAG_LATE_SAMPLE у наступному записі.
    const uint32_t measure_us = static_cast<uint32_t>(esp_timer_get_time() - t_map);

    if (!on_time) {
      s.flags |= FLAG_LATE_SAMPLE;
      consecutive_late++;
    } else {
      consecutive_late = 0;
    }

    portENTER_CRITICAL(&s_mux);
    s_latest = s;
    s_has_latest = true;
    portEXIT_CRITICAL(&s_mux);

    capture::onSample(s, measure_us);   // лише кладе в чергу, не чекає на flash

    // Якщо цикли постійно запізнюються, задача не віддає процесор — даємо 1 тік,
    // щоб не голодували loop() і веб-сервер на цьому ядрі.
    if (consecutive_late >= 10) {
      vTaskDelay(1);
      wake = xTaskGetTickCount();
      consecutive_late = 0;
    }
  }
}

}  // namespace

bool begin(Ads1115* ads) {
  s_ads = ads;
  // Ядро 1: на ядрі 0 працює стек Wi-Fi з вищим пріоритетом і витісняв збір на 30–45 мс
  // (перші логи 09.12.2026, телефон підключений). Пріоритет вищий за loop() (1).
  // У flash ця задача не пише (це робить задача запису в capture_control, ядро 0),
  // тож 4 КБ стеку достатньо.
  return xTaskCreatePinnedToCore(taskFn, "sampler", 4096, nullptr, 5, &s_task, 1) == pdPASS;
}

bool setPeriodMs(uint16_t ms) {
  if (ms < MIN_PERIOD_MS || ms > MAX_PERIOD_MS) return false;
  s_period_ms = ms;
  return true;
}

uint16_t periodMs() { return s_period_ms; }

void setMode(uint8_t m) { s_mode = m; }
uint8_t mode() { return s_mode; }

bool latest(Sample& out) {
  portENTER_CRITICAL(&s_mux);
  const bool ok = s_has_latest;
  out = s_latest;
  portEXIT_CRITICAL(&s_mux);
  return ok;
}

}  // namespace sampler
