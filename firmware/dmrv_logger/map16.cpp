#include "map16.h"
#include "boot_info.h"
#include "sampler.h"
#include <Preferences.h>
#include <math.h>
#include <string.h>
#include <stddef.h>

namespace map16 {
namespace {

// Базова карта VanKo Flow 3.6 (Audi ABK / VW 2E), значення ×10 (у VanKo крок 0,1).
// Напруга на виході = (K + 3) · 16 кодів · 5 В / 4096 (поправка +3 профілю).
const uint16_t VANKO_K10[MAP16_N][MAP16_N] = {
  {100,150,90,30,40,50,60,10,10,10,100,110,120,130,140,140},
  {100,270,295,320,330,350,350,200,100,100,100,100,100,100,100,100},
  {100,300,335,370,500,550,650,700,800,900,1000,1000,1000,1050,1100,1100},
  {100,308,355,402,560,590,830,900,1000,1080,1160,1180,1200,1290,1340,1340},
  {100,320,385,450,650,650,1100,1200,1300,1350,1400,1450,1500,1650,1700,1700},
  {100,372,421,470,690,830,1140,1240,1320,1370,1420,1470,1520,1670,1720,1720},
  {100,450,475,500,750,1100,1200,1300,1350,1400,1450,1500,1550,1700,1750,1750},
  {100,470,505,540,790,1120,1220,1360,1410,1460,1510,1560,1610,1720,1770,1770},
  {100,500,550,600,850,1150,1250,1450,1500,1550,1600,1650,1700,1750,1800,1800},
  {120,650,685,720,1050,1250,1350,1500,1550,1600,1650,1700,1750,1800,1850,1850},
  {150,800,900,1000,1200,1400,1450,1550,1600,1650,1700,1750,1800,1850,1900,1900},
  {150,850,1025,1200,1300,1450,1550,1600,1650,1700,1750,1800,1850,1900,1950,1950},
  {200,850,1075,1300,1450,1550,1600,1650,1700,1750,1800,1850,1900,1950,2000,2000},
  {200,850,1175,1500,1550,1600,1650,1700,1750,1800,1850,1900,1950,2000,2100,2100},
  {200,900,1275,1650,1650,1700,1750,1800,1900,1950,2050,2100,2250,2350,2400,2400},
  {200,900,1300,1700,1700,1750,1800,1850,1950,2050,2150,2250,2350,2400,2400,2400},
};

constexpr uint32_t BLOB_MAGIC = 0x4D313603;   // 'M16' + версія 3 (одна зібрана карта, 19.12.2026)
bool s_reset_notice = false;
struct Blob {
  uint32_t magic;
  Cell cells[MAP16_MAPS][MAP16_N][MAP16_N];
};

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
float s_mean[MAP16_MAPS][MAP16_N][MAP16_N];   // точне середнє в RAM
Cell s_cells[MAP16_MAPS][MAP16_N][MAP16_N];   // те, що бачить веб і що зберігається
volatile int8_t s_cur_r = -1, s_cur_c = -1, s_cur_m = -1;
volatile float s_cur_v = 0, s_cur_rpm = 0;   // медіани ДАД і обертів для поточної позиції (4 комірки, 21.12.2026)
volatile bool s_dirty = false;
uint32_t s_last_save_ms = 0;
uint32_t s_saves = 0;
bool s_save_failed = false;
float s_row_v[MAP16_N];
Blob s_blob;                           // буфер збереження (не на стеку задачі)

// Робоча карта: окремий ключ NVS «w» (не залежить від версії блоба зібраних карт).
constexpr uint32_t WORK_MAGIC = 0x4D315701;   // 'M1W' + версія 1
struct WorkBlob {
  uint32_t magic;
  uint16_t mv[MAP16_N][MAP16_N];
};
WorkBlob s_work;                       // доступ лише з ядра 0 (веб, навчання — задача svc), тож без блокування

uint32_t crc32(const uint8_t* p, size_t n, uint32_t crc = 0xFFFFFFFFu) {
  for (size_t i = 0; i < n; i++) {
    crc ^= p[i];
    for (uint8_t b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
  }
  return crc;
}

// Крок 4, п. 10: робоча карта в двох слотах NVS («wa», «wb»), у кожному — лічильник версії, карта й CRC-32.
// Пишемо завжди в старіший слот; при старті — слот з більшим лічильником і правильною CRC, інакше інший.
// Зникнення живлення посеред запису псує лише один слот. Старий ключ «w» лише видаляється.
constexpr uint32_t SLOT_MAGIC = 0x4D315702;
struct WorkSlot {
  uint32_t magic;
  uint32_t ver;
  uint16_t mv[MAP16_N][MAP16_N];
  uint32_t crc;   // CRC-32 по magic, ver, mv
};
uint32_t s_work_ver = 0;
uint8_t s_slot_last = 1;      // куди писали востаннє (0 — «wa», 1 — «wb»)
uint32_t s_work_saves = 0;
uint32_t s_saved_crc = 0;     // CRC карти, що лежить у NVS (для work_map_crc32 у лозі)
WorkSlot s_slot;              // буфер запису/читання (не на стеку)

uint32_t slotCrc(const WorkSlot& s) {
  return ~crc32(reinterpret_cast<const uint8_t*>(&s), offsetof(WorkSlot, crc));
}

bool readSlot(Preferences& p, const char* key, WorkSlot& s) {
  return p.getBytesLength(key) == sizeof(WorkSlot) && p.getBytes(key, &s, sizeof(s)) == sizeof(s) &&
         s.magic == SLOT_MAGIC && s.crc == slotCrc(s);
}

bool saveWork() {
  boot_info::mark("nvsW");
  s_work.magic = WORK_MAGIC;
  s_slot.magic = SLOT_MAGIC;
  s_slot.ver = s_work_ver + 1;
  memcpy(s_slot.mv, s_work.mv, sizeof(s_slot.mv));
  s_slot.crc = slotCrc(s_slot);
  const uint8_t slot = s_slot_last ^ 1;   // старіший
  sampler::NvsMark nvs_mark;   // запис у flash зупиняє кеш обох ядер — рахуємо вплив на цикл G19
  Preferences p;
  bool ok = p.begin("dmrvmap", false);
  if (ok) {
    ok = p.putBytes(slot ? "wb" : "wa", &s_slot, sizeof(s_slot)) == sizeof(s_slot);
    if (ok && p.isKey("w")) p.remove("w");   // старий формат більше не потрібен
    p.end();
  }
  if (ok) {
    s_work_ver = s_slot.ver;
    s_slot_last = slot;
    s_work_saves++;
    s_saved_crc = workCrc();
  }
  return ok;
}

// Резервні версії (крок 4, п. 10): «k0»..«k2», кільце за номером.
constexpr uint32_t BACKUP_MAGIC = 0x4D31424B;
struct Backup {
  uint32_t magic;
  uint32_t num;       // номер версії (росте)
  uint32_t epoch_s;   // коли збережено (0 — часу не було)
  uint32_t map_crc;   // workCrc() цієї карти
  uint16_t mv[MAP16_N][MAP16_N];
};
Backup s_bk;                  // буфер (не на стеку)

void backupKey(uint8_t i, char* k) { k[0] = 'k'; k[1] = static_cast<char>('0' + i); k[2] = 0; }

// Вікно сирих значень і історія медіан (лише ядро 1).
constexpr uint8_t W = 2 * MAP16_HALF_WIN + 1;
float s_raw_map[W], s_raw_ref[W], s_raw_rpm[W];
float s_h_map[W], s_h_ref[W], s_h_rpm[W];
uint8_t s_raw_head = 0, s_raw_fill = 0, s_h_head = 0, s_h_fill = 0;
uint32_t s_last_ms = 0;
uint32_t s_next_ms = 0;   // коли брати наступний кадр (проріджування до ≈50 Гц)

float median(const float* v) {
  float a[W];
  memcpy(a, v, sizeof(a));
  for (uint8_t i = 1; i < W; i++) {
    const float x = a[i];
    int8_t j = static_cast<int8_t>(i) - 1;
    while (j >= 0 && a[j] > x) { a[j + 1] = a[j]; j--; }
    a[j + 1] = x;
  }
  return a[W / 2];
}

int8_t nearestRow(float map_v) {
  int8_t best = 0;
  for (uint8_t i = 1; i < MAP16_N; i++)
    if (fabsf(s_row_v[i] - map_v) < fabsf(s_row_v[best] - map_v)) best = static_cast<int8_t>(i);
  return best;
}

int8_t nearestCol(float rpm) {
  int8_t best = 0;
  for (uint8_t i = 1; i < MAP16_N; i++)
    if (fabsf(MAP16_RPM[i] - rpm) < fabsf(MAP16_RPM[best] - rpm)) best = static_cast<int8_t>(i);
  return best;
}

uint16_t toMv(float v) {
  const float mv = v * 1000.0f;
  return mv <= 0 ? 0 : (mv >= 65535.0f ? 65535 : static_cast<uint16_t>(mv + 0.5f));
}

void restartWindow() {
  s_raw_fill = 0;
  s_h_fill = 0;
  s_cur_r = -1;
  s_cur_c = -1;
  s_cur_m = -1;
}

}  // namespace

void baseLoad();   // п. 16.3, нижче

float rowKpa(uint8_t r) { return MAP16_VANKO_KPA0 + MAP16_VANKO_ADC[r] * MAP16_VANKO_KPA_PER_ADC; }
float rowMapV(uint8_t r) { return (rowKpa(r) - MAP_KPA_EST_OFFSET) / MAP_KPA_EST_SLOPE; }

uint16_t vankoMv(uint8_t r, uint8_t c) {
  // (K + 3) · 16 · 5000 / 4096 мВ, K = K10/10
  return static_cast<uint16_t>((VANKO_K10[r][c] + 30) * 16UL * 5000UL / 40960UL);
}

void begin() {
  for (uint8_t r = 0; r < MAP16_N; r++) s_row_v[r] = rowMapV(r);
  memset(s_cells, 0, sizeof(s_cells));
  Preferences p;
  for (uint8_t r = 0; r < MAP16_N; r++)
    for (uint8_t c = 0; c < MAP16_N; c++) s_work.mv[r][c] = WORK_EMPTY;
  if (p.begin("dmrvmap", true)) {
    static WorkSlot b;   // разово при старті
    const bool a_ok = readSlot(p, "wa", s_slot);
    const bool b_ok = readSlot(p, "wb", b);
    if (a_ok || b_ok) {
      const bool use_b = b_ok && (!a_ok || b.ver > s_slot.ver);
      const WorkSlot& s = use_b ? b : s_slot;
      memcpy(s_work.mv, s.mv, sizeof(s_work.mv));
      s_work_ver = s.ver;
      s_slot_last = use_b ? 1 : 0;
    }   // старий ключ «w» (до A/B) більше не читається: перехід відбувся 21.12.2026; saveWork() його прибирає
    const size_t len = p.getBytesLength("t");
    if (len == sizeof(Blob) && p.getBytes("t", &s_blob, sizeof(Blob)) == sizeof(Blob) && s_blob.magic == BLOB_MAGIC)
      memcpy(s_cells, s_blob.cells, sizeof(s_cells));
    else if (len) s_reset_notice = true;   // старий формат (дві карти) — почати з нуля (рішення власника 19.12)
    p.end();
    if (s_reset_notice && p.begin("dmrvmap", false)) {   // прибрати старий блоб, щоб повідомлення було один раз
      p.remove("t");
      p.end();
    }
  }
  for (uint8_t m = 0; m < MAP16_MAPS; m++)
    for (uint8_t r = 0; r < MAP16_N; r++)
      for (uint8_t c = 0; c < MAP16_N; c++) s_mean[m][r][c] = s_cells[m][r][c].mean_mv;
  s_saved_crc = workCrc();
  baseLoad();
}

bool resetNotice() { return s_reset_notice; }
void resetNoticeShown() { s_reset_notice = false; }

void onSample(float rpm, float map_v, float ref_v, bool ok, uint32_t now_ms) {
  if (!ok) return;   // збій читання — пропускаємо кадр; вікно скидається, лише якщо збої тривали довше MAP16_GAP_MS
  if (s_raw_fill && now_ms - s_last_ms > MAP16_GAP_MS) restartWindow();
  // Проріджування за розкладом: один кадр на MAP16_FRAME_MS (на 200 Гц — кожен 4-й); пачки записів після
  // затримки циклу не губляться, бо розклад «наздоганяє».
  if (s_raw_fill && static_cast<int32_t>(now_ms - s_next_ms) < 0) return;
  s_next_ms = (s_raw_fill && now_ms - s_next_ms < MAP16_GAP_MS) ? s_next_ms + MAP16_FRAME_MS : now_ms + MAP16_FRAME_MS;
  s_last_ms = now_ms;
  if (rpm < MAP16_MIN_RPM) { restartWindow(); return; }

  s_raw_map[s_raw_head] = map_v;
  s_raw_ref[s_raw_head] = ref_v;
  s_raw_rpm[s_raw_head] = rpm;
  s_raw_head = (s_raw_head + 1) % W;
  if (s_raw_fill < W) s_raw_fill++;
  if (s_raw_fill < W) return;

  // Медіана вікна — значення для запису на HALF_WIN кадрів раніше (центр вікна).
  const float m_map = median(s_raw_map);
  const float m_ref = median(s_raw_ref);
  const float m_rpm = median(s_raw_rpm);
  constexpr int8_t m = COLLECTED_MAP;
  s_cur_r = nearestRow(m_map);
  s_cur_c = nearestCol(m_rpm);
  s_cur_v = m_map;
  s_cur_rpm = m_rpm;
  s_cur_m = m;

  s_h_map[s_h_head] = m_map;
  s_h_ref[s_h_head] = m_ref;
  s_h_rpm[s_h_head] = m_rpm;
  const uint8_t newest = s_h_head;
  s_h_head = (s_h_head + 1) % W;
  if (s_h_fill < W) s_h_fill++;
  if (s_h_fill < W) return;

  // Сталий режим: медіана ДАД за ±HALF_WIN кадрів від середини історії майже не змінилась.
  const uint8_t oldest = s_h_head;                       // найстаріший елемент історії
  const uint8_t mid = (newest + W - MAP16_HALF_WIN) % W;
  if (fabsf(s_h_map[newest] - s_h_map[oldest]) >= MAP16_STABLE_V) return;

  const int8_t r = nearestRow(s_h_map[mid]);
  const int8_t c = nearestCol(s_h_rpm[mid]);
  const float mv = s_h_ref[mid] * 1000.0f;
  portENTER_CRITICAL(&s_mux);
  Cell& cell = s_cells[m][r][c];
  float& mean = s_mean[m][r][c];
  if (cell.n == 0) {
    mean = mv;
    cell.min_mv = toMv(s_h_ref[mid]);
    cell.max_mv = cell.min_mv;
  } else {
    const uint16_t w = cell.n < MAP16_AVG_CAP ? cell.n + 1 : MAP16_AVG_CAP;
    mean += (mv - mean) / w;
    const uint16_t x = toMv(s_h_ref[mid]);
    if (x < cell.min_mv) cell.min_mv = x;
    if (x > cell.max_mv) cell.max_mv = x;
  }
  if (cell.n < 65535) cell.n++;
  cell.mean_mv = toMv(mean / 1000.0f);
  s_dirty = true;
  portEXIT_CRITICAL(&s_mux);
}

void snapshot(uint8_t m, Cell out[MAP16_N][MAP16_N], int8_t& cur_r, int8_t& cur_c, int8_t& cur_map) {
  if (m >= MAP16_MAPS) m = COLLECTED_MAP;
  portENTER_CRITICAL(&s_mux);
  memcpy(out, s_cells[m], sizeof(s_cells[m]));
  cur_r = s_cur_r;
  cur_c = s_cur_c;
  cur_map = s_cur_m;
  portEXIT_CRITICAL(&s_mux);
}

namespace {
void save() {
  s_blob.magic = BLOB_MAGIC;
  portENTER_CRITICAL(&s_mux);
  memcpy(s_blob.cells, s_cells, sizeof(s_cells));
  s_dirty = false;
  portEXIT_CRITICAL(&s_mux);
  sampler::NvsMark nvs_mark;   // запис у flash зупиняє кеш обох ядер — рахуємо вплив на цикл G19
  Preferences p;
  bool ok = p.begin("dmrvmap", false);
  if (ok) {
    ok = p.putBytes("t", &s_blob, sizeof(Blob)) == sizeof(Blob);
    p.end();
  }
  s_save_failed = !ok;
  if (ok) s_saves++;
  else s_dirty = true;   // спробуємо наступного разу
}
}  // namespace

void service(uint32_t now_ms, bool allow_save, bool engine_running) {
  if (!s_dirty || !allow_save) return;
  if (engine_running && !sampler::nvsWriteAllowed()) return;   // п. 17.2: на ходу — лише холостий хід
  if (now_ms - s_last_save_ms < (engine_running ? MAP16_SAVE_RUN_MS : MAP16_SAVE_MS)) return;
  s_last_save_ms = now_ms;
  save();
}

void reset(uint8_t m) {
  if (m >= MAP16_MAPS) return;
  portENTER_CRITICAL(&s_mux);
  memset(s_cells[m], 0, sizeof(s_cells[m]));
  memset(s_mean[m], 0, sizeof(s_mean[m]));
  portEXIT_CRITICAL(&s_mux);
  save();
  s_last_save_ms = millis();
}

uint32_t workCrc() {
  bool any = false;
  for (uint8_t r = 0; r < MAP16_N && !any; r++)
    for (uint8_t c = 0; c < MAP16_N; c++)
      if (s_work.mv[r][c] != WORK_EMPTY) { any = true; break; }
  if (!any) return 0;
  return ~crc32(reinterpret_cast<const uint8_t*>(s_work.mv), sizeof(s_work.mv));   // ESP32 — little-endian
}

uint16_t workCell(uint8_t r, uint8_t c) { return s_work.mv[r][c]; }

void cellPos(float map_v, float rpm, uint8_t& r0, uint8_t& c0, float& fr, float& fc) {
  // Осі: s_row_v (наша напруга ДАД рядків, зростає) і MAP16_RPM; поза сіткою — крайній вузол.
  r0 = 0; c0 = 0; fr = 0; fc = 0;
  if (map_v >= s_row_v[MAP16_N - 1]) { r0 = MAP16_N - 2; fr = 1; }
  else if (map_v > s_row_v[0]) {
    while (r0 < MAP16_N - 2 && map_v > s_row_v[r0 + 1]) r0++;
    fr = (map_v - s_row_v[r0]) / (s_row_v[r0 + 1] - s_row_v[r0]);
  }
  if (rpm >= MAP16_RPM[MAP16_N - 1]) { c0 = MAP16_N - 2; fc = 1; }
  else if (rpm > MAP16_RPM[0]) {
    while (c0 < MAP16_N - 2 && rpm > MAP16_RPM[c0 + 1]) c0++;
    fc = (rpm - MAP16_RPM[c0]) / static_cast<float>(MAP16_RPM[c0 + 1] - MAP16_RPM[c0]);
  }
}

bool currentPos(uint8_t& r0, uint8_t& c0, float& fr, float& fc) {
  if (s_cur_r < 0) return false;
  cellPos(s_cur_v, s_cur_rpm, r0, c0, fr, fc);
  return true;
}

bool workLookup(float map_v, float rpm, uint16_t& mv) {
  uint8_t r0, c0;
  float fr, fc;
  cellPos(map_v, rpm, r0, c0, fr, fc);
  float acc = 0;
  for (uint8_t dr = 0; dr < 2; dr++)
    for (uint8_t dc = 0; dc < 2; dc++) {
      const float w = (dr ? fr : 1 - fr) * (dc ? fc : 1 - fc);
      if (w <= 0) continue;
      const uint16_t v = s_work.mv[r0 + dr][c0 + dc];   // uint16 — читання атомарне
      if (v == WORK_EMPTY) return false;
      acc += w * v;
    }
  mv = static_cast<uint16_t>(acc + 0.5f);
  return true;
}
void workSetCell(uint8_t r, uint8_t c, uint16_t mv) { s_work.mv[r][c] = mv; }   // uint16 — запис атомарний
bool workSave() { return saveWork(); }
uint32_t workVersion() { return s_work_ver; }
uint32_t workSavedCrc() { return s_saved_crc; }
uint32_t workSaveCount() { return s_work_saves; }

bool baseSave();

bool workBackup(uint32_t epoch_s, const uint16_t* src) {
  sampler::NvsMark nvs_mark;   // запис у flash зупиняє кеш обох ядер — рахуємо вплив на цикл G19
  Preferences p;
  if (!p.begin("dmrvmap", false)) return false;
  uint32_t top = 0;
  uint8_t slot = 0;
  char k[3];
  for (uint8_t i = 0; i < OL_BACKUPS; i++) {
    backupKey(i, k);
    if (p.getBytesLength(k) == sizeof(Backup) && p.getBytes(k, &s_bk, sizeof(s_bk)) == sizeof(s_bk) &&
        s_bk.magic == BACKUP_MAGIC && s_bk.num >= top) top = s_bk.num;
  }
  s_bk.magic = BACKUP_MAGIC;
  s_bk.num = top + 1;
  s_bk.epoch_s = epoch_s;
  s_bk.map_crc = src ? ~crc32(reinterpret_cast<const uint8_t*>(src), sizeof(s_bk.mv)) : workCrc();
  memcpy(s_bk.mv, src ? src : &s_work.mv[0][0], sizeof(s_bk.mv));
  slot = s_bk.num % OL_BACKUPS;
  backupKey(slot, k);
  const bool ok = p.putBytes(k, &s_bk, sizeof(s_bk)) == sizeof(s_bk);
  p.end();
  return ok;
}

bool workRestorePrevious() {
  sampler::NvsMark nvs_mark;   // запис у flash зупиняє кеш обох ядер — рахуємо вплив на цикл G19
  Preferences p;
  if (!p.begin("dmrvmap", false)) return false;
  int8_t best = -1;
  uint32_t top = 0;
  char k[3];
  for (uint8_t i = 0; i < OL_BACKUPS; i++) {
    backupKey(i, k);
    if (p.getBytesLength(k) == sizeof(Backup) && p.getBytes(k, &s_bk, sizeof(s_bk)) == sizeof(s_bk) &&
        s_bk.magic == BACKUP_MAGIC && s_bk.num >= top) { top = s_bk.num; best = i; }
  }
  if (best < 0) { p.end(); return false; }
  backupKey(best, k);
  p.getBytes(k, &s_bk, sizeof(s_bk));
  p.remove(k);   // наступне «Повернути» візьме ще старішу
  p.end();
  memcpy(s_work.mv, s_bk.mv, sizeof(s_work.mv));
  const bool ok = saveWork();
  baseSave();
  return ok;
}

void printBackupsJson(Print& out) {
  out.print("[");
  Preferences p;
  bool first = true;
  if (p.begin("dmrvmap", true)) {
    char k[3];
    for (uint8_t i = 0; i < OL_BACKUPS; i++) {
      backupKey(i, k);
      if (p.getBytesLength(k) == sizeof(Backup) && p.getBytes(k, &s_bk, sizeof(s_bk)) == sizeof(s_bk) &&
          s_bk.magic == BACKUP_MAGIC) {
        out.printf("%s{\"num\":%lu,\"time\":%lu,\"crc\":\"%08lX\"}", first ? "" : ",",
                   static_cast<unsigned long>(s_bk.num), static_cast<unsigned long>(s_bk.epoch_s),
                   static_cast<unsigned long>(s_bk.map_crc));
        first = false;
      }
    }
    p.end();
  }
  out.print("]");
}

void workSnapshot(uint16_t out[MAP16_N][MAP16_N]) { memcpy(out, s_work.mv, sizeof(s_work.mv)); }

// П. 16.3 (23.12.2026): основа — карта, яку залив власник (імпорт, «Заповнити із зібраної», очищення,
// «Повернути попередню версію»). Від неї рахується сумарна межа онлайн-навчання (OL_TOTAL_LIMIT_MV).
constexpr uint32_t BASE_MAGIC = 0x4D314253;
struct BaseBlob { uint32_t magic; uint16_t mv[MAP16_N][MAP16_N]; };
BaseBlob s_base{};

bool baseSave() {
  s_base.magic = BASE_MAGIC;
  memcpy(s_base.mv, s_work.mv, sizeof(s_base.mv));
  sampler::NvsMark nvs_mark;
  Preferences p;
  bool ok = p.begin("dmrvmap", false);
  if (ok) {
    ok = p.putBytes("wbase", &s_base, sizeof(s_base)) == sizeof(s_base);
    p.end();
  }
  return ok;
}

void baseLoad() {
  Preferences p;
  bool ok = false;
  if (p.begin("dmrvmap", true)) {
    ok = p.getBytesLength("wbase") == sizeof(BaseBlob) && p.getBytes("wbase", &s_base, sizeof(s_base)) == sizeof(s_base) &&
         s_base.magic == BASE_MAGIC;
    p.end();
  }
  if (!ok) baseSave();   // перший старт із цією прошивкою: основа = поточна робоча карта
}

uint16_t workBase(uint8_t r, uint8_t c) { return s_base.mv[r][c]; }

bool workSet(const uint16_t in[MAP16_N][MAP16_N]) {
  memcpy(s_work.mv, in, sizeof(s_work.mv));
  const bool ok = saveWork();
  baseSave();
  return ok;
}

CellGrid& scratch() {
  static CellGrid g;
  return g;
}

MvGrid& scratchMv() {
  static MvGrid g;
  return g;
}

bool workSeedFromCollected(uint16_t min_frames) {
  CellGrid& warm = scratch();   // svc; зібрана карта
  int8_t r0, c0, m0;
  snapshot(COLLECTED_MAP, warm, r0, c0, m0);
  for (uint8_t r = 0; r < MAP16_N; r++)
    for (uint8_t c = 0; c < MAP16_N; c++)
      s_work.mv[r][c] = warm[r][c].n >= min_frames ? warm[r][c].mean_mv : vankoMv(r, c);
  const bool ok = saveWork();
  baseSave();
  return ok;
}

bool workClear() {
  for (uint8_t r = 0; r < MAP16_N; r++)
    for (uint8_t c = 0; c < MAP16_N; c++) s_work.mv[r][c] = WORK_EMPTY;
  const bool ok = saveWork();
  baseSave();
  return ok;
}

uint32_t savedCount() { return s_saves; }
bool saveFailed() { return s_save_failed; }

}  // namespace map16
