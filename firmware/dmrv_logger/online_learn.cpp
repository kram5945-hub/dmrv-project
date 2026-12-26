// online_learn.cpp — див. online_learn.h. Пункти — з завдання власника (крок 4).
#include "online_learn.h"
#include "boot_info.h"
#include "config.h"
#include "map16.h"
#include "settings.h"
#include "sampler.h"
#include "g19_output.h"
#include <Preferences.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <math.h>
#include <string.h>
#include <time.h>

namespace olearn {
namespace {

constexpr uint16_t NODES = MAP16_N * MAP16_N;
constexpr float FRAME_S = OL_FRAME_MS / 1000.0f;

struct Frame {
  float kpa;
  float rpm;
  float mv;
};
QueueHandle_t s_q = nullptr;

// Лічильники (п. 2: причини пропуску — у status).
struct Counters {
  uint32_t frames, skip_ecu, skip_g19map, skip_bypass, skip_flags, skip_rpm, skip_ref, skip_hold, skip_steady, skip_queue;
  uint32_t updates, limit, order, sigma, empty, masked;
};
volatile Counters s_cnt{};

// --- Ядро 1: кадри ---
constexpr uint8_t FS = OL_FRAME_SAMPLES;
float s_fm[FS], s_fr[FS], s_fu[FS];
uint8_t s_fn = 0;
bool s_fbad = false;
uint32_t s_frame_start = 0, s_next_ms = 0, s_last_ms = 0;
uint32_t s_rpm_since = 0, s_hold_until = 0;
constexpr uint8_t HN = (OL_STEADY_MS + OL_FRAME_MS - 1) / OL_FRAME_MS + 1;   // кадрів у вікні сталості (0,5 с → 4)
float s_hm[HN], s_hr[HN];
uint8_t s_hn = 0, s_hh = 0;

float median(float* a, uint8_t n) {
  for (uint8_t i = 1; i < n; i++) {
    const float x = a[i];
    int8_t j = static_cast<int8_t>(i) - 1;
    while (j >= 0 && a[j] > x) { a[j + 1] = a[j]; j--; }
    a[j + 1] = x;
  }
  return (n & 1) ? a[n / 2] : 0.5f * (a[n / 2 - 1] + a[n / 2]);
}

void restart() { s_fn = 0; s_fbad = false; s_hn = 0; s_hh = 0; }

// --- Ядро 0: вузли ---
struct Acc { float sw, swu, swu2, swdt; };   // з 23.12.2026 swu/swu2 — по похибці e, не по напрузі
struct CellStat { uint16_t upd; int16_t total_mv; uint32_t time_s; };   // п. 11: від скидання лічильників
constexpr uint32_t STAT_MAGIC = 0x4F4C5301;
struct StatBlob { uint32_t magic; CellStat c[NODES]; };
Acc* s_acc = nullptr;              // 4 КБ — лише коли навчання ввімкнено
StatBlob* s_stat = nullptr;        // 2 КБ
uint16_t* s_trip_start = nullptr;  // 512 Б: значення комірок на початку поїздки
uint16_t* s_trip_upd = nullptr;    // 512 Б: оновлень за поїздку
bool s_trip_started = false, s_backed_up = false, s_dirty = false, s_need_backup = false;
uint32_t s_last_save = 0;
bool s_was_running = false;
uint8_t s_mask[NODES / 8];

bool alloc() {
  if (s_acc) return true;
  s_acc = static_cast<Acc*>(calloc(NODES, sizeof(Acc)));
  s_stat = static_cast<StatBlob*>(calloc(1, sizeof(StatBlob)));
  s_trip_start = static_cast<uint16_t*>(calloc(NODES, sizeof(uint16_t)));
  s_trip_upd = static_cast<uint16_t*>(calloc(NODES, sizeof(uint16_t)));
  if (!s_acc || !s_stat || !s_trip_start || !s_trip_upd) {
    free(s_acc); free(s_stat); free(s_trip_start); free(s_trip_upd);
    s_acc = nullptr; s_stat = nullptr; s_trip_start = nullptr; s_trip_upd = nullptr;
    return false;
  }
  Preferences p;
  if (p.begin("dmrvmap", true)) {
    if (p.getBytesLength("ls") != sizeof(StatBlob) || p.getBytes("ls", s_stat, sizeof(StatBlob)) != sizeof(StatBlob) ||
        s_stat->magic != STAT_MAGIC)
      memset(s_stat, 0, sizeof(StatBlob));
    p.end();
  }
  s_stat->magic = STAT_MAGIC;
  return true;
}

bool masked(uint16_t i) { return s_mask[i >> 3] & (1u << (i & 7)); }

uint32_t epochS() {
  const time_t t = time(nullptr);
  return t >= 1700000000 ? static_cast<uint32_t>(t) : 0;
}

bool s_stat_dirty = false;

// Лічильники вузлів (2 КБ) — лише коли двигун стоїть або навчання вимкнули: менше записів у flash на ходу.
void saveStats() {
  if (!s_stat_dirty || !s_stat) return;
  boot_info::mark("nvsS");
  sampler::NvsMark nvs_mark;   // запис у flash зупиняє кеш обох ядер — рахуємо вплив на цикл G19
  Preferences p;
  if (p.begin("dmrvmap", false)) {
    if (p.putBytes("ls", s_stat, sizeof(StatBlob)) == sizeof(StatBlob)) s_stat_dirty = false;
    p.end();
  }
}

void save() {
  if (!s_dirty) return;
  if (s_need_backup && s_trip_start) {   // попередня версія = карта на початку поїздки
    map16::workBackup(epochS(), s_trip_start);
    s_backed_up = true;
    s_need_backup = false;
  }
  if (map16::workSave()) {
    s_dirty = false;
  }
}

// Білінійні ваги по осі: індекс нижнього вузла і вага верхнього (0..1).
void axis(float x, const float* nodes, uint8_t& i0, float& f) {
  if (x <= nodes[0]) { i0 = 0; f = 0; return; }
  if (x >= nodes[MAP16_N - 1]) { i0 = MAP16_N - 2; f = 1; return; }
  uint8_t i = 0;
  while (i < MAP16_N - 2 && x > nodes[i + 1]) i++;
  i0 = i;
  f = (x - nodes[i]) / (nodes[i + 1] - nodes[i]);
}

void tryUpdate(uint8_t r, uint8_t c) {
  const uint16_t i = r * MAP16_N + c;
  Acc& a = s_acc[i];
  if (a.swdt < OL_NODE_WDT_S) return;
  // П. 16.3 (23.12.2026): накопичується ПОХИБКА карти в точці кадру (рідний ДМРВ − інтерполяція з 4 комірок),
  // а не сама напруга: кадр далеко від вузла на схилі карти більше не тягне комірку до чужого значення.
  const float mean = a.swu / a.sw;   // середня похибка, мВ
  const float var = a.swu2 / a.sw - mean * mean;
  const float sigma = var > 0 ? sqrtf(var) : 0;
  a = Acc{};
  if (sigma > OL_SIGMA_MAX_MV) { s_cnt.sigma = s_cnt.sigma + 1; return; }
  const uint16_t old = map16::workCell(r, c);
  if (old == map16::WORK_EMPTY) { s_cnt.empty = s_cnt.empty + 1; return; }   // п. 5: порожні не чіпати
  if (masked(i)) { s_cnt.masked = s_cnt.masked + 1; return; }
  int32_t d = lroundf(OL_K * mean);
  if (d > OL_STEP_MAX_MV) d = OL_STEP_MAX_MV;
  if (d < -OL_STEP_MAX_MV) d = -OL_STEP_MAX_MV;
  if (!d) return;
  // п. 6: межа за поїздку.
  const int32_t lo = static_cast<int32_t>(s_trip_start[i]) - OL_TRIP_LIMIT_MV;
  const int32_t hi = static_cast<int32_t>(s_trip_start[i]) + OL_TRIP_LIMIT_MV;
  int32_t nv = old + d;
  if (nv > hi) nv = hi;
  if (nv < lo) nv = lo;
  // П. 16.3: і сумарно від основи, залитої власником (не лише за поїздку).
  {
    const uint16_t base = map16::workBase(r, c);
    if (base != map16::WORK_EMPTY) {
      if (nv > base + OL_TOTAL_LIMIT_MV) nv = base + OL_TOTAL_LIMIT_MV;
      if (nv < static_cast<int32_t>(base) - OL_TOTAL_LIMIT_MV) nv = static_cast<int32_t>(base) - OL_TOTAL_LIMIT_MV;
    }
  }
  if (nv < OL_CELL_MIN_MV) nv = OL_CELL_MIN_MV;
  if (nv > OL_CELL_MAX_MV) nv = OL_CELL_MAX_MV;
  if (nv == old) { s_cnt.limit = s_cnt.limit + 1; return; }
  // п. 6: порядок за тиском (ті самі оберти).
  if (r > 0) {
    const uint16_t lower = map16::workCell(r - 1, c);
    if (lower != map16::WORK_EMPTY && nv < static_cast<int32_t>(lower) - OL_ORDER_TOL_MV) { s_cnt.order = s_cnt.order + 1; return; }
  }
  if (r + 1 < MAP16_N) {
    const uint16_t upper = map16::workCell(r + 1, c);
    if (upper != map16::WORK_EMPTY && nv > static_cast<int32_t>(upper) + OL_ORDER_TOL_MV) { s_cnt.order = s_cnt.order + 1; return; }
  }
  // п. 10: перед першою зміною в поїздці — попередню карту в резервні.
  // Резервна копія карти на початок поїздки — при першому збереженні (п. 17.2: не пишемо NVS посеред руху).
  s_need_backup = !s_backed_up;
  map16::workSetCell(r, c, static_cast<uint16_t>(nv));
  s_dirty = true;
  s_cnt.updates = s_cnt.updates + 1;
  CellStat& st = s_stat->c[i];
  if (st.upd < 65535) st.upd++;
  st.total_mv = static_cast<int16_t>(constrain(st.total_mv + (nv - old), -32000, 32000));
  st.time_s = epochS();
  s_stat_dirty = true;
  if (s_trip_upd[i] < 65535) s_trip_upd[i]++;
}

void learn(const Frame& f) {
  if (!s_trip_started) {   // п. 6: значення на початку поїздки (від подачі живлення)
    for (uint8_t r = 0; r < MAP16_N; r++)
      for (uint8_t c = 0; c < MAP16_N; c++) s_trip_start[r * MAP16_N + c] = map16::workCell(r, c);
    s_trip_started = true;
  }
  static float rows[MAP16_N], cols[MAP16_N];
  static bool axes = false;
  if (!axes) {
    for (uint8_t i = 0; i < MAP16_N; i++) { rows[i] = map16::rowKpa(i); cols[i] = MAP16_RPM[i]; }
    axes = true;
  }
  uint8_t r0, c0;
  float fr, fc;
  axis(f.kpa, rows, r0, fr);
  axis(f.rpm, cols, c0, fc);
  // Прогноз карти в точці кадру: потрібні всі 4 комірки (порожня поруч — кадр пропускається).
  float pred = 0;
  for (uint8_t dr = 0; dr < 2; dr++)
    for (uint8_t dc = 0; dc < 2; dc++) {
      const float w = (dr ? fr : 1 - fr) * (dc ? fc : 1 - fc);
      if (w <= 0) continue;
      const uint16_t v = map16::workCell(r0 + dr, c0 + dc);
      if (v == map16::WORK_EMPTY) { s_cnt.empty = s_cnt.empty + 1; return; }
      pred += w * v;
    }
  const float e = f.mv - pred;
  for (uint8_t dr = 0; dr < 2; dr++)
    for (uint8_t dc = 0; dc < 2; dc++) {
      const float w = (dr ? fr : 1 - fr) * (dc ? fc : 1 - fc);
      if (w < OL_MIN_W) continue;   // п. 16.3: далекий від вузла кадр вузол не вчить
      const uint8_t r = r0 + dr, c = c0 + dc;
      Acc& a = s_acc[r * MAP16_N + c];
      a.sw += w;
      a.swu += w * e;
      a.swu2 += w * e * e;
      a.swdt += w * FRAME_S;
      tryUpdate(r, c);
    }
}

}  // namespace

void begin() {
  memset(s_mask, 0, sizeof(s_mask));
  Preferences p;
  if (p.begin("dmrvmap", true)) {
    if (p.getBytesLength("om") == sizeof(s_mask)) p.getBytes("om", s_mask, sizeof(s_mask));
    p.end();
  }
  s_q = xQueueCreate(16, sizeof(Frame));
}

bool onSample(float rpm, float map_v, float ref_v, uint8_t flags, uint32_t now_ms) {
  if (!settings::onlineLearnOn() || !s_q) return false;   // п. 1: вимкнено — нічого не накопичується
  if (s_last_ms && now_ms - s_last_ms > OL_FRAME_MS) restart();   // пауза (запис flash тощо)
  s_last_ms = now_ms;
  // п. 2: 3 с після виходу обертів за 300.
  if (rpm < OL_MIN_RPM) s_rpm_since = 0;
  else if (!s_rpm_since) s_rpm_since = now_ms ? now_ms : 1;
  if (flags & (FLAG_MAP_ADC_ERR | FLAG_REF_ADC_ERR)) s_fbad = true;
  // Проріджування: одне значення на OL_FRAME_MS / OL_FRAME_SAMPLES.
  if (s_fn && static_cast<int32_t>(now_ms - s_next_ms) < 0) return false;
  if (!s_fn) s_frame_start = now_ms;
  s_next_ms = now_ms + OL_FRAME_MS / FS;
  if (!(flags & (FLAG_MAP_ADC_ERR | FLAG_REF_ADC_ERR))) {
    s_fm[s_fn] = map_v;
    s_fr[s_fn] = rpm;
    s_fu[s_fn] = ref_v * 1000.0f;
    s_fn++;
  }
  if (s_fn < FS && now_ms - s_frame_start < OL_FRAME_MS) return false;
  // Кадр готовий (п. 3): медіани за 0,2 с.
  const uint8_t n = s_fn;
  const bool bad = s_fbad || n < FS / 2;
  s_fn = 0;
  s_fbad = false;
  if (bad) { s_cnt.skip_flags = s_cnt.skip_flags + 1; s_hn = 0; return false; }
  const float m_map = median(s_fm, n), m_rpm = median(s_fr, n), m_ref = median(s_fu, n);
  const uint8_t prev = (s_hh + HN - 1) % HN;
  if (s_hn && fabsf(m_map - s_hm[prev]) / FRAME_S > OL_DUDT_V_PER_S) s_hold_until = now_ms + OL_HOLD_MS;
  s_hm[s_hh] = m_map;
  s_hr[s_hh] = m_rpm;
  s_hh = (s_hh + 1) % HN;
  if (s_hn < HN) s_hn++;
  s_cnt.frames = s_cnt.frames + 1;
  if (settings::ecuSrc() != 1) { s_cnt.skip_ecu = s_cnt.skip_ecu + 1; return false; }
  // Власник 21.12.2026: у режимі «G19 з робочої карти» навчання не працює.
  if (g19::mapActive()) { s_cnt.skip_g19map = s_cnt.skip_g19map + 1; return false; }
  if (g19::bypassActive()) { s_cnt.skip_bypass = s_cnt.skip_bypass + 1; return false; }
  if (!s_rpm_since || now_ms - s_rpm_since < OL_RPM_SETTLE_MS) { s_cnt.skip_rpm = s_cnt.skip_rpm + 1; return false; }
  if (m_ref < OL_REF_MIN_MV || m_ref > OL_REF_MAX_MV) { s_cnt.skip_ref = s_cnt.skip_ref + 1; return false; }
  if (static_cast<int32_t>(now_ms - s_hold_until) < 0) { s_cnt.skip_hold = s_cnt.skip_hold + 1; return false; }
  // Сталий режим за останні 0,5 с.
  bool steady = s_hn >= HN;
  if (steady) {
    float mn = s_hm[0], mx = s_hm[0], rn = s_hr[0], rx = s_hr[0];
    for (uint8_t i = 1; i < HN; i++) {
      mn = fminf(mn, s_hm[i]); mx = fmaxf(mx, s_hm[i]);
      rn = fminf(rn, s_hr[i]); rx = fmaxf(rx, s_hr[i]);
    }
    steady = mx - mn <= OL_STEADY_MAP_V && rx - rn <= OL_STEADY_RPM_REL * rn;
  }
  if (!steady) { s_cnt.skip_steady = s_cnt.skip_steady + 1; return false; }
  const Frame f{MAP_KPA_EST_OFFSET + MAP_KPA_EST_SLOPE * m_map, m_rpm, m_ref};
  if (xQueueSend(s_q, &f, 0) != pdTRUE) { s_cnt.skip_queue = s_cnt.skip_queue + 1; return false; }
  return true;
}

void service(uint32_t now_ms) {
  if (!s_q) return;
  Frame f;
  if (!settings::onlineLearnOn()) {
    while (xQueueReceive(s_q, &f, 0) == pdTRUE) {}
    save();   // зміни, зроблені до вимкнення
    saveStats();
    return;
  }
  if (!alloc()) { while (xQueueReceive(s_q, &f, 0) == pdTRUE) {} return; }
  while (xQueueReceive(s_q, &f, 0) == pdTRUE) learn(f);
  // п. 9: раз на ol_save_min хв, лише при змінах; і коли двигун заглух, а плата ще живлена.
  const bool running = sampler::engineRunning();
  const bool stopped = s_was_running && !running;
  s_was_running = running;
  const uint32_t period = static_cast<uint32_t>(settings::get().ol_save_min) * 60000UL;
  if (s_dirty && (stopped || now_ms - s_last_save >= period) && sampler::nvsWriteAllowed()) {
    s_last_save = now_ms;
    save();
  }
  if (stopped || !running) saveStats();   // лічильники — лише на зупиненому двигуні
}

bool setOn(bool v) {
  settings::Net n = settings::get();
  if (n.ol_on != v) {
    n.ol_on = v;
    settings::set(n);
  }
  return settings::onlineLearnOn();
}

bool on() { return settings::onlineLearnOn(); }

bool setMaskHex(const char* hex) {
  if (!hex || strlen(hex) != 2 * sizeof(s_mask)) return false;
  uint8_t m[sizeof(s_mask)];
  for (size_t i = 0; i < sizeof(m); i++) {
    char b[3] = {hex[2 * i], hex[2 * i + 1], 0};
    char* e;
    const long v = strtol(b, &e, 16);
    if (*e) return false;
    m[i] = static_cast<uint8_t>(v);
  }
  if (!memcmp(m, s_mask, sizeof(m))) return true;   // без змін — flash не чіпаємо
  memcpy(s_mask, m, sizeof(m));
  sampler::NvsMark nvs_mark;   // запис у flash зупиняє кеш обох ядер — рахуємо вплив на цикл G19
  Preferences p;
  if (!p.begin("dmrvmap", false)) return false;
  const bool ok = p.putBytes("om", s_mask, sizeof(s_mask)) == sizeof(s_mask);
  p.end();
  return ok;
}

void maskHex(char out[65]) {
  for (size_t i = 0; i < sizeof(s_mask); i++) snprintf(out + 2 * i, 3, "%02X", s_mask[i]);
}

void resetCounters() {
  if (!alloc()) return;
  memset(s_stat->c, 0, sizeof(s_stat->c));
  sampler::NvsMark nvs_mark;   // запис у flash зупиняє кеш обох ядер — рахуємо вплив на цикл G19
  Preferences p;
  if (p.begin("dmrvmap", false)) {
    p.putBytes("ls", s_stat, sizeof(StatBlob));
    p.end();
  }
}

bool restorePrevious() {
  save();   // спершу зберегти навчене (воно ж стане поточною версією в слотах)
  const bool ok = map16::workRestorePrevious();
  if (ok && s_trip_start)   // межа поїздки — від відновленої карти
    for (uint8_t r = 0; r < MAP16_N; r++)
      for (uint8_t c = 0; c < MAP16_N; c++) s_trip_start[r * MAP16_N + c] = map16::workCell(r, c);
  return ok;
}

void printJson(Print& out, bool with_cells) {
  char mh[65];
  maskHex(mh);
  out.printf("{\"on\":%s,\"k\":%.2f,\"step_mv\":%d,\"trip_limit_mv\":%d,\"save_min\":%u,\"frames\":%lu,"
             "\"skip\":{\"ecu\":%lu,\"g19map\":%lu,\"bypass\":%lu,\"flags\":%lu,\"rpm\":%lu,\"ref\":%lu,\"hold\":%lu,\"steady\":%lu,"
             "\"queue\":%lu},\"updates\":%lu,\"limit\":%lu,\"order\":%lu,\"sigma\":%lu,\"empty\":%lu,\"masked\":%lu,"
             "\"nvs_writes\":%lu,\"ver\":%lu,\"crc\":\"%08lX\",\"mask\":\"%s\",\"backups\":",
             on() ? "true" : "false", OL_K, OL_STEP_MAX_MV, OL_TRIP_LIMIT_MV,
             static_cast<unsigned>(settings::get().ol_save_min), static_cast<unsigned long>(s_cnt.frames),
             static_cast<unsigned long>(s_cnt.skip_ecu), static_cast<unsigned long>(s_cnt.skip_g19map),
             static_cast<unsigned long>(s_cnt.skip_bypass),
             static_cast<unsigned long>(s_cnt.skip_flags), static_cast<unsigned long>(s_cnt.skip_rpm),
             static_cast<unsigned long>(s_cnt.skip_ref), static_cast<unsigned long>(s_cnt.skip_hold),
             static_cast<unsigned long>(s_cnt.skip_steady), static_cast<unsigned long>(s_cnt.skip_queue),
             static_cast<unsigned long>(s_cnt.updates), static_cast<unsigned long>(s_cnt.limit),
             static_cast<unsigned long>(s_cnt.order), static_cast<unsigned long>(s_cnt.sigma),
             static_cast<unsigned long>(s_cnt.empty), static_cast<unsigned long>(s_cnt.masked),
             static_cast<unsigned long>(map16::workSaveCount()), static_cast<unsigned long>(map16::workVersion()),
             static_cast<unsigned long>(map16::workCrc()), mh);
  map16::printBackupsJson(out);
  if (with_cells) {
    // На вузол: [оновлень за поїздку, зміна мВ за поїздку, оновлень від скидання, зміна мВ від скидання, час].
    out.print(",\"cells\":[");
    for (uint16_t i = 0; i < NODES; i++) {
      const uint16_t cur = map16::workCell(i / MAP16_N, i % MAP16_N);
      const int trip = (s_trip_start && s_trip_started && cur != map16::WORK_EMPTY && s_trip_start[i] != map16::WORK_EMPTY)
                           ? static_cast<int>(cur) - s_trip_start[i] : 0;
      const CellStat st = s_stat ? s_stat->c[i] : CellStat{};
      out.printf("%s[%u,%d,%u,%d,%lu]", i ? "," : "", s_trip_upd ? s_trip_upd[i] : 0, trip, st.upd, st.total_mv,
                 static_cast<unsigned long>(st.time_s));
    }
    out.print("]");
  }
  out.print("}");
}

}  // namespace olearn
