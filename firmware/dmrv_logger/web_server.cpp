#include "web_server.h"
#include "config.h"
#include "sampler.h"
#include "sample_store.h"
#include "flash_store.h"
#include "csv_export.h"
#include "capture_control.h"
#include "rpm_counter.h"

#include <WiFi.h>
#include <WebServer.h>

namespace web {
namespace {

WebServer server(WEB_PORT);
bool g_started = false;

// Статус ADS1115/flash передається один раз із setup() через setStatusRefs().
bool g_ads_ok_ref = false;
bool g_flash_ok_ref = false;

// ---------------------------------------------------------------------------
// Print-адаптер: буферизує байти і відправляє їх шматками через chunked HTTP,
// щоб не тримати весь CSV/HTML у пам'яті одразу.
// ---------------------------------------------------------------------------
class ChunkedPrint : public Print {
public:
  explicit ChunkedPrint(WebServer& s) : server_(s) {}

  size_t write(uint8_t c) override {
    buf_[len_++] = c;
    if (len_ >= sizeof(buf_)) flush();
    return 1;
  }
  size_t write(const uint8_t* data, size_t size) override {
    size_t done = 0;
    while (done < size) {
      const size_t room = sizeof(buf_) - len_;
      const size_t take = (size - done < room) ? size - done : room;
      memcpy(buf_ + len_, data + done, take);
      len_ += take;
      done += take;
      if (len_ >= sizeof(buf_)) flush();
    }
    return size;
  }
  void finish() {
    flush();
    server_.sendContent("");   // порожній чанк = кінець відповіді
  }

private:
  void flush() {
    if (len_) {
      server_.sendContent(reinterpret_cast<const char*>(buf_), len_);
      len_ = 0;
    }
  }
  WebServer& server_;
  uint8_t buf_[512];
  size_t len_ = 0;
};

void beginChunked(const char* contentType) {
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, contentType, "");
}

const char PAGE_CSS[] =
    "body{font-family:-apple-system,Arial,sans-serif;background:#111;color:#eee;"
    "margin:0;padding:12px;max-width:640px}"
    "h1{font-size:20px}h2{font-size:16px;margin-top:24px;color:#9cf}"
    ".card{background:#1c1c1c;border-radius:10px;padding:12px;margin-bottom:12px}"
    ".row{display:flex;justify-content:space-between;margin:4px 0;font-size:14px}"
    ".muted{color:#888;font-size:13px}"
    "a.btn,input.btn{display:inline-block;background:#2563eb;color:#fff;text-decoration:none;border:0;"
    "padding:8px 14px;border-radius:8px;margin:4px 6px 4px 0;font-size:14px;width:auto}"
    "a.btn.danger{background:#b91c1c}"
    "input{background:#222;color:#eee;border:1px solid #444;border-radius:6px;"
    "padding:6px;width:70px;font-size:14px}"
    "form{display:inline}"
    ".warn{color:#f87171}.ok{color:#4ade80}";

void handleRoot() {
  ChunkedPrint out(server);
  beginChunked("text/html; charset=utf-8");

  out.printf(
      "<!doctype html><html><head><meta charset=utf-8>"
      "<meta name=viewport content='width=device-width,initial-scale=1'>"
      "<title>ДМРВ logger</title><style>%s</style></head><body>"
      "<h1>ДМРВ logger %s</h1>",
      PAGE_CSS, FW_VERSION);

  out.printf(
      "<div class=card>"
      "<div class=row><span>ADS1115</span><span class=%s>%s</span></div>"
      "<div class=row><span>Flash</span><span class=%s>%s</span></div>"
      "<div class=row><span>Вільно у flash</span><span>%u з %u КБ</span></div>"
      "</div>",
      g_ads_ok_ref ? "ok" : "warn", g_ads_ok_ref ? "OK" : "не знайдено",
      g_flash_ok_ref ? "ok" : "warn", g_flash_ok_ref ? "OK" : "помилка",
      static_cast<unsigned>(flash::freeBytes() / 1024), static_cast<unsigned>(flash::totalBytes() / 1024));

  // --- Логування ---
  // --- Поточні значення (оновлюються з /live раз на секунду) ---
  out.printf(
      "<h2>Наживо</h2><div class=card>"
      "<div class=row><span>RPM <span class=muted>(попередньо, %.0f імп/об)</span></span><span id=l_rpm>—</span></div>"
      "<div class=row><span>Частота імпульсів</span><span id=l_hz>—</span></div>"
      "<div class=row><span>MAP</span><span id=l_map>—</span></div>"
      "<div class=row><span>ДМРВ</span><span id=l_ref>—</span></div>"
      "<div class=row><span>Стан</span><span id=l_flags>—</span></div>"
      "<div class=row><span class=muted id=l_err></span></div>"
      "</div>",
      RPM_PULSES_PER_REV);
  out.print(
      "<script>"
      "function u(){fetch('/live').then(r=>r.json()).then(d=>{"
      "for(const k in d){const e=document.getElementById('l_'+k);if(e)e.textContent=d[k];}"
      "document.getElementById('l_err').textContent='';"
      "}).catch(()=>{document.getElementById('l_err').textContent='немає зв’язку з платою';});}"
      "u();setInterval(u,1000);"
      "</script>");

  out.print("<h2>Логування</h2><div class=card>");
  if (capture::active()) {
    out.printf(
        "<div class=row><span>Йде запис</span><span class=ok>файл #%u</span></div>"
        "<div class=row><span>У файлі</span><span>%lu записів, %.0f с</span></div>"
        "<div class=row><span>Період</span><span>%u мс (%.0f Гц)</span></div>"
        "<div class=row><span>Mode</span><span>%u</span></div>"
        "<a class='btn danger' href=/stop>Пауза</a>"
        "<p class=muted>Поточний файл можна завантажити після паузи. "
        "Новий файл відкривається автоматично кожні %lu с.</p>",
        capture::currentFileIndex(), static_cast<unsigned long>(capture::currentFileRecords()),
        capture::currentFileElapsedMs() / 1000.0f, sampler::periodMs(), 1000.0f / sampler::periodMs(),
        sampler::mode(), static_cast<unsigned long>(CAPTURE_FILE_DURATION_MS / 1000));
  } else if (!capture::allowed()) {
    out.print("<div class=row><span class=warn>Запис заблоковано: ADS1115 не ініціалізувався при старті. "
              "Перевірте підключення і перезапустіть плату.</span></div>");
  } else {
    out.printf(
        "<div class=row><span class=warn>Пауза</span></div>"
        "<form action=/start method=get>"
        "період мс <input name=period value=%u min=%u max=%u type=number> "
        "mode <input name=mode value=%u min=0 max=255 type=number> "
        "<input class=btn type=submit value='Продовжити'></form>",
        sampler::periodMs(), MIN_PERIOD_MS, MAX_PERIOD_MS, sampler::mode());
  }
  out.print("</div>");

  // --- Закриті файли у flash, новіші зверху ---
  out.print("<h2>Збережені записи</h2><div class=card>");
  const uint16_t last = flash::lastIndex();
  const uint16_t open_idx = flash::currentOpenIndex();
  bool any = false;
  for (uint16_t i = last; i >= 1; --i) {
    if (i == open_idx) continue;
    flash::Reader r;
    if (!r.open(i)) continue;
    const CaptureStats st = r.stats();
    const uint16_t period = r.fixedMeta().period_ms;
    r.close();
    any = true;
    const float seconds = period ? st.count * period / 1000.0f : 0.0f;
    const char* mark = !st.stats_known                    ? " <span class=warn>обірвано</span>"
                       : (st.overruns || st.ads_errors) ? " <span class=warn>⚠</span>"
                                                          : "";
    out.printf(
        "<div class=row style='border-bottom:1px solid #333;padding-bottom:6px'>"
        "<span>#%u — %lu зап., ~%.0f с%s</span>"
        "<span><a class=btn href='/dl?i=%u'>CSV</a>"
        "<a class='btn danger' href='/del?i=%u' onclick=\"return confirm('Видалити файл %u?')\">✕</a></span>"
        "</div>",
        i, static_cast<unsigned long>(st.count), seconds, mark, i, i, i);
  }
  if (!any) out.print("<span class=muted>Немає закритих файлів</span>");
  out.print("</div>");
  if (any)
    out.print("<a class='btn danger' href=/delall onclick=\"return confirm('Видалити всі закриті файли?')\">"
              "Видалити все</a>");

  out.printf("<p class=muted style='margin-top:20px'>Коли бракує місця, найстаріші файли видаляються "
             "автоматично.<br>Точка доступу: %s · IP %s</p></body></html>",
             AP_SSID, apIp());
  out.finish();
}

void handleDownload() {
  if (!server.hasArg("i")) { server.send(400, "text/plain", "missing ?i="); return; }
  const uint16_t idx = static_cast<uint16_t>(server.arg("i").toInt());
  if (idx && idx == flash::currentOpenIndex()) {
    server.send(409, "text/plain; charset=utf-8", "Файл ще пишеться. Натисніть Пауза, потім завантажте.");
    return;
  }
  flash::Reader r;
  if (!r.open(idx)) { server.send(404, "text/plain", "file not found"); return; }

  char hdr[48];
  snprintf(hdr, sizeof(hdr), "attachment; filename=dmrv_%03u.csv", idx);
  server.sendHeader("Content-Disposition", hdr);
  char src[16];
  snprintf(src, sizeof(src), "flash:%u", idx);

  ChunkedPrint out(server);
  beginChunked("text/csv");
  csv::printBegin(out, r.fixedMeta(), r.stats(), src);
  Sample s;
  uint32_t rows = 0;
  while (r.next(s)) {
    csv::printRow(out, r.fixedMeta(), s);
    rows++;
  }
  csv::printEnd(out, rows);
  out.finish();
}

// Останнє вимірювання у JSON для блоку «Наживо». Значення вже відформатовані як текст.
void handleLive() {
  Sample s;
  if (!sampler::latest(s)) {
    server.send(200, "application/json", "{\"flags\":\"ще немає вимірювань\"}");
    return;
  }
  const CaptureFixedMeta m = currentFixedMeta();
  const float k = m.ads_fsr_v / 32768.0f;

  char map_txt[24] = "помилка";
  char ref_txt[24] = "помилка";
  if (!(s.flags & FLAG_MAP_ADC_ERR)) snprintf(map_txt, sizeof(map_txt), "%.3f В", s.map_adc * k * m.map_divider_ratio);
  if (!(s.flags & FLAG_REF_ADC_ERR)) snprintf(ref_txt, sizeof(ref_txt), "%.3f В", s.ref_adc * k * m.ref_divider_ratio);

  char flags_txt[96] = "";
  if (s.flags & FLAG_MAP_ADC_ERR) strlcat(flags_txt, "MAP не читається; ", sizeof(flags_txt));
  if (s.flags & FLAG_REF_ADC_ERR) strlcat(flags_txt, "ДМРВ не читається; ", sizeof(flags_txt));
  if (s.flags & FLAG_RPM_NO_SIGNAL) strlcat(flags_txt, "немає імпульсів RPM; ", sizeof(flags_txt));
  if (s.flags & FLAG_LATE_SAMPLE) strlcat(flags_txt, "запізнення циклу; ", sizeof(flags_txt));
  if (!flags_txt[0]) strlcpy(flags_txt, "OK", sizeof(flags_txt));

  char json[320];
  snprintf(json, sizeof(json),
           "{\"rpm\":\"%.0f\",\"hz\":\"%.1f Гц\",\"map\":\"%s\",\"ref\":\"%s\",\"flags\":\"%s\"}",
           rpm::periodToRpm(s.rpm_period_us, m.rpm_pulses_per_rev), rpm::periodToHz(s.rpm_period_us),
           map_txt, ref_txt, flags_txt);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json; charset=utf-8", json);
}

void redirectHome() {
  server.sendHeader("Location", "/");
  server.send(303);
}

void handleStart() {
  if (!capture::active()) {
    if (server.hasArg("period")) sampler::setPeriodMs(static_cast<uint16_t>(server.arg("period").toInt()));
    if (server.hasArg("mode")) sampler::setMode(static_cast<uint8_t>(server.arg("mode").toInt()));
    capture::start(nullptr);
  }
  redirectHome();
}

void handleStop() {
  capture::stop(nullptr);
  redirectHome();
}

void handleDelete() {
  if (server.hasArg("i")) flash::remove(static_cast<uint16_t>(server.arg("i").toInt()));
  redirectHome();
}

void handleDeleteAll() {
  flash::removeAll();
  redirectHome();
}

}  // namespace

void begin() {
  if (!WEB_ENABLED) return;
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASSWORD);

  server.on("/", handleRoot);
  server.on("/dl", handleDownload);
  server.on("/live", handleLive);
  server.on("/start", handleStart);
  server.on("/stop", handleStop);
  server.on("/del", handleDelete);
  server.on("/delall", handleDeleteAll);
  server.begin();
  g_started = true;
}

void loop() {
  if (g_started) server.handleClient();
}

const char* apIp() {
  static char buf[16];
  IPAddress ip = WiFi.softAPIP();
  snprintf(buf, sizeof(buf), "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
  return buf;
}

void setStatusRefs(bool ads_ok, bool flash_ok) {
  g_ads_ok_ref = ads_ok;
  g_flash_ok_ref = flash_ok;
}

}  // namespace web
