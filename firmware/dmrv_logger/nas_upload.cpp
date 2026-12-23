#include "nas_upload.h"
#include "boot_info.h"
#include <Preferences.h>
#include "sampler.h"
#include "map16.h"
#include "config.h"
#include "settings.h"
#include "home_net.h"
#include "flash_store.h"
#include "csv_export.h"
#include <WiFi.h>
#include <vector>
#include <array>
#include <cstdarg>
#include <algorithm>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

namespace nas {
namespace {

SemaphoreHandle_t g_mtx = nullptr;
Status g_st{};
volatile uint32_t g_next_try_ms = 0;
volatile bool g_retry_wait = false;
volatile bool g_clear_req = false;
volatile bool g_pause = false;   // оновлення прошивки — див. pauseForUpdate

void setState(const char* s) {
  xSemaphoreTake(g_mtx, portMAX_DELAY);
  strlcpy(g_st.state, s, sizeof(g_st.state));
  xSemaphoreGive(g_mtx);
}

void setPruneInfo(const char* fmt, ...) {
  char buf[96];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (!g_mtx) return;   // у Serial — окремий рядок англійською в місці виклику
  xSemaphoreTake(g_mtx, portMAX_DELAY);
  strlcpy(g_st.prune_info, buf, sizeof(g_st.prune_info));
  xSemaphoreGive(g_mtx);
}

void setError(const char* e) {
  xSemaphoreTake(g_mtx, portMAX_DELAY);
  strlcpy(g_st.last_err, e, sizeof(g_st.last_err));
  xSemaphoreGive(g_mtx);
}

int64_t nowEpochMs() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  if (tv.tv_sec < 1700000000) return 0;
  return static_cast<int64_t>(tv.tv_sec) * 1000 + tv.tv_usec / 1000;
}

// ---------------------------------------------------------------------------
// Мінімальний FTP-клієнт: керувальне з'єднання + пасивний режим для даних.
// ---------------------------------------------------------------------------
class Ftp {
public:
  char err[96] = "";
  char err_en[64] = "";   // те саме англійською для Serial

  bool open(const settings::Net& n) {
    boot_info::mark("nas:ftp");
    if (!ctrl_.connect(n.ftp_host, n.ftp_port, NAS_IO_TIMEOUT_MS)) return fail("NAS не відповідає (адреса/порт FTP)", "NAS not responding (FTP address/port)");
    // Що саме відповів NAS — у текст помилки (16.12.2026: «немає привітання», причину не видно).
    char t[200] = "";
    const uint32_t t0 = millis();
    const int g = reply(t, sizeof(t));
    if (g != 220) {
      char why[48];
      if (g) snprintf(why, sizeof(why), "%.40s", t);   // напр. «421 Too many connections»
      else if (!ctrl_.connected()) snprintf(why, sizeof(why), "NAS закрив з'єднання за %lu мс",
                                            static_cast<unsigned long>(millis() - t0));
      else snprintf(why, sizeof(why), "тиша %lu с", static_cast<unsigned long>(NAS_IO_TIMEOUT_MS / 1000));
      snprintf(err, sizeof(err), "NAS: немає привітання FTP (%s)", why);
      // для Serial — лише ASCII: код відповіді або причина англійською
      if (g) snprintf(err_en, sizeof(err_en), "no FTP greeting (reply %d)", g);
      else snprintf(err_en, sizeof(err_en), "no FTP greeting (%s)", ctrl_.connected() ? "timeout" : "closed by NAS");
      return false;
    }
    int c = cmd("USER %s", n.ftp_user);
    if (c == 331) c = cmd("PASS %s", n.ftp_pass);
    if (c != 230) return fail("NAS: невірний користувач або пароль FTP", "wrong FTP user or password");
    if (cmd("TYPE I") != 200) return fail("NAS: TYPE I відхилено", "TYPE I rejected");
    return cwdPath(n.ftp_dir);
  }

  // Передає дані: tmp_name — тимчасове ім'я, після 226 перейменовується в name.
  template <typename F>
  bool store(const char* tmp_name, const char* name, F writer) {
    IPAddress dip;
    uint16_t dport = 0;
    if (!pasv(dip, dport)) return false;
    WiFiClient data;
    if (!data.connect(dip, dport, NAS_IO_TIMEOUT_MS)) return fail("NAS: не вдалося відкрити канал даних", "failed to open data channel");
    const int c = cmd("STOR %s", tmp_name);
    if (c != 150 && c != 125) { data.stop(); return fail("NAS: запис файлу відхилено (права на папку?)", "file write rejected (folder permissions?)"); }
    BufferedPrint bp(data);
    const bool ok = writer(bp) && bp.flushAll();
    data.stop();
    const int done = reply();
    if (!ok) return fail("NAS: обрив під час передачі", "connection lost during transfer");
    if (done != 226 && done != 250) return fail("NAS не підтвердив отримання файлу", "NAS did not confirm the file");
    if (cmd("RNFR %s", tmp_name) != 350 || cmd("RNTO %s", name) != 250)
      return fail("NAS: не вдалося перейменувати файл", "failed to rename the file");
    return true;
  }

  // Імена файлів у поточній папці (NLST): visit(name) для кожного. Пам'ять не росте з кількістю
  // файлів — що зберігати, вирішує visit.
  template <typename V>
  bool list(V visit) {
    IPAddress dip;
    uint16_t dport = 0;
    if (!pasv(dip, dport)) return false;
    WiFiClient data;
    if (!data.connect(dip, dport, NAS_IO_TIMEOUT_MS)) return fail("NAS: не вдалося відкрити канал даних", "failed to open data channel");
    const int c = cmd("NLST");
    if (c != 150 && c != 125) { data.stop(); return fail("NAS: список файлів відхилено", "file list rejected"); }
    char line[96];
    size_t n = 0;
    const uint32_t t0 = millis();
    while (millis() - t0 < NAS_IO_TIMEOUT_MS) {
      if (!data.available()) {
        if (!data.connected()) break;
        vTaskDelay(pdMS_TO_TICKS(5));
        continue;
      }
      const char ch = static_cast<char>(data.read());
      if (ch == '\r') continue;
      if (ch != '\n') { if (n < sizeof(line) - 1) line[n++] = ch; continue; }
      line[n] = 0;
      n = 0;
      const char* base = strrchr(line, '/');   // деякі сервери віддають шлях
      base = base ? base + 1 : line;
      visit(base);
    }
    data.stop();
    const int done = reply();
    if (done != 226 && done != 250) return fail("NAS: список файлів не завершено", "file list not completed");
    return true;
  }

  bool remove(const char* name) { return cmd("DELE %s", name) == 250; }

  bool alive() { return ctrl_.connected(); }

  void close() {
    if (ctrl_.connected()) { send("QUIT"); reply(); }
    ctrl_.stop();
  }

private:
  WiFiClient ctrl_;

  // Буфер ~1,4 КБ: запис у WiFiClient дрібними шматками дуже повільний.
  class BufferedPrint : public Print {
  public:
    explicit BufferedPrint(WiFiClient& c) : c_(c) {}
    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t* p, size_t n) override {
      size_t done = 0;
      while (done < n && ok_) {
        const size_t k = min(n - done, sizeof(buf_) - len_);
        memcpy(buf_ + len_, p + done, k);
        len_ += k;
        done += k;
        if (len_ == sizeof(buf_)) flushAll();
      }
      return ok_ ? n : 0;
    }
    bool flushAll() {
      size_t off = 0;
      while (ok_ && off < len_) {
        const size_t w = c_.write(buf_ + off, len_ - off);
        if (w == 0) ok_ = false;
        off += w;
      }
      len_ = 0;
      return ok_;
    }
    bool ok() const { return ok_; }
  private:
    WiFiClient& c_;
    uint8_t buf_[1400];
    size_t len_ = 0;
    bool ok_ = true;
  };

  // m — для вебу (українською), en — для Serial (лише ASCII, рішення власника 16.12.2026).
  bool fail(const char* m, const char* en) {
    strlcpy(err, m, sizeof(err));
    strlcpy(err_en, en, sizeof(err_en));
    return false;
  }

  void send(const char* line) {
    ctrl_.print(line);
    ctrl_.print("\r\n");
  }

  int cmd(const char* fmt, ...) {
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    send(line);
    return reply();
  }

  // Читає відповідь (включно з багаторядковою «123-...» ... «123 ...»); повертає код або 0.
  int reply(char* text = nullptr, size_t tlen = 0) {
    char line[200];
    int code = 0;
    const uint32_t t0 = millis();
    while (millis() - t0 < NAS_IO_TIMEOUT_MS) {
      size_t n = 0;
      bool got = false;
      while (millis() - t0 < NAS_IO_TIMEOUT_MS) {
        if (!ctrl_.available()) {
          if (!ctrl_.connected()) return 0;
          vTaskDelay(pdMS_TO_TICKS(5));
          continue;
        }
        const char ch = static_cast<char>(ctrl_.read());
        if (ch == '\n') { got = true; break; }
        if (ch != '\r' && n < sizeof(line) - 1) line[n++] = ch;
      }
      if (!got) return 0;
      line[n] = 0;
      if (n < 4 || !isdigit(line[0]) || !isdigit(line[1]) || !isdigit(line[2])) continue;
      const int c = atoi(line);
      if (!code) code = c;
      if (c == code && line[3] == ' ') {
        if (text) strlcpy(text, line, tlen);
        return code;
      }
    }
    return 0;
  }

  bool pasv(IPAddress& ip, uint16_t& port) {
    char text[200];
    send("PASV");
    if (reply(text, sizeof(text)) != 227) return fail("NAS: пасивний режим FTP відхилено", "FTP passive mode rejected");
    const char* p = strchr(text, '(');
    unsigned h1, h2, h3, h4, p1, p2;
    if (!p || sscanf(p, "(%u,%u,%u,%u,%u,%u)", &h1, &h2, &h3, &h4, &p1, &p2) != 6)
      return fail("NAS: незрозуміла відповідь PASV", "unexpected PASV reply");
    ip = ctrl_.remoteIP();   // адреса самого NAS (надійніше за адресу з відповіді)
    port = static_cast<uint16_t>(p1 * 256 + p2);
    return true;
  }

public:
  // Переходить у папку (вкладені через '/'), створюючи відсутні (і для карти, п. 15).
  bool cwdPath(const char* dir) {
    if (!dir || !dir[0]) return true;
    char path[96];
    strlcpy(path, dir, sizeof(path));
    if (path[0] == '/' && cmd("CWD /") != 250) return fail("NAS: немає доступу до кореня FTP", "no access to FTP root");
    for (char* seg = strtok(path, "/"); seg; seg = strtok(nullptr, "/")) {
      if (cmd("CWD %s", seg) == 250) continue;
      if (cmd("MKD %s", seg) != 257 || cmd("CWD %s", seg) != 250) return fail("NAS: не вдалося створити/відкрити папку", "failed to create/open folder");
    }
    return true;
  }
};

// Наш лог: dmrv_*.csv (не тимчасовий .part, не чужі файли).
bool isOurLog(const char* name) {
  const size_t n = strlen(name);
  return n > 9 && strncmp(name, "dmrv_", 5) == 0 && strcmp(name + n - 4, ".csv") == 0;
}

using Name = std::array<char, 64>;

// Видаляє на NAS наші логи, для яких del(name) == true, порціями по NAS_DELETE_BATCH імен:
// список → видалення → знову список (поки порція повна). Пам'ять — лише одна порція.
// found — скільки знайдено таких файлів, removed — скільки видалено. false — помилка FTP.
template <typename D>
bool deleteMatching(Ftp& ftp, D del, size_t& found, size_t& removed) {
  found = removed = 0;
  std::vector<Name> batch;
  batch.reserve(NAS_DELETE_BATCH);
  for (int round = 0; round < NAS_DELETE_ROUNDS; round++) {
    batch.clear();
    size_t matched = 0;
    const bool ok = ftp.list([&](const char* name) {
      if (!isOurLog(name) || !del(name)) return;
      matched++;
      if (batch.size() < NAS_DELETE_BATCH) {
        Name nm{};
        strlcpy(nm.data(), name, nm.size());
        batch.push_back(nm);
      }
    });
    if (!ok) return false;
    if (round == 0) found = matched;
    if (batch.empty()) return true;
    size_t ok_now = 0;
    for (const Name& nm : batch) {
      if (ftp.remove(nm.data())) ok_now++;
      vTaskDelay(1);
    }
    removed += ok_now;
    if (ok_now == 0) return true;   // NAS не дозволяє видаляти — не крутимось
    if (matched <= batch.size()) return true;
  }
  return true;
}

// Лишає на NAS не більше NAS_KEEP_FILES наших логів: видаляє найстаріші.
// Імена з датою (dmrv_РРРР-ММ-ДД_...) сортуються за часом; dmrv_notime_* — після них.
// Прохід: лічильник наших логів і NAS_DELETE_BATCH найстаріших імен (≈6 КБ незалежно від ліміту й
// кількості файлів) → видалити зайві з них → повторити, доки на NAS не більше NAS_KEEP_FILES.
// Помилка тут не скасовує відправку.
void pruneOld(Ftp& ftp) {
  if (NAS_KEEP_FILES == 0) return;
  auto cmp = [](const Name& a, const Name& b) { return strcmp(a.data(), b.data()) < 0; };
  std::vector<Name> oldest;   // відсортовані за зростанням, не більше NAS_DELETE_BATCH
  oldest.reserve(NAS_DELETE_BATCH);
  size_t removed = 0, total_first = 0;
  for (int round = 0; round < NAS_DELETE_ROUNDS; round++) {
    oldest.clear();
    size_t total = 0;
    const bool ok = ftp.list([&](const char* name) {
      if (!isOurLog(name)) return;
      total++;
      Name nm{};
      strlcpy(nm.data(), name, nm.size());
      if (oldest.size() < NAS_DELETE_BATCH) {
        oldest.insert(std::upper_bound(oldest.begin(), oldest.end(), nm, cmp), nm);
      } else if (cmp(nm, oldest.back())) {
        oldest.pop_back();
        oldest.insert(std::upper_bound(oldest.begin(), oldest.end(), nm, cmp), nm);
      }
    });
    if (!ok) {
      if (round == 0) setPruneInfo("ліміт не перевірено: %s", ftp.err);
      else setPruneInfo("видалено %u, далі помилка: %s", static_cast<unsigned>(removed), ftp.err);
      Serial.printf("# NAS: limit check failed after %u deletions: %s\n", static_cast<unsigned>(removed), ftp.err_en);
      return;
    }
    if (round == 0) total_first = total;
    if (total <= NAS_KEEP_FILES) break;
    const size_t excess = total - NAS_KEEP_FILES;
    const size_t n = excess < oldest.size() ? excess : oldest.size();
    size_t ok_now = 0;
    for (size_t i = 0; i < n; i++) {
      if (ftp.remove(oldest[i].data())) ok_now++;
      vTaskDelay(1);
    }
    removed += ok_now;
    if (ok_now == 0) {   // NAS не дозволяє видаляти — не крутимось
      setPruneInfo("NAS не дозволив видалити старі логи (на NAS %u, ліміт %u)", static_cast<unsigned>(total),
                   NAS_KEEP_FILES);
      Serial.printf("# NAS: old logs not deleted (NAS refused): %u on NAS, limit %u\n", static_cast<unsigned>(total),
                    NAS_KEEP_FILES);
      return;
    }
    if (excess <= n) break;
  }
  if (removed) {
    setPruneInfo("видалено старих логів: %u (на NAS було %u, ліміт %u)", static_cast<unsigned>(removed),
                 static_cast<unsigned>(total_first), NAS_KEEP_FILES);
    Serial.printf("# NAS: deleted %u old logs (%u on NAS, limit %u)\n", static_cast<unsigned>(removed),
                  static_cast<unsigned>(total_first), NAS_KEEP_FILES);
  }
}

// Видаляє на NAS усі наші логи (dmrv_*.csv). Повертає текст результату в res.
void clearAll(const settings::Net& n, char* res, size_t len) {
  Ftp ftp;
  if (!ftp.open(n)) {
    snprintf(res, len, "Не очищено: %s", ftp.err);
    Serial.printf("# NAS: clear failed: %s\n", ftp.err_en);
    ftp.close();
    return;
  }
  size_t found = 0, removed = 0;
  const bool ok = deleteMatching(ftp, [](const char*) { return true; }, found, removed);
  ftp.close();
  if (!ok) snprintf(res, len, "Видалено %u, далі помилка: %s", static_cast<unsigned>(removed), ftp.err);
  else if (removed == found) snprintf(res, len, "Видалено логів на NAS: %u", static_cast<unsigned>(removed));
  else snprintf(res, len, "Видалено %u з %u (решту NAS не дозволив)", static_cast<unsigned>(removed),
                static_cast<unsigned>(found));
  Serial.printf("# NAS: clear - deleted %u of %u%s%s\n", static_cast<unsigned>(removed), static_cast<unsigned>(found),
                ok ? "" : ", then error: ", ok ? "" : ftp.err_en);
}

// Відправляє один закритий файл. true — NAS підтвердив отримання.
// err — для вебу (українською), err_en — для Serial (ASCII).
// Передає один файл через уже відкрите з'єднання ftp (вхід і папку робить taskFn один раз на чергу).
bool uploadOne(Ftp& ftp, uint16_t idx, char* out_name, size_t name_len, char* err, size_t err_len,
               char* err_en, size_t err_en_len) {
  flash::Reader r;
  if (!r.open(idx)) {
    strlcpy(err, "не вдалося прочитати файл на платі", err_len);
    strlcpy(err_en, "failed to read the file on the board", err_en_len);
    return false;
  }

  int64_t start_ms = 0;
  char start_local[24] = "";
  char name[64];
  const bool startup = flash::isStartup(idx);   // лог запуску (п. 10) — «_start» у кінці імені
  if (flash::startEpochMs(idx, start_ms) &&
      home_net::formatLocal(start_ms, "%Y-%m-%d %H:%M:%S", start_local, sizeof(start_local))) {
    char stamp[24];
    home_net::formatLocal(start_ms, "%Y-%m-%d_%H-%M-%S", stamp, sizeof(stamp));
    snprintf(name, sizeof(name), "dmrv_%s%s.csv", stamp, startup ? "_start" : "");
  } else {
    char up[24] = "";
    if (home_net::formatLocal(nowEpochMs(), "%Y-%m-%d_%H-%M", up, sizeof(up)))
      snprintf(name, sizeof(name), "dmrv_notime_%03u_up%s%s.csv", idx, up, startup ? "_start" : "");
    else
      snprintf(name, sizeof(name), "dmrv_notime_%03u%s.csv", idx, startup ? "_start" : "");
  }
  char tmp[72];
  snprintf(tmp, sizeof(tmp), ".%s.part", name);

  bool ok = true;
  {
    char src[16];
    snprintf(src, sizeof(src), "flash:%u", idx);
    ok = ftp.store(tmp, name, [&](Print& out) {
      csv::printBegin(out, r.fixedMeta(), r.stats(), src, start_local[0] ? start_local : nullptr);
      Sample s;
      uint32_t rows = 0;
      while (!g_pause && r.next(s)) {
        csv::printRow(out, r.fixedMeta(), s, r.timeUs());
        rows++;
        if ((rows & 1023) == 0) vTaskDelay(1);   // віддати процесор іншим задачам ядра
      }
      if (g_pause) return false;   // оновлення прошивки: обірвати, файл лишається на платі
      csv::printEnd(out, rows);
      return true;
    });
  }
  if (!ok) {
    strlcpy(err, ftp.err, err_len);
    strlcpy(err_en, ftp.err_en, err_en_len);
  }
  r.close();
  if (ok) strlcpy(out_name, name, name_len);
  return ok;
}

// П. 15 (22.12.2026): робоча карта, збережена в NVS, — профіль VanKo в review/board/ (окреме з'єднання: вхід
// у домашню папку FTP, без папки логів). Лише коли змінилась: CRC останньої надісланої — у NVS («dmrvnas»/«mcrc»).
uint32_t s_map_sent_crc = 0;
bool s_map_crc_loaded = false;
uint32_t s_map_next_try = 0;

void mapStatus(const char* name, const char* err) {
  xSemaphoreTake(g_mtx, portMAX_DELAY);
  if (name) {
    strlcpy(g_st.map_name, name, sizeof(g_st.map_name));
    g_st.map_ok_ms = nowEpochMs();
    g_st.map_err[0] = 0;
  }
  if (err) strlcpy(g_st.map_err, err, sizeof(g_st.map_err));
  xSemaphoreGive(g_mtx);
}

// true — надсилати нічого не треба або надіслано; false — помилка (повтор пізніше).
bool sendMapIfChanged(const settings::Net& n) {
  if (!s_map_crc_loaded) {
    Preferences p;
    if (p.begin("dmrvnas", true)) { s_map_sent_crc = p.getUInt("mcrc", 0); p.end(); }
    s_map_crc_loaded = true;
  }
  const uint32_t crc = map16::workSavedCrc();
  if (!crc || crc == s_map_sent_crc) return true;          // порожня або вже надіслана
  if (sampler::engineRunning()) return true;               // лише на зупиненому двигуні
  if (map16::workCrc() != crc) return true;                // у RAM є ще не збережені зміни — дочекатися запису
  if (static_cast<int32_t>(millis() - s_map_next_try) < 0) return true;

  char name[56], tmp[64], stamp[24];
  if (home_net::formatLocal(nowEpochMs(), "%Y-%m-%d_%H-%M-%S", stamp, sizeof(stamp)))
    snprintf(name, sizeof(name), "board_%s_%08lX.json", stamp, static_cast<unsigned long>(crc));
  else
    snprintf(name, sizeof(name), "board_notime_%08lX.json", static_cast<unsigned long>(crc));
  snprintf(tmp, sizeof(tmp), ".%s.part", name);

  boot_info::mark("nas:map");
  Ftp ftp;
  settings::Net home = n;
  home.ftp_dir[0] = 0;                                     // вхід — домашня папка FTP
  bool ok = ftp.open(home) && ftp.cwdPath(NAS_MAP_DIR);
  if (ok) {
    ok = ftp.store(tmp, name, [&](Print& out) {
      out.print("{\"format\":\"VanKo.Flow.34\",\"rpmAxis\":[");
      for (uint8_t c = 0; c < MAP16_N; c++) out.printf("%s%u", c ? "," : "", MAP16_RPM[c]);
      out.print("],\"adcAxis\":[");
      for (uint8_t r = 0; r < MAP16_N; r++) out.printf("%s%u", r ? "," : "", MAP16_VANKO_ADC[r]);
      out.printf("],\"flags\":0,\"offset\":%u,\"map\":[", NAS_MAP_VANKO_OFFSET);
      for (uint8_t r = 0; r < MAP16_N; r++) {
        out.print(r ? ",[" : "[");
        for (uint8_t c = 0; c < MAP16_N; c++) {
          uint16_t mv = map16::workCell(r, c);
          if (mv == map16::WORK_EMPTY) mv = map16::vankoMv(r, c);   // не задано на платі — VanKo
          // K = мВ · 4096 / (16 · 5000) − offset, крок 0,1; K у 0..255, K + offset ≤ 255.
          float k = mv * 4096.0f / 80000.0f - NAS_MAP_VANKO_OFFSET;
          k = roundf(k * 10.0f) / 10.0f;
          if (k < 0) k = 0;
          if (k > 255 - NAS_MAP_VANKO_OFFSET) k = 255 - NAS_MAP_VANKO_OFFSET;
          out.printf("%s%.1f", c ? "," : "", k);
        }
        out.print("]");
      }
      out.print("]}\n");
      return true;
    });
  }
  ftp.close();
  if (!ok) {
    mapStatus(nullptr, ftp.err);
    s_map_next_try = millis() + NAS_RETRY_MS;
    Serial.printf("# NAS: work map not sent: %s\n", ftp.err_en);
    return false;
  }
  s_map_sent_crc = crc;
  {
    sampler::NvsMark nvs_mark;
    Preferences p;
    if (p.begin("dmrvnas", false)) { p.putUInt("mcrc", crc); p.end(); }
  }
  mapStatus(name, nullptr);
  Serial.printf("# NAS: work map sent as %s/%s\n", NAS_MAP_DIR, name);
  return true;
}

// Одне з'єднання FTP на всю чергу файлів (оптимізація 17.12.2026): вхід і папка — один раз, далі файл за
// файлом; закривається, коли черга порожня (тоді ж — очищення старих файлів на NAS), після помилки, на час
// оновлення прошивки або коли змінились налаштування NAS. Менше з'єднань — швидше й менше завислих сеансів.
Ftp s_ftp;
bool s_ftp_open = false;
bool s_sent_since_prune = false;
char s_ftp_key[200] = "";   // адреса/порт/користувач/папка, з якими відкрито з'єднання

void ftpKey(const settings::Net& n, char* out, size_t len) {
  snprintf(out, len, "%s|%u|%s|%s", n.ftp_host, n.ftp_port, n.ftp_user, n.ftp_dir);
}

// Закрити з'єднання; якщо щось відправлено — спершу прибрати старі файли на NAS (один раз на чергу).
void sessionEnd(bool prune) {
  if (!s_ftp_open) return;
  if (prune && s_sent_since_prune && s_ftp.alive()) pruneOld(s_ftp);
  s_sent_since_prune = false;
  s_ftp.close();
  s_ftp_open = false;
}

void taskFn(void*) {
  for (;;) {
    vTaskDelay(pdMS_TO_TICKS(s_ftp_open ? 50 : 2000));   // у черзі — наступний файл одразу
    if (g_pause) { sessionEnd(false); setState("пауза: оновлення прошивки"); continue; }
    const settings::Net n = settings::get();
    // Очищення NAS на запит власника — незалежно від того, чи ввімкнена відправка.
    if (g_clear_req) {
      char res[160];
      if (!settings::ftpConfigured()) strlcpy(res, "Не очищено: NAS не налаштовано", sizeof(res));
      else if (!home_net::connected()) strlcpy(res, "Не очищено: немає домашньої мережі", sizeof(res));
      else clearAll(n, res, sizeof(res));
      xSemaphoreTake(g_mtx, portMAX_DELAY);
      strlcpy(g_st.clear_result, res, sizeof(g_st.clear_result));
      xSemaphoreGive(g_mtx);
      g_clear_req = false;
      continue;
    }
    if (!n.upload_on) { sessionEnd(true); setState("вимкнено в налаштуваннях"); continue; }
    if (!settings::ftpConfigured()) { sessionEnd(false); setState("NAS не налаштовано"); continue; }
    if (!home_net::connected()) {
      sessionEnd(false);
      setState(WiFi.getMode() == WIFI_AP ? "режим точки доступу: NAS не використовується" : "немає домашньої мережі");
      continue;
    }
    if (g_retry_wait && static_cast<int32_t>(millis() - g_next_try_ms) < 0) {
      setState("пауза після помилки");
      continue;
    }
    g_retry_wait = false;

    const uint16_t idx = flash::oldestClosed();
    if (!idx) {
      sessionEnd(true);
      sendMapIfChanged(n);   // п. 15: після логів — робоча карта, якщо змінилась
      setState("усе відправлено");
      continue;
    }

    char key[sizeof(s_ftp_key)];
    ftpKey(n, key, sizeof(key));
    if (s_ftp_open && (!s_ftp.alive() || strcmp(key, s_ftp_key) != 0)) sessionEnd(false);
    if (!s_ftp_open) {
      if (!s_ftp.open(n)) {
        setError(s_ftp.err);
        g_next_try_ms = millis() + NAS_RETRY_MS;
        g_retry_wait = true;
        Serial.printf("# NAS: not connected: %s\n", s_ftp.err_en);
        s_ftp.close();
        continue;
      }
      s_ftp_open = true;
      strlcpy(s_ftp_key, key, sizeof(s_ftp_key));
    }

    flash::setBusy(idx);
    xSemaphoreTake(g_mtx, portMAX_DELAY);
    g_st.sending_index = idx;
    snprintf(g_st.state, sizeof(g_st.state), "відправляється файл #%u", idx);
    xSemaphoreGive(g_mtx);

    char name[64] = "";
    char err[96] = "";
    char err_en[64] = "";
    const bool ok = uploadOne(s_ftp, idx, name, sizeof(name), err, sizeof(err), err_en, sizeof(err_en));
    if (ok) s_sent_since_prune = true;
    else sessionEnd(false);   // після помилки — нове з'єднання на наступній спробі
    flash::setBusy(0);

    xSemaphoreTake(g_mtx, portMAX_DELAY);
    g_st.sending_index = 0;
    xSemaphoreGive(g_mtx);

    if (ok) {
      flash::remove(idx);
      xSemaphoreTake(g_mtx, portMAX_DELAY);
      strlcpy(g_st.last_name, name, sizeof(g_st.last_name));
      g_st.last_ok_ms = nowEpochMs();
      g_st.last_ok_uptime = millis();
      g_st.sent_count++;
      g_st.last_err[0] = 0;
      xSemaphoreGive(g_mtx);
      Serial.printf("# NAS: file #%u uploaded as %s, deleted from the board\n", idx, name);
    } else if (g_pause) {
      Serial.printf("# NAS: file #%u upload stopped for the firmware update, will be sent later\n", idx);
    } else {
      setError(err);
      g_next_try_ms = millis() + NAS_RETRY_MS;
      g_retry_wait = true;
      Serial.printf("# NAS: file #%u not uploaded: %s\n", idx, err_en);
    }
  }
}

}  // namespace

void begin() {
  if (g_mtx) return;
  g_mtx = xSemaphoreCreateMutex();
  strlcpy(g_st.state, "очікування", sizeof(g_st.state));
  // Ядро 0, низький пріоритет: мережа й читання flash не заважають збору (ядро 1).
  xTaskCreatePinnedToCore(taskFn, "nas", 8192, nullptr, 1, nullptr, 0);
}

Status status() {
  Status s{};
  if (!g_mtx) return s;
  xSemaphoreTake(g_mtx, portMAX_DELAY);
  s = g_st;
  xSemaphoreGive(g_mtx);
  return s;
}

void requestNow() {
  g_retry_wait = false;
}

void requestClear() {
  g_clear_req = true;
  g_retry_wait = false;
}

bool clearPending() { return g_clear_req; }

void pauseForUpdate(bool on) {
  g_pause = on;
  if (!on) g_retry_wait = false;
}

}  // namespace nas
