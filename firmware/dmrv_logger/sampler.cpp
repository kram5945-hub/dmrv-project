#include "sampler.h"
#include "map16.h"
#include "lambda_offset.h"
#include "online_learn.h"
#include "settings.h"
#include "config.h"
#include "rpm_counter.h"
#include "capture_control.h"
#include "g19_output.h"
#include "settings.h"
#include "esp_timer.h"

namespace sampler {
namespace {

Ads1115* s_ads = nullptr;
TaskHandle_t s_task = nullptr;
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;

volatile uint16_t s_period_ms = LOG_STORAGE_SD ? DEFAULT_PERIOD_MS_SD : DEFAULT_PERIOD_MS;   // п. 6: 200 Гц з карткою
volatile uint8_t s_mode = 0;

Sample s_latest{};
bool s_has_latest = false;

Stats s_stats{};
volatile int16_t s_lambda_raw = 0;
volatile bool s_lambda_err = false;
volatile bool s_lambda_have = false;
volatile bool s_reset_stats = false;
volatile bool s_bypass_stale = false;   // у байпасі A1 давно не читається — вихід завмер

// Програмний байпас: працює, доки g19::bypassRequested(). Див. G19_BYPASS_* у config.h.
uint32_t s_idle_since = 0;   // п. 17.2: з якого моменту холостий хід (лише задача svc)
// Позначка запису в NVS (крок «запис рідше», 21.12.2026).
volatile uint32_t s_nvs_seq = 0;      // росте на кожному початку й кінці запису
volatile uint8_t s_nvs_depth = 0;     // скільки записів іде зараз
uint32_t s_nvs_seq_seen = 0;          // лише цикл двигуна
portMUX_TYPE s_nvs_mux = portMUX_INITIALIZER_UNLOCKED;

// Фаза двигуна з обертів (власник 21.12.2026): лише цикл двигуна (ядро 1).
uint8_t s_phase = PHASE_STOP;
uint32_t s_phase_since = 0;
uint8_t updatePhase(float rpm, uint32_t now_ms) {
  if (rpm <= 0.0f) s_phase = PHASE_STOP;
  else if (s_phase == PHASE_STOP || s_phase == PHASE_CRANK) {
    if (rpm >= PHASE_RUN_RPM) { s_phase = PHASE_TRANS; s_phase_since = now_ms; }
    else s_phase = PHASE_CRANK;
  } else if (rpm < PHASE_STALL_RPM) s_phase = PHASE_CRANK;
  else if (s_phase == PHASE_TRANS && now_ms - s_phase_since >= PHASE_TRANS_MS) s_phase = PHASE_RUN;
  return s_phase;
}

void bypassLoop() {
  g19::setBypassActive(true);
  bool cont_ok = s_ads->startContinuous(ADS_CH_REF);
  int64_t cont_retry_us = 0;
  int64_t cfg_check_us = 0;
  TickType_t wake = xTaskGetTickCount();
  int64_t start_us = esp_timer_get_time();
  int64_t last_ok_us = start_us;
  int64_t last_write_us = 0;
  int64_t last_log_us = 0;
  int16_t ref_raw = 0;
  bool have = false;
  const float k = ADS_FSR_V / 32768.0f * REF_DIVIDER_RATIO * 1000.0f;   // код A1 → мВ на вході ДМРВ

  while (g19::bypassRequested()) {
    xTaskDelayUntil(&wake, 1);
    const int64_t now = esp_timer_get_time();
    if (s_reset_stats) { s_stats = Stats{}; s_reset_stats = false; }

    // Безперервний режим не запустився (АЦП не відповів) — пробуємо знову раз на 100 мс.
    if (!cont_ok && now - cont_retry_us >= 100000) {
      cont_retry_us = now;
      cont_ok = s_ads->startContinuous(ADS_CH_REF);
      if (cont_ok) start_us = now;
    }
    // Контроль конфігурації (issue #98, п. 2): раз на BYPASS_CFG_CHECK_US, а також одразу, якщо прийшов
    // нуль чи від'ємне (після скидання регістр результату = 0; справжній ДМРВ навіть на зупиненому двигуні
    // дає > 0). Не той режим — у ЦАП не пишемо (вихід завмирає), безперервний режим перезапускаємо.
    int16_t raw = 0;
    bool ok = cont_ok && now - start_us >= 2000 && s_ads->readLast(raw);
    if (cont_ok && (now - cfg_check_us >= BYPASS_CFG_CHECK_US || (ok && raw <= 0))) {
      cfg_check_us = now;
      if (!s_ads->continuousOk(ADS_CH_REF)) {
        s_stats.bypass_cfg_lost++;
        ok = false;
        cont_ok = s_ads->startContinuous(ADS_CH_REF);
        cont_retry_us = now;
        if (cont_ok) start_us = now;   // перший результат — через ~1,2 мс, до того не пишемо
      }
    }
    if (ok && raw <= 0) ok = false;   // нуль у ЦАП не віддаємо
    if (ok) {
      ref_raw = raw;
      have = true;
      last_ok_us = now;
      s_bypass_stale = false;
      const float mv = raw > 0 ? raw * k : 0.0f;
      g19::writeDirect(static_cast<uint16_t>(mv > 65535.0f ? 65535.0f : mv + 0.5f));
      if (last_write_us && now - last_write_us > s_stats.bypass_max_gap_us)
        s_stats.bypass_max_gap_us = static_cast<uint32_t>(now - last_write_us);
      last_write_us = now;
    } else {
      if (now - start_us >= 2000) s_stats.bypass_read_errors++;
      // A1 не читається: вихід ЗАВМИРАЄ на останньому значенні (рішення власника 14.12.2026 —
      // байпас — це робота за заводською схемою, падіння на стартове значення заглушило б двигун).
      // Довше G19_BYPASS_STALE_MS — лише попередження у вебі й позначка в лозі.
      if (now - last_ok_us > static_cast<int64_t>(G19_BYPASS_STALE_MS) * 1000) {
        s_bypass_stale = true;
        have = false;
      }
    }
    s_stats.bypass_loops++;

    // Запис у лог і для вебу — з тим самим періодом, що й звичайний цикл.
    if (now - last_log_us >= static_cast<int64_t>(s_period_ms) * 1000) {
      last_log_us = now;
      Sample s{};
      s.mode = s_mode;
      s.t_us = static_cast<uint32_t>(now);
      s.map_adc = MAP_NONE;
      s.lambda_adc = LAMBDA_NONE;
      s.ref_adc = have ? ref_raw : 0;
      if (!have) s.flags |= FLAG_REF_ADC_ERR;
      const rpm::Snapshot r = rpm::read();
      s.rpm_period_us = r.avg_period_us;
      if (!r.avg_period_us) s.flags |= FLAG_RPM_NO_SIGNAL;
      s.g19_code = g19::lastCode();
      s.ecu_src = settings::ecuSrc();
      s.lambda_off_mv = lamoff::currentMv();
      s.phase = updatePhase(r.avg_period_us ? rpm::periodToRpm(r.avg_period_us, RPM_PULSES_PER_REV) : 0.0f,
                            static_cast<uint32_t>(now / 1000));
      portENTER_CRITICAL(&s_mux);
      s_latest = s;
      s_has_latest = true;
      portEXIT_CRITICAL(&s_mux);
      capture::onSample(s, static_cast<uint32_t>(esp_timer_get_time() - now));
    }
  }

  // Вихід із байпасу: стартове значення; наступний readSingle() поверне АЦП в одиночний режим.
  g19::writeDirect(g19::startMillivolts());
  g19::setBypassActive(false);
  s_bypass_stale = false;
}

void taskFn(void*) {
  TickType_t wake = xTaskGetTickCount();
  uint16_t consecutive_late = 0;
  int64_t due_us = 0;   // коли за розкладом мав початися цей цикл (0 — розклад ще не задано)
  int64_t lambda_last_us = 0;   // останнє опитування лямбди (0 — ще не було)
  // Лямбда між циклами (16.12.2026: синхронне читання третього каналу виштовхувало цикл за 5 мс —
  // 600 запізнень за 60 с на 200 Гц, без лямбди — 2): перетворення A2 запускається в кінці циклу,
  // АЦП міряє в паузі, результат забирається на початку наступного циклу — до ДАД.
  bool lam_pending = false;

  for (;;) {
    if (g19::bypassRequested()) {
      bypassLoop();
      wake = xTaskGetTickCount();
      due_us = 0;
      consecutive_late = 0;
      lambda_last_us = 0;
      lam_pending = false;   // байпас переписав конфігурацію АЦП — запущене перетворення втрачене
      continue;
    }
    const uint16_t period = s_period_ms;
    const bool on_time = xTaskDelayUntil(&wake, pdMS_TO_TICKS(period)) == pdTRUE;
    const int64_t start_us = esp_timer_get_time();
    const bool nvs_at_start = s_nvs_depth != 0;
    bool nvs_cycle = false;
    if (s_reset_stats) { s_stats = Stats{}; s_reset_stats = false; due_us = 0; }
    uint32_t late_us = 0;
    if (due_us) {
      due_us += static_cast<int64_t>(period) * 1000;
      if (start_us > due_us) late_us = static_cast<uint32_t>(start_us - due_us);
      // Пропущений цілий період (або зміна періоду) — заново прив'язуємось до розкладу.
      if (late_us >= static_cast<uint32_t>(period) * 1000) due_us = start_us;
    } else {
      due_us = start_us;
    }

    Sample s{};
    s.mode = s_mode;

    // Через локальні змінні: на поля packed-структури не можна брати посилання (невирівняний доступ).
    // Час фіксується безпосередньо перед кожним каналом: канали читаються послідовно.
    // Збій читання — одразу друга спроба (~0,6 мс лише в цьому разі); час — початок вдалої спроби.
    // Результат лямбди, запущеної наприкінці попереднього циклу (поки його не забрали, АЦП не чіпаємо).
    int16_t lam_v = 0;
    int8_t lam_res = -1;   // -1 — не було, 0 — помилка, 1 — є значення
    if (lam_pending) {
      lam_pending = false;
      lam_res = s_ads->readStarted(lam_v) ? 1 : 0;
    }
    int16_t map_raw = 0, ref_raw = 0;
    int64_t t_map = esp_timer_get_time();
    if (!s_ads->readSingle(ADS_CH_MAP, map_raw)) {
      s_stats.ads_retries++;
      t_map = esp_timer_get_time();
      if (!s_ads->readSingle(ADS_CH_MAP, map_raw)) { s.flags |= FLAG_MAP_ADC_ERR; map_raw = 0; s_stats.ads_retry_failed++; }
    }
    int64_t t_ref = esp_timer_get_time();
    if (!s_ads->readSingle(ADS_CH_REF, ref_raw)) {
      s_stats.ads_retries++;
      t_ref = esp_timer_get_time();
      if (!s_ads->readSingle(ADS_CH_REF, ref_raw)) { s.flags |= FLAG_REF_ADC_ERR; ref_raw = 0; s_stats.ads_retry_failed++; }
    }
    s.t_us = static_cast<uint32_t>(t_map);   // молодші 32 біти; повний час відновлює flash::Reader
    const int64_t dt = t_ref - t_map;
    s.ref_dt_us = static_cast<uint16_t>(dt > 65535 ? 65535 : dt);
    s.map_adc = map_raw;
    s.ref_adc = ref_raw;

    const rpm::Snapshot r = rpm::read();
    s.rpm_period_us = r.avg_period_us;
    if (!r.avg_period_us) s.flags |= FLAG_RPM_NO_SIGNAL;

    // Лямбда (A2): лише якщо в налаштуваннях «підключено», раз на LAMBDA_POLL_MS, після ДАД і ДМРВ.
    s.lambda_adc = LAMBDA_NONE;
    if (settings::lambdaOn()) {
      if (lam_res >= 0) {   // значення, виміряне в паузі після попереднього циклу
        if (lam_res == 1) {
          s.lambda_adc = (lam_v == LAMBDA_NONE) ? static_cast<int16_t>(lam_v + 1) : lam_v;
          s_lambda_raw = s.lambda_adc;
          s_lambda_err = false;
        } else {
          s.flags |= FLAG_LAMBDA_ERR;
          s_stats.lambda_errors++;
          s_lambda_err = true;
        }
        s_lambda_have = true;
      }
      // Раз на LAMBDA_POLL_MS — запустити перетворення A2 (останнє звернення до АЦП у цьому циклі).
      if (!lambda_last_us || t_map - lambda_last_us >= static_cast<int64_t>(LAMBDA_POLL_MS) * 1000) {
        lambda_last_us = t_map;
        s_stats.lambda_reads++;
        if (s_ads->startSingle(ADS_CH_LAMBDA, ADS_PGA_LAMBDA_BITS)) {
          lam_pending = true;
        } else {
          s.flags |= FLAG_LAMBDA_ERR;
          s_stats.lambda_errors++;
          s_lambda_err = true;
          s_lambda_have = true;
        }
      }
    } else {
      lambda_last_us = 0;
      lam_pending = false;
      s_lambda_have = false;
    }

    // Тривалість вимірювальної частини циклу (обидва канали + RPM), без запису у flash.
    // Затримки через запис у flash видно окремо — як FLAG_LATE_SAMPLE у наступному записі.
    const uint32_t measure_us = static_cast<uint32_t>(esp_timer_get_time() - t_map);

    {
      const float rpm_now = r.avg_period_us ? rpm::periodToRpm(r.avg_period_us, RPM_PULSES_PER_REV) : 0.0f;
      const float map_v = (s.flags & FLAG_MAP_ADC_ERR) ? -1.0f : s.map_adc * (ADS_FSR_V / 32768.0f) * MAP_DIVIDER_RATIO;
      // Поправка зсуву лямбди: шукає відсічку палива й оцінює зсув (лише пам'ять).
      const float lam_v = (s.lambda_adc != LAMBDA_NONE && !(s.flags & FLAG_LAMBDA_ERR))
                              ? s.lambda_adc * (ADS_FSR_LAMBDA_V / 32768.0f) : -10.0f;
      lamoff::onSample(rpm_now, map_v >= 0 ? MAP_KPA_EST_OFFSET + MAP_KPA_EST_SLOPE * map_v : -1.0f, lam_v,
                       static_cast<uint32_t>(t_map / 1000));
      // Карта 16×16 для сторінки /map (лише перегляд): медіана вікна й сталий режим — усередині.
      const float ref_v = s.ref_adc * (ADS_FSR_V / 32768.0f) * REF_DIVIDER_RATIO;
      map16::onSample(rpm_now, map_v, ref_v, !(s.flags & (FLAG_MAP_ADC_ERR | FLAG_REF_ADC_ERR)),
                      static_cast<uint32_t>(t_map / 1000));
      // Онлайн-навчання (крок 4): тут лише кадри 0,2 с у чергу; навчання — у задачі svc.
      if (olearn::onSample(rpm_now, map_v, ref_v, s.flags, static_cast<uint32_t>(t_map / 1000)))
        s.flags |= FLAG_ONLINE_LEARN;

      // G19 з робочої карти (власник 21.12.2026). Запасне — рідний ДМРВ, як у байпасі; не прочитався і він —
      // вихід завмирає на останньому значенні (як у байпасі: падіння на стартове заглушило б двигун).
      const bool want_map = g19::mapRequested() && g19::present();
      if (want_map != g19::mapActive()) {
        g19::setMapActive(want_map);
        if (!want_map) g19::writeDirect(g19::startMillivolts());   // вихід з режиму — як вихід з байпасу
      }
      if (g19::mapActive()) {
        uint16_t mv = 0;
        const bool from_map = !(s.flags & FLAG_MAP_ADC_ERR) && rpm_now >= MAP16_MIN_RPM &&
                              map16::workLookup(map_v, rpm_now, mv);
        if (from_map) {
          s.flags |= FLAG_G19_MAP;
          g19::writeDirect(mv);
        } else if (!(s.flags & FLAG_REF_ADC_ERR) && s.ref_adc > 0) {
          g19::writeDirect(static_cast<uint16_t>(ref_v * 1000.0f + 0.5f));
        }
        g19::countMap(from_map);
      }
    }

    // ЦАП не знайшовся при старті — шукаємо знову; знайшовся — відновлюємо збережений байпас.
    if (g19::retryProbe(static_cast<uint32_t>(start_us / 1000)) && settings::get().bypass_on) g19::setBypass(true);

    // Вихід G19: поки що безпечне або тестове значення; пише лише ця задача.
    g19::service();

    const uint32_t work_us = static_cast<uint32_t>(esp_timer_get_time() - start_us);
    s_stats.cycles++;
    if (work_us > s_stats.max_cycle_us) s_stats.max_cycle_us = work_us;
    if (late_us > s_stats.max_late_us) s_stats.max_late_us = late_us;
    if (late_us > SAMPLER_LATE_US) s_stats.late_cycles++;
    // Збіг із записом у NVS: запис ішов на початку чи в кінці циклу або почався/скінчився після попереднього.
    {
      const uint32_t seq = s_nvs_seq;
      nvs_cycle = nvs_at_start || s_nvs_depth || seq != s_nvs_seq_seen;
      if (nvs_cycle) {
        s_stats.nvs_cycles++;
        if (work_us > s_stats.nvs_max_cycle_us) s_stats.nvs_max_cycle_us = work_us;
        if (late_us > s_stats.nvs_max_late_us) s_stats.nvs_max_late_us = late_us;
        if (late_us > SAMPLER_LATE_US) s_stats.nvs_late_cycles++;
      }
      s_nvs_seq_seen = seq;
    }

    if (!on_time) {
      s.flags |= FLAG_LATE_SAMPLE;
      consecutive_late++;
    } else {
      consecutive_late = 0;
    }

    s.g19_code = g19::lastCode();          // код, записаний у ЦАП у цьому циклі (g19::service вище)
    s.ecu_src = settings::ecuSrc();
    s.lambda_off_mv = lamoff::currentMv();
    s.phase = updatePhase(r.avg_period_us ? rpm::periodToRpm(r.avg_period_us, RPM_PULSES_PER_REV) : 0.0f,
                          static_cast<uint32_t>(start_us / 1000));

    portENTER_CRITICAL(&s_mux);
    s_latest = s;
    s_has_latest = true;
    portEXIT_CRITICAL(&s_mux);

    capture::onSample(s, measure_us, nvs_cycle);   // лише кладе в чергу, не чекає на flash

    // Якщо цикли постійно запізнюються, задача не віддає процесор — даємо 1 тік
    // (на ядрі 1 є ще системна idle-задача зі сторожовим таймером).
    if (consecutive_late >= 10) {
      vTaskDelay(1);
      wake = xTaskGetTickCount();
      consecutive_late = 0;
      due_us = 0;
    }
  }
}

}  // namespace

bool begin(Ads1115* ads) {
  s_ads = ads;
  // Ядро 1: на ядрі 0 працює стек Wi-Fi з вищим пріоритетом і витісняв збір на 30–45 мс
  // (перші логи 09.12.2026, телефон підключений). Веб, Serial, домашня мережа й NAS
  // теж на ядрі 0 (задача «svc» у dmrv_logger.ino), Arduino loop() нічого не робить.
  // У flash ця задача не пише (це робить задача запису в capture_control, ядро 0),
  // тож 4 КБ стеку достатньо.
  // Увага: запис у flash (LittleFS) на час операції зупиняє виконання з flash на ОБОХ
  // ядрах — ці паузи (до ~45 мс) розподіл по ядрах не прибирає; їх прибере microSD.
  return xTaskCreatePinnedToCore(taskFn, "sampler", 4096, nullptr, SAMPLER_TASK_PRIORITY, &s_task, 1) == pdPASS;
}

bool setPeriodMs(uint16_t ms) {
  if (ms < MIN_PERIOD_MS || ms > MAX_PERIOD_MS) return false;
  s_period_ms = ms;
  return true;
}

uint16_t periodMs() { return s_period_ms; }

void setMode(uint8_t m) { s_mode = m; }
uint8_t mode() { return s_mode; }

Stats stats() { return s_stats; }   // 32-бітні поля; можлива розбіжність між полями на 1 цикл — несуттєво
void resetStats() { s_reset_stats = true; }

void nvsBusy(bool on) {
  portENTER_CRITICAL(&s_nvs_mux);
  if (on) { s_nvs_depth = s_nvs_depth + 1; s_stats.nvs_writes++; }
  else if (s_nvs_depth) s_nvs_depth = s_nvs_depth - 1;
  s_nvs_seq = s_nvs_seq + 1;
  portEXIT_CRITICAL(&s_nvs_mux);
}
bool bypassStale() { return s_bypass_stale; }

bool engineRunning() {
  Sample s;
  return latest(s) && s.rpm_period_us != 0;
}

// П. 17.2 (26.12.2026): запис у flash зупиняє цикл G19 на ~40 мс. Поки двигун працює, писати в NVS лише
// на холостому ходу (оберти ≤ NVS_IDLE_MAX_RPM довше NVS_IDLE_MS): там вихід майже сталий, і завмирання
// на 40 мс непомітне. Двигун стоїть — можна завжди.
bool nvsWriteAllowed() {
  Sample s;
  if (!latest(s) || !s.rpm_period_us) { s_idle_since = 0; return true; }
  const float rpm = rpm::periodToRpm(s.rpm_period_us, RPM_PULSES_PER_REV);
  const uint32_t now = millis();
  if (rpm > NVS_IDLE_MAX_RPM) { s_idle_since = 0; return false; }
  if (!s_idle_since) s_idle_since = now ? now : 1;
  return now - s_idle_since >= NVS_IDLE_MS;
}

bool setG19Map(bool on, const char** why) {
  if (!g19::present()) { if (why) *why = "DAC MCP4725 not found"; return false; }
  if (!on && g19::mapRequested() && engineRunning()) {
    if (why) *why = "engine running: output would drop to the start value. Stop the engine, then turn the map mode off";
    return false;
  }
  g19::setMapMode(on);
  settings::Net n = settings::get();
  if (n.g19_map_on != on) {
    n.g19_map_on = on;
    settings::set(n);
  }
  return true;
}

bool setBypass(bool on, const char** why) {
  if (!g19::present()) { if (why) *why = "DAC MCP4725 not found"; return false; }
  if (!on && g19::bypassRequested() && engineRunning()) {
    if (why) *why = "engine running: output would drop to the start value. Stop the engine, then turn bypass off";
    return false;
  }
  g19::setBypass(on);
  settings::Net n = settings::get();
  if (n.bypass_on != on) {
    n.bypass_on = on;
    settings::set(n);
  }
  return true;
}

bool lastLambda(int16_t& raw, bool& err) {
  raw = s_lambda_raw;
  err = s_lambda_err;
  return s_lambda_have;
}

bool latest(Sample& out) {
  portENTER_CRITICAL(&s_mux);
  const bool ok = s_has_latest;
  out = s_latest;
  portEXIT_CRITICAL(&s_mux);
  return ok;
}

}  // namespace sampler
