#include "web_server.h"
#include "config.h"
#include "sampler.h"
#include "sample_store.h"
#include "flash_store.h"
#include "csv_export.h"
#include "capture_control.h"
#include "rpm_counter.h"
#include "g19_output.h"
#include "settings.h"
#include "home_net.h"
#include "nas_upload.h"
#include "map16.h"
#include "lambda_offset.h"
#include "online_learn.h"
#include "screen_awake_js.h"
#include "fw_version.h"
#include "net_diag.h"
#include "boot_info.h"
#include "pc_link.h"

#include <WiFi.h>
#include <WebServer.h>
#include <Update.h>
#include <sys/time.h>

namespace web {
namespace {

WebServer server(WEB_PORT);
bool g_started = false;
uint32_t g_sta_lost_since = 0;    // режим домашньої мережі: з якого моменту немає підключення (0 — є)
uint32_t g_last_check_ms = 0;

// Статус ADS1115/flash передається один раз із setup() через setStatusRefs().
bool g_ads_ok_ref = false;
bool g_flash_ok_ref = false;

// Перелік помилок і попереджень — спільний для блоку на сторінці та синього світлодіода.
// cls: "bad" — помилка (червоним; рішення власника 14.12.2026); "warn" — стан, на який варто
// зважати, але не збій (байпас увімкнено, пам'ять ЦАП відрізняється); "muted" — довідка.
template <typename F>
void forEachProblem(F item) {
  char buf[320];
  if (!g_ads_ok_ref)
    item("bad", "ADS1115 не відповідає: запис заблоковано до перезапуску. Перевірте живлення, SDA/SCL.");
  if (!flash::mounted())
    item("bad", flash::isSd()
                    ? (flash::sdInfo().state == flash::SdState::Lost
                           ? "Картка microSD зникла під час роботи — запис логів зупинено, шукаю картку знову. G19 працює."
                           : "Картки microSD немає або вона не читається — запис логів зупинено. G19 працює.")
                    : "Пам'ять для логів недоступна — див. кнопку форматування вище.");
  if (capture::allowed() && flash::mounted() && !capture::active() && !capture::userPaused())
    item("bad", "Запис не йде: не вдалося відкрити файл логу (бракує місця?).");
  if (capture::droppedTotal()) {
    snprintf(buf, sizeof(buf), "Відкинуто %lu записів: черга запису переповнилась (пам'ять не встигає).",
             static_cast<unsigned long>(capture::droppedTotal()));
    item("bad", buf);
  }
  if (netdiag::nearLimit()) {
    const netdiag::Info c = netdiag::current();
    snprintf(buf, sizeof(buf), "Майже вичерпано мережеві з'єднання: TCP %u з %u (закриваються %u), сокети %u з %u — "
             "веб і NAS можуть перестати відповідати. Подробиці — Налаштування → Стан.",
             c.tcp_active, netdiag::tcpMax(), c.tcp_closing, c.sockets, netdiag::socketsMax());
    item("warn", buf);
  }
  if (capture::active() && capture::currentFileOverruns()) {
    snprintf(buf, sizeof(buf), "У поточному файлі %lu запізнень циклу (найдовше вимірювання %lu мкс).",
             static_cast<unsigned long>(capture::currentFileOverruns()),
             static_cast<unsigned long>(capture::currentFileMaxCycleUs()));
    item("warn", buf);   // жовтим, світлодіод не блимає (прохання власника 16.12.2026): поодинокі запізнення — не збій
  }
  if (capture::active() && capture::currentFileAdsErrors()) {
    snprintf(buf, sizeof(buf), "У поточному файлі %lu помилок читання ADS1115.",
             static_cast<unsigned long>(capture::currentFileAdsErrors()));
    item("bad", buf);
  }
  const rpm::Snapshot rs = rpm::read();
  if (rs.rejected_pulses) {
    snprintf(buf, sizeof(buf), "Відкинуто %lu імпульсів RPM як завади (ближче %lu мкс один до одного).",
             static_cast<unsigned long>(rs.rejected_pulses), static_cast<unsigned long>(RPM_MIN_PULSE_GAP_US));
    item("warn", buf);   // жовтим, без блимання світлодіода (власник 16.12.2026): фільтр завад працює штатно
  }
  if (!g19::present()) {
    snprintf(buf, sizeof(buf), "ЦАП MCP4725 (вихід G19) не відповідає — шукаю знову (спроб: %lu). "
             "На виході значення з пам'яті ЦАП; байпас не працює.", static_cast<unsigned long>(g19::probeRetries()));
    item("bad", buf);
  }
  else if (g19::lastWriteFailed()) item("bad", "ЦАП MCP4725: останній запис на виході G19 не вдався (помилка I²C).");
  else if (g19::bypassRequested() && sampler::bypassStale())
    item("bad", "Байпас: вхід ДМРВ (A1) не читається — вихід G19 завмер на останньому значенні.");
  else if (g19::bypassRequested())
    item("warn", "Програмний байпас увімкнено: вихід G19 повторює вхід ДМРВ; ДАД і лямбда не пишуться в лог.");
  else if (!g19::eepromMatchesStart())
    item("warn", "Пам'ять ЦАП (EEPROM) не збігається зі стартовим значенням G19 — див. «Налаштування».");
  if (settings::get().upload_on && settings::ftpConfigured() && !apOn()) {   // у режимі точки доступу NAS немає
    const nas::Status ns = nas::status();
    if (ns.last_err[0]) {
      snprintf(buf, sizeof(buf), "NAS: %s", ns.last_err);
      item("bad", buf);
    }
  }
  if (flash::autoFormatted())
    item("muted", "Пам'ять для логів була порожня і відформатована автоматично при цьому старті.");
}

// ---------------------------------------------------------------------------
// Графік: останні TREND_LEN точок у RAM, одна точка кожні TREND_STEP_MS (з loop(),
// із останнього вимірювання; задачу збору не зачіпає). Напруги — у мВ на вході датчика.
// ---------------------------------------------------------------------------
struct TrendPt {
  uint32_t t_ms;
  uint16_t rpm;
  uint16_t map_mv;
  uint16_t ref_mv;
  uint16_t out_mv;
  uint16_t lam_mv;   // лямбда (останнє опитування), TREND_NA — вимкнена або не читається
};
constexpr uint16_t TREND_NA = 0xFFFF;   // немає значення (помилка каналу, ЦАП не знайдено)
TrendPt g_trend[TREND_LEN];
uint16_t g_trend_head = 0;
uint16_t g_trend_count = 0;
uint32_t g_trend_last_ms = 0;

uint16_t toMv(float v) {
  if (v <= 0.0f) return 0;
  const float mv = v * 1000.0f + 0.5f;
  return mv > 65534.0f ? 65534 : static_cast<uint16_t>(mv);
}

void trendTick() {
  const uint32_t now = millis();
  if (now - g_trend_last_ms < TREND_STEP_MS) return;
  g_trend_last_ms = now;
  Sample s;
  if (!sampler::latest(s)) return;
  const CaptureFixedMeta m = currentFixedMeta();
  const float k = m.ads_fsr_v / 32768.0f;
  TrendPt p;
  p.t_ms = now;
  const float r = rpm::periodToRpm(s.rpm_period_us, m.rpm_pulses_per_rev);
  p.rpm = r > 65534.0f ? 65534 : static_cast<uint16_t>(r + 0.5f);
  p.map_mv = ((s.flags & FLAG_MAP_ADC_ERR) || s.map_adc == MAP_NONE) ? TREND_NA
                                                                     : toMv(s.map_adc * k * m.map_divider_ratio);
  p.ref_mv = (s.flags & FLAG_REF_ADC_ERR) ? TREND_NA : toMv(s.ref_adc * k * m.ref_divider_ratio);
  p.out_mv = g19::present() ? g19::lastMillivolts() : TREND_NA;   // задане значення, не виміряне
  int16_t lam_raw = 0;
  bool lam_err = false;
  p.lam_mv = (sampler::lastLambda(lam_raw, lam_err) && !lam_err) ? toMv(lam_raw * (ADS_FSR_LAMBDA_V / 32768.0f))
                                                                  : TREND_NA;
  g_trend[g_trend_head] = p;
  g_trend_head = (g_trend_head + 1) % TREND_LEN;
  if (g_trend_count < TREND_LEN) g_trend_count++;
}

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

// Стилі сторінки. Лише вбудований CSS: телефон підключений до точки доступу плати
// і не має інтернету, тож зовнішні шрифти/бібліотеки не завантажаться.
const char PAGE_CSS[] =
    ":root{--bg:#0f1115;--card:#181b22;--line:#262a33;--text:#e8eaf0;--muted:#8a90a0;"
    "--accent:#3b82f6;--ok:#22c55e;--warn:#f59e0b;--bad:#ef4444}"
    "@media(prefers-color-scheme:light){:root{--bg:#f3f4f7;--card:#fff;--line:#e3e5ea;"
    "--text:#14161b;--muted:#6b7180}}"
    "*{box-sizing:border-box}"
    "body{font-family:-apple-system,system-ui,'Segoe UI',Roboto,Arial,sans-serif;background:var(--bg);"
    "color:var(--text);margin:0 auto;padding:16px;max-width:560px;font-variant-numeric:tabular-nums}"
    "header{display:flex;align-items:center;justify-content:space-between;margin:4px 0 16px}"
    "h1{font-size:20px;margin:0}h1 small{font-size:12px;color:var(--muted);font-weight:400;margin-left:6px}"
    "h2{font-size:13px;text-transform:uppercase;letter-spacing:.06em;color:var(--muted);margin:22px 4px 8px}"
    "details.sp>summary{list-style:none;cursor:pointer;display:flex;align-items:center;gap:8px;"
    "font-size:13px;text-transform:uppercase;letter-spacing:.06em;color:var(--muted);margin:22px 4px 8px;"
    "-webkit-user-select:none;user-select:none}"
    "details.sp>summary::-webkit-details-marker{display:none}"
    "details.sp>summary:before{content:'';width:7px;height:7px;border-right:2px solid currentColor;"
    "border-bottom:2px solid currentColor;transform:rotate(-45deg);transition:transform .15s;margin:0 2px}"
    "details.sp[open]>summary:before{transform:rotate(45deg)}"
    "details.sp>summary .cnt{margin-left:auto;text-transform:none;letter-spacing:0}"
    ".card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:14px}"
    ".pill{display:inline-flex;align-items:center;gap:6px;padding:5px 11px;border-radius:999px;"
    "font-size:13px;font-weight:600}"
    ".pill:before{content:'';width:8px;height:8px;border-radius:50%;background:currentColor}"
    ".pill.ok{color:var(--ok);background:rgba(34,197,94,.13)}"
    ".pill.warn{color:var(--warn);background:rgba(245,158,11,.14)}"
    ".pill.bad{color:var(--bad);background:rgba(239,68,68,.14)}"
    ".chips{display:flex;gap:8px;flex-wrap:wrap;margin-bottom:12px}"
    ".bar{height:6px;background:var(--line);border-radius:3px;overflow:hidden;margin-top:6px}"
    ".bar i{display:block;height:100%;background:var(--accent)}"
    ".tiles{display:grid;grid-template-columns:1fr 1fr;gap:10px}"
    ".tile{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:12px 14px}"
    ".tile .k{font-size:12px;color:var(--muted)}"
    ".tile .v{font-size:26px;font-weight:650;margin-top:4px;white-space:nowrap}"
    ".tile.big{grid-column:1/-1}.tile.big .v{font-size:40px}"
    ".tile .s{font-size:14px;color:var(--muted);margin-top:2px;white-space:nowrap}"
    ".tile.wide{grid-column:1/-1}"
    ".row{display:flex;justify-content:space-between;align-items:center;gap:10px;padding:7px 0;"
    "font-size:15px;border-bottom:1px solid var(--line)}"
    ".row:last-child{border-bottom:0}"
    ".muted{color:var(--muted);font-size:13px}"
    ".btn{display:inline-block;background:var(--accent);color:#fff;text-decoration:none;border:0;"
    "padding:10px 16px;border-radius:10px;font-size:15px;font-weight:600;cursor:pointer;text-align:center}"
    ".btn.full{display:block;width:100%;margin-top:12px}"
    ".btn.danger{background:var(--bad)}"
    ".btn.ghost{background:transparent;color:var(--bad);border:1px solid var(--line);padding:8px 12px}"
    ".btn.sm{padding:8px 14px;font-size:14px}"
    ".btn.sec{background:transparent;color:var(--text);border:1px solid var(--line)}"
    ".file{display:flex;align-items:center;justify-content:space-between;gap:10px;padding:10px 0;"
    "border-bottom:1px solid var(--line)}"
    ".file:last-child{border-bottom:0}"
    ".file b{font-size:16px}.file .acts{display:flex;gap:8px}"
    ".tag{font-size:11px;font-weight:600;padding:2px 7px;border-radius:6px;margin-left:6px;"
    "color:var(--warn);background:rgba(245,158,11,.14)}"
    "form{display:grid;grid-template-columns:1fr 1fr;gap:10px;margin-top:10px}"
    "label{font-size:12px;color:var(--muted)}"
    "input[type=number]{width:100%;margin-top:4px;background:var(--bg);color:var(--text);"
    "border:1px solid var(--line);border-radius:8px;padding:9px;font-size:15px}"
    "form .btn{grid-column:1/-1}"
    ".warn{color:var(--warn)}.bad{color:var(--bad)}"
    "footer{margin:24px 4px 8px;line-height:1.5}"
    "#tc{width:100%;height:240px;display:block}"
    "label.lg{display:inline-flex;align-items:center;gap:6px;margin:0 14px 6px 0;font-size:13px;color:var(--text)}"
    "label.lg i{width:16px;height:3px;border-radius:2px;display:inline-block}label.lg input{margin:0}"
    ".nav{display:flex;gap:4px;margin:0 0 14px;border-bottom:1px solid var(--line)}"
    ".nav a{padding:9px 12px;color:var(--muted);text-decoration:none;font-size:15px;"
    "border-bottom:2px solid transparent;margin-bottom:-1px}"
    ".nav a.on{color:var(--text);border-bottom-color:var(--accent);font-weight:600}"
    ".nav a.nsb{margin:0 0 6px auto;align-self:center;font-size:12px;padding:5px 10px;border:1px solid var(--line);"
    "border-radius:999px;white-space:nowrap}"
    ".nav a.nsb.on{color:var(--ok);border-color:var(--ok);font-weight:600}";

// Однакова навігація вгорі кожної сторінки (прохання власника 16.12.2026). active: 0 головна, 1 карта, 2 налаштування.
void printNav(Print& out, int active) {
  out.printf("<nav class=nav><a href=/%s>Головна</a><a href=/map%s>Карта</a><a href=/settings%s>Налаштування</a>"
             // Перемикач «Екран не гасне» (прохання власника 16.12.2026): працює телефон, плата лише віддає /ns.js.
             "<a href=# id=nsb class=nsb>Екран</a></nav><script src=/ns.js?v=2 defer></script>",
             active == 0 ? " class=on" : "", active == 1 ? " class=on" : "", active == 2 ? " class=on" : "");
  // Час з телефона (власник 23.12.2026): у режимі точки доступу NTP немає. Поки плата часу не має, кожна
  // сторінка один раз надсилає час телефона; плата бере його лише тоді, коли свого ще немає.
  if (!home_net::timeSynced()) out.print("<script>fetch('/time',{method:'POST',body:String(Date.now())})</script>");
}

// POST /time, тіло — мс від 1970 (час телефона). Приймається лише без власного часу (NTP пріоритетніший).
void handleTime() {
  const int64_t ms = atoll(server.arg("plain").c_str());
  if (!home_net::timeSynced() && ms > 1700000000000LL && ms < 4100000000000LL) home_net::setTimeFromClient(ms);
  server.send(204);
}

void handleRoot() {
  ChunkedPrint out(server);
  beginChunked("text/html; charset=utf-8");

  // Стан логування — у шапці, щоб було видно одразу.
  const char* pill_cls = capture::active() ? "ok" : (!capture::allowed() ? "bad" : "warn");
  const char* pill_txt = capture::active() ? "Запис"
                         : (!capture::allowed() ? "Заблоковано" : (settings::get().log_on ? "Пауза" : "Запис вимкнено"));

  out.printf(
      "<!doctype html><html><head><meta charset=utf-8>"
      "<meta name=viewport content='width=device-width,initial-scale=1'>"
      "<title>" PROJECT_NAME "</title><style>%s</style></head><body>"
      "<header><h1>" PROJECT_NAME "<small>v%s</small></h1><span class='pill %s'>%s</span></header>",
      PAGE_CSS, FW_VERSION, pill_cls, pill_txt);
  printNav(out, 0);

  // --- Стан системи ---
  // Стан вимірювань (з /live) — угорі, поруч зі станом ADS1115 і Flash.
  out.printf(
      "<div class=chips><span class='pill %s'>ADS1115 %s</span><span class='pill %s'>%s %s</span>"
      "<span class='pill ok' id=l_st>Сигнали: <span id=l_flags>—</span></span></div>",
      g_ads_ok_ref ? "ok" : "bad", g_ads_ok_ref ? "OK" : "немає", flash::mounted() ? "ok" : "bad",
      flash::isSd() ? "microSD" : "Flash", flash::mounted() ? "OK" : (flash::isSd() ? "немає" : "помилка"));

  if (server.hasArg("bp"))
    out.print("<div class=card style='margin-top:10px'><p class=bad style='margin:0'>Байпас не вимкнено: двигун "
              "працює — вихід G19 упав би на стартове значення. Заглушіть двигун і повторіть.</p></div>");

  // Картки немає — пояснення (форматування картки з плати немає: FAT — на ПК).
  if (!flash::mounted() && flash::isSd()) {
    out.print("<div class=card style='margin-top:10px'><p class=bad style='margin:0'>Картки microSD немає або вона "
              "не читається: запис логів зупинено. Вихід G19 і байпас працюють. Вставте картку (FAT32) — плата "
              "підхопить її сама за кілька секунд. Стан картки — у Налаштуваннях.</p></div>");
  }
  // Пам'ять для логів пошкоджена (порожня нова плата форматується сама при старті).
  if (!flash::mounted() && !flash::isSd()) {
    out.print(
        "<div class=card style='margin-top:10px'><p class=bad style='margin:0 0 10px'>Пам'ять для логів "
        "пошкоджена. Автоматично не форматується, щоб не стерти логи, які ще можна відновити.</p>"
        "<form action=/format method=post style='display:block;margin:0' "
        "onsubmit=\"return confirm('Відформатувати пам\\'ять? Усі логи буде стерто.')\">"
        "<input class='btn danger full' style='margin-top:0' type=submit value='Відформатувати пам&#39;ять'>"
        "</form></div>");
  }

  // --- Помилки й попередження: усе, що раніше було видно лише в Serial ---
  {
    int n = 0;
    forEachProblem([&](const char* cls, const char* text) {
      if (!n) out.print("<h2>Помилки й попередження</h2><div class=card>");
      out.printf("<div class=row><span class=%s>%s</span></div>", cls, text);
      n++;
    });
    if (n) out.print("</div>");
  }

  // --- Поточні значення (оновлюються з /live раз на секунду) ---
  out.printf(
      "<h2>Наживо</h2><div class=tiles>"
      "<div class='tile%s'><div class=k>Оберти · %.0f імп/об</div><div class=v id=l_rpm>—</div>"
      "<div class=s><span id=l_hz>—</span></div></div>"
      "<div class=tile><div class=k>ДАД (MAP)%s</div><div class=v id=l_map_kpa>—</div>"
      "<div class=s id=l_map>—</div></div>"
      "<div class=tile><div class=k>ДМРВ</div><div class=v id=l_ref>—</div></div>"
      "%s"
      "<div class='tile wide'><div class=k>Вихід G19 · задано ЦАП</div><div class=v id=l_g19>—</div>"
      "<div class=s id=l_g19s>—</div>%s</div>"
      "</div><div class=muted id=l_err style='margin:8px 4px'></div>",
      settings::lambdaOn() ? "" : " wide", RPM_PULSES_PER_REV, MAP_KPA_EST_ENABLED ? " · орієнтовно" : "",
      settings::lambdaOn() ? "<div class=tile><div class=k>Лямбда-зонд</div><div class=v id=l_lam>—</div>"
                             "<div class=s id=l_lams>—</div></div>" : "",
      // Байпас: окремо стан і дія (прохання власника 16.12.2026).
      !g19::present() ? ""
      : g19::bypassRequested()
          ? "<div class=row style='border:0;padding:12px 0 0'><span>Програмний байпас</span>"
            "<span class='pill warn'>увімкнено</span></div>"
            "<div class=muted>G19 повторює вхід ДМРВ (заводська схема).</div>"
            "<form method=post action=/bypass style='display:block;margin:0'><input type=hidden name=on value=0>"
            "<input class='btn sec full' type=submit value='Вимкнути байпас'></form>"
          : "<div class=row style='border:0;padding:12px 0 0'><span>Програмний байпас</span>"
            "<span class=muted>вимкнено</span></div>"
            "<form method=post action=/bypass style='display:block;margin:0'><input type=hidden name=on value=1>"
            "<input class='btn sec full' type=submit value='Увімкнути байпас'></form>"
            "<div class=muted style='margin-top:6px'>Увімкнений байпас: G19 повторює вхід ДМРВ (заводська схема).</div>");
  // Крок 5, п. 5: поточний режим Wi-Fi (лише показ; перемикає кнопка BOOT).
  out.printf("<div class=muted style='margin-top:10px'>Wi-Fi: %s · перемикає кнопка BOOT</div>",
             apOn() ? (settings::get().ap_fallback ? "точка доступу (домашню мережу не знайдено)" : "точка доступу")
                    : "домашня мережа");
  out.print(
      "<script>"
      "function u(){fetch('/live').then(r=>r.json()).then(d=>{"
      "for(const k in d){const e=document.getElementById('l_'+k);if(e)e.textContent=d[k];}"
      "document.getElementById('l_st').className='pill '+(d.flags==='OK'?'ok':'warn');"
      "document.getElementById('l_err').textContent='';"
      "}).catch(()=>{document.getElementById('l_err').textContent='Немає зв’язку з платою';});}"
      "u();setInterval(u,1000);"
      "</script>");

  // --- Графік: оберти, вхід ДМРВ, вихід G19, ДАД (останні TREND_LEN × TREND_STEP_MS) ---
  out.printf("<details class=sp id=sp-chart><summary>Графік · останні %lu с</summary>"
             "<div class=card><div id=tl></div><canvas id=tc></canvas>"
             "<p class=muted style='margin:8px 0 0'>Ліва шкала — вольти (вхід ДМРВ, ДАД, вихід G19), права — оберти. "
             "Вихід G19 — задане значення ЦАП, не виміряне. Точка кожні %lu мс; лінії згладжено (медіана 0,5 с), логи — без згладжування.</p></div></details>",
             static_cast<unsigned long>(TREND_LEN * TREND_STEP_MS / 1000),
             static_cast<unsigned long>(TREND_STEP_MS));
  // Окремий спойлер графіка лямбди — лише коли зонд підключено.
  if (settings::lambdaOn())
    out.printf("<details class=sp id=sp-lambda><summary>Лямбда-зонд · останні %lu с</summary>"
               "<div class=card><canvas id=tc2 style='width:100%%;height:160px;display:block'></canvas>"
               "<p class=muted style='margin:8px 0 0'>Шкала 0–1,2 В, згладжено (медіана 0,5 с). Пунктир — поріг багата/бідна. "
               "Червоним — понад 1,1 В: це вже не сигнал зонда (вхід не підключений або проблема з масою). "
               "Справний зонд на ХХ перемикається приблизно раз на секунду; у перші хвилини після пуску "
               "зонд може не перемикатися — це не помилка. Показ — з поправкою зсуву (оцінюється на відсічці палива).</p>"
               "</div></details>",
               static_cast<unsigned long>(TREND_LEN * TREND_STEP_MS / 1000));
  out.printf("<script>const LAMBDA_TH=%.3f,LAMBDA_MAX=%.3f;</script>", LAMBDA_RICH_V, LAMBDA_VALID_MAX_V);
  out.print(R"JS(<script>(()=>{
const C=document.getElementById('tc'),X=C.getContext('2d'),L=document.getElementById('tl');
// Згладжування лише для показу (рішення власника 15.12.2026): ковзна медіана по SM точках
// (SM×100 мс) — прибирає поодинокі викиди й тремтіння; логи на платі не змінюються.
const SM=5;
function smooth(k){const o=new Array(P.length);let w=[];
for(let i=0;i<P.length;i++){const v=P[i][k];
if(v===null||v===undefined||(i&&P[i][0]-P[i-1][0]>3*step)){w=[];}
if(v===null||v===undefined){o[i]=null;continue;}
w.push(v);if(w.length>SM)w.shift();const q=w.slice().sort((a,b)=>a-b);o[i]=q[q.length>>1];}
return o;}
const S=[{k:1,n:'Оберти',c:'#3b82f6',r:1},{k:3,n:'Вхід ДМРВ',c:'#f59e0b'},
{k:4,n:'Вихід G19',c:'#22c55e',d:1},{k:2,n:'ДАД (MAP)',c:'#a855f7'}];
let P=[],last=0,step=100,W=60000;
S.forEach(s=>{const b=document.createElement('label');b.className='lg';
b.innerHTML='<input type=checkbox checked><i style="background:'+s.c+'"></i>'+s.n;
b.firstChild.onchange=e=>{s.off=!e.target.checked;draw();};L.appendChild(b);});
function draw(){
const dpr=window.devicePixelRatio||1,w=C.clientWidth,h=C.clientHeight;
if(C.width!==Math.round(w*dpr)||C.height!==Math.round(h*dpr)){C.width=Math.round(w*dpr);C.height=Math.round(h*dpr);}
X.setTransform(dpr,0,0,dpr,0,0);X.clearRect(0,0,w,h);
const cs=getComputedStyle(document.documentElement);
const mu=cs.getPropertyValue('--muted').trim()||'#888',ln=cs.getPropertyValue('--line').trim()||'#333';
const l=34,r=44,t=8,b=20,pw=w-l-r,ph=h-t-b;if(pw<10)return;
const now=P.length?P[P.length-1][0]:0;
let rmax=1000;smooth(1).forEach(v=>{if(v>rmax)rmax=v;});rmax=Math.ceil(rmax/1000)*1000;
const vmax=5;X.font='11px system-ui,sans-serif';X.lineWidth=1;X.setLineDash([]);
for(let v=0;v<=vmax;v++){const y=t+ph-v/vmax*ph;X.strokeStyle=ln;X.beginPath();X.moveTo(l,y);X.lineTo(l+pw,y);X.stroke();
X.fillStyle=mu;X.textAlign='right';X.fillText(v+' В',l-4,y+4);X.textAlign='left';X.fillText(Math.round(rmax*v/vmax),l+pw+4,y+4);}
X.textAlign='center';const ws=W/1000;
for(let s=0;s<=ws;s+=ws/6){const x=l+pw-s/ws*pw;X.fillText(s?'−'+Math.round(s)+' с':'0',x,h-4);}
S.forEach(s=>{if(s.off)return;X.strokeStyle=s.c;X.lineWidth=1.6;X.setLineDash(s.d?[5,3]:[]);X.beginPath();
let pen=false,pt=0;const A=s.k===4?null:smooth(s.k);
P.forEach((p,i)=>{const v=A?A[i]:p[s.k],x=l+pw-(now-p[0])/W*pw;
if(v===null||x<l){pen=false;return;}
if(pen&&p[0]-pt>3*step)pen=false;
const y=s.r?t+ph-Math.min(v,rmax)/rmax*ph:t+ph-Math.min(v/1000,vmax)/vmax*ph;
if(pen)X.lineTo(x,y);else X.moveTo(x,y);pen=true;pt=p[0];});
X.stroke();});X.setLineDash([]);draw2();}
// Окремий графік лямбди: шкала 0–1 В, поріг багата/бідна пунктиром.
const C2=document.getElementById('tc2'),X2=C2&&C2.getContext('2d'),TH=LAMBDA_TH;
function draw2(){if(!C2)return;
const dpr=window.devicePixelRatio||1,w=C2.clientWidth,h=C2.clientHeight;
if(C2.width!==Math.round(w*dpr)||C2.height!==Math.round(h*dpr)){C2.width=Math.round(w*dpr);C2.height=Math.round(h*dpr);}
X2.setTransform(dpr,0,0,dpr,0,0);X2.clearRect(0,0,w,h);
const cs=getComputedStyle(document.documentElement);
const mu=cs.getPropertyValue('--muted').trim()||'#888',ln=cs.getPropertyValue('--line').trim()||'#333';
const l=34,r=44,t=8,b=20,pw=w-l-r,ph=h-t-b;if(pw<10)return;
const YM=1.2,now=P.length?P[P.length-1][0]:0,Y=v=>t+ph-Math.min(Math.max(v,0),YM)/YM*ph;
X2.font='11px system-ui,sans-serif';X2.lineWidth=1;X2.setLineDash([]);
for(let v=0;v<=YM+0.001;v+=0.2){const y=Y(v);X2.strokeStyle=ln;X2.beginPath();X2.moveTo(l,y);X2.lineTo(l+pw,y);X2.stroke();
X2.fillStyle=mu;X2.textAlign='right';X2.fillText(v.toFixed(1),l-4,y+4);}
X2.textAlign='center';const ws=W/1000;
for(let s=0;s<=ws;s+=ws/6){const x=l+pw-s/ws*pw;X2.fillText(s?'−'+Math.round(s)+' с':'0',x,h-4);}
X2.strokeStyle=mu;X2.setLineDash([4,4]);X2.beginPath();X2.moveTo(l,Y(TH));X2.lineTo(l+pw,Y(TH));X2.stroke();
X2.setLineDash([]);X2.fillStyle=mu;X2.textAlign='left';X2.fillText('багата',l+pw+4,Y(TH)-4);X2.fillText('бідна',l+pw+4,Y(TH)+12);
const L=smooth(5),bad=cs.getPropertyValue('--bad').trim()||'#ef4444';
// Два проходи: уся лінія бірюзова, поверх — червоним ділянки понад LAMBDA_MAX (поза діапазоном зонда).
[[ '#14b8a6',v=>true],[bad,v=>v/1000>LAMBDA_MAX]].forEach(([col,ok])=>{
X2.strokeStyle=col;X2.lineWidth=1.6;X2.beginPath();let pen=false,pt=0;
P.forEach((p,i)=>{const v=L[i],x=l+pw-(now-p[0])/W*pw;
if(v===null||v===undefined||x<l||!ok(v)){pen=false;return;}
if(pen&&p[0]-pt>3*step)pen=false;
const y=Y(v/1000);if(pen)X2.lineTo(x,y);else X2.moveTo(x,y);pen=true;pt=p[0];});
X2.stroke();});}
// Один запит за раз: інакше два одночасні запити з тим самим since додавали ті самі точки двічі
// (лінія «поверталась назад у часі»). Додатково відкидаємо точки, не новіші за останню.
let busy=false;
function poll(){if(busy)return;busy=true;fetch('/trend?since='+last).then(r=>r.json()).then(d=>{
step=d.step;W=d.win;if(d.now<last){P=[];last=0;}
const np=d.p.filter(p=>p[0]>last);
if(np.length){P=P.concat(np);last=P[P.length-1][0];}
while(P.length&&P[0][0]<last-W)P.shift();draw();}).catch(()=>{}).finally(()=>{busy=false;});}
// Опитування лише коли розкритий хоча б один із двох спойлерів — без зайвого трафіку Wi-Fi.
const D=document.getElementById('sp-chart'),D2=document.getElementById('sp-lambda');
const on=()=>D.open||(D2&&D2.open);
D.addEventListener('toggle',()=>{if(D.open){draw();poll();}});
if(D2)D2.addEventListener('toggle',()=>{if(D2.open){draw();poll();}});
setInterval(()=>{if(on())poll();},1000);window.addEventListener('resize',draw);
})();</script>)JS");

  // --- Логування ---
  // Стан — у заголовку спойлера, щоб було видно й у згорнутому вигляді.
  if (capture::active())
    out.printf("<details class=sp id=sp-log><summary>Логування<span class=cnt>#%u · %.0f Гц</span></summary>",
               capture::currentFileIndex(), 1000.0f / sampler::periodMs());
  else
    out.printf("<details class=sp id=sp-log><summary>Логування<span class=cnt>%s</span></summary>",
               !capture::allowed() ? "заблоковано" : (settings::get().log_on ? "пауза" : "вимкнено"));
  out.print("<div class=card>");
  if (capture::active()) {
    out.printf(
        "<div class=row><span>Файл</span><b>#%u</b></div>"
        "<div class=row><span>У файлі</span><span>%lu записів · %.0f с</span></div>"
        "<div class=row><span>Період</span><span>%u мс · %.0f Гц</span></div>"
        "<div class=row><span>Mode</span><span>%u</span></div>"
        "<a class='btn danger full' href=/stop>Пауза</a>"
        "<p class=muted style='margin:10px 0 0'>Поточний файл можна завантажити після паузи. "
        "Новий файл відкривається кожні %lu с (поки двигун стоїть — раз на %lu хв).</p>",
        capture::currentFileIndex(), static_cast<unsigned long>(capture::currentFileRecords()),
        capture::currentFileElapsedMs() / 1000.0f, sampler::periodMs(), 1000.0f / sampler::periodMs(),
        sampler::mode(), static_cast<unsigned long>(CAPTURE_FILE_DURATION_MS / 1000),
        static_cast<unsigned long>(CAPTURE_IDLE_FILE_MS / 60000));
  } else if (!capture::allowed()) {
    out.print("<p class=bad style='margin:0'>Запис заблоковано: ADS1115 не ініціалізувався при старті. "
              "Перевірте підключення і перезапустіть плату.</p>");
  } else {
    out.printf(
        "<span class=muted>Логування на паузі</span>"
        "<form action=/start method=get>"
        "<label>Період, мс<input name=period value=%u min=%u max=%u type=number></label>"
        "<label>Mode<input name=mode value=%u min=0 max=255 type=number></label>"
        "<input class=btn type=submit value='Продовжити запис'></form>",
        sampler::periodMs(), MIN_PERIOD_MS, MAX_PERIOD_MS, sampler::mode());
  }
  out.print("</div></details>");

  // --- Закриті файли у flash, новіші зверху ---

  // Кількість закритих файлів — для заголовка спойлера (до самого списку). На картці файлів може
  // бути сотні — показуємо WEB_FILES_SHOWN найновіших (один обхід каталогу, без перебору номерів).
  static uint16_t idxs[WEB_FILES_SHOWN];
  const uint16_t n_files = flash::fileCount();
  const uint16_t n_shown = flash::closedIndices(idxs, WEB_FILES_SHOWN);
  out.printf("<details class=sp id=sp-files><summary>Збережені записи<span class=cnt>%u</span></summary>"
             "<div class=card style='padding:4px 14px'>", n_files);
  if (n_files > n_shown)
    out.printf("<p class=muted style='margin:8px 0'>Показано %u найновіших з %u.</p>", n_shown, n_files);
  bool any = false;
  for (uint16_t k = 0; k < n_shown; ++k) {
    const uint16_t i = idxs[k];
    flash::Reader r;
    if (!r.open(i)) continue;
    const CaptureStats st = r.stats();
    r.close();
    any = true;
    const float seconds = st.duration_ms / 1000.0f;
    const char* tag = !st.stats_known                    ? "<span class=tag>обірвано</span>"
                      : (st.overruns || st.ads_errors) ? "<span class=tag>є помилки</span>"
                                                         : "";
    out.printf(
        "<div class=file><div><b>#%u</b>%s%s<div class=muted>%lu записів · %.0f с</div></div>"
        "<div class=acts><a class='btn sm' href='/dl?i=%u'>CSV</a>"
        "<a class='btn ghost' href='/del?i=%u' onclick=\"return confirm('Видалити файл %u?')\">✕</a></div>"
        "</div>",
        i, flash::isStartup(i) ? "<span class=tag>запуск</span>" : "", tag, static_cast<unsigned long>(st.count),
        seconds, i, i, i);
  }
  if (!any) out.print("<p class=muted style='margin:10px 0'>Немає закритих файлів</p>");
  out.print("</div>");
  if (any)
    out.print("<a class='btn ghost full' href=/delall onclick=\"return confirm('Видалити всі закриті файли?')\">"
              "Видалити всі файли</a>");
  out.print("</details>");

  // Стан спойлерів запам'ятовується в браузері (якщо сховище недоступне — усі згорнуті).
  out.print("<script>document.querySelectorAll('details.sp').forEach(d=>{"
            "try{if(localStorage.getItem(d.id)==='1'){d.open=true;}}catch(e){}"
            "d.addEventListener('toggle',()=>{try{localStorage.setItem(d.id,d.open?'1':'0');}catch(e){}});});"
            "</script>");

  out.printf("<footer class=muted>Коли бракує місця, найстаріші файли видаляються автоматично.<br>"
             "Wi-Fi %s · %s%s%s%s</footer></body></html>",
             AP_SSID, apIp(), home_net::mdnsOn() ? " · вдома: http://" : "",
             home_net::mdnsOn() ? NET_HOSTNAME : "", home_net::mdnsOn() ? ".local/" : "");
  out.finish();
}

// --- Налаштування домашньої мережі й NAS (окрема сторінка /settings) ---
// Друкує текст, безпечний для атрибута value='...'.
void printAttr(Print& out, const char* v) {
  for (; *v; ++v) {
    switch (*v) {
      case '&': out.print("&amp;"); break;
      case '<': out.print("&lt;"); break;
      case '>': out.print("&gt;"); break;
      case '\'': out.print("&#39;"); break;
      case '"': out.print("&quot;"); break;
      default: out.write(static_cast<uint8_t>(*v));
    }
  }
}

void field(Print& out, const char* label, const char* name, const char* type, const char* value,
           const char* hint) {
  out.printf("<label style='display:block;margin-top:10px'>%s<input form=cfg type=%s name=%s value='", label, type, name);
  printAttr(out, value);
  out.printf("' autocomplete=off autocapitalize=off style='width:100%%;margin-top:4px;background:var(--bg);"
             "color:var(--text);border:1px solid var(--line);border-radius:8px;padding:9px;font-size:15px'></label>");
  if (hint && hint[0]) out.printf("<div class=muted style='font-size:12px;margin-top:3px'>%s</div>", hint);
}

void check(Print& out, const char* name, const char* label, bool on) {
  out.printf("<label style='display:flex;gap:8px;align-items:center;margin-top:12px;font-size:15px;color:var(--text)'>"
             "<input form=cfg type=checkbox name=%s value=1%s> %s</label>", name, on ? " checked" : "", label);
}

void handleSettings() {
  const settings::Net n = settings::get();
  ChunkedPrint out(server);
  beginChunked("text/html; charset=utf-8");
  out.printf(
      "<!doctype html><html><head><meta charset=utf-8>"
      "<meta name=viewport content='width=device-width,initial-scale=1'>"
      "<title>Налаштування · " PROJECT_NAME "</title><style>%s</style></head><body>"
      "<header><h1>Налаштування<small>v%s</small></h1></header>",
      PAGE_CSS, FW_VERSION);
  printNav(out, 2);
  if (server.hasArg("ok"))
    out.print("<div class=card style='margin-bottom:10px'><span class='pill ok'>Збережено</span></div>");
  if (server.hasArg("imp"))
    out.print("<div class=card style='margin-bottom:10px'><span class='pill ok'>Налаштування імпортовано</span>"
              "<p class=muted style='margin:8px 0 0'>Паролі лишились поточні; байпас і точку доступу не змінено.</p></div>");
  if (server.hasArg("err"))
    out.printf("<div class=card style='margin-bottom:10px'><span class='pill bad'>Не збережено: %s</span></div>",
               server.arg("err") == "2" ? "стартове значення G19 поза межами" : "перевірте IP-адресу, шлюз і маску");

  // Підрозділи «Мережа / Файли / Плата» (власник 21.12.2026): кожен розділ — <section data-g=…>, вкладки
  // показують одну групу; вибір пам'ятається в адресі (#net, #files, #board).
  out.print("<style>.tabs{display:flex;gap:6px;margin:4px 0 6px}.tabs .btn.on{background:var(--accent);color:#fff}"
            "section[data-g]{display:none}section[data-g].on{display:block}</style>"
            "<div class=tabs><button class='btn sec sm' data-t=net>Мережа</button>"
            "<button class='btn sec sm' data-t=files>Файли</button><button class='btn sec sm' data-t=board>Плата</button></div>");

  // --- Програма на ПК: галочка «зв'язок» і перемикач каналу (власник 17.12.2026) ---
  {
    const bool on = n.pc_on, wifi = n.pc_ch_wifi;
    out.printf(
        "<section data-g=net><h2 id=pc>Програма на ПК</h2><div class=card>"
        "<form method=post action=/pclink style='margin:0'>"
        "<div style='display:flex;align-items:center;gap:14px;flex-wrap:wrap'>"
        "<label style='display:flex;gap:6px;align-items:center;font-size:15px;color:var(--text)'>"
        "<input type=checkbox name=on value=1%s onchange=this.form.submit()> Зв'язок з програмою</label>"
        "<span style='display:inline-flex;border:1px solid var(--line);border-radius:8px;overflow:hidden'>"
        "<label style='padding:6px 12px;cursor:pointer;%s'><input type=radio name=ch value=usb%s "
        "onchange=this.form.submit() style='display:none'>Кабель</label>"
        "<label style='padding:6px 12px;cursor:pointer;%s'><input type=radio name=ch value=wifi%s "
        "onchange=this.form.submit() style='display:none'>Wi-Fi</label></span>"
        "<span class='pill %s'>%s</span></div></form>"
        "<p class=muted style='margin:8px 0 0'>Працює один канал — той, що вибрано. Запам'ятовується. "
        "Без галочки плата програмі не відповідає, пам'яті й часу на це не витрачає. По Wi-Fi програма опитує "
        "плату ~10 разів за секунду: веб і NAS тоді повільніші — вмикайте лише на час роботи з програмою. "
        "Якщо веб чи NAS почали збоїти — зніміть галочку й подивіться, чи минуло.</p></div></section>",
        on ? " checked" : "",
        wifi ? "" : "background:var(--accent);color:#fff", wifi ? "" : " checked",
        wifi ? "background:var(--accent);color:#fff" : "", wifi ? " checked" : "",
        on ? "ok" : "warn", on ? (wifi ? "Wi-Fi" : "кабель") : "вимкнено");
  }

  // --- Стан мережі й NAS ---
  {
    const nas::Status ns = nas::status();
    out.print("<section data-g=net><h2>Стан мережі</h2><div class=card>");
    if (!settings::staConfigured())
      out.print("<div class=row><span>Домашня мережа</span><span class=muted>вимкнено / не задано</span></div>");
    else if (home_net::connected())
      out.printf("<div class=row><span>Домашня мережа</span><span>%s · %s</span></div>", home_net::ssid(),
                 home_net::ip());
    else
      out.printf("<div class=row><span>Домашня мережа</span><span class=muted>%s — не в зоні</span></div>",
                 home_net::ssid());
    out.printf("<div class=row><span>%s.local</span><span%s>%s</span></div>", NET_HOSTNAME, home_net::mdnsOn() ? "" : " class=muted",
               home_net::mdnsOn() ? "працює" : (n.mdns_on ? "після підключення" : "вимкнено"));
    char now_txt[24] = "";
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    if (home_net::timeSynced() &&
        home_net::formatLocal(static_cast<int64_t>(tv.tv_sec) * 1000, "%d.%m.%Y %H:%M", now_txt, sizeof(now_txt)))
      out.printf("<div class=row><span>Час</span><span>%s</span></div>", now_txt);
    else
      out.printf("<div class=row><span>Час</span><span class=muted>%s</span></div>",
                 n.ntp_on ? "ще не синхронізовано" : "вимкнено");
    // Лічильники (17.12.2026): що закінчується, коли веб перестає відповідати при живому пінгу.
    {
      const netdiag::Info c = netdiag::current(), pk = netdiag::peak();
      const uint32_t up = millis() / 60000UL;
      out.printf("</div></section><section data-g=board><h2>Стан плати</h2><div class=card>"
                 "<div class=row><span>Без перезапуску</span><span>%lu год %lu хв</span></div>"
                 "<div class=row><span>Причина перезапуску</span><span>%s",
                 static_cast<unsigned long>(up / 60), static_cast<unsigned long>(up % 60), netdiag::resetReason());
      if (boot_info::wdtTasks()[0]) out.printf(" (%s)", boot_info::wdtTasks());
      if (boot_info::prevKnown())
        out.printf(" · до того працювала %lu хв · запуск №%lu від увімкнення",
                   static_cast<unsigned long>(boot_info::prevUptimeS() / 60),
                   static_cast<unsigned long>(boot_info::bootCount()));
      out.print("</span></div>");
      out.printf("<div class=row><span>Пам'ять</span><span>вільно %lu КБ · мінімум %lu КБ · шматок %lu КБ</span></div>"
                 "</div></section><section data-g=net><div class=card style='margin-top:10px'>",
                 static_cast<unsigned long>(c.heap / 1024), static_cast<unsigned long>(c.heap_min / 1024),
                 static_cast<unsigned long>(c.heap_big / 1024));
      out.printf("<div class=row><span>Wi-Fi</span><span>%s</span></div>",   // крок 5, п. 5 (лише показ)
                 apOn() ? (settings::get().ap_fallback ? "Точка доступу: домашню мережу не знайдено"
                                                        : "Точка доступу")
                         : "Домашня мережа");
      if (home_net::connected()) {
        const int rssi = WiFi.RSSI();
        out.printf("<div class=row><span>Сигнал Wi-Fi</span><span%s>%d dBm · %s</span></div>",
                   rssi < -75 ? " class=bad" : "", rssi, rssi >= -60 ? "добрий" : rssi >= -70 ? "середній" : "слабкий");
      }
      const bool tcp_near = c.tcp_active + NETDIAG_WARN_LEFT >= netdiag::tcpMax();
      const bool so_near = c.sockets + NETDIAG_WARN_LEFT >= netdiag::socketsMax();
      out.printf("<div class=row><span>З'єднання TCP</span><span%s>зараз %u з %u (закриваються %u) · найбільше %u</span></div>"
                 "<div class=row><span>Сокети</span><span%s>зараз %u з %u · найбільше %u</span></div>",
                 tcp_near ? " class=bad" : "", c.tcp_active, netdiag::tcpMax(), c.tcp_closing, pk.tcp_active,
                 so_near ? " class=bad" : "", c.sockets, netdiag::socketsMax(), pk.sockets);
    }
    out.printf("<div class=row><span>NAS</span><span>%s</span></div>", n.upload_on ? ns.state : "вимкнено");
    if (ns.sent_count) {
      char when[24] = "";
      if (!home_net::formatLocal(ns.last_ok_ms, "%H:%M", when, sizeof(when)))
        snprintf(when, sizeof(when), "%lu хв тому", static_cast<unsigned long>((millis() - ns.last_ok_uptime) / 60000UL));
      out.printf("<div class=row><span>Відправлено</span><span>%lu файл(ів), останній о %s</span></div>"
                 "<div class=muted style='margin-top:6px;word-break:break-all'>%s</div>",
                 static_cast<unsigned long>(ns.sent_count), when, ns.last_name);
    }
    if (ns.last_err[0] && !apOn()) out.printf("<div class=bad style='margin-top:8px'>%s</div>", ns.last_err);
    if (ns.prune_info[0])
      out.printf("<div class=muted style='margin-top:6px'>Ліміт %u логів: %s</div>", NAS_KEEP_FILES, ns.prune_info);
    if (n.upload_on && home_net::connected())
      out.print("<a class='btn sec full' href=/nas/now>Відправити зараз</a>");
    // Очищення логів на NAS (запит власника 14.12.2026): лише наші dmrv_*.csv у папці з налаштувань.
    if (nas::clearPending())
      out.print("<div class=muted style='margin-top:8px'>Очищення NAS виконується… оновіть сторінку.</div>");
    else if (ns.clear_result[0])
      out.printf("<div class=muted style='margin-top:8px'>%s</div>", ns.clear_result);
    if (settings::ftpConfigured())
      out.print("<form method=post action=/nas/clear style='margin:0' "
                "onsubmit=\"return confirm('Видалити ВСІ логи dmrv_*.csv на NAS? Відновити їх буде неможливо.')\">"
                "<input class='btn danger full' type=submit value='Видалити всі логи на NAS'></form>");
    out.print("</div></section>");
  }

  // Порядок розділів (прохання власника 16.12.2026): запис логів → G19 → датчики → мережа й NAS → пам'ять.
  // Поля налаштувань належать формі #cfg (атрибут form=), тож картки можна ставити в будь-якому порядку.
  out.print("<form id=cfg method=post action=/settings style='display:none'></form>");
  // Запис логів: вмикається/вимикається тут і запам'ятовується (прохання власника 16.12.2026).
  {
    const bool on = n.log_on;
    out.printf(
        "<section data-g=files><h2>Запис логів</h2><div class=card><div class=row style='border:0;padding:0 0 10px'>"
        "<span>Запис у пам'ять плати</span><span class='pill %s'>%s</span></div>"
        "<form method=post action=/log style='margin:0'><input type=hidden name=on value=%d>"
        "<input class='btn %s full' type=submit value='%s'></form>"
        "<p class=muted style='margin:8px 0 0'>Запам'ятовується: після ввімкнення плати запис %s. "
        "Вимірювання, вихід G19, веб і карта працюють незалежно від цього.</p></div></section>",
        on ? "ok" : "warn", on ? "увімкнено" : "вимкнено", on ? 0 : 1, on ? "danger" : "",
        on ? "Вимкнути запис логів" : "Увімкнути запис логів", on ? "почнеться сам" : "не почнеться");
  }
  // Стартове значення виходу G19 (п. 9): поле тут, запис у EEPROM ЦАП — окремою кнопкою нижче.
  out.print("<section data-g=board><h2>Вихід G19</h2><div class=card>");
  char g19mv[8];
  snprintf(g19mv, sizeof(g19mv), "%u", n.g19_start_mv);
  char g19hint[320];
  snprintf(g19hint, sizeof(g19hint),
           "Напруга рідного ДМРВ при ввімкненому запалюванні й заглушеному двигуні, мВ (%u–%u). "
           "Плата виставляє її при старті й командою dac off.", G19_START_MIN_MV, G19_START_MAX_MV);
  field(out, "Стартове значення, мВ", "g19", "number", g19mv, g19hint);
  out.print("<button class='btn full' form=cfg>Зберегти</button>");
  // Пам'ять ЦАП (EEPROM): те, що MCP4725 видає одразу після ввімкнення живлення, ще до старту прошивки.
  // Записується лише цією кнопкою (ресурс записів EEPROM обмежений).
  if (g19::present()) {
    out.print("<div class=row style='margin-top:14px;border-top:1px solid var(--line);padding-top:10px'>"
              "<b style='font-size:14px'>Пам'ять ЦАП (EEPROM)</b><span></span></div>");
    out.printf("<div class=row><span>Після ввімкнення живлення</span><span>%.3f В</span></div>"
               "<div class=row><span>Стартове значення</span><span>%.3f В</span></div>",
               g19::eepromMillivolts() / 1000.0f, g19::startMillivolts() / 1000.0f);
    if (server.hasArg("ee") && g19::eepromLastFailed())
      out.print("<div class=bad style='margin-top:8px'>Запис у пам'ять ЦАП не вдався (I²C).</div>");
    if (g19::eepromMatchesStart()) {
      out.print("<p class=muted style='margin:8px 0 0'>Збігається — записувати не потрібно.</p>");
    } else {
      out.print("<p class=muted style='margin:8px 0 0'>Відрізняється: до старту прошивки (~0,3 с після "
                "ввімкнення) ЦАП видає значення з пам'яті. Записати стартове значення?</p>"
                "<form method=post action=/g19/eeprom style='margin:0'>"
                "<input class='btn sec full' type=submit value='Записати в пам&#39;ять ЦАП'></form>");
    }
  }
  out.print("</div>");
  out.print("<h2>Датчики</h2><div class=card>");
  check(out, "lam", "Лямбда-зонд підключено (A2: опитування, колонки в лозі, плитка наживо)", n.lambda_on);
  out.print("<button class='btn full' form=cfg>Зберегти</button>");
  out.print("</div>");
  // Крок 4: онлайн-навчання робочої карти (типово вимкнено).
  out.print("<h2>Онлайн-навчання карти</h2><div class=card>");
  check(out, "ol", "Онлайн-навчання карти увімкнено (лише коли «Що бачить ЕБУ» = 1)", n.ol_on);
  out.printf("<label style='display:block;margin-top:12px;font-size:15px'>Зберігати в пам'ять плати раз на, хв (1–10)"
             "<input form=cfg type=number name=ols min=1 max=10 value=%u style='width:100%%;margin-top:6px'></label>"
             "<p class=muted style='margin:6px 0 0'>Лише якщо карта змінилась; ще — коли двигун заглух, а плата живлена. "
             "Вимкнули запалення — втрачається навчене за останній проміжок.</p>"
             "<button class='btn full' form=cfg>Зберегти</button></div>", n.ol_save_min);
  out.print("</section><section data-g=net><h2>Мережа й NAS</h2>");
  out.print("<div class=card><b style='font-size:14px'>Домашня мережа Wi-Fi</b>");
  check(out, "son", "Підключатися до домашньої мережі", n.sta_on);
  out.printf("<p class=muted style='margin:6px 0 0'>Плата працює АБО своєю точкою доступу %s, АБО в домашній мережі — "
             "перемикає кнопка BOOT. Домашньої мережі немає 5 хв — плата сама вмикає точку доступу.</p>", AP_SSID);
  field(out, "Назва мережі (SSID)", "ss", "text", n.sta_ssid, "");
  field(out, "Пароль", "sp", "password", "", n.sta_pass[0] ? "Збережено. Залиште порожнім, щоб не змінювати." : "");
  out.printf("<div style='margin-top:12px;display:flex;gap:16px'>"
             "<label style='display:flex;gap:6px;align-items:center;font-size:15px;color:var(--text)'>"
             "<input form=cfg type=radio name=dhcp value=1%s onchange=ipv()> Адреса від роутера (DHCP)</label>"
             "<label style='display:flex;gap:6px;align-items:center;font-size:15px;color:var(--text)'>"
             "<input form=cfg type=radio name=dhcp value=0%s onchange=ipv()> Вручну</label></div><div id=ipf>",
             n.dhcp ? " checked" : "", n.dhcp ? "" : " checked");
  field(out, "IP-адреса", "ip", "text", n.ip, "Напр. 192.168.1.60 — поза діапазоном DHCP роутера.");
  field(out, "Шлюз", "gw", "text", n.gw, "Зазвичай адреса роутера, напр. 192.168.1.1");
  field(out, "Маска", "mk", "text", n.mask[0] ? n.mask : "255.255.255.0", "");
  field(out, "DNS", "dn", "text", n.dns, "Порожньо — як шлюз.");
  out.print("</div><script>function ipv(){document.getElementById('ipf').style.display="
            "document.querySelector('input[name=dhcp]:checked').value==='0'?'':'none';}ipv();</script>");
  out.print("</div>");
  out.print("<div class=card style='margin-top:10px'><b style='font-size:14px'>Служби</b>");
  check(out, "mdns", "Ім'я " NET_HOSTNAME_STR ".local (вдома сторінка відкривається за іменем)", n.mdns_on);
  check(out, "ntp", "Реальний час з інтернету (дата й час у назвах файлів на NAS)", n.ntp_on);
  out.print("</div>");
  out.print("<div class=card style='margin-top:10px'><b style='font-size:14px'>NAS (FTP)</b>");
  out.print("<p class=muted style='margin:0'>Закриті логи відправляються як CSV і після підтвердження NAS "
            "видаляються з плати. TrueNAS: System → Services → FTP, окремий користувач і dataset.</p>");
  field(out, "Адреса NAS", "fh", "text", n.ftp_host, "IP, напр. 192.168.1.10");
  char port[8];
  snprintf(port, sizeof(port), "%u", n.ftp_port);
  field(out, "Порт FTP", "fp", "number", port, "");
  field(out, "Користувач", "fu", "text", n.ftp_user, "");
  field(out, "Пароль", "fw", "password", "", n.ftp_pass[0] ? "Збережено. Залиште порожнім, щоб не змінювати." : "");
  field(out, "Папка на NAS", "fd", "text", n.ftp_dir, "Зазвичай порожньо: файли лягають у домашню теку користувача FTP. Підтеку вказуйте лише за потреби — створиться, якщо немає.");
  check(out, "on", "Відправляти логи на NAS", n.upload_on);
  out.print("<button class='btn full' form=cfg>Зберегти</button>");
  out.print("</div>");
  out.print("</section><section data-g=files>");
  // Картка microSD: стан і вільне місце (прохання власника 16.12.2026).
  if (flash::isSd()) {
    const flash::SdInfo si = flash::sdInfo();
    const bool ok = si.state == flash::SdState::Ok && flash::mounted();
    const char* type = si.card_type == 1 ? "MMC" : si.card_type == 2 ? "SDSC" : si.card_type == 3 ? "SDHC/SDXC" : "—";
    auto human = [](uint64_t b, char* buf, size_t n) {
      if (b >= 1024ULL * 1024 * 1024) snprintf(buf, n, "%.1f ГБ", b / 1073741824.0);
      else snprintf(buf, n, "%.0f МБ", b / 1048576.0);
    };
    out.printf("<h2>Картка microSD</h2><div class=card><div class=row style='border:0;padding:0 0 8px'>"
               "<span>Стан</span><span class='pill %s'>%s</span></div>",
               ok ? "ok" : "bad",
               ok ? "працює" : (si.state == flash::SdState::Lost ? "зникла — шукаю знову" : "немає або не читається"));
    if (ok) {
      char tot[24], fr[24], cap[24];
      human(si.total, tot, sizeof(tot));
      human(si.free, fr, sizeof(fr));
      human(si.card_bytes, cap, sizeof(cap));
      const unsigned used_pct = si.total ? static_cast<unsigned>((si.total - si.free) * 100 / si.total) : 0;
      out.printf("<div class=row><span>Тип і обсяг</span><span class=muted>%s · %s</span></div>"
                 "<div class=row><span>Вільно</span><span class=muted>%s з %s</span></div>"
                 "<div class=bar><i style='width:%u%%'></i></div>"
                 "<div class=row style='border:0'><span>Файлів логів</span><span class=muted>%u (не більше %u)</span></div>",
                 type, cap, fr, tot, used_pct, flash::fileCount(), SD_MAX_FILES);
    } else {
      out.print("<p class=muted style='margin:0'>Запис логів зупинено; вихід G19 і байпас працюють. Вставте картку "
                "(FAT32) — плата перевіряє кожні кілька секунд і підхопить її сама.</p>");
    }
    if (si.lost_count)
      out.printf("<p class=muted style='margin:8px 0 0'>Картка зникала з моменту старту: %lu раз.</p>",
                 static_cast<unsigned long>(si.lost_count));
    out.printf("<p class=muted style='margin:8px 0 0'>Коли вільного місця менше %u МБ або файлів більше %u — "
               "найстаріші видаляються автоматично. Відправлені на NAS файли з картки видаляються.</p></div>",
               static_cast<unsigned>(SD_RESERVE_BYTES / 1048576), SD_MAX_FILES);
  } else
  // Пам'ять для логів (перенесено з головної сторінки на прохання власника 14.12.2026).
  {
    const uint64_t total = flash::totalBytes();
    const uint64_t free_b = flash::freeBytes();
    const unsigned used_pct = total ? static_cast<unsigned>((total - free_b) * 100 / total) : 0;
    out.printf(
        "<h2>Пам'ять для логів</h2><div class=card><div class=row style='border:0;padding:0'>"
        "<span>Вільно</span><span class=muted>%u з %u КБ</span></div>"
        "<div class=bar><i style='width:%u%%'></i></div>"
        "<p class=muted style='margin:8px 0 0'>Коли бракує місця, найстаріші файли видаляються автоматично.</p></div>",
        static_cast<unsigned>(free_b / 1024), static_cast<unsigned>(total / 1024), used_pct);
  }

  // --- Експорт налаштувань (прохання власника 16.12.2026) ---
  out.print("<h2>Резервна копія налаштувань</h2><div class=card>"
            "<p class=muted style='margin:0 0 10px'>Файл JSON з усіма налаштуваннями плати: домашня мережа, NAS, "
            "служби, лямбда, стартове значення G19, байпас, запис логів, точка доступу. Паролі Wi-Fi і FTP "
            "у файл не потрапляють — лише позначка, чи вони задані.</p>"
            "<a class='btn sec full' href=/settings/export>Експортувати налаштування</a>"
            "<div style='margin-top:14px;border-top:1px solid var(--line);padding-top:10px'>"
            "<b style='font-size:14px'>Імпорт</b>"
            "<p class=muted style='margin:6px 0 10px'>Файл, експортований цією кнопкою. Поля перевіряються так само, "
            "як при «Зберегти». Паролі Wi-Fi і FTP лишаються поточні (у файлі їх немає). Програмний байпас і точку "
            "доступу імпорт не змінює — їх перемикайте кнопкою у вебі та кнопкою BOOT.</p>"
            "<input type=file id=imf accept='.json,application/json' style='width:100%;margin-bottom:10px'>"
            "<button class='btn sec full' style='margin-top:0' onclick='imp()'>Імпортувати налаштування</button>"
            "<div class=muted id=imst style='margin-top:8px'></div></div></div>");
  // Імпорт (прохання власника 16.12.2026): браузер читає JSON і надсилає ту саму форму, що й «Зберегти»
  // (POST /settings — та сама перевірка полів), а запис логів — через /log. Без розбору JSON на платі.
  out.printf("<script>const LOG_NOW=%s;", n.log_on ? "true" : "false");
  out.print(R"JS(function imp(){const f=document.getElementById('imf').files[0],s=document.getElementById('imst');
if(!f){s.textContent='Оберіть файл налаштувань (.json).';return;}
const r=new FileReader();r.onload=async()=>{let j;try{j=JSON.parse(r.result);}catch(e){s.textContent='Це не JSON.';return;}
if(!j||j.format!=='dmrv-settings-1'){s.textContent='Це не файл налаштувань Digifant MAP (dmrv-settings-1).';return;}
if(!confirm('Застосувати налаштування з файлу '+f.name+'? Паролі лишаться поточні.'))return;
const w=j.home_wifi||{},v=j.services||{},n=j.nas||{},p=new URLSearchParams(),str=x=>(x===undefined||x===null)?'':String(x);
if(w.enabled)p.append('son','1');p.append('dhcp',w.dhcp===false?'0':'1');p.append('ip',str(w.ip));p.append('gw',str(w.gateway));
p.append('mk',str(w.mask));p.append('dn',str(w.dns));p.append('ss',str(w.ssid));
if(v.mdns_dmrv_local)p.append('mdns','1');if(v.ntp)p.append('ntp','1');if(j.lambda_connected)p.append('lam','1');if(j.online_learn){if(j.online_learn.on)p.append('ol','1');p.append('ols',j.online_learn.save_min);}
if(j.g19_start_mv)p.append('g19',str(j.g19_start_mv));
p.append('fh',str(n.host));p.append('fp',str(n.port||21));p.append('fu',str(n.user));p.append('fd',str(n.dir));if(n.upload)p.append('on','1');
s.textContent='Надсилаю…';
try{const res=await fetch('/settings',{method:'POST',body:p});
if(res.url.indexOf('err=')>=0){s.textContent=res.url.indexOf('err=2')>=0?'Не імпортовано: стартове значення G19 поза межами.':'Не імпортовано: перевірте IP-адресу, шлюз і маску у файлі.';return;}
if(typeof j.logging==='boolean'&&j.logging!==LOG_NOW)await fetch('/log',{method:'POST',body:new URLSearchParams({on:j.logging?'1':'0'})});
location.href='/settings?imp=1';}catch(e){s.textContent='Зв’язок обірвався. Якщо змінилась мережа — відкрийте сторінку знову й перевірте налаштування.';}};
r.readAsText(f);}
)JS" "</script>");

  // --- Оновлення прошивки файлом .bin (перенесено з головної сторінки) ---
  out.print("</section><section data-g=board><h2>Оновлення прошивки</h2><div class=card>");
  out.print(flash::isSd()
                ? "<p class=muted style='margin:0 0 10px'>Лише при заглушеному двигуні. Логування стане на паузу, "
                  "логи на картці лишаються, після оновлення плата перезапуститься. "
                : "<p class=muted style='margin:0 0 10px'>Лише при заглушеному двигуні. Логування стане на паузу, "
                  "<b>перед прошивкою всі логи буде видалено</b>, після оновлення плата перезапуститься. ");
  out.print(
      "Файл: Arduino IDE → Скетч → Експортувати скомпільований бінарний файл → "
      "<b>dmrv_logger.ino.bin</b> (не merged/bootloader).</p>"
      "<input type=file id=fw accept='.bin' style='width:100%;margin-bottom:10px'>"
      "<button class='btn full' style='margin-top:0' onclick='upd()'>Оновити прошивку</button>"
      "<div class=muted id=fwst style='margin-top:8px'></div></div>"
      "<script>");
  out.printf("const SDK=%s;", flash::isSd() ? "true" : "false");
  out.print(
      "function upd(){const f=document.getElementById('fw').files[0],s=document.getElementById('fwst');"
      "if(!f){s.textContent='Оберіть файл .bin';return;}"
      "if(!confirm('Оновити прошивку файлом '+f.name+'? '+(SDK?'Логи на картці лишаються.':'Перед прошивкою всі логи буде ВИДАЛЕНО.')+' Двигун має бути заглушений.'))return;"
      "const d=new FormData();d.append('fw',f);const x=new XMLHttpRequest();"
      "x.upload.onprogress=e=>{if(e.lengthComputable)s.textContent='Завантаження '+Math.round(e.loaded*100/e.total)+'%';};"
      "x.onload=()=>{s.textContent=x.responseText;if(x.status==200)setTimeout(()=>location.reload(),15000);};"
      "x.onerror=()=>{s.textContent='Зв’язок обірвався. Якщо плата перезапускається — оновіть сторінку за 15 с';};"
      "x.open('POST','/update');x.send(d);s.textContent='Завантаження 0%';}"
      "</script>");

  // Назва прошивки, що стоїть, — у самому кінці сторінки налаштувань (прохання власника 16.12.2026).
  out.printf("<div class=card style='margin-top:18px'><div class=row style='border:0;padding:0'>"
             "<span>Прошивка, що стоїть</span><b style='font-size:13px;word-break:break-all;text-align:right'>%s</b>"
             "</div></div></section>", fwFull());
  // Вкладки: група з адреси (#net / #files / #board), інакше остання вибрана, інакше «Мережа».
  out.print(R"JS(<script>(()=>{const G=['net','files','board'];let g=location.hash.slice(1);if(g==='pc')g='net';
if(G.indexOf(g)<0){try{g=localStorage.getItem('stab')||'';}catch(e){}}if(G.indexOf(g)<0)g='net';
function show(x){g=x;document.querySelectorAll('section[data-g]').forEach(e=>e.classList.toggle('on',e.dataset.g===x));
document.querySelectorAll('.tabs .btn').forEach(b=>b.classList.toggle('on',b.dataset.t===x));
try{localStorage.setItem('stab',x);}catch(e){}history.replaceState(null,'','#'+x);}
document.querySelectorAll('.tabs .btn').forEach(b=>b.onclick=()=>show(b.dataset.t));show(g);})();</script>)JS");
  out.print("<footer class=muted>Паролі зберігаються лише в пам'яті плати й на сторінці не показуються.</footer>"
            "</body></html>");
  out.finish();
}

void handleSettingsSave() {
  const settings::Net old = settings::get();
  settings::Net n = old;
  n.sta_on = server.hasArg("son");
  n.dhcp = server.arg("dhcp") != "0";
  strlcpy(n.ip, server.arg("ip").c_str(), sizeof(n.ip));
  strlcpy(n.gw, server.arg("gw").c_str(), sizeof(n.gw));
  strlcpy(n.mask, server.arg("mk").c_str(), sizeof(n.mask));
  strlcpy(n.dns, server.arg("dn").c_str(), sizeof(n.dns));
  if (!n.dhcp) {
    IPAddress a;
    if (!a.fromString(n.ip) || !a.fromString(n.gw) || !a.fromString(n.mask) || (n.dns[0] && !a.fromString(n.dns))) {
      server.sendHeader("Location", "/settings?err=1");
      server.send(303);
      return;
    }
  }
  n.mdns_on = server.hasArg("mdns");
  n.lambda_on = server.hasArg("lam");
  n.ol_on = server.hasArg("ol");
  if (server.hasArg("ols")) {
    const long v = server.arg("ols").toInt();
    if (v >= 1 && v <= 10) n.ol_save_min = static_cast<uint8_t>(v);
  }
  if (server.hasArg("g19")) {
    const long mv = server.arg("g19").toInt();
    if (mv < G19_START_MIN_MV || mv > G19_START_MAX_MV) {
      server.sendHeader("Location", "/settings?err=2");
      server.send(303);
      return;
    }
    n.g19_start_mv = static_cast<uint16_t>(mv);
  }
  n.ntp_on = server.hasArg("ntp");
  strlcpy(n.sta_ssid, server.arg("ss").c_str(), sizeof(n.sta_ssid));
  if (server.arg("sp").length()) strlcpy(n.sta_pass, server.arg("sp").c_str(), sizeof(n.sta_pass));
  if (!n.sta_ssid[0]) n.sta_pass[0] = 0;
  strlcpy(n.ftp_host, server.arg("fh").c_str(), sizeof(n.ftp_host));
  const long port = server.arg("fp").toInt();
  n.ftp_port = (port > 0 && port < 65536) ? static_cast<uint16_t>(port) : 21;
  strlcpy(n.ftp_user, server.arg("fu").c_str(), sizeof(n.ftp_user));
  if (server.arg("fw").length()) strlcpy(n.ftp_pass, server.arg("fw").c_str(), sizeof(n.ftp_pass));
  strlcpy(n.ftp_dir, server.arg("fd").c_str(), sizeof(n.ftp_dir));
  n.upload_on = server.hasArg("on");
  const bool net_changed = !settings::sameNetwork(old, n);
  settings::set(n);
  if (n.g19_start_mv != old.g19_start_mv) {
    g19::setStartMillivolts(n.g19_start_mv);
    if (!g19::active()) g19::toSafe();   // вихід у стартовому стані — одразу нове значення (EEPROM не чіпаємо)
  }
  nas::requestNow();
  server.sendHeader("Location", "/settings?ok=1");
  server.send(303);
  if (net_changed) home_net::apply();   // після відповіді: телефон може на мить відключитися
}

// Явна дія власника: стартове значення в EEPROM ЦАП. Пише цикл двигуна; чекаємо до ~0,4 с.
void handleG19Eeprom() {
  g19::requestEepromWrite();
  for (int i = 0; i < 40 && g19::eepromBusy(); i++) vTaskDelay(pdMS_TO_TICKS(10));
  server.sendHeader("Location", "/settings?ee=1");
  server.send(303);
}

// Програмний байпас: вмикає/вимикає цикл двигуна; стан зберігається (NVS). Вимкнення на працюючому
// двигуні заборонене.
// Експорт налаштувань у JSON (прохання власника 16.12.2026). Паролі Wi-Fi і FTP не експортуються —
// вони зберігаються лише в пам'яті плати (правило проєкту); замість них — «задано: так/ні».
void printJsonStr(Print& out, const char* v) {
  out.print('"');
  for (; *v; ++v) {
    const unsigned char c = static_cast<unsigned char>(*v);
    if (c == '"' || c == '\\') { out.print('\\'); out.print(static_cast<char>(c)); }
    else if (c < 0x20) out.printf("\\u%04x", c);
    else out.print(static_cast<char>(c));
  }
  out.print('"');
}

void handleSettingsExport() {
  const settings::Net n = settings::get();
  char stamp[24] = "";
  char fname[64];
  int64_t now_ms = 0;
  {
    struct timeval tv;
    gettimeofday(&tv, nullptr);
    if (tv.tv_sec > 1700000000) now_ms = static_cast<int64_t>(tv.tv_sec) * 1000;
  }
  if (now_ms && home_net::formatLocal(now_ms, "%Y-%m-%d_%H-%M", stamp, sizeof(stamp)))
    snprintf(fname, sizeof(fname), "attachment; filename=dmrv_settings_%s.json", stamp);
  else
    snprintf(fname, sizeof(fname), "attachment; filename=dmrv_settings.json");
  server.sendHeader("Content-Disposition", fname);
  ChunkedPrint out(server);
  beginChunked("application/json; charset=utf-8");
  auto b = [](bool v) { return v ? "true" : "false"; };
  out.print("{\n  \"format\": \"dmrv-settings-1\",\n  \"firmware\": ");
  printJsonStr(out, fwFull());
  out.print(",\n  \"exported\": ");
  printJsonStr(out, stamp[0] ? stamp : "");
  out.print(",\n  \"home_wifi\": {\"enabled\": ");
  out.print(b(n.sta_on));
  out.print(", \"ssid\": ");
  printJsonStr(out, n.sta_ssid);
  out.printf(", \"password_set\": %s, \"dhcp\": %s, \"ip\": ", b(n.sta_pass[0] != 0), b(n.dhcp));
  printJsonStr(out, n.ip);
  out.print(", \"gateway\": ");
  printJsonStr(out, n.gw);
  out.print(", \"mask\": ");
  printJsonStr(out, n.mask);
  out.print(", \"dns\": ");
  printJsonStr(out, n.dns);
  out.printf("},\n  \"services\": {\"mdns_dmrv_local\": %s, \"ntp\": %s},\n  \"nas\": {\"host\": ",
             b(n.mdns_on), b(n.ntp_on));
  printJsonStr(out, n.ftp_host);
  out.printf(", \"port\": %u, \"user\": ", n.ftp_port);
  printJsonStr(out, n.ftp_user);
  out.printf(", \"password_set\": %s, \"dir\": ", b(n.ftp_pass[0] != 0));
  printJsonStr(out, n.ftp_dir);
  out.printf(", \"upload\": %s},\n", b(n.upload_on));
  out.printf("  \"lambda_connected\": %s,\n  \"g19_start_mv\": %u,\n  \"bypass\": %s,\n"
             "  \"logging\": %s,\n  \"access_point\": %s,\n  \"pc_link\": {\"on\": %s, \"channel\": \"%s\"},\n"
             "  \"online_learn\": {\"on\": %s, \"save_min\": %u},\n",
             b(n.lambda_on), n.g19_start_mv, b(n.bypass_on), b(n.log_on), b(n.ap_on), b(n.pc_on), n.pc_ch_wifi ? "wifi" : "usb",
             b(n.ol_on), static_cast<unsigned>(n.ol_save_min));
  // Довідково — сталі прошивки, від яких залежать значення (змінюються лише новою прошивкою).
  out.printf("  \"firmware_constants\": {\"mcp4725_vref_mv\": %u, \"g19_load_comp\": %.3f, "
             "\"map_kpa_est\": [%.2f, %.2f], \"period_ms\": %u, \"lambda_poll_ms\": %u, \"nas_keep_files\": %u}\n}\n",
             MCP4725_VREF_MV, G19_LOAD_COMP, MAP_KPA_EST_OFFSET, MAP_KPA_EST_SLOPE, sampler::periodMs(),
             LAMBDA_POLL_MS, NAS_KEEP_FILES);
  out.finish();
}

// Скрипт перемикача «Екран не гасне»: віддається один раз, далі телефон бере з кешу (тиждень).
void handleScreenAwakeJs() {
  server.sendHeader("Cache-Control", "max-age=604800");
  server.send_P(200, "application/javascript", SCREEN_AWAKE_JS, sizeof(SCREEN_AWAKE_JS) - 1);
}

// Програма на ПК по Wi-Fi — лише коли ввімкнено перемикач (рішення власника 17.12.2026); інакше коротка відмова.
bool pcWifiAllowed() {
  if (settings::pcWifiOn()) return true;
  server.send(403, "text/plain", "PC link over Wi-Fi is off in board settings");
  return false;
}

void handlePcLive() {
  if (!pcWifiAllowed()) return;
  char json[400];
  pc::liveJson(json, sizeof(json));
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", json);
}

void handlePcInfo() {
  if (!pcWifiAllowed()) return;
  ChunkedPrint out(server);
  server.sendHeader("Cache-Control", "no-store");
  beginChunked("application/json");
  pc::printInfo(out);
  out.finish();
}

void handlePcProblems() {
  if (!pcWifiAllowed()) return;
  ChunkedPrint out(server);
  server.sendHeader("Cache-Control", "no-store");
  beginChunked("application/json");
  web::printProblemsJson(out);
  out.finish();
}

// «Програма на ПК»: on (галочка) і ch=usb|wifi (канал). Запам'ятовуються.
void handlePcSwitch() {
  settings::Net n = settings::get();
  n.pc_on = server.hasArg("on");
  if (server.hasArg("ch")) n.pc_ch_wifi = server.arg("ch") == "wifi";
  settings::set(n);   // кабель вимкнено — svc звільнить чергу й задачу потоку (див. dmrv_logger.ino)
  server.sendHeader("Location", "/settings#pc");
  server.send(303);
}

void handleLogSwitch() {
  settings::Net n = settings::get();
  n.log_on = server.arg("on") == "1";
  settings::set(n);
  if (n.log_on) capture::start(nullptr);
  else capture::stop(nullptr);   // штатно закрити поточний файл
  server.sendHeader("Location", "/settings");
  server.send(303);
}

void handleG19Map() {
  const bool ok = sampler::setG19Map(server.arg("on") == "1");
  server.sendHeader("Location", ok ? "/map" : "/map?gm=run");
  server.send(303);
}

void handleBypass() {
  const bool ok = sampler::setBypass(server.arg("on") == "1");
  server.sendHeader("Location", ok ? "/" : "/?bp=run");
  server.send(303);
}

// --- Карта 16×16 (окрема сторінка /map; лише перегляд, на G19 не впливає) ---
void handleMap() {
  ChunkedPrint out(server);
  beginChunked("text/html; charset=utf-8");
  out.printf(
      "<!doctype html><html><head><meta charset=utf-8>"
      "<meta name=viewport content='width=device-width,initial-scale=1'>"
      "<title>Карта · " PROJECT_NAME "</title><style>%s"
      "#mt{border-collapse:separate;border-spacing:2px;table-layout:fixed;width:100%%;min-width:540px;font-size:11px}"
      "#mt td{text-align:center;padding:4px 0;border-radius:4px;cursor:pointer;white-space:nowrap}"
      "#mt td.h{color:var(--muted);cursor:default}#mt td.e{color:var(--muted)}"
      "#mt td.cur{outline:2px solid var(--warn);outline-offset:-2px}#mt td.cur2{outline:1px dashed var(--warn);outline-offset:-2px}#mt td.sel{outline:2px solid var(--text);outline-offset:-2px}"
      ".vb{display:flex;gap:6px;flex-wrap:wrap;margin-bottom:10px}.vb .btn.on{background:var(--accent);color:#fff}"
      "</style></head><body>"
      "<header><h1>Карта 16×16<small>v%s</small></h1></header>",
      PAGE_CSS, FW_VERSION);
  printNav(out, 1);
  if (map16::resetNotice()) {   // один раз після оновлення, що змінило формат зібраної карти (крок 2)
    out.print("<div class=card style='margin-bottom:10px'>Зібрану карту скинуто після оновлення прошивки "
              "(тепер одна карта замість двох) — плата збирає її заново.</div>");
    map16::resetNoticeShown();
  }
  // Перемикач SA1 (власник 21.12.2026, для тесту): власник сам перемикає SA1 і ставить тут те саме положення.
  // 3 — G19 з робочої карти (ecu_src = 3), 1 — ЕБУ на рідному ДМРВ, режим карти вимкнено (ecu_src = 1).
  if (g19::present()) {
    const bool p3 = g19::mapRequested();
    out.printf("<div class=card style='margin-bottom:10px'><div class=row style='border:0;padding:0'>"
               "<span>Перемикач SA1</span><span style='display:inline-flex;border:1px solid var(--line);border-radius:8px;overflow:hidden'>"
               "<form method=post action=/g19map style='margin:0'><input type=hidden name=on value=0>"
               "<button style='padding:6px 16px;border:0;cursor:pointer;%s'>1</button></form>"
               "<form method=post action=/g19map style='margin:0' onsubmit=\"return confirm('Положення 3: G19 з робочої карти. "
               "SA1 на платі перемкнено в 3?')\"><input type=hidden name=on value=1>"
               "<button style='padding:6px 16px;border:0;cursor:pointer;%s'>3</button></form></span></div>"
               "<p class=muted style='margin:8px 0 0'>%s Плата SA1 не бачить: перемкнули на платі — поставте тут те саме. "
               "З 3 на 1 — лише на заглушеному двигуні (вихід G19 стає стартовим значенням).</p>%s</div>",
               p3 ? "background:transparent;color:var(--text)" : "background:var(--accent);color:#fff",
               p3 ? "background:var(--accent);color:#fff" : "background:transparent;color:var(--text)",
               p3 ? "3 — ЕБУ отримує робочу карту (де комірки порожні, збій ДАД або оберти нижче 300 — рідний ДМРВ)."
                  : "1 — ЕБУ працює від рідного ДМРВ; плата вчиться (якщо онлайн-навчання ввімкнено).",
               server.hasArg("gm") ? "<p><span class='pill bad'>Двигун працює: спершу заглушіть, потім перемикайте на 1.</span></p>" : "");
  }
  out.print("<div class=vb id=mb><button class='btn sec sm on' data-m=0>Зібрана</button>"
            "<button class='btn sec sm' data-m=2>Робоча</button>"
            "<span class=muted id=me style='align-self:center;margin-left:4px'></span></div>"
            "<div class=vb id=vb><button class='btn sec sm on' data-v=0>ДМРВ</button>"
            "<button class='btn sec sm' data-v=4>Онлайн</button></div>"
            "<div class=card style='padding:8px;overflow-x:auto'><table id=mt></table></div>"
            "<div class=card id=mi style='margin-top:10px;font-size:14px'>Торкніться комірки — покажу подробиці.</div>"
            "<p class=muted>Рядки — тиск ДАД (сітка VanKo, кПа за орієнтовною шкалою), стовпці — оберти. "
            "Комірки заповнює сама плата: напруга штатного ДМРВ у сталих режимах (медіана 0,2 с, ДАД не змінюється), "
            "у програмному байпасі не заповнюються. Жовті рамки — 4 комірки, які зараз використовуються (суцільна — найбільша частка; частка — у деталях комірки). «·» — даних ще немає (базова карта VanKo Flow 3.6 "
            "для комірки — у її деталях). Карта зберігається в пам'яті плати раз на хвилину. "
            "«Робоча» — окрема карта для правок (імпорт таблиці нижче): плата змінює її лише онлайн-навчанням (якщо ввімкнено); "
            "згодом саме вона стане таблицею для виходу G19. "
            "На вихід G19 впливає лише робоча карта і лише в положенні 3 перемикача SA1 угорі.</p>"
            "<div style='display:flex;gap:10px;flex-wrap:wrap;margin-top:10px'>"
            "<form method=post action=/map/reset style='margin:0' "
            "onsubmit=\"return confirm('Скинути карту «'+(MP===2?'робоча':'зібрана')+'»? Її комірки буде очищено.')\">"
            "<input type=hidden name=m id=rm value=0><button class='btn ghost'>Скинути цю карту</button></form></div>");
  char wcrc[16];
  if (const uint32_t crc = map16::workCrc()) snprintf(wcrc, sizeof(wcrc), "%08lX", static_cast<unsigned long>(crc));
  else strcpy(wcrc, "порожня");
  // Робоча карта: заповнення, таблиця 16×16 для правок, імпорт (рішення власника 16.12.2026).
  // П. 15: коли робочу карту востаннє надіслано на NAS (review/board/).
  char nasmap[256];
  {
    const nas::Status ns = nas::status();
    char when[24] = "";
    if (ns.map_ok_ms) home_net::formatLocal(ns.map_ok_ms, "%d.%m %H:%M", when, sizeof(when));
    if (apOn())
      snprintf(nasmap, sizeof(nasmap), "<p class=muted style='margin:8px 0 0'>На NAS: режим точки доступу — надішлеться в домашній мережі.</p>");
    else if (ns.map_err[0])
      snprintf(nasmap, sizeof(nasmap), "<p class=muted style='margin:8px 0 0'>На NAS: <span class=bad>не надіслано — %s</span></p>", ns.map_err);
    else if (ns.map_name[0])
      snprintf(nasmap, sizeof(nasmap), "<p class=muted style='margin:8px 0 0'>На NAS: %s%s%s</p>", ns.map_name, when[0] ? " · " : "", when);
    else
      snprintf(nasmap, sizeof(nasmap), "<p class=muted style='margin:8px 0 0'>На NAS (review/board/): надсилається сама, коли змінилась і двигун стоїть.</p>");
  }
  out.printf(
      "<h2>Робоча карта</h2><div class=card>"
      "<p style='margin:0 0 10px'>Контрольна сума: <b>%s</b> "
      "<span class=muted>— пишеться в кожен лог (рядок work_map_crc32), щоб знати, з якою картою їхали</span></p>"
      "<p class=muted style='margin:0 0 10px'>Файл карти — профіль VanKo Flow (.json; власник 21.12.2026: CSV лише "
      "в логах). Імпорт замінює всю робочу карту; зібрана карта не змінюється.</p>"
      "<div style='display:flex;gap:10px;flex-wrap:wrap'>"
      "<form method=post action=/map/work/seed style='margin:0' onsubmit=\"return confirm('Заповнити робочу карту з "
      "зібраної? Комірки, де менше %u кадрів, — з VanKo. Поточна робоча карта буде замінена.')\">"
      "<button class='btn sec'>Заповнити із зібраної</button></form>"
      "</div>"
      "<input type=file id=wf accept='.json,application/json' style='width:100%%;margin:12px 0 10px'>"
      "<button class='btn sec full' style='margin-top:0' onclick='wimp()'>Імпортувати робочу карту</button>"
      "<button class='btn sec full' style='margin-top:10px' onclick='wexp()'>Зберегти робочу карту в профіль VanKo</button>"
      "<p class=muted style='margin:8px 0 0'>Профіль VanKo Flow (.json) підходить без перетворень: з нього береться лише карта "
      "з поправкою. Для збереження оберіть той самий файл вище: у ньому зміниться лише карта.</p>"
      "<div class=muted id=wst style='margin-top:8px'></div>%s</div>"
      // Крок 4: онлайн-навчання (вимикач — у «Налаштуваннях»; вид «Онлайн» — кнопка над картою, режим «Робоча»).
      "<h2>Онлайн-навчання</h2><div class=card><p class=muted id=ol style='margin:0 0 10px'>Оберіть «Робоча» — покажу стан.</p>"
      "<p class=muted style='margin:0 0 10px'>Поки ЕБУ працює від рідного ДМРВ (SA1 = 1, перемикач угорі — на 1), "
      "плата в сталих режимах потроху підтягує робочу карту до рідного ДМРВ: не більше 10 мВ за раз і 150 мВ за поїздку. "
      "Вид «Онлайн» — зміна за поїздку, мВ. Перед першою зміною в поїздці попередня карта йде в резервні (3 останні).</p>"
      "<div style='display:flex;gap:10px;flex-wrap:wrap'>"
      "<form method=post action=/map/learn style='margin:0' onsubmit=\"return confirm('Повернути попередню версію "
      "робочої карти? Поточна буде замінена.')\"><input type=hidden name=a value=restore>"
      "<button class='btn sec'>Повернути попередню версію</button></form>"
      "<form method=post action=/map/learn style='margin:0'><input type=hidden name=a value=reset>"
      "<button class='btn ghost'>Скинути лічильники</button></form></div></div>",
      wcrc, MAP16_SEED_MIN_FRAMES, nasmap);
  if (server.hasArg("wi")) out.printf("<p><span class='pill ok'>Робочу карту імпортовано: %s комірок</span></p>",
                                      server.arg("wi").c_str());
  if (map16::saveFailed()) out.print("<p><span class='pill bad'>Карта не зберігається в пам'ять плати</span></p>");
  out.print("<script>const K=[");
  for (uint8_t r = 0; r < MAP16_N; r++) out.printf("%s%.0f", r ? "," : "", map16::rowKpa(r));
  out.print("],KV=[");
  for (uint8_t r = 0; r < MAP16_N; r++) out.printf("%s%.2f", r ? "," : "", map16::rowMapV(r));
  out.print("],C=[");
  for (uint8_t c = 0; c < MAP16_N; c++) out.printf("%s%u", c ? "," : "", MAP16_RPM[c]);
  out.print("],VK=[");
  for (uint8_t r = 0; r < MAP16_N; r++)
    for (uint8_t c = 0; c < MAP16_N; c++) out.printf("%s%u", (r || c) ? "," : "", map16::vankoMv(r, c));
  out.print("];\n"
R"JS(const N=16,T=document.getElementById('mt'),I=document.getElementById('mi');let V=0,MP=0,D=null,busy=0,sel=-1;
const td=[];{let h='<tr><td class=h>кПа</td>'+C.map(x=>'<td class=h>'+x+'</td>').join('')+'</tr>';
for(let r=N-1;r>=0;r--){h+='<tr><td class=h>'+K[r]+'</td>';for(let c=0;c<N;c++)h+='<td data-i='+(r*N+c)+'></td>';h+='</tr>';}
T.innerHTML=h;T.querySelectorAll('td[data-i]').forEach(e=>{td[+e.dataset.i]=e;e.onclick=()=>{sel=+e.dataset.i;draw();};});}
document.querySelectorAll('#vb .btn').forEach(b=>b.onclick=()=>{V=+b.dataset.v;document.querySelectorAll('#vb .btn').forEach(x=>x.classList.toggle('on',x===b));draw();poll(1);});
document.querySelectorAll('#mb .btn').forEach(b=>b.onclick=()=>{MP=+b.dataset.m;document.getElementById('rm').value=MP;
document.querySelectorAll('#mb .btn').forEach(x=>x.classList.toggle('on',x===b));D=null;draw();poll(1);});
// Профіль VanKo Flow (VanKo.Flow.34) — спільний файл карти для всіх пристроїв (рішення власника 21.12.2026).
// мВ = (K + offset) · 16 · 5000 / 4096, як vankoMv(); код ЦАП VanKo обмежує до 4050 (4944 мВ).
const VA=[0,85,170,204,255,289,340,374,425,510,595,680,765,850,935,1020],VMAX=4944;
function vkp(t){let p;try{p=JSON.parse(t);}catch(e){throw'файл .json пошкоджений';}
if(!p||p.format!=='VanKo.Flow.34')throw'це не профіль VanKo Flow (VanKo.Flow.34)';
if(JSON.stringify(p.rpmAxis)!==JSON.stringify(C)||JSON.stringify(p.adcAxis)!==JSON.stringify(VA))throw'осі профілю не збігаються з сіткою плати';
if(!Number.isInteger(p.offset)||Math.abs(p.offset)>30)throw'поправка поза межами −30…+30';
if(!Array.isArray(p.map)||p.map.length!==N||p.map.some(r=>!Array.isArray(r)||r.length!==N||r.some(k=>typeof k!=='number'||!(k>=0&&k<=255))))throw'карта в профілі не 16×16 або значення поза 0–255';
return p;}
function vkl(p){const l=[];p.map.forEach((r,i)=>r.forEach((k,c)=>l.push(i+','+c+','+Math.min(VMAX,Math.max(0,Math.round((k+p.offset)*78.125/4))))));return l;}
async function wexp(){const f=document.getElementById('wf').files[0],s=document.getElementById('wst');
if(!f){s.textContent='Оберіть профіль VanKo (.json), у який зберегти карту.';return;}
try{const p=vkp((await f.text()).replace(/^\uFEFF/,'')),r=await fetch('/map.json?m=2');if(!r.ok)throw'плата не віддала карту';
const d=await r.json();let e=0;for(let i=0;i<N*N;i++){const x=d.c[i];if(!x[1]){e++;continue;}
p.map[Math.floor(i/N)][i%N]=Math.min(255,255-p.offset,Math.max(0,Math.round((x[0]*4/78.125-p.offset)*10)/10));}
const a=document.createElement('a');a.href=URL.createObjectURL(new Blob([JSON.stringify(p,null,2)],{type:'application/json'}));
a.download='DigifantMAP_VanKo_'+new Date().toISOString().slice(0,16).replace(/[-:]/g,'').replace('T','_')+'.json';a.click();
s.textContent='Збережено'+(e?'; не задано на платі, лишено з файлу: '+e+' комірок':'')+'.';}catch(e){s.textContent='Не збережено: '+(typeof e==='string'?e:'помилка читання');}}
// Імпорт робочої карти: лише профіль VanKo (.json); CSV на сторінці карти не використовується (власник 21.12.2026).
function wimp(){const f=document.getElementById('wf').files[0],s=document.getElementById('wst');
if(!f){s.textContent='Оберіть профіль VanKo (.json).';return;}
const rd=new FileReader();rd.onload=async()=>{let lines;try{
lines=vkl(vkp(String(rd.result).replace(/^\uFEFF/,'')));
if(!lines.length)throw'жодного значення';}catch(e){s.textContent='Не імпортовано: '+e;return;}
if(!confirm('Замінити робочу карту даними з '+f.name+' ('+lines.length+' комірок)?'))return;
s.textContent='Надсилаю…';
try{const r=await fetch('/map/work',{method:'POST',headers:{'Content-Type':'text/plain'},body:lines.join('\n')});
const t=await r.text();if(!r.ok){s.textContent='Плата не прийняла: '+t;return;}location.href='/map?wi='+lines.length;}
catch(e){s.textContent='Зв’язок обірвався.';}};rd.readAsText(f);}
const f2=v=>(v/1000).toFixed(2);
// Вага комірки i у поточній позиції двигуна (4 сусідні комірки, як для G19 і навчання); PM — найбільша.
let PM=0;function PW(i){if(!D||!D.pos)return 0;const[r0,c0,fr,fc]=D.pos,r=Math.floor(i/N),c=i%N;
if(r<r0||r>r0+1||c<c0||c>c0+1)return 0;return(r===r0?1-fr:fr)*(c===c0?1-fc:fc);}
function cell(i){const c=D?D.c[i]:[0,0,0,0];return{mv:c[0],n:c[1],mn:c[2],mx:c[3],vk:VK[i]};}
function draw(){PM=0;if(D&&D.pos){const[r0,c0]=D.pos;for(const i of[r0*N+c0,r0*N+c0+1,(r0+1)*N+c0,(r0+1)*N+c0+1])PM=Math.max(PM,PW(i));}
for(let i=0;i<N*N;i++){const e=td[i],x=cell(i);let t='',bg='',cls='';
if(V===0&&!x.n){t='·';cls='e';}   // порожня комірка — крапка (VanKo — у деталях комірки)
if(V===0&&x.n){t=f2(x.mv);bg='rgba(59,130,246,'+(0.12+0.68*x.mv/5000).toFixed(2)+')';}
if(V===4){const L=D&&D.learn&&D.learn.cells?D.learn.cells[i]:null;if(L&&(L[0]||L[2])){const d=L[1],a=Math.min(Math.abs(d)/150,1);t=(d>0?'+':'')+d;
bg=d===0?'var(--line)':(d>0?'rgba(239,68,68,':'rgba(59,130,246,')+(0.15+0.6*a).toFixed(2)+')';}else{t='·';cls='e';}}
const w=PW(i);e.textContent=t;e.style.background=bg;e.className=cls+(w>0.02?(w===PM?' cur':' cur2'):'')+(sel===i?' sel':'');}
document.querySelector('#vb [data-v="0"]').textContent=MP===2?'Робоча':'ДМРВ';
document.getElementById('me').textContent=D?('двигун зараз: '+(D.run?'працює':'не працює')+(D.pos?' · рамки — 4 комірки, що зараз використовуються':'')):'';
if(sel>=0){const x=cell(sel),r=Math.floor(sel/N),c=sel%N,ws=PW(sel);I.textContent='≈'+K[r]+' кПа (ДАД ≈'+KV[r].toFixed(2)+' В) · '+C[c]+' об/хв: '+(ws>0.005?'зараз використовується '+Math.round(ws*100)+' % · ':'')+
(x.n?(MP===2?'робоча '+f2(x.mv)+' В · ':'ДМРВ '+f2(x.mv)+' В (мін '+f2(x.mn)+', макс '+f2(x.mx)+', кадрів '+x.n+') · '):(MP===2?'не задано · ':'даних ще немає · '))+'VanKo '+f2(x.vk)+' В'+
(x.n?' · різниця '+((x.mv-x.vk)>0?'+':'')+((x.mv-x.vk)/1000).toFixed(2)+' В':'')+
(D&&D.learn&&D.learn.cells?(()=>{const L=D.learn.cells[sel];return ' · онлайн: за поїздку '+L[0]+' онов., '+(L[1]>0?'+':'')+L[1]+' мВ; від скидання '+L[2]+' онов., '+(L[3]>0?'+':'')+L[3]+' мВ'+(L[4]?', востаннє '+new Date(L[4]*1000).toLocaleString():'');})():'');}
const OL=document.getElementById('ol');if(OL)OL.textContent=D&&D.learn?('Онлайн-навчання: '+(D.learn.on?'увімкнено':'вимкнено')+' · оновлень '+D.learn.updates+' · межа '+D.learn.limit+' · порядок '+D.learn.order+' · записів у пам\'ять '+D.learn.nvs_writes+' · резервних версій '+D.learn.backups.length):'';}
async function poll(f){if(busy&&!f)return;busy=1;const m=MP;try{const r=await fetch('/map.json?m='+m+(m===2?'&learn='+((V===4||sel>=0)?1:0):''));if(r.ok){const d=await r.json();if(m===MP){D=d;draw();}}}catch(e){}busy=0;}
draw();poll();setInterval(poll,1000);
)JS" "</script></body></html>");
  out.finish();
}

void handleMapJson() {
  ChunkedPrint out(server);
  server.sendHeader("Cache-Control", "no-store");
  const uint8_t m = static_cast<uint8_t>(server.arg("m").toInt());
  if (m != 0 && m != 2) { server.send(400, "text/plain", "m: 0 (collected) or 2 (work)"); return; }
  beginChunked("application/json");
  // Сторінка «Карта» опитує щосекунди: комірки навчання (≈7 КБ) — лише з learn=1 (вид «Онлайн» або вибрана
  // комірка); без аргументу — як раніше, з комірками (програма на ПК).
  web::printMapJson(out, m, !server.hasArg("learn") || server.arg("learn") == "1");
  out.finish();
}

void handleMapReset() {
  const uint8_t m = static_cast<uint8_t>(server.arg("m").toInt());
  if (m != 0 && m != 2) { server.send(400, "text/plain", "m: 0 (collected) or 2 (work)"); return; }
  if (m == 2) map16::workClear();
  else map16::reset(map16::COLLECTED_MAP);
  server.sendHeader("Location", "/map");
  server.send(303);
}

// Імпорт робочої карти: тіло — рядки «рядок,стовпець,мВ» (браузер перетворює профіль VanKo сам).
// Замінює всю робочу карту; комірок, яких немає в тілі, — не задано.
void handleMapWorkImport() {
  map16::MvGrid& w = map16::scratchMv();   // svc
  for (uint8_t r = 0; r < MAP16_N; r++)
    for (uint8_t c = 0; c < MAP16_N; c++) w[r][c] = map16::WORK_EMPTY;
  const String body = server.arg("plain");
  unsigned count = 0;
  int start = 0;
  while (start < static_cast<int>(body.length())) {
    int end = body.indexOf('\n', start);
    if (end < 0) end = body.length();
    unsigned r = 0, c = 0, mv = 0;
    const String line = body.substring(start, end);
    start = end + 1;
    if (!line.length()) continue;
    if (sscanf(line.c_str(), "%u,%u,%u", &r, &c, &mv) != 3 || r >= MAP16_N || c >= MAP16_N || mv > 5000) {
      server.send(400, "text/plain; charset=utf-8", "некоректний рядок: " + line);
      return;
    }
    w[r][c] = static_cast<uint16_t>(mv);
    count++;
  }
  if (!count) { server.send(400, "text/plain; charset=utf-8", "жодного значення"); return; }
  if (!map16::workSet(w)) { server.send(500, "text/plain; charset=utf-8", "не вдалося зберегти в пам'ять плати"); return; }
  server.send(200, "text/plain", "OK");
}

// Крок 4: «Повернути попередню версію» і «Скинути лічильники» зі сторінки /map.
void handleMapLearn() {
  const String a = server.arg("a");
  if (a == "restore") olearn::restorePrevious();
  else if (a == "reset") olearn::resetCounters();
  server.sendHeader("Location", "/map");
  server.send(303);
}

// Крок 4, для програми через Wi-Fi: GET /pc/learn[?cells=1] — стан; POST on=0|1, mask=HEX64, reset=1, restore=1.
void handlePcLearn() {
  if (!pcWifiAllowed()) return;
  bool ok = true;
  if (server.method() == HTTP_POST) {
    if (server.hasArg("on")) olearn::setOn(server.arg("on") == "1");
    if (server.hasArg("mask")) ok = olearn::setMaskHex(server.arg("mask").c_str()) && ok;
    if (server.hasArg("reset")) olearn::resetCounters();
    if (server.hasArg("restore")) ok = olearn::restorePrevious() && ok;
  }
  if (!ok) { server.send(400, "text/plain", "error"); return; }
  ChunkedPrint out(server);
  server.sendHeader("Cache-Control", "no-store");
  beginChunked("application/json");
  olearn::printJson(out, server.hasArg("cells"));
  out.finish();
}

void handleMapWorkSeed() {
  map16::workSeedFromCollected(MAP16_SEED_MIN_FRAMES);
  server.sendHeader("Location", "/map");
  server.send(303);
}

void handleNasClear() {
  nas::requestClear();
  server.sendHeader("Location", "/settings");
  server.send(303);
}

void handleNasNow() {
  nas::requestNow();
  server.sendHeader("Location", "/");
  server.send(303);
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
  snprintf(hdr, sizeof(hdr), "attachment; filename=dmrv_%03u%s.csv", idx, flash::isStartup(idx) ? "_start" : "");
  server.sendHeader("Content-Disposition", hdr);
  char src[16];
  snprintf(src, sizeof(src), "flash:%u", idx);

  ChunkedPrint out(server);
  beginChunked("text/csv");
  csv::printBegin(out, r.fixedMeta(), r.stats(), src);
  Sample s;
  uint32_t rows = 0;
  while (r.next(s)) {
    csv::printRow(out, r.fixedMeta(), s, r.timeUs());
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
  char kpa_txt[24] = "—";
  char ref_txt[24] = "помилка";
  if (s.map_adc == MAP_NONE) {
    strlcpy(map_txt, "байпас", sizeof(map_txt));   // у байпасі ДАД не опитується
  } else if (!(s.flags & FLAG_MAP_ADC_ERR)) {
    const float u = s.map_adc * k * m.map_divider_ratio;
    snprintf(map_txt, sizeof(map_txt), "%.3f В", u);
    if (MAP_KPA_EST_ENABLED)
      snprintf(kpa_txt, sizeof(kpa_txt), "≈%.0f кПа", MAP_KPA_EST_OFFSET + MAP_KPA_EST_SLOPE * u);
  }
  if (!(s.flags & FLAG_REF_ADC_ERR)) snprintf(ref_txt, sizeof(ref_txt), "%.3f В", s.ref_adc * k * m.ref_divider_ratio);

  char flags_txt[200] = "";
  if (s.flags & FLAG_MAP_ADC_ERR) strlcat(flags_txt, "MAP не читається; ", sizeof(flags_txt));
  if (s.flags & FLAG_REF_ADC_ERR) strlcat(flags_txt, "ДМРВ не читається; ", sizeof(flags_txt));
  if (s.flags & FLAG_RPM_NO_SIGNAL) strlcat(flags_txt, "немає імпульсів RPM; ", sizeof(flags_txt));
  if (s.flags & FLAG_LATE_SAMPLE) strlcat(flags_txt, "запізнення циклу; ", sizeof(flags_txt));
  // Лямбда: останнє опитування (у поточному записі її може не бути — опитується рідше).
  char lam_txt[16] = "—";
  const char* lam_s = "";
  int16_t lam_raw = 0;
  bool lam_err = false;
  if (sampler::lastLambda(lam_raw, lam_err)) {
    if (lam_err) {
      lam_s = "не читається";
      strlcat(flags_txt, "лямбда не читається; ", sizeof(flags_txt));
    } else {
      // Показ з поправкою зсуву (крок 2 п. 16а); у лозі lambda_v лишається сирою.
      const float v = lam_raw * (ADS_FSR_LAMBDA_V / 32768.0f) + lamoff::currentMv() / 1000.0f;
      snprintf(lam_txt, sizeof(lam_txt), "%.3f В", v);
      lam_s = v > LAMBDA_VALID_MAX_V ? "поза діапазоном" : (v > LAMBDA_RICH_V ? "багата" : "бідна");
    }
  }
  if (!flags_txt[0]) strlcpy(flags_txt, "OK", sizeof(flags_txt));

  // Вихід G19 — задане значення ЦАП (не виміряне: окремого входу для виміру немає).
  char g19_txt[16] = "—";
  const char* g19_s = "ЦАП MCP4725 не знайдено";
  if (g19::present()) {
    snprintf(g19_txt, sizeof(g19_txt), "%.3f В", g19::lastMillivolts() / 1000.0f);
    static char start_s[64];
    snprintf(start_s, sizeof(start_s), "стартове значення (%.2f В)", g19::startMillivolts() / 1000.0f);
    g19_s = g19::bypassActive() ? "байпас: повторює вхід ДМРВ"
          : g19::mapActive()    ? ((s.flags & FLAG_G19_MAP) ? "з робочої карти" : "режим карти: запасний — вхід ДМРВ")
          : g19::active()       ? "тестове значення (команда dac)"
                                : start_s;
  }

  char json[720];
  snprintf(json, sizeof(json),
           "{\"rpm\":\"%.0f\",\"hz\":\"%.1f Гц\",\"map\":\"%s\",\"map_kpa\":\"%s\",\"ref\":\"%s\",\"g19\":\"%s\",\"g19s\":\"%s\",\"lam\":\"%s\",\"lams\":\"%s\",\"ol\":\"%s\",\"flags\":\"%s\"}",
           rpm::periodToRpm(s.rpm_period_us, m.rpm_pulses_per_rev), rpm::periodToHz(s.rpm_period_us),
           map_txt, kpa_txt, ref_txt, g19_txt, g19_s, lam_txt, lam_s,
           settings::onlineLearnOn() ? "увімкнено" : "вимкнено", flags_txt);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json; charset=utf-8", json);
}

// Точки графіка, новіші за ?since=<t_ms>, у JSON: {"now","step","win","p":[[t,rpm,map,ref,out,lam],...]}.
// Напруги в мВ; null — немає значення. Клієнт кожну секунду забирає лише нові точки.
void printMv(Print& out, uint16_t v) {
  if (v == TREND_NA) out.print("null");
  else out.print(v);
}

void handleTrend() {
  const uint32_t since = static_cast<uint32_t>(strtoul(server.arg("since").c_str(), nullptr, 10));
  server.sendHeader("Cache-Control", "no-store");
  beginChunked("application/json");
  ChunkedPrint out(server);
  out.printf("{\"now\":%lu,\"step\":%lu,\"win\":%lu,\"p\":[",
             static_cast<unsigned long>(millis()), static_cast<unsigned long>(TREND_STEP_MS),
             static_cast<unsigned long>(TREND_LEN * TREND_STEP_MS));
  const uint16_t count = g_trend_count;
  const uint16_t start = (g_trend_head + TREND_LEN - count) % TREND_LEN;
  bool first = true;
  for (uint16_t i = 0; i < count; i++) {
    const TrendPt& p = g_trend[(start + i) % TREND_LEN];
    if (p.t_ms <= since) continue;
    if (!first) out.print(',');
    first = false;
    out.printf("[%lu,%u,", static_cast<unsigned long>(p.t_ms), p.rpm);
    printMv(out, p.map_mv); out.print(',');
    printMv(out, p.ref_mv); out.print(',');
    printMv(out, p.out_mv); out.print(',');
    printMv(out, p.lam_mv); out.print(']');
  }
  out.print("]}");
  out.finish();
}

// --- Оновлення прошивки (OTA через завантаження файлу) ---
// Записується в другий слот прошивки; поточна прошивка не чіпається, доки новий образ
// не записаний і не перевірений повністю. При будь-якій помилці стара прошивка лишається,
// перезапуску немає, логування відновлюється.
String g_update_err;
bool g_update_resume = false;   // чи відновлювати логування, якщо оновлення не вдалося
bool g_update_busy = false;     // іде прийом файлу прошивки
bool g_update_refused = false;  // відмова: двигун працює (#98, п. 3)
bool g_restart_when_stopped = false;   // прошивку записано при працюючому двигуні — перезапуск після зупинки
uint32_t g_stopped_since_ms = 0;
uint32_t g_update_last_ms = 0;  // останній отриманий шматок

// Оновлення не вдалося або обірвалося: стара прошивка лишається — повернути логування й NAS.
void updateCleanup() {
  if (Update.isRunning()) Update.abort();
  if (g_update_busy && g_update_resume) capture::start(nullptr);
  g_update_busy = false;
  nas::pauseForUpdate(false);
}

void handleUpdateUpload() {
  HTTPUpload& up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    g_update_err = "";
    g_update_refused = false;
    // Issue #98, п. 3: при працюючому двигуні не оновлюємо — запис у flash зупиняє цикл, а наприкінці
    // плата перезапускається. Без сигналу обертів перевірка не спрацює (видно лише за обертами).
    if (sampler::engineRunning()) {
      g_update_refused = true;
      g_update_err = "двигун працює (є оберти) — заглушіть двигун і повторіть";
      return;
    }
    g_update_resume = capture::active();
    g_update_busy = true;
    g_update_last_ms = millis();
    nas::pauseForUpdate(true);   // NAS не ділить Wi-Fi і картку з файлом прошивки
    capture::stop(nullptr);   // штатно закрити поточний файл логу перед записом прошивки
    // Логи у внутрішній flash видаляються ПЕРЕД записом прошивки (вказівка власника). На картці microSD
    // логи прошивці не заважають — не видаляються (рішення власника 16.12.2026).
    if (!flash::isSd()) flash::removeAll();
    if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) g_update_err = Update.errorString();
  } else if (up.status == UPLOAD_FILE_WRITE) {
    g_update_last_ms = millis();
    // Update сам перевіряє заголовок образу ESP32 і відхиляє не-прошивку.
    if (g_update_err.isEmpty() && Update.write(up.buf, up.currentSize) != up.currentSize)
      g_update_err = Update.errorString();
  } else if (up.status == UPLOAD_FILE_END) {
    if (g_update_err.isEmpty() && !Update.end(true)) g_update_err = Update.errorString();
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    // Раніше тут лишалися зупиненими логування (до перезапуску) — тепер прибираємо одразу.
    if (!g_update_refused) g_update_err = "завантаження перервано";
    updateCleanup();
  }
}

void handleUpdateDone() {
  if (g_update_err.isEmpty() && !Update.isFinished()) g_update_err = "файл не отримано";
  if (!g_update_err.isEmpty()) {
    updateCleanup();
    server.send(g_update_refused ? 409 : 500, "text/plain; charset=utf-8",
                "Помилка оновлення: " + g_update_err + ". Стара прошивка працює далі.");
    return;
  }
  // Ще раз перед перезапуском (#98, п. 3): двигун завели під час завантаження — нова прошивка вже записана
  // й стане при наступному запуску, а сам перезапуск — коли двигун зупиниться (web::loop).
  if (sampler::engineRunning()) {
    g_restart_when_stopped = true;
    if (g_update_resume) capture::start(nullptr);   // до перезапуску лог і NAS працюють далі
    g_update_busy = false;
    nas::pauseForUpdate(false);
    server.send(200, "text/plain; charset=utf-8",
                "Прошивку записано. Двигун працює — плата перезапуститься сама після його зупинки.");
    return;
  }
  server.send(200, "text/plain; charset=utf-8", "Прошивку оновлено. Плата перезапускається…");
  delay(500);   // дати відповіді дійти до телефона
  ESP.restart();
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

// Явне форматування пошкодженої пам'яті з веб-сторінки (замість Serial "format YES").
void handleFormat() {
  if (!flash::mounted()) {
    capture::stop(nullptr);
    if (flash::format()) capture::start(nullptr);   // запис продовжиться, якщо ADS1115 у порядку
  }
  redirectHome();
}

void handleDeleteAll() {
  flash::removeAll();
  redirectHome();
}

}  // namespace

bool g_routes = false;   // маршрути реєструються один раз; точка доступу може вмикатися знову
bool g_ap_on = false;    // точка доступу DigiMAP (веб може працювати й без неї — через домашню мережу)

void registerRoutes() {
  if (!g_routes) {
    server.on("/", handleRoot);
    server.on("/dl", handleDownload);
    server.on("/live", handleLive);
    server.on("/trend", handleTrend);
    server.on("/start", handleStart);
    server.on("/stop", handleStop);
    server.on("/del", handleDelete);
    server.on("/delall", handleDeleteAll);
    server.on("/format", HTTP_POST, handleFormat);
    server.on("/update", HTTP_POST, handleUpdateDone, handleUpdateUpload);
    server.on("/settings", HTTP_GET, handleSettings);
    server.on("/settings", HTTP_POST, handleSettingsSave);
    server.on("/nas/now", handleNasNow);
    server.on("/nas/clear", HTTP_POST, handleNasClear);
    server.on("/g19/eeprom", HTTP_POST, handleG19Eeprom);
    server.on("/bypass", HTTP_POST, handleBypass);
    server.on("/g19map", HTTP_POST, handleG19Map);
    server.on("/log", HTTP_POST, handleLogSwitch);
    server.on("/pclink", HTTP_POST, handlePcSwitch);
    server.on("/pc/live", HTTP_GET, handlePcLive);
    server.on("/pc/info", HTTP_GET, handlePcInfo);
    server.on("/pc/problems", HTTP_GET, handlePcProblems);
    server.on("/ns.js", HTTP_GET, handleScreenAwakeJs);
    server.on("/settings/export", HTTP_GET, handleSettingsExport);
    server.on("/map", HTTP_GET, handleMap);
    server.on("/map.json", HTTP_GET, handleMapJson);
    server.on("/map/reset", HTTP_POST, handleMapReset);
    server.on("/map/work", HTTP_POST, handleMapWorkImport);
    server.on("/map/work/seed", HTTP_POST, handleMapWorkSeed);
    server.on("/map/learn", HTTP_POST, handleMapLearn);
    server.on("/time", HTTP_POST, handleTime);
    server.on("/pc/learn", handlePcLearn);
    g_routes = true;
  }
  if (!g_started) server.begin();
  g_started = true;
}

// Крок 5: радіо працює АБО точкою доступу, АБО клієнтом домашньої мережі (ніколи AP_STA).
void startAp() {
  boot_info::mark("wifi>ap");
  home_net::beforeModeChange();   // п. 16.1: mDNS зупинити ДО зміни режиму радіо (інакше — ризик збою)
  // Крок 5, п. 3: спершу повністю зупинити поточний режим (WIFI_OFF), потім запустити інший.
  WiFi.disconnect(false, true);
  WiFi.mode(WIFI_OFF);
  WiFi.mode(WIFI_AP);
  WiFi.softAP(AP_SSID, AP_PASSWORD);
  registerRoutes();
  g_ap_on = true;
  g_sta_lost_since = 0;
}

void startSta() {
  boot_info::mark("wifi>sta");
  home_net::beforeModeChange();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  WiFi.mode(WIFI_STA);
  home_net::radioOn();
  registerRoutes();
  g_ap_on = false;
  g_sta_lost_since = millis();   // відлік до переходу на точку доступу — від початку пошуку
}

// Запам'ятати режим (рідкісна дія — запис у NVS лише при зміні). fallback — точку доступу ввімкнено, бо
// домашню мережу не знайдено (п. 5: підпис у «Стані»); будь-яке натискання BOOT цю ознаку скидає.
void saveMode(bool fallback = false) {
  settings::Net n = settings::get();
  if (n.ap_on != g_ap_on || n.ap_fallback != fallback) {
    n.ap_on = g_ap_on;
    n.ap_fallback = fallback;
    settings::set(n);
  }
}

// JSON карти m (0 зібрана, 2 робоча; 1 більше немає) — для /map.json і для кабелю (команда "pc map N").
// Лише із задачі сервісів (svc): статичні буфери.
namespace {
// Рядок UTF-8 → вміст рядка JSON лише ASCII: \" \\ керівні символи й усе не-ASCII як \uXXXX.
void printJsonAscii(Print& out, const char* s) {
  const uint8_t* p = reinterpret_cast<const uint8_t*>(s);
  while (*p) {
    uint32_t cp = *p++;
    if (cp >= 0x80) {
      int extra = cp >= 0xF0 ? 3 : cp >= 0xE0 ? 2 : cp >= 0xC0 ? 1 : -1;
      if (extra < 0) { cp = 0xFFFD; extra = 0; }   // байт продовження без початку
      else cp &= extra == 3 ? 0x07 : extra == 2 ? 0x0F : 0x1F;
      for (; extra > 0 && (*p & 0xC0) == 0x80; extra--) cp = (cp << 6) | (*p++ & 0x3F);
      if (extra) cp = 0xFFFD;   // обірвана послідовність
    }
    if (cp == '"' || cp == '\\') { out.write('\\'); out.write(static_cast<uint8_t>(cp)); }
    else if (cp >= 0x20 && cp < 0x80) out.write(static_cast<uint8_t>(cp));
    else if (cp < 0x10000) out.printf("\\u%04X", static_cast<unsigned>(cp));
    else {
      cp -= 0x10000;
      out.printf("\\u%04X\\u%04X", static_cast<unsigned>(0xD800 + (cp >> 10)), static_cast<unsigned>(0xDC00 + (cp & 0x3FF)));
    }
  }
}
}  // namespace

void printProblemsJson(Print& out) {
  out.print("{\"p\":[");
  bool first = true;
  forEachProblem([&](const char* cls, const char* text) {
    out.printf("%s{\"l\":\"%s\",\"t\":\"", first ? "" : ",", cls);
    first = false;
    printJsonAscii(out, text);
    out.print("\"}");
  });
  out.print("]}");
}

void printMapJson(Print& out, uint8_t m, bool learn_cells) {
  map16::CellGrid& cells = map16::scratch();   // svc — єдина задача вебу; спільний буфер, не на стеку
  int8_t cr = -1, cc = -1, cm = -1;
  map16::snapshot(map16::COLLECTED_MAP, cells, cr, cc, cm);   // для робочої — лише поточна комірка
  if (m == 2) {   // робоча карта: [мВ, 1, мВ, мВ] або нулі для незаданої комірки
    map16::MvGrid& w = map16::scratchMv();   // svc
    map16::workSnapshot(w);
    for (uint8_t r = 0; r < MAP16_N; r++)
      for (uint8_t c = 0; c < MAP16_N; c++) {
        const bool set = w[r][c] != map16::WORK_EMPTY;
        cells[r][c] = map16::Cell{set ? w[r][c] : uint16_t(0), set ? w[r][c] : uint16_t(0),
                                  set ? w[r][c] : uint16_t(0), uint16_t(set ? 1 : 0)};
      }
  }
  out.printf("{\"m\":%u,\"run\":%s,\"cm\":%d,", static_cast<unsigned>(m),
             sampler::engineRunning() ? "true" : "false", cm);
  if (cr >= 0) out.printf("\"cur\":[%d,%d],", cr, cc);
  else out.print("\"cur\":null,");
  {   // 4 комірки, які зараз використовуються (G19 з карти, онлайн-навчання): нижній вузол і частки
    uint8_t r0, c0;
    float fr, fc;
    if (map16::currentPos(r0, c0, fr, fc)) out.printf("\"pos\":[%u,%u,%.3f,%.3f],\"c\":[", r0, c0, fr, fc);
    else out.print("\"pos\":null,\"c\":[");
  }
  for (uint8_t r = 0; r < MAP16_N; r++)
    for (uint8_t c = 0; c < MAP16_N; c++) {
      const map16::Cell& x = cells[r][c];
      out.printf("%s[%u,%u,%u,%u]", (r || c) ? "," : "", x.mean_mv, x.n, x.min_mv, x.max_mv);
    }
  out.print("]");
  if (m == 2) {   // крок 4, п. 11: що вивчено онлайн
    out.print(",\"learn\":");
    olearn::printJson(out, learn_cells);
  }
  out.print("}");
}

void begin() {
  // П. 16.2: Arduino за замовчуванням пише налаштування Wi-Fi у flash (NVS) при кожному WiFi.begin/softAP —
  // а запис у flash зупиняє обидва ядра. Режим і мережу плата тримає у своїх налаштуваннях, тож не треба.
  WiFi.persistent(false);
  if (!WEB_ENABLED) return;
  // Режим з NVS (ap_on: true — точка доступу, false — домашня мережа). Мережу не задано — лише точка доступу.
  if (!settings::get().ap_on && settings::staConfigured()) startSta();
  else startAp();
}

bool setWifi(bool on) {
  if (!WEB_ENABLED) return false;
  if (!on && !settings::staConfigured()) on = true;   // домашньої мережі немає — лишається точка доступу
  if (on && !g_ap_on) startAp();
  else if (!on && g_ap_on) startSta();
  saveMode();
  return g_ap_on;
}

bool apOn() { return g_ap_on; }

void loop() {
  if (!g_started) return;
  server.handleClient();
  // Нова прошивка вже записана, а двигун працював: перезапуск, коли обертів немає 3 с поспіль (#98, п. 3).
  if (g_restart_when_stopped) {
    if (sampler::engineRunning()) g_stopped_since_ms = 0;
    else if (!g_stopped_since_ms) g_stopped_since_ms = millis();
    else if (millis() - g_stopped_since_ms > 3000) {
      Serial.println("# firmware update: engine stopped - restarting into the new firmware");
      delay(100);
      ESP.restart();
    }
  }
  // Страховка: прийом прошивки завис (з'єднання зникло без сповіщення) — за 30 с повернути логування й NAS.
  if (g_update_busy && millis() - g_update_last_ms > 30000) {
    Serial.println("# firmware update: no data for 30 s, cancelled - old firmware keeps running");
    updateCleanup();
  }
  trendTick();

  // Режим домашньої мережі: мережу прибрали в налаштуваннях або її немає STA_FALLBACK_MS поспіль —
  // точка доступу (запам'ятовується до наступного натискання BOOT).
  if (g_ap_on) return;
  const uint32_t now = millis();
  if (now - g_last_check_ms < 1000) return;
  g_last_check_ms = now;
  if (home_net::connected()) { g_sta_lost_since = 0; return; }
  if (!g_sta_lost_since) g_sta_lost_since = now;
  if (!settings::staConfigured() || now - g_sta_lost_since >= STA_FALLBACK_MS) {
    startAp();
    saveMode(true);
    Serial.printf("# home network not found for %lu min - access point %s on (BOOT - back to home network)\n",
                  static_cast<unsigned long>(STA_FALLBACK_MS / 60000UL), AP_SSID);
  }
}

bool running() { return g_started; }

bool hasProblems() {
  bool any = false;
  forEachProblem([&](const char* cls, const char*) {
    if (cls[0] == 'b') any = true;   // лише "bad" (червоні); "warn" — стан, не збій; "muted" — довідка
  });
  return any;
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
