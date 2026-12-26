// boot_info.cpp — див. boot_info.h.
#include "boot_info.h"
#include <esp_system.h>
#include <esp_attr.h>
#include <esp_task_wdt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace {
constexpr uint32_t MAGIC = 0x424F4F54;   // "BOOT"

// Пам'ять RTC без ініціалізації: переживає перезапуск, крім зникнення живлення (тоді magic невірний).
struct RtcBoot {
  uint32_t magic;
  uint32_t boot_count;
  uint32_t alive_s;          // скільки секунд працює поточний запуск (оновлюється раз на секунду)
  char wdt_tasks[40];        // заповнює обробник сторожового таймера
  uint32_t check;            // magic ^ boot_count — від сміття
  // П. 16.1 (23.12.2026): остання помітна подія перед збоєм (Wi-Fi, NAS, запис NVS…) і коли (alive_s).
  char last_ev[12];
  uint32_t last_ev_s;
  uint8_t svc_stage;         // п. 17.1: на якому кроці циклу задачі svc вона була (STAGE_*)
};
RTC_NOINIT_ATTR RtcBoot s_rtc;

uint8_t s_reason = 0;
uint32_t s_boot = 1;
bool s_prev_known = false;
uint32_t s_prev_up = 0;
char s_wdt[40] = "";
uint32_t s_last_tick = 0;
}  // namespace

// Викликається з переривання сторожового таймера задач перед аварійним перезапуском
// (CONFIG_ESP_TASK_WDT_PANIC=y). Лише запам'ятати імена задач — без друку й без виділення пам'яті.
extern "C" void IRAM_ATTR esp_task_wdt_isr_user_handler(void) {
  if (s_rtc.magic != MAGIC) return;
  char* p = s_rtc.wdt_tasks;
  size_t left = sizeof(s_rtc.wdt_tasks);
  // Коротко (п. 17.1: у заголовок логу йде лише 32 символи): «ядро0/ядро1», напр. «svc/IDLE1».
  for (int core = 0; core < 2 && left > 1; core++) {
    TaskHandle_t t = xTaskGetCurrentTaskHandleForCore(core);
    const char* n = t ? pcTaskGetName(t) : "?";
    for (const char* s = core ? "/" : ""; *s && left > 1; s++, left--) *p++ = *s;
    for (const char* s = n; s && *s && left > 1; s++, left--) *p++ = *s;
  }
  *p = 0;
}

namespace boot_info {

void begin() {
  s_reason = static_cast<uint8_t>(esp_reset_reason());
  const bool valid = s_rtc.magic == MAGIC && s_rtc.check == (MAGIC ^ s_rtc.boot_count) &&
                     s_reason != ESP_RST_POWERON;
  if (valid) {
    s_prev_known = true;
    s_prev_up = s_rtc.alive_s;
    s_boot = s_rtc.boot_count + 1;
    if (s_reason == ESP_RST_TASK_WDT) {
      s_rtc.wdt_tasks[sizeof(s_rtc.wdt_tasks) - 1] = 0;
      strlcpy(s_wdt, s_rtc.wdt_tasks, sizeof(s_wdt));
    }
    // Після збою (panic, сторожові таймери): що відбувалось останнім і за скільки секунд до збою.
    if (s_reason == ESP_RST_PANIC || s_reason == ESP_RST_TASK_WDT || s_reason == ESP_RST_INT_WDT ||
        s_reason == ESP_RST_WDT) {
      s_rtc.last_ev[sizeof(s_rtc.last_ev) - 1] = 0;
      static const char* const ST[] = {"", "ser", "boot", "web", "net", "led", "map", "lamb", "learn", "pc", "nas"};
      if (s_rtc.svc_stage && s_rtc.svc_stage < sizeof(ST) / sizeof(ST[0])) {
        strlcat(s_wdt, "@", sizeof(s_wdt));
        strlcat(s_wdt, ST[s_rtc.svc_stage], sizeof(s_wdt));
      }
      if (s_rtc.last_ev[0] && s_rtc.last_ev_s <= s_rtc.alive_s) {
        char ev[32];
        snprintf(ev, sizeof(ev), "%s%s-%lus", s_wdt[0] ? " " : "", s_rtc.last_ev,
                 static_cast<unsigned long>(s_rtc.alive_s - s_rtc.last_ev_s));
        strlcat(s_wdt, ev, sizeof(s_wdt));
      }
    }
  }
  s_rtc.magic = MAGIC;
  s_rtc.boot_count = s_boot;
  s_rtc.check = MAGIC ^ s_boot;
  s_rtc.alive_s = 0;
  s_rtc.wdt_tasks[0] = 0;
  s_rtc.last_ev[0] = 0;
  s_rtc.last_ev_s = 0;
  s_rtc.svc_stage = 0;
}

void stage(uint8_t st) { s_rtc.svc_stage = st; }

void mark(const char* ev) {
  if (s_rtc.magic != MAGIC || !ev) return;
  strlcpy(s_rtc.last_ev, ev, sizeof(s_rtc.last_ev));
  s_rtc.last_ev_s = millis() / 1000;
}

void tick(uint32_t now_ms) {
  if (now_ms - s_last_tick < 1000) return;
  s_last_tick = now_ms;
  s_rtc.alive_s = now_ms / 1000;
}

uint8_t reason() { return s_reason; }

const char* reasonEn() { return reasonEnFor(s_reason); }

const char* reasonEnFor(uint8_t r) {
  switch (r) {
    case ESP_RST_POWERON:   return "power-on";
    case ESP_RST_EXT:       return "external reset (EN button)";
    case ESP_RST_SW:        return "software restart (update, command)";
    case ESP_RST_PANIC:     return "firmware crash (panic)";
    case ESP_RST_INT_WDT:   return "interrupt watchdog";
    case ESP_RST_TASK_WDT:  return "task watchdog";
    case ESP_RST_WDT:       return "other watchdog";
    case ESP_RST_BROWNOUT:  return "brownout (supply voltage dropped)";
    case ESP_RST_DEEPSLEEP: return "wake from deep sleep";
    default:                return "unknown";
  }
}

uint32_t bootCount() { return s_boot; }
bool prevKnown() { return s_prev_known; }
uint32_t prevUptimeS() { return s_prev_up; }
const char* wdtTasks() { return s_wdt; }

}  // namespace boot_info
