#include "flash_store.h"
#include "config.h"
#include <FS.h>
#include <LittleFS.h>
#include "esp_partition.h"
#include <sys/time.h>
#include "esp_timer.h"

namespace flash {
namespace {

constexpr uint32_t HEADER_MAGIC   = 0x56524D44;   // "DMRV" у little-endian
constexpr uint32_t FOOTER_MAGIC   = 0x444E4546;   // "FEND" у little-endian
constexpr uint16_t FORMAT_VERSION = 5;   // 5: запис 18 байт (лямбда), у заголовку параметри лямбди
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

struct __attribute__((packed)) FileFooter {
  uint32_t magic;
  uint32_t record_count;
  uint32_t overruns;
  uint32_t ads_errors;
  uint32_t max_cycle_us;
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

// Видаляє лог і його файл часу.
bool removeFiles(uint16_t index) {
  char path[24];
  timePathFor(index, path, sizeof(path));
  if (LittleFS.exists(path)) LittleFS.remove(path);
  pathFor(index, path, sizeof(path));
  return LittleFS.remove(path);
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
  if (strcmp(tail, "bin") != 0 || idx == 0 || idx > 999) return 0;
  return static_cast<uint16_t>(idx);
}

// Найменший номер серед закритих файлів (кандидат на видалення при ротації).
uint16_t oldestClosedIndex() {
  if (!s_ok) return 0;
  uint16_t best = 0;
  File root = LittleFS.open("/");
  if (!root) return 0;
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    const uint16_t i = indexOf(f.name());
    if (i && i != s_open_index && i != s_busy_index && (best == 0 || i < best)) best = i;
  }
  return best;
}

// Видаляє найстаріші закриті файли, доки вільного місця не стане щонайменше
// need_free байт, або доки видаляти вже нічого. Відкритий файл не чіпає ніколи.
void makeRoom(size_t need_free) {
  while (s_ok && freeBytes() < need_free) {
    const uint16_t victim = oldestClosedIndex();
    if (!victim) break;
    removeFiles(victim);
  }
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
  s_ok = LittleFS.begin(false);
  // Автоформатування ЛИШЕ порожнього розділу (нова плата): стирати там нічого.
  // Якщо файлова система вже була, але не монтується — НЕ форматуємо, щоб не
  // втратити логи; користувач вирішує сам (кнопка на веб-сторінці або "format YES").
  if (!s_ok && !partitionHasLittleFs()) {
    s_ok = LittleFS.format() && LittleFS.begin(false);
    s_auto_formatted = s_ok;
  }
  return s_ok;
}

bool mounted() { return s_ok; }
bool autoFormatted() { return s_auto_formatted; }

bool format() {
  if (s_open_file) {
    s_open_file.close();
    s_open_index = 0;
  }
  LittleFS.end();
  s_ok = LittleFS.format() && LittleFS.begin(false);
  return s_ok;
}

size_t freeBytes() { return s_ok ? LittleFS.totalBytes() - LittleFS.usedBytes() : 0; }
size_t totalBytes() { return s_ok ? LittleFS.totalBytes() : 0; }

uint16_t lastIndex() {
  if (!s_ok) return 0;
  uint16_t best = 0;
  File root = LittleFS.open("/");
  if (!root) return 0;
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    const uint16_t i = indexOf(f.name());
    if (i > best) best = i;
  }
  return best;
}

uint16_t lastClosedIndex() {
  if (!s_ok) return 0;
  uint16_t best = 0;
  File root = LittleFS.open("/");
  if (!root) return 0;
  for (File f = root.openNextFile(); f; f = root.openNextFile()) {
    const uint16_t i = indexOf(f.name());
    if (i && i != s_open_index && i > best) best = i;
  }
  return best;
}

uint16_t currentOpenIndex() { return s_open_index; }

void list(Print& out) {
  if (!s_ok) { out.println("# flash: LittleFS недоступна"); return; }
  bool any = false;
  const uint16_t last = lastIndex();
  for (uint16_t i = 1; i <= last; ++i) {
    if (i == s_open_index) {
      out.printf("#  %3u: пишеться зараз (деталі — status)\n", i);
      any = true;
      continue;
    }
    Reader r;
    if (!r.open(i)) continue;
    const CaptureStats& st = r.stats();
    const float seconds = st.duration_ms / 1000.0f;
    if (st.stats_known) {
      out.printf("#  %3u: %6lu записів, період %u мс, ~%.1f с, overruns %lu, ads_errors %lu\n", i,
                 static_cast<unsigned long>(st.count), r.fixedMeta().period_ms, seconds,
                 static_cast<unsigned long>(st.overruns), static_cast<unsigned long>(st.ads_errors));
    } else {
      out.printf("#  %3u: %6lu записів, період %u мс, ~%.1f с  [обірвано — зникло живлення]\n", i,
                 static_cast<unsigned long>(st.count), r.fixedMeta().period_ms, seconds);
    }
    any = true;
  }
  if (!any) out.println("#  (немає збережених записів)");
  out.printf("# flash: вільно %u з %u байт\n", static_cast<unsigned>(freeBytes()),
             static_cast<unsigned>(totalBytes()));
}

bool exists(uint16_t index) {
  if (!s_ok || index == 0) return false;
  char path[24];
  pathFor(index, path, sizeof(path));
  return LittleFS.exists(path);
}

bool remove(uint16_t index) {
  if (!s_ok || index == 0 || index == s_open_index || index == s_busy_index) return false;
  return removeFiles(index);
}

uint16_t oldestClosed() { return oldestClosedIndex(); }

void setBusy(uint16_t index) { s_busy_index = index; }

bool setStartEpochMs(uint16_t index, int64_t epoch_ms) {
  if (!s_ok || index == 0 || epoch_ms <= 0) return false;
  char path[24];
  timePathFor(index, path, sizeof(path));
  File f = LittleFS.open(path, FILE_WRITE);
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
  if (!LittleFS.exists(path)) return false;
  File f = LittleFS.open(path, FILE_READ);
  if (!f) return false;
  const bool ok = f.read(reinterpret_cast<uint8_t*>(&epoch_ms), sizeof(epoch_ms)) == sizeof(epoch_ms);
  f.close();
  return ok && epoch_ms > 0;
}

bool removeAll() {
  if (!s_ok) return false;
  bool ok = true;
  const uint16_t last = lastIndex();
  for (uint16_t i = 1; i <= last; ++i) {
    if (i == s_open_index || i == s_busy_index) continue;
    char path[24];
    pathFor(i, path, sizeof(path));
    if (LittleFS.exists(path)) ok = removeFiles(i) && ok;
  }
  return ok;
}

uint16_t openNewCapture(const CaptureFixedMeta& meta) {
  if (!s_ok) return 0;
  if (s_open_file) {         // не мало б статися: capture_control завжди закриває перед відкриттям
    s_open_file.close();
    s_open_index = 0;
  }

  makeRoom(FLASH_RESERVE_BYTES);
  if (freeBytes() < FLASH_RESERVE_BYTES) return 0;

  const uint16_t index = lastIndex() + 1;
  if (index > 999) return 0;   // номери вичерпано; знадобиться delall або чистка вручну
  char path[24];
  pathFor(index, path, sizeof(path));

  s_open_file = LittleFS.open(path, FILE_WRITE);
  if (!s_open_file) return 0;

  FileHeader h{};
  h.magic = HEADER_MAGIC;
  h.version = FORMAT_VERSION;
  h.header_size = sizeof(FileHeader) + sizeof(FileHeaderV4Ext) + sizeof(FileHeaderV5Ext);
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
  if (s_open_file.write(reinterpret_cast<const uint8_t*>(&h), sizeof(h)) != sizeof(h) ||
      s_open_file.write(reinterpret_cast<const uint8_t*>(&ext), sizeof(ext)) != sizeof(ext) ||
      s_open_file.write(reinterpret_cast<const uint8_t*>(&ext5), sizeof(ext5)) != sizeof(ext5)) {
    s_open_file.close();
    LittleFS.remove(path);
    return 0;
  }
  s_open_file.flush();
  s_open_index = index;
  // Час початку: якщо годинник уже синхронізований — одразу; інакше його допише
  // home_net при першій синхронізації. Старий файл часу з тим самим номером прибираємо.
  char tpath[24];
  timePathFor(index, tpath, sizeof(tpath));
  if (LittleFS.exists(tpath)) LittleFS.remove(tpath);
  const int64_t now_ms = nowEpochMs();
  if (now_ms) setStartEpochMs(index, now_ms);
  return index;
}

bool appendRecords(const Sample* recs, size_t n) {
  if (!s_ok || !s_open_file || !recs || !n) return false;
  const size_t bytes = n * sizeof(Sample);
  // Звільняємо місце заздалегідь, щоб пакет записався цілком, а не обірвався посередині.
  if (freeBytes() < bytes + FLASH_RESERVE_BYTES) makeRoom(bytes + FLASH_RESERVE_BYTES);
  return s_open_file.write(reinterpret_cast<const uint8_t*>(recs), bytes) == bytes;
}

void flushOpen() {
  if (s_open_file) s_open_file.flush();
}

bool closeCurrent(const CaptureStats& stats) {
  if (!s_ok || !s_open_file) return false;
  FileFooter f{};
  f.magic = FOOTER_MAGIC;
  f.record_count = stats.count;
  f.overruns = stats.overruns;
  f.ads_errors = stats.ads_errors;
  f.max_cycle_us = stats.max_cycle_us;
  const bool ok = s_open_file.write(reinterpret_cast<const uint8_t*>(&f), sizeof(f)) == sizeof(f);
  s_open_file.flush();
  s_open_file.close();
  s_open_index = 0;
  return ok;
}

bool Reader::open(uint16_t index) {
  close();
  if (!s_ok || index == 0 || index == s_open_index) return false;
  char path[24];
  pathFor(index, path, sizeof(path));

  File* f = new File(LittleFS.open(path, FILE_READ));
  if (!*f) { delete f; return false; }

  FileHeader h{};
  FileHeaderV4Ext ext{};
  FileHeaderV5Ext ext5{};
  bool hdr_ok = f->read(reinterpret_cast<uint8_t*>(&h), sizeof(h)) == sizeof(h) && h.magic == HEADER_MAGIC;
  if (hdr_ok && h.version == FORMAT_VERSION) {
    hdr_ok = h.sample_size == sizeof(Sample) && h.header_size >= sizeof(h) + sizeof(ext) + sizeof(ext5) &&
             f->read(reinterpret_cast<uint8_t*>(&ext), sizeof(ext)) == sizeof(ext) &&
             f->read(reinterpret_cast<uint8_t*>(&ext5), sizeof(ext5)) == sizeof(ext5);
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
  rec_size_ = h.sample_size;

  const size_t file_size = f->size();
  const size_t header_size = h.header_size;
  stats_ = CaptureStats{};

  // Штатно закритий файл має в кінці футер, і його розмір точно сходиться.
  bool footer_ok = false;
  if (file_size >= header_size + sizeof(FileFooter)) {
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
  if (rec_size_ < sizeof(Sample)) out.lambda_adc = LAMBDA_NONE;   // формати 3–4: лямбди немає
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
