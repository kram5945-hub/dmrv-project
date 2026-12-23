#include "flash_store.h"
#include "config.h"
#include <FS.h>
#include <LittleFS.h>
#include <SD.h>
#include <SPI.h>
#include "esp_partition.h"
#include <sys/time.h>
#include "esp_timer.h"
#include <dirent.h>

namespace flash {
namespace {

// Файлова система логів: картка (SD) або внутрішня flash (LittleFS) — див. LOG_STORAGE_SD.
fs::FS& FSX() {
  if (LOG_STORAGE_SD) return SD;
  return LittleFS;
}

// Номери файлів: на картці файлів може бути багато (видаляються після відправки на NAS або
// понад SD_MAX_FILES), тож лічильник іде далі за 999; ім'я «/cap_1000.bin» — та сама схема.
constexpr uint16_t MAX_INDEX = LOG_STORAGE_SD ? 60000 : 999;

SdState s_sd_state = SdState::None;
uint8_t s_card_type = 0;
uint64_t s_card_bytes = 0, s_sd_total = 0, s_sd_free = 0;
uint32_t s_sd_lost = 0;
uint32_t s_sd_last_try_ms = 0;

constexpr uint32_t HEADER_MAGIC   = 0x56524D44;   // "DMRV" у little-endian
constexpr uint32_t FOOTER_MAGIC   = 0x444E4546;   // "FEND" у little-endian
constexpr uint16_t FORMAT_VERSION = 5;   // 5: запис 18 байт (лямбда), у заголовку параметри лямбди; з 21.12.2026 — 24 байти (g19_code, ecu_src, lambda_off_mv, phase; 18 і 23 теж читаються)
constexpr uint16_t FORMAT_V4      = 4;   // 4: у заголовку 64-бітний час відкриття файлу; запис 16 байт
constexpr uint16_t FORMAT_V3      = 3;   // 3: запис 16 байт (додано ref_dt_us)
// Формати 3 і 4 читаються й далі (лямбда в них порожня).

struct __attribute__((packed)) FileHeader {
  uint32_t magic;
  uint16_t version;
  uint16_t header_size;
  uint16_t sample_size;
  uint16_t period_ms;
  float    map_divider_ratio;
  float    ref_divider_ratio;
  float    ads_fsr_v;
  float    rpm_pulses_per_rev;
};

// Формат 4: одразу після FileHeader. Повний час відкриття файлу (мкс від старту плати),
// щоб відновити 64-бітний час записів: у самому записі t_us лише молодші 32 біти
// (переповнюються через ≈71,6 хв роботи плати).
struct __attribute__((packed)) FileHeaderV4Ext {
  int64_t t_open_us;
};

// Формат 5: одразу після FileHeaderV4Ext.
struct __attribute__((packed)) FileHeaderV5Ext {
  float    lambda_fsr_v;     // 0 — лямбда в цьому файлі не записувалась
  uint16_t lambda_poll_ms;
  float    lambda_rich_v;
};

// Розширення формату 5 (з 16.12.2026) — одразу після FileHeaderV5Ext, версія лишається 5:
// записи починаються з header_size, тож старіші прошивки такі файли читають, просто без цього поля.
struct __attribute__((packed)) FileHeaderV5Ext2 {
  uint32_t work_crc;   // CRC-32 робочої карти на момент відкриття файлу; 0 — порожня
};

// Ще одне розширення формату 5 (17.12.2026) — після FileHeaderV5Ext2: запуск плати (boot_info.h).
struct __attribute__((packed)) FileHeaderV5Ext3 {
  uint8_t reason;          // esp_reset_reason_t
  uint8_t prev_known;      // 1 — відомо, скільки працювала до перезапуску
  uint16_t reserved;       // з 21.12.2026: онлайн-навчання (CaptureFixedMeta::ol_info); раніше 0
  uint32_t boot_count;
  uint32_t prev_uptime_s;
  char wdt_tasks[32];      // "core0=… core1=…" після сторожового таймера задач, інакше порожньо
};

struct __attribute__((packed)) FileFooter {
  uint32_t magic;
  uint32_t record_count;
  uint32_t overruns;
  uint32_t ads_errors;
  uint32_t max_cycle_us;
};
// Футер v2 (21.12.2026, п. 14): + відкинуті імпульси обертів за час файлу. Читаються обидва.
constexpr uint32_t FOOTER2_MAGIC = 0x32444E46;   // "FND2"
struct __attribute__((packed)) FileFooter2 {
  uint32_t magic;
  uint32_t record_count;
  uint32_t overruns;
  uint32_t ads_errors;
  uint32_t max_cycle_us;
  uint32_t rejected_pulses;
};
// Футер v3 (23.12.2026, п. 16.2): + затримки циклу за файл (усі цикли, і без двигуна): скільки довших за
// CAPTURE_STALL_US, скільки з них збіглися із записом у NVS, рядок даних з найдовшою.
constexpr uint32_t FOOTER3_MAGIC = 0x33444E46;   // "FND3"
struct __attribute__((packed)) FileFooter3 {
  FileFooter2 v2;
  uint32_t stalls;
  uint32_t stalls_nvs;
  uint32_t stall_max_us;
  uint32_t stall_max_row;
};

bool s_ok = false;
File s_open_file;
uint16_t s_open_index = 0;
volatile uint16_t s_busy_index = 0;   // файл, що зараз відправляється на NAS — не видаляти

void pathFor(uint16_t index, char* buf, size_t len) {
  snprintf(buf, len, "/cap_%03u.bin", static_cast<unsigned>(index));
}

// Поруч із логом — файл часу початку «/cap_NNN.t» (8 байт: мс від 1970 UTC), якщо на момент
// запису плата знала реальний час (NTP через домашню мережу).
void timePathFor(uint16_t index, char* buf, size_t len) {
  snprintf(buf, len, "/cap_%03u.t", static_cast<unsigned>(index));
}

void startupPathFor(uint16_t index, char* buf, size_t len) {
  snprintf(buf, len, "/cap_%03u.s", static_cast<unsigned>(index));
}

void idxRemove(uint16_t i);   // індекс файлів у пам'яті — нижче
void idxReset();

// Видаляє лог, його файл часу й позначку логу запуску.
bool removeFiles(uint16_t index) {
  char path[24];
  timePathFor(index, path, sizeof(path));
  if (FSX().exists(path)) FSX().remove(path);
  startupPathFor(index, path, sizeof(path));
  if (FSX().exists(path)) FSX().remove(path);
  pathFor(index, path, sizeof(path));
  const bool ok = FSX().remove(path);
  if (ok || !FSX().exists(path)) idxRemove(index);
  return ok;
}

// Поточний реальний час у мс, або 0, якщо годинник ще не синхронізовано.
int64_t nowEpochMs() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  if (tv.tv_sec < 1700000000) return 0;   // ще не синхронізовано (до листопада 2023)
  return static_cast<int64_t>(tv.tv_sec) * 1000 + tv.tv_usec / 1000;
}

// Розбирає ім'я файлу ("cap_007.bin" або "/cap_007.bin") у номер; 0 — не наш файл.
uint16_t indexOf(const char* name) {
  if (!name) return 0;
  if (name[0] == '/') name++;
  unsigned idx = 0;
  char tail[8] = {};
  if (sscanf(name, "cap_%u.%7s", &idx, tail) != 2) return 0;
  if (strcmp(tail, "bin") != 0 || idx == 0 || idx > MAX_INDEX) return 0;
  return static_cast<uint16_t>(idx);
}

// Обхід файлів логів у корені — через readdir (лише імена). Раніше File::openNextFile() відкривав КОЖЕН
// файл (fopen → пошук у каталозі з початку): на картці з сотнями записів каталогу це O(n²) читань по SPI
// без жодної паузи, ядро 0 зайняте секундами → сторожовий таймер (лог Serial 17.12.2026: writer у countClosed /
// lastIndex, nas в oldestClosedIndex). Тепер O(n) і пауза в 1 тік кожні SCAN_YIELD_EVERY записів.
constexpr uint16_t SCAN_YIELD_EVERY = 32;
template <typename Fn>
void forEachIndex(Fn fn) {
  DIR* d = opendir(LOG_STORAGE_SD ? "/sd" : "/littlefs");
  if (!d) return;
  uint16_t k = 0;
  for (dirent* e = readdir(d); e; e = readdir(d)) {
    const uint16_t i = indexOf(e->d_name);
    if (i) fn(i);
    if (++k % SCAN_YIELD_EVERY == 0) vTaskDelay(1);
  }
  closedir(d);
}

// Індекс файлів у пам'яті (оптимізація 17.12.2026): відсортовані номери всіх логів на картці, включно з
// відкритим. Каталог читається лише раз після монтування (або коли індекс скинуто); далі — додавання при
// створенні й вилучення при видаленні. Під час роботи обходів картки немає зовсім. Понад IDX_CAP файлів
// (картку наповнили іншою прошивкою) — запасний шлях: обхід каталогу, як раніше.
constexpr uint16_t IDX_CAP = SD_MAX_FILES + 16;   // 2 байти на файл
uint16_t s_idx[IDX_CAP];
uint16_t s_idx_n = 0;
bool s_idx_valid = false;      // false — перебудувати при першому запиті
bool s_idx_overflow = false;   // файлів більше IDX_CAP — працюємо обходом
SemaphoreHandle_t s_idx_mtx = nullptr;

struct IdxLock {
  IdxLock() {
    if (!s_idx_mtx) s_idx_mtx = xSemaphoreCreateMutex();
    xSemaphoreTake(s_idx_mtx, portMAX_DELAY);
  }
  ~IdxLock() { xSemaphoreGive(s_idx_mtx); }
};

void idxInsertLocked(uint16_t i) {
  if (s_idx_n >= IDX_CAP) { s_idx_overflow = true; return; }
  uint16_t pos = s_idx_n;
  while (pos > 0 && s_idx[pos - 1] > i) pos--;
  if (pos > 0 && s_idx[pos - 1] == i) return;   // уже є
  memmove(&s_idx[pos + 1], &s_idx[pos], (s_idx_n - pos) * sizeof(uint16_t));
  s_idx[pos] = i;
  s_idx_n++;
}

// Готовий індекс (під замком). false — файлів забагато, викликач робить обхід.
bool idxReadyLocked() {
  if (!s_ok) return false;
  if (!s_idx_valid) {
    s_idx_n = 0;
    s_idx_overflow = false;
    forEachIndex([&](uint16_t i) { idxInsertLocked(i); });
    s_idx_valid = true;
  }
  return !s_idx_overflow;
}

void idxReset() {
  IdxLock l;
  s_idx_valid = false;
}

void idxAdd(uint16_t i) {
  IdxLock l;
  if (s_idx_valid && !s_idx_overflow) idxInsertLocked(i);
}

void idxRemove(uint16_t i) {
  IdxLock l;
  if (!s_idx_valid || s_idx_overflow) return;
  for (uint16_t k = 0; k < s_idx_n; ++k)
    if (s_idx[k] == i) {
      memmove(&s_idx[k], &s_idx[k + 1], (s_idx_n - k - 1) * sizeof(uint16_t));
      s_idx_n--;
      return;
    }
}

// Найменший номер серед закритих файлів (кандидат на видалення при ротації).
uint16_t oldestClosedIndex() {
  if (!s_ok) return 0;
  {
    IdxLock l;
    if (idxReadyLocked()) {
      for (uint16_t k = 0; k < s_idx_n; ++k)
        if (s_idx[k] != s_open_index && s_idx[k] != s_busy_index) return s_idx[k];
      return 0;
    }
  }
  uint16_t best = 0;
  forEachIndex([&](uint16_t i) {
    if (i && i != s_open_index && i != s_busy_index && (best == 0 || i < best)) best = i;
  });
  return best;
}

// Видаляє найстаріші закриті файли, доки вільного місця не стане щонайменше
// need_free байт, або доки видаляти вже нічого. Відкритий файл не чіпає ніколи.
void refreshSdFree();
uint16_t countClosed();

void makeRoom(uint64_t need_free) {
  // На картці — ще й межа кількості файлів (новий файл теж рахуємо).
  uint16_t files = LOG_STORAGE_SD ? countClosed() : 0;
  while (s_ok && (freeBytes() < need_free || (LOG_STORAGE_SD && files + 1 > SD_MAX_FILES))) {
    const uint16_t victim = oldestClosedIndex();
    if (!victim) break;
    removeFiles(victim);
    if (files) files--;
    if (LOG_STORAGE_SD) refreshSdFree();
  }
}

// Картка не відповідає (вийняли, контакт): закрити все й чекати повторного підключення.
void sdLost() {
  if (s_open_file) s_open_file.close();
  s_open_index = 0;
  s_ok = false;
  s_sd_state = SdState::Lost;
  s_sd_lost++;
  idxReset();
  SD.end();
}

void refreshSdFree() {
  if (!s_ok) return;
  s_sd_total = SD.totalBytes();
  const uint64_t used = SD.usedBytes();
  s_sd_free = s_sd_total > used ? s_sd_total - used : 0;
}

bool mountSd() {
  static bool spi_started = false;
  if (!spi_started) {
    SPI.begin(PIN_SD_SCK, PIN_SD_MISO, PIN_SD_MOSI, PIN_SD_CS);
    spi_started = true;
  }
  if (!SD.begin(PIN_SD_CS, SPI, SD_SPI_HZ, "/sd", 5, false)) return false;
  s_card_type = static_cast<uint8_t>(SD.cardType());
  if (s_card_type == CARD_NONE) {
    SD.end();
    return false;
  }
  s_card_bytes = SD.cardSize();
  idxReset();   // перебудується з каталогу при першому запиті
  s_ok = true;
  s_sd_state = SdState::Ok;
  refreshSdFree();   // перший раз FAT може рахувати вільне місце довше — це ще до старту запису
  return true;
}

uint16_t countClosed() {
  if (!s_ok) return 0;
  {
    IdxLock l;
    if (idxReadyLocked()) {
      uint16_t n = s_idx_n;
      for (uint16_t k = 0; k < s_idx_n; ++k)
        if (s_idx[k] == s_open_index) { n--; break; }
      return n;
    }
  }
  uint16_t n = 0;
  forEachIndex([&](uint16_t i) {
    if (i && i != s_open_index) n++;
  });
  return n;
}

}  // namespace

namespace {
// Чи вже є в розділі файлова система LittleFS. Її суперблок (блок 0 або 1 — littlefs
// тримає дві копії по черзі) містить рядок "littlefs" зі зміщенням 8 байт.
// Немає підпису в жодному з блоків — розділ ніколи не форматувався (нова плата).
bool partitionHasLittleFs() {
  const esp_partition_t* p =
      esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "spiffs");
  if (!p) return true;   // розділ не знайдено — не ризикуємо, вважаємо зайнятим
  constexpr uint32_t BLOCK = 4096;
  char sig[8];
  for (uint32_t blk = 0; blk < 2; ++blk) {
    if (esp_partition_read(p, blk * BLOCK + 8, sig, sizeof(sig)) != ESP_OK) return true;
    if (memcmp(sig, "littlefs", sizeof(sig)) == 0) return true;
  }
  return false;
}
bool s_auto_formatted = false;
}  // namespace

bool begin() {
  if (LOG_STORAGE_SD) {
    s_sd_last_try_ms = millis();
    return mountSd();   // LittleFS для логів не монтується зовсім
  }
  s_ok = LittleFS.begin(false);
  // Автоформатування ЛИШЕ порожнього розділу (нова плата): стирати там нічого.
  // Якщо файлова система вже була, але не монтується — НЕ форматуємо, щоб не
  // втратити логи; користувач вирішує сам (кнопка на веб-сторінці або "format YES").
  if (!s_ok && !partitionHasLittleFs()) {
    s_ok = LittleFS.format() && LittleFS.begin(false);
  idxReset();
    s_auto_formatted = s_ok;
  }
  return s_ok;
}

bool mounted() { return s_ok; }
bool autoFormatted() { return s_auto_formatted; }

bool format() {
  if (LOG_STORAGE_SD) return false;   // картку не форматуємо з плати (FAT — на ПК)
  if (s_open_file) {
    s_open_file.close();
    s_open_index = 0;
  }
  LittleFS.end();
  s_ok = LittleFS.format() && LittleFS.begin(false);
  idxReset();
  return s_ok;
}

uint64_t freeBytes() {
  if (!s_ok) return 0;
  if (LOG_STORAGE_SD) return s_sd_free;
  return LittleFS.totalBytes() - LittleFS.usedBytes();
}
uint64_t totalBytes() {
  if (!s_ok) return 0;
  if (LOG_STORAGE_SD) return s_sd_total;
  return LittleFS.totalBytes();
}

bool isSd() { return LOG_STORAGE_SD; }

SdInfo sdInfo() {
  SdInfo i;
  i.state = s_sd_state;
  i.card_type = s_card_type;
  i.card_bytes = s_ok ? s_card_bytes : 0;
  i.total = s_ok ? s_sd_total : 0;
  i.free = s_ok ? s_sd_free : 0;
  i.lost_count = s_sd_lost;
  return i;
}

bool retryMount(uint32_t now_ms) {
  if (!LOG_STORAGE_SD || s_ok) return false;
  if (now_ms - s_sd_last_try_ms < SD_RETRY_MS) return false;
  s_sd_last_try_ms = now_ms;
  SD.end();
  return mountSd();
}

uint16_t fileCount() { return countClosed(); }

uint16_t closedIndices(uint16_t* out, uint16_t max) {
  if (!s_ok || !out || !max) return 0;
  {
    IdxLock l;
    if (idxReadyLocked()) {   // max найбільших, за спаданням
      uint16_t n = 0;
      for (int k = static_cast<int>(s_idx_n) - 1; k >= 0 && n < max; --k)
        if (s_idx[k] != s_open_index) out[n++] = s_idx[k];
      return n;
    }
  }
  uint16_t n = 0;   // out тримається відсортованим за спаданням; лишаються max найбільших
  forEachIndex([&](uint16_t idx) {
    if (!idx || idx == s_open_index) return;
    if (n == max && idx <= out[n - 1]) return;
    uint16_t pos = (n < max) ? n++ : static_cast<uint16_t>(max - 1);
    while (pos > 0 && out[pos - 1] < idx) { out[pos] = out[pos - 1]; pos--; }
    out[pos] = idx;
  });
  return n;
}

uint16_t lastIndex() {
  if (!s_ok) return 0;
  {
    IdxLock l;
    if (idxReadyLocked()) return s_idx_n ? s_idx[s_idx_n - 1] : 0;
  }
  uint16_t best = 0;
  forEachIndex([&](uint16_t i) {
    if (i > best) best = i;
  });
  return best;
}

uint16_t lastClosedIndex() {
  if (!s_ok) return 0;
  {
    IdxLock l;
    if (idxReadyLocked()) {
      for (int k = static_cast<int>(s_idx_n) - 1; k >= 0; --k)
        if (s_idx[k] != s_open_index) return s_idx[k];
      return 0;
    }
  }
  uint16_t best = 0;
  forEachIndex([&](uint16_t i) {
    if (i && i != s_open_index && i > best) best = i;
  });
  return best;
}

uint16_t currentOpenIndex() { return s_open_index; }

void list(Print& out) {
  if (!s_ok) { out.println(LOG_STORAGE_SD ? "# microSD: no card or unreadable" : "# flash: LittleFS unavailable"); return; }
  bool any = false;
  if (s_open_index) {
    out.printf("#  %3u: being written now (details - status)\n", s_open_index);
    any = true;
  }
  static uint16_t idxs[50];
  const uint16_t n = closedIndices(idxs, 50);
  for (int k = n - 1; k >= 0; --k) {   // старіші першими, як раніше
    const uint16_t i = idxs[k];
    Reader r;
    if (!r.open(i)) continue;
    const CaptureStats& st = r.stats();
    const float seconds = st.duration_ms / 1000.0f;
    if (st.stats_known) {
      out.printf("#  %3u: %6lu rows, period %u ms, ~%.1f s, overruns %lu, ads_errors %lu\n", i,
                 static_cast<unsigned long>(st.count), r.fixedMeta().period_ms, seconds,
                 static_cast<unsigned long>(st.overruns), static_cast<unsigned long>(st.ads_errors));
    } else {
      out.printf("#  %3u: %6lu rows, period %u ms, ~%.1f s  [truncated - power lost]\n", i,
                 static_cast<unsigned long>(st.count), r.fixedMeta().period_ms, seconds);
    }
    any = true;
  }
  if (!any) out.println("#  (no stored files)");
  if (n == 50) out.println("#  (showing the 50 newest)");
  out.printf("# %s: free %llu of %llu KB\n", LOG_STORAGE_SD ? "microSD" : "flash",
             static_cast<unsigned long long>(freeBytes() / 1024), static_cast<unsigned long long>(totalBytes() / 1024));
}

bool exists(uint16_t index) {
  if (!s_ok || index == 0) return false;
  char path[24];
  pathFor(index, path, sizeof(path));
  return FSX().exists(path);
}

bool remove(uint16_t index) {
  if (!s_ok || index == 0 || index == s_open_index || index == s_busy_index) return false;
  const bool ok = removeFiles(index);
  if (LOG_STORAGE_SD) refreshSdFree();
  return ok;
}

uint16_t oldestClosed() { return oldestClosedIndex(); }

void setBusy(uint16_t index) { s_busy_index = index; }

bool setStartEpochMs(uint16_t index, int64_t epoch_ms) {
  if (!s_ok || index == 0 || epoch_ms <= 0) return false;
  char path[24];
  pathFor(index, path, sizeof(path));
  if (!FSX().exists(path)) return false;   // файл уже відправлено й видалено — без «сиріт»
  timePathFor(index, path, sizeof(path));
  File f = FSX().open(path, FILE_WRITE);
  if (!f) return false;
  const bool ok = f.write(reinterpret_cast<const uint8_t*>(&epoch_ms), sizeof(epoch_ms)) == sizeof(epoch_ms);
  f.close();
  return ok;
}

bool startEpochMs(uint16_t index, int64_t& epoch_ms) {
  epoch_ms = 0;
  if (!s_ok || index == 0) return false;
  char path[24];
  timePathFor(index, path, sizeof(path));
  if (!FSX().exists(path)) return false;
  File f = FSX().open(path, FILE_READ);
  if (!f) return false;
  const bool ok = f.read(reinterpret_cast<uint8_t*>(&epoch_ms), sizeof(epoch_ms)) == sizeof(epoch_ms);
  f.close();
  return ok && epoch_ms > 0;
}

bool setStartupMark(uint16_t index) {
  if (!s_ok || index == 0) return false;
  char path[24];
  startupPathFor(index, path, sizeof(path));
  File f = FSX().open(path, FILE_WRITE);
  if (!f) return false;
  f.close();
  return true;
}

bool isStartup(uint16_t index) {
  if (!s_ok || index == 0) return false;
  char path[24];
  startupPathFor(index, path, sizeof(path));
  return FSX().exists(path);
}

bool removeAll() {
  if (!s_ok) return false;
  bool ok = true;
  // Порціями: список номерів → видалити → знову (не видаляємо під час обходу каталогу).
  static uint16_t idxs[64];
  for (uint16_t guard = 0; guard < 2000; ++guard) {
    const uint16_t n = closedIndices(idxs, 64);
    uint16_t removed = 0;
    for (uint16_t k = 0; k < n; ++k) {
      if (idxs[k] == s_busy_index) continue;
      if (removeFiles(idxs[k])) removed++;
      else ok = false;
    }
    if (!removed) break;
  }
  if (LOG_STORAGE_SD) refreshSdFree();
  return ok;
}

uint16_t openNewCapture(const CaptureFixedMeta& meta) {
  if (!s_ok) return 0;
  if (s_open_file) {         // не мало б статися: capture_control завжди закриває перед відкриттям
    s_open_file.close();
    s_open_index = 0;
  }

  const uint64_t reserve = LOG_STORAGE_SD ? SD_RESERVE_BYTES : FLASH_RESERVE_BYTES;
  makeRoom(reserve);
  if (freeBytes() < reserve) return 0;

  const uint32_t next = static_cast<uint32_t>(lastIndex()) + 1;
  if (next > MAX_INDEX) return 0;   // номери вичерпано; знадобиться delall або чистка вручну
  const uint16_t index = static_cast<uint16_t>(next);
  char path[24];
  pathFor(index, path, sizeof(path));

  s_open_file = FSX().open(path, FILE_WRITE);
  if (!s_open_file) {
    if (LOG_STORAGE_SD) sdLost();   // місце є, а файл не створюється — найімовірніше, картки вже немає
    return 0;
  }

  FileHeader h{};
  h.magic = HEADER_MAGIC;
  h.version = FORMAT_VERSION;
  h.header_size = sizeof(FileHeader) + sizeof(FileHeaderV4Ext) + sizeof(FileHeaderV5Ext) + sizeof(FileHeaderV5Ext2) +
                  sizeof(FileHeaderV5Ext3);
  h.sample_size = sizeof(Sample);
  h.period_ms = meta.period_ms;
  h.map_divider_ratio = meta.map_divider_ratio;
  h.ref_divider_ratio = meta.ref_divider_ratio;
  h.ads_fsr_v = meta.ads_fsr_v;
  h.rpm_pulses_per_rev = meta.rpm_pulses_per_rev;

  FileHeaderV4Ext ext{};
  ext.t_open_us = esp_timer_get_time();
  FileHeaderV5Ext ext5{};
  ext5.lambda_fsr_v = meta.lambda_fsr_v;
  ext5.lambda_poll_ms = meta.lambda_poll_ms;
  ext5.lambda_rich_v = meta.lambda_rich_v;
  FileHeaderV5Ext2 ext52{};
  ext52.work_crc = meta.work_crc;
  FileHeaderV5Ext3 ext53{};
  ext53.reason = meta.boot_reason;
  ext53.prev_known = meta.boot_prev_known ? 1 : 0;
  ext53.boot_count = meta.boot_count;
  ext53.prev_uptime_s = meta.boot_prev_s;
  ext53.reserved = meta.ol_info;
  strlcpy(ext53.wdt_tasks, meta.boot_wdt, sizeof(ext53.wdt_tasks));
  if (s_open_file.write(reinterpret_cast<const uint8_t*>(&h), sizeof(h)) != sizeof(h) ||
      s_open_file.write(reinterpret_cast<const uint8_t*>(&ext), sizeof(ext)) != sizeof(ext) ||
      s_open_file.write(reinterpret_cast<const uint8_t*>(&ext5), sizeof(ext5)) != sizeof(ext5) ||
      s_open_file.write(reinterpret_cast<const uint8_t*>(&ext52), sizeof(ext52)) != sizeof(ext52) ||
      s_open_file.write(reinterpret_cast<const uint8_t*>(&ext53), sizeof(ext53)) != sizeof(ext53)) {
    s_open_file.close();
    FSX().remove(path);
    if (LOG_STORAGE_SD) sdLost();
    return 0;
  }
  s_open_file.flush();
  s_open_index = index;
  idxAdd(index);
  // Час початку: якщо годинник уже синхронізований — одразу; інакше його допише
  // home_net при першій синхронізації. Старий файл часу з тим самим номером прибираємо.
  char tpath[24];
  timePathFor(index, tpath, sizeof(tpath));
  if (FSX().exists(tpath)) FSX().remove(tpath);
  startupPathFor(index, tpath, sizeof(tpath));
  if (FSX().exists(tpath)) FSX().remove(tpath);
  const int64_t now_ms = nowEpochMs();
  if (now_ms) setStartEpochMs(index, now_ms);
  return index;
}

bool appendRecords(const Sample* recs, size_t n) {
  if (!s_ok || !s_open_file || !recs || !n) return false;
  const size_t bytes = n * sizeof(Sample);
  if (LOG_STORAGE_SD) {
    // Місце на картці перевіряється при відкритті файлу (запас SD_RESERVE_BYTES ≫ файл на 5 хв);
    // тут — лише облік, без звернень до FAT. Запис не вдався — картки, найімовірніше, немає.
    if (s_open_file.write(reinterpret_cast<const uint8_t*>(recs), bytes) != bytes) {
      sdLost();
      return false;
    }
    s_sd_free = s_sd_free > bytes ? s_sd_free - bytes : 0;
    return true;
  }
  // Звільняємо місце заздалегідь, щоб пакет записався цілком, а не обірвався посередині.
  if (freeBytes() < bytes + FLASH_RESERVE_BYTES) makeRoom(bytes + FLASH_RESERVE_BYTES);
  return s_open_file.write(reinterpret_cast<const uint8_t*>(recs), bytes) == bytes;
}

void flushOpen() {
  if (!s_open_file) return;
  s_open_file.flush();
  // Картка: бібліотека ігнорує помилку скидання (VFSFileImpl::flush → fflush/fsync без результату),
  // а дрібні записи осідають у буфері — вийняту картку так не помітити (перевірено 16.12.2026: плата
  // хвилинами «писала» без картки). Тому після кожного скидання — пряме читання сектора 0 з картки
  // (≈1 мс на 10 МГц); немає відповіді — картки немає.
  if (LOG_STORAGE_SD) {
    static uint8_t sector[512];
    if (!SD.readRAW(sector, 0)) sdLost();
  }
}

bool closeCurrent(const CaptureStats& stats) {
  if (!s_ok || !s_open_file) return false;
  FileFooter3 f3{};
  FileFooter2& f = f3.v2;
  f.magic = FOOTER3_MAGIC;
  f.record_count = stats.count;
  f.overruns = stats.overruns;
  f.ads_errors = stats.ads_errors;
  f.max_cycle_us = stats.max_cycle_us;
  f.rejected_pulses = stats.rejected_pulses;
  f3.stalls = stats.stalls;
  f3.stalls_nvs = stats.stalls_nvs;
  f3.stall_max_us = stats.stall_max_us;
  f3.stall_max_row = stats.stall_max_row;
  const bool ok = s_open_file.write(reinterpret_cast<const uint8_t*>(&f3), sizeof(f3)) == sizeof(f3);
  s_open_file.flush();
  s_open_file.close();
  s_open_index = 0;
  if (LOG_STORAGE_SD) {
    if (!ok) sdLost();
    else refreshSdFree();
  }
  return ok;
}

bool Reader::open(uint16_t index) {
  close();
  if (!s_ok || index == 0 || index == s_open_index) return false;
  char path[24];
  pathFor(index, path, sizeof(path));

  File* f = new File(FSX().open(path, FILE_READ));
  if (!*f) { delete f; return false; }

  FileHeader h{};
  FileHeaderV4Ext ext{};
  FileHeaderV5Ext ext5{};
  FileHeaderV5Ext2 ext52{};
  FileHeaderV5Ext3 ext53{};
  bool has_crc = false, has_boot = false;
  bool hdr_ok = f->read(reinterpret_cast<uint8_t*>(&h), sizeof(h)) == sizeof(h) && h.magic == HEADER_MAGIC;
  if (hdr_ok && h.version == FORMAT_VERSION) {
    hdr_ok = (h.sample_size == sizeof(Sample) || h.sample_size == SAMPLE_SIZE_V5_23 ||
              h.sample_size == SAMPLE_SIZE_V5_18) &&
             h.header_size >= sizeof(h) + sizeof(ext) + sizeof(ext5) &&
             f->read(reinterpret_cast<uint8_t*>(&ext), sizeof(ext)) == sizeof(ext) &&
             f->read(reinterpret_cast<uint8_t*>(&ext5), sizeof(ext5)) == sizeof(ext5);
    if (hdr_ok && h.header_size >= sizeof(h) + sizeof(ext) + sizeof(ext5) + sizeof(ext52))
      has_crc = f->read(reinterpret_cast<uint8_t*>(&ext52), sizeof(ext52)) == sizeof(ext52);
    if (has_crc && h.header_size >= sizeof(h) + sizeof(ext) + sizeof(ext5) + sizeof(ext52) + sizeof(ext53))
      has_boot = f->read(reinterpret_cast<uint8_t*>(&ext53), sizeof(ext53)) == sizeof(ext53);
  } else if (hdr_ok && h.version == FORMAT_V4) {
    hdr_ok = h.sample_size == SAMPLE_SIZE_V3 && h.header_size >= sizeof(h) + sizeof(ext) &&
             f->read(reinterpret_cast<uint8_t*>(&ext), sizeof(ext)) == sizeof(ext);
  } else if (hdr_ok && h.version == FORMAT_V3) {
    // часу відкриття немає: відлік — від першого запису
    hdr_ok = h.sample_size == SAMPLE_SIZE_V3 && h.header_size >= sizeof(h);
  } else {
    hdr_ok = false;
  }
  if (!hdr_ok) {
    f->close();
    delete f;
    return false;
  }
  fixed_.period_ms = h.period_ms;
  fixed_.map_divider_ratio = h.map_divider_ratio;
  fixed_.ref_divider_ratio = h.ref_divider_ratio;
  fixed_.ads_fsr_v = h.ads_fsr_v;
  fixed_.rpm_pulses_per_rev = h.rpm_pulses_per_rev;
  fixed_.lambda_fsr_v = ext5.lambda_fsr_v;
  fixed_.lambda_poll_ms = ext5.lambda_poll_ms;
  fixed_.lambda_rich_v = ext5.lambda_rich_v;
  fixed_.work_crc = has_crc ? ext52.work_crc : 0;
  fixed_.work_crc_known = has_crc;
  fixed_.boot_known = has_boot;
  if (has_boot) {
    fixed_.boot_reason = ext53.reason;
    fixed_.boot_prev_known = ext53.prev_known != 0;
    fixed_.boot_count = ext53.boot_count;
    fixed_.boot_prev_s = ext53.prev_uptime_s;
    fixed_.ol_info = ext53.reserved;
    ext53.wdt_tasks[sizeof(ext53.wdt_tasks) - 1] = 0;
    strlcpy(fixed_.boot_wdt, ext53.wdt_tasks, sizeof(fixed_.boot_wdt));
  }
  rec_size_ = h.sample_size;

  const size_t file_size = f->size();
  const size_t header_size = h.header_size;
  stats_ = CaptureStats{};

  // Штатно закритий файл має в кінці футер, і його розмір точно сходиться.
  bool footer_ok = false;
  if (file_size >= header_size + sizeof(FileFooter3)) {
    FileFooter3 ft{};
    if (f->seek(file_size - sizeof(FileFooter3)) &&
        f->read(reinterpret_cast<uint8_t*>(&ft), sizeof(ft)) == sizeof(ft) && ft.v2.magic == FOOTER3_MAGIC &&
        header_size + static_cast<size_t>(ft.v2.record_count) * rec_size_ + sizeof(FileFooter3) == file_size) {
      stats_.count = ft.v2.record_count;
      stats_.overruns = ft.v2.overruns;
      stats_.ads_errors = ft.v2.ads_errors;
      stats_.max_cycle_us = ft.v2.max_cycle_us;
      stats_.rejected_pulses = ft.v2.rejected_pulses;
      stats_.rejected_known = true;
      stats_.stalls = ft.stalls;
      stats_.stalls_nvs = ft.stalls_nvs;
      stats_.stall_max_us = ft.stall_max_us;
      stats_.stall_max_row = ft.stall_max_row;
      stats_.stalls_known = true;
      stats_.stats_known = true;
      footer_ok = true;
    }
  }
  if (!footer_ok && file_size >= header_size + sizeof(FileFooter2)) {
    FileFooter2 ft{};
    if (f->seek(file_size - sizeof(FileFooter2)) &&
        f->read(reinterpret_cast<uint8_t*>(&ft), sizeof(ft)) == sizeof(ft) && ft.magic == FOOTER2_MAGIC &&
        header_size + static_cast<size_t>(ft.record_count) * rec_size_ + sizeof(FileFooter2) == file_size) {
      stats_.count = ft.record_count;
      stats_.overruns = ft.overruns;
      stats_.ads_errors = ft.ads_errors;
      stats_.max_cycle_us = ft.max_cycle_us;
      stats_.rejected_pulses = ft.rejected_pulses;
      stats_.rejected_known = true;
      stats_.stats_known = true;
      footer_ok = true;
    }
  }
  if (!footer_ok && file_size >= header_size + sizeof(FileFooter)) {
    FileFooter ft{};
    if (f->seek(file_size - sizeof(FileFooter)) &&
        f->read(reinterpret_cast<uint8_t*>(&ft), sizeof(ft)) == sizeof(ft) && ft.magic == FOOTER_MAGIC &&
        header_size + static_cast<size_t>(ft.record_count) * rec_size_ + sizeof(FileFooter) == file_size) {
      stats_.count = ft.record_count;
      stats_.overruns = ft.overruns;
      stats_.ads_errors = ft.ads_errors;
      stats_.max_cycle_us = ft.max_cycle_us;
      stats_.stats_known = true;
      footer_ok = true;
    }
  }
  // Обірваний файл (живлення зникло): рахуємо лише цілі записи, неповний хвіст відкидаємо.
  if (!footer_ok) stats_.count = (file_size > header_size) ? (file_size - header_size) / rec_size_ : 0;

  if (stats_.count >= 2) {
    Sample first{}, last{};
    if (f->seek(header_size) && f->read(reinterpret_cast<uint8_t*>(&first), rec_size_) == rec_size_ &&
        f->seek(header_size + (stats_.count - 1) * rec_size_) &&
        f->read(reinterpret_cast<uint8_t*>(&last), rec_size_) == rec_size_) {
      stats_.duration_ms = (last.t_us - first.t_us) / 1000;   // беззнакова різниця переживає переповнення
    }
  }
  // Опорний 64-бітний час для відновлення: формат 4 — час відкриття файлу;
  // формат 3 — перший запис як є (старі файли показують той самий час, що й раніше).
  if (h.version == FORMAT_VERSION) {
    ref_us_ = ext.t_open_us;
  } else {
    Sample first{};
    ref_us_ = (stats_.count && f->seek(header_size) &&
               f->read(reinterpret_cast<uint8_t*>(&first), rec_size_) == rec_size_) ? first.t_us : 0;
  }
  last_us_ = ref_us_;

  if (!f->seek(header_size)) {
    f->close();
    delete f;
    return false;
  }
  file_ = f;
  read_ = 0;
  return true;
}

bool Reader::next(Sample& out) {
  if (!file_ || read_ >= stats_.count) return false;
  File* f = static_cast<File*>(file_);
  out = Sample{};
  if (f->read(reinterpret_cast<uint8_t*>(&out), rec_size_) != rec_size_) return false;
  if (rec_size_ < SAMPLE_SIZE_V5_18) out.lambda_adc = LAMBDA_NONE;   // формати 3–4: лямбди немає
  if (rec_size_ < SAMPLE_SIZE_V5_23) {   // запис до 21.12.2026: нових полів немає
    out.g19_code = G19_CODE_NONE;
    out.ecu_src = 0;
    out.lambda_off_mv = LAMOFF_NONE;
  }
  if (rec_size_ < sizeof(Sample)) out.phase = PHASE_NONE;
  read_++;
  last_us_ = unwrapTimeUs(ref_us_, out.t_us);
  ref_us_ = last_us_;
  return true;
}

void Reader::close() {
  if (!file_) return;
  File* f = static_cast<File*>(file_);
  f->close();
  delete f;
  file_ = nullptr;
}

}  // namespace flash
