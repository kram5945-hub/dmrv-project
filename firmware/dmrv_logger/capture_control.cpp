#include "capture_control.h"
#include "config.h"
#include "flash_store.h"

// Увесь стан нижче змінюється з двох місць: задачі збору (ядро 0, onSample) і
// loop() (ядро 1, start/stop з Serial або веб). Тому все під одним м'ютексом.
// Запис у flash виконується під цим самим м'ютексом — loop() у цей час просто
// почекає кілька мілісекунд, це нормально.

namespace capture {
namespace {

SemaphoreHandle_t g_lock = nullptr;

bool g_allowed = false;
volatile bool g_active = false;
volatile uint16_t g_file_index = 0;
uint32_t g_file_open_ms = 0;
volatile uint32_t g_file_records = 0;
uint32_t g_overruns = 0;
uint32_t g_ads_errors = 0;
volatile uint32_t g_max_cycle_us = 0;
uint32_t g_last_flush_ms = 0;

struct Lock {
  Lock() { xSemaphoreTake(g_lock, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(g_lock); }
};

void openNewFileLocked() {
  batch::clear();
  g_file_records = 0;
  g_overruns = 0;
  g_ads_errors = 0;
  g_max_cycle_us = 0;
  g_file_index = flash::openNewCapture(currentFixedMeta());
  g_file_open_ms = millis();
  g_last_flush_ms = g_file_open_ms;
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

void closeFileLocked() {
  flushBatchLocked();
  CaptureStats st;
  st.count = g_file_records;
  st.overruns = g_overruns;
  st.ads_errors = g_ads_errors;
  st.max_cycle_us = g_max_cycle_us;
  st.stats_known = true;
  flash::closeCurrent(st);
  g_file_index = 0;
  g_active = false;
}

}  // namespace

bool begin(bool ads_ok) {
  if (!g_lock) g_lock = xSemaphoreCreateMutex();
  g_allowed = ads_ok;
  if (!g_allowed) return false;
  Lock l;
  openNewFileLocked();
  return g_active;
}

void onSample(const Sample& s, uint32_t measure_us) {
  if (!g_active || !g_lock) return;
  Lock l;
  if (!g_active) return;   // могли поставити на паузу, поки чекали м'ютекс

  if (s.flags & FLAG_LATE_SAMPLE) g_overruns++;
  if (s.flags & (FLAG_MAP_ADC_ERR | FLAG_REF_ADC_ERR)) g_ads_errors++;
  if (measure_us > g_max_cycle_us) g_max_cycle_us = measure_us;

  if (!batch::push(s)) {   // не мало б статися, але про всяк випадок
    flushBatchLocked();
    batch::push(s);
  }
  g_file_records = g_file_records + 1;

  const uint32_t now = millis();
  if (batch::count() >= batch::CAPACITY || now - g_last_flush_ms >= FORCE_FLUSH_INTERVAL_MS) flushBatchLocked();

  if (now - g_file_open_ms >= CAPTURE_FILE_DURATION_MS) {
    closeFileLocked();
    openNewFileLocked();   // ротація: новий відрізок логу
  }
}

bool allowed() { return g_allowed; }
bool active() { return g_active; }

bool start(Print* out) {
  if (!g_lock) return false;
  if (!g_allowed) {
    if (out) out->println("# запис заблоковано: ADS1115 не ініціалізувався при старті");
    return false;
  }
  Lock l;
  if (g_active) {
    if (out) out->println("# логування вже йде");
    return false;
  }
  openNewFileLocked();
  if (out) {
    if (g_active) out->printf("# логування продовжено, файл %u\n", g_file_index);
    else out->println("# не вдалося відкрити файл (flash?)");
  }
  return g_active;
}

void stop(Print* out) {
  if (!g_lock) return;
  Lock l;
  if (!g_active) {
    if (out) out->println("# логування вже на паузі");
    return;
  }
  const uint16_t idx = g_file_index;
  const uint32_t n = g_file_records;
  closeFileLocked();
  if (out) out->printf("# пауза: файл %u закрито, %lu записів\n", idx, static_cast<unsigned long>(n));
}

uint16_t currentFileIndex() { return g_file_index; }
uint32_t currentFileRecords() { return g_file_records; }
uint32_t currentFileElapsedMs() { return g_active ? millis() - g_file_open_ms : 0; }
uint32_t currentFileMaxCycleUs() { return g_max_cycle_us; }

}  // namespace capture
