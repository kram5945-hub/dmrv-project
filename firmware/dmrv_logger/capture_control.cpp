#include "capture_control.h"
#include "config.h"
#include "flash_store.h"
#include "rpm_counter.h"
#include "home_net.h"
#include "pc_link.h"

// Дві задачі:
//  - задача збору (sampler, ядро 1) викликає onSample(): лише кладе запис у чергу,
//    ніколи не чекає на flash — період вимірювання не залежить від запису;
//  - задача запису (writer, ядро 0, нижчий пріоритет) забирає записи з черги,
//    складає пакети, пише у flash, робить ротацію файлів.
// Стан файлу змінюють writer і loop() (start/stop з Serial або веб) — під м'ютексом.

namespace capture {
namespace {

struct Item {
  Sample s;
  uint32_t measure_us;
};

SemaphoreHandle_t g_lock = nullptr;
QueueHandle_t g_queue = nullptr;
TaskHandle_t g_writer = nullptr;

bool g_allowed = false;
bool g_user_paused = false;   // логування зупинене командою stop / кнопкою «Пауза»
volatile bool g_active = false;
volatile uint16_t g_file_index = 0;
uint32_t g_file_open_ms = 0;
bool g_file_had_rpm = false;   // у поточному файлі вже були оберти (тоді ротація 5 хв, інакше година)
volatile uint32_t g_file_records = 0;
uint32_t g_overruns = 0;
uint32_t g_ads_errors = 0;
volatile uint32_t g_max_cycle_us = 0;
volatile uint32_t g_stalls = 0, g_stalls_nvs = 0, g_stall_max_us = 0, g_stall_max_row = 0;   // п. 16.2
uint32_t g_last_flush_ms = 0;

// Лог запуску (п. 10): перший файл після старту плати.
volatile bool g_startup = false;        // поточний файл — лог запуску (без проріджування)
uint32_t g_startup_open_ms = 0;
uint32_t g_startup_run_ms = 0;          // з якого моменту двигун працює безперервно (0 — не працює)

// Лише для задачі збору.
bool g_drop_pending = false;
uint32_t g_last_idle_ms = 0;
volatile uint32_t g_dropped_total = 0;

struct Lock {
  Lock() { xSemaphoreTake(g_lock, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(g_lock); }
};

uint32_t g_rej_base = 0;   // лічильник відкинутих імпульсів на момент відкриття файлу (п. 14)

volatile uint32_t g_queue_max = 0;   // найбільше записів у черзі з моменту старту (ядро 1 пише)
// Файли цього запуску, відкриті без реального часу (до 64 останніх): номер і millis() відкриття.
struct Untimed { uint16_t idx; uint32_t open_ms; };
constexpr uint16_t UNTIMED_MAX = 64;
Untimed g_untimed[UNTIMED_MAX];
uint16_t g_untimed_n = 0;

void openNewFileLocked() {
  batch::clear();
  g_file_records = 0;
  g_overruns = 0;
  g_ads_errors = 0;
  g_max_cycle_us = 0;
  g_stalls = 0;
  g_stalls_nvs = 0;
  g_stall_max_us = 0;
  g_stall_max_row = 0;
  g_rej_base = rpm::read().rejected_pulses;
  g_file_index = flash::openNewCapture(currentFixedMeta());
  g_file_open_ms = millis();
  if (g_file_index && !home_net::timeSynced()) {   // файл без часу — запам'ятати, щоб дописати час пізніше
    g_untimed[g_untimed_n % UNTIMED_MAX] = {g_file_index, g_file_open_ms};
    g_untimed_n++;
  }
  g_last_flush_ms = g_file_open_ms;
  g_file_had_rpm = false;
  g_active = g_file_index != 0;
}

void flushBatchLocked() {
  if (batch::count()) {
    // Якщо запис не вдався навіть після чистки місця — пакет втрачається,
    // але збір триває: зависати через лог під час руху не можна.
    flash::appendRecords(batch::data(), batch::count());
    batch::clear();
  }
  flash::flushOpen();
  g_last_flush_ms = millis();
}

void appendLocked(const Item& it) {
  const Sample& s = it.s;
  if (s.flags & FLAG_LATE_SAMPLE) g_overruns++;
  if (s.flags & (FLAG_MAP_ADC_ERR | FLAG_REF_ADC_ERR)) g_ads_errors++;
  if (it.measure_us > g_max_cycle_us) g_max_cycle_us = it.measure_us;

  if (!batch::push(s)) {
    flushBatchLocked();
    batch::push(s);
  }
  g_file_records = g_file_records + 1;
  if (batch::count() >= batch::CAPACITY) flushBatchLocked();
}

void closeFileLocked() {
  flushBatchLocked();
  CaptureStats st;
  st.count = g_file_records;
  st.overruns = g_overruns;
  st.ads_errors = g_ads_errors;
  st.max_cycle_us = g_max_cycle_us;
  st.stalls = g_stalls;
  st.stalls_nvs = g_stalls_nvs;
  st.stall_max_us = g_stall_max_us;
  st.stall_max_row = g_stall_max_row;
  st.stalls_known = true;
  st.stats_known = true;
  st.rejected_pulses = rpm::read().rejected_pulses - g_rej_base;
  st.rejected_known = true;
  flash::closeCurrent(st);
  g_file_index = 0;
  g_active = false;
}

// Забрати з черги все, що вже є, у поточний файл (без очікування).
void drainLocked() {
  Item it;
  while (xQueueReceive(g_queue, &it, 0) == pdTRUE) {
    if (g_active) appendLocked(it);
  }
}

void writerTask(void*) {
  Item it;
  for (;;) {
    // Чекаємо запис не довше 100 мс, щоб скидання за часом і ротація працювали
    // і тоді, коли записів мало (двигун не працює — 1 запис на секунду).
    const bool got = xQueueReceive(g_queue, &it, pdMS_TO_TICKS(100)) == pdTRUE;
    Lock l;
    if (got && g_active) {
      const bool rpm_now = !(it.s.flags & FLAG_RPM_NO_SIGNAL);
      // Довгий файл без двигуна, і двигун запустився: закрити його, щоб поїздка почалась з нового файлу.
      if (rpm_now && !g_file_had_rpm && !g_startup && millis() - g_file_open_ms >= CAPTURE_FILE_DURATION_MS) {
        closeFileLocked();
        openNewFileLocked();
      }
      if (rpm_now) g_file_had_rpm = true;
      if (g_active) appendLocked(it);
    }
    if (got) drainLocked();
    const uint32_t now = millis();
    // Лог запуску: стежимо, чи двигун працює (за останнім записом), і закриваємо файл, коли
    // двигун пропрацював STARTUP_LOG_RUN_MS поспіль або не запустився за STARTUP_LOG_WAIT_MS.
    if (g_startup && g_active) {
      const bool running = got && !(it.s.flags & FLAG_RPM_NO_SIGNAL);
      if (got) {
        if (running && !g_startup_run_ms) g_startup_run_ms = now ? now : 1;
        if (!running) g_startup_run_ms = 0;
      }
      const bool done = (g_startup_run_ms && now - g_startup_run_ms >= STARTUP_LOG_RUN_MS) ||
                        (!g_startup_run_ms && now - g_startup_open_ms >= STARTUP_LOG_WAIT_MS);
      if (done) {
        g_startup = false;
        closeFileLocked();
        openNewFileLocked();   // далі — звичайні файли
        continue;              // now — з часу до відкриття: інакше «5 хв минуло» і одразу ще один (порожній) файл
      }
    }
    // Картка microSD зникла посеред файлу — запис зупинено (файл закрито в flash_store).
    if (g_active && !flash::mounted()) {
      batch::clear();
      g_file_index = 0;
      g_active = false;
      g_startup = false;
    }
    // Картки немає — раз на SD_RETRY_MS шукаємо знову (і на паузі, щоб веб показував картку);
    // з'явилась — новий файл, якщо запис не на паузі.
    const bool remounted = !flash::mounted() && flash::retryMount(now);
    if (remounted && !g_active && g_allowed && !g_user_paused) {
      openNewFileLocked();
      continue;   // те саме: не перевіряти ротацію зі старим now
    }
    if (!g_active) continue;

    if (now - g_last_flush_ms >= FORCE_FLUSH_INTERVAL_MS) flushBatchLocked();
    if (now - g_file_open_ms >= (g_file_had_rpm ? CAPTURE_FILE_DURATION_MS : CAPTURE_IDLE_FILE_MS)) {
      closeFileLocked();
      openNewFileLocked();   // ротація: новий відрізок логу
    }
  }
}

}  // namespace

bool begin(bool ads_ok, bool open_file) {
  if (!g_lock) g_lock = xSemaphoreCreateMutex();
  g_allowed = ads_ok;
  if (!g_allowed) return false;
  if (!g_queue) g_queue = xQueueCreate(CAPTURE_QUEUE_LEN, sizeof(Item));
  if (!g_queue) {
    g_allowed = false;   // без черги писати нікуди
    return false;
  }
  if (!g_writer) xTaskCreatePinnedToCore(writerTask, "writer", 8192, nullptr, 3, &g_writer, 0);  // ядро 0: ядро 1 — збір
  Lock l;
  if (!open_file) {
    g_user_paused = true;
    return false;
  }
  openNewFileLocked();
  if (STARTUP_LOG_ENABLED && g_active) {   // перший файл після подачі живлення — лог запуску
    flash::setStartupMark(g_file_index);
    g_startup = true;
    g_startup_open_ms = millis();
    g_startup_run_ms = 0;
  }
  return g_active;
}

void onSample(const Sample& sample, uint32_t measure_us, bool nvs) {
  pc::tap(sample);   // швидкий потік на ПК кабелем (якщо ввімкнено) — незалежно від логування
  if (!g_active || !g_queue) return;
  // П. 16.2: затримки рахуються для КОЖНОГО циклу, і коли рядок не пишеться (двигун стоїть).
  if (measure_us > CAPTURE_STALL_US) {
    g_stalls = g_stalls + 1;
    if (nvs) g_stalls_nvs = g_stalls_nvs + 1;
    if (measure_us > g_stall_max_us) { g_stall_max_us = measure_us; g_stall_max_row = g_file_records; }
  }

  // Двигун не працює (немає імпульсів RPM) — пишемо рідше. У лозі запуску — кожен запис.
  const uint32_t now = millis();
  if ((sample.flags & FLAG_RPM_NO_SIGNAL) && !g_startup) {
    if (now - g_last_idle_ms < IDLE_LOG_INTERVAL_MS) return;
    g_last_idle_ms = now;
  } else {
    g_last_idle_ms = now - IDLE_LOG_INTERVAL_MS;   // перший запис після зупинки двигуна — одразу
  }

  Item it{sample, measure_us};
  if (g_drop_pending) it.s.flags |= FLAG_DROPPED_BEFORE;
  if (xQueueSend(g_queue, &it, 0) == pdTRUE) {
    g_drop_pending = false;
    const uint32_t n = uxQueueMessagesWaiting(g_queue);   // найбільше заповнення черги (22.12.2026)
    if (n > g_queue_max) g_queue_max = n;
  } else {
    g_drop_pending = true;
    g_dropped_total = g_dropped_total + 1;
  }
}

bool allowed() { return g_allowed; }
bool active() { return g_active; }

bool start(Print* out) {
  if (!g_lock) return false;
  if (!g_allowed) {
    if (out) out->println("# logging blocked: ADS1115 did not initialise at boot");
    return false;
  }
  Lock l;
  if (g_active) {
    if (out) out->println("# logging already running");
    return false;
  }
  xQueueReset(g_queue);   // прибрати записи, що могли потрапити в чергу під час паузи
  g_user_paused = false;
  openNewFileLocked();
  if (out) {
    if (g_active) out->printf("# logging resumed, file %u\n", g_file_index);
    else out->println("# failed to open a file (storage?)");
  }
  return g_active;
}

void stop(Print* out) {
  if (!g_lock) return;
  Lock l;
  g_user_paused = true;
  g_startup = false;   // пауза завершує лог запуску
  if (!g_active) {
    if (out) out->println("# logging already paused");
    return;
  }
  drainLocked();   // дописати все, що вже в черзі, у поточний файл
  const uint16_t idx = g_file_index;
  const uint32_t n = g_file_records;
  closeFileLocked();
  if (out) out->printf("# paused: file %u closed, %lu rows\n", idx, static_cast<unsigned long>(n));
}

uint16_t currentFileIndex() { return g_file_index; }
uint32_t currentFileRecords() { return g_file_records; }
uint32_t currentFileElapsedMs() { return g_active ? millis() - g_file_open_ms : 0; }
uint32_t currentFileMaxCycleUs() { return g_max_cycle_us; }
uint32_t queueMax() { return g_queue_max; }

void forEachUntimed(void (*fn)(uint16_t, uint32_t, void*), void* ctx) {
  Untimed copy[UNTIMED_MAX];
  uint16_t n;
  {
    Lock l;
    n = g_untimed_n < UNTIMED_MAX ? g_untimed_n : UNTIMED_MAX;
    for (uint16_t k = 0; k < n; k++) copy[k] = g_untimed[k];
    g_untimed_n = 0;
  }
  for (uint16_t k = 0; k < n; k++) fn(copy[k].idx, copy[k].open_ms, ctx);
}

uint32_t droppedTotal() { return g_dropped_total; }
uint32_t currentFileOverruns() { return g_overruns; }
uint32_t currentFileAdsErrors() { return g_ads_errors; }
bool userPaused() { return g_user_paused; }

}  // namespace capture
