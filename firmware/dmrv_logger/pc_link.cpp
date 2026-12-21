// pc_link.cpp — див. pc_link.h.
#include "pc_link.h"
#include "config.h"
#include "sampler.h"
#include "sample_store.h"
#include "rpm_counter.h"
#include "g19_output.h"
#include "capture_control.h"
#include "map16.h"
#include "settings.h"
#include "fw_version.h"
#include "web_server.h"

namespace pc {

namespace {
// Дописати число з 3 знаками або null.
void addV(char* buf, size_t n, size_t& len, const char* key, bool ok, float v) {
  if (len >= n) return;
  const int w = ok ? snprintf(buf + len, n - len, ",\"%s\":%.3f", key, v)
                   : snprintf(buf + len, n - len, ",\"%s\":null", key);
  if (w > 0) len += static_cast<size_t>(w);
}
}  // namespace

size_t liveJson(char* buf, size_t n) {
  Sample s;
  if (!sampler::latest(s)) return static_cast<size_t>(snprintf(buf, n, "{\"t\":%lu,\"none\":true}",
                                                                static_cast<unsigned long>(millis())));
  const CaptureFixedMeta m = currentFixedMeta();
  const float k = m.ads_fsr_v / 32768.0f;
  const bool byp = g19::bypassActive();

  const bool map_ok = s.map_adc != MAP_NONE && !(s.flags & FLAG_MAP_ADC_ERR);
  const float map_v = map_ok ? s.map_adc * k * m.map_divider_ratio : 0.0f;
  const bool ref_ok = !(s.flags & FLAG_REF_ADC_ERR);
  const float ref_v = ref_ok ? s.ref_adc * k * m.ref_divider_ratio : 0.0f;

  int16_t lam_raw = 0;
  bool lam_err = false;
  const bool lam_ok = sampler::lastLambda(lam_raw, lam_err) && !lam_err;
  const float lam_v = lam_ok ? lam_raw * (ADS_FSR_LAMBDA_V / 32768.0f) : 0.0f;

  const bool dac = g19::present();
  // g19m: 0 — ЦАП не знайдено, 1 — стартове значення, 2 — тест (dac), 3 — байпас, 4 — з робочої карти,
  // 5 — режим карти, але зараз запасний (вхід ДМРВ)
  const unsigned g19m = !dac ? 0u : byp ? 3u : g19::mapActive() ? ((s.flags & FLAG_G19_MAP) ? 4u : 5u)
                      : g19::active() ? 2u : 1u;

  size_t len = 0;
  int w = snprintf(buf, n, "{\"t\":%lu,\"rpm\":%.0f,\"hz\":%.2f",
                   static_cast<unsigned long>(millis()),
                   rpm::periodToRpm(s.rpm_period_us, m.rpm_pulses_per_rev), rpm::periodToHz(s.rpm_period_us));
  if (w < 0) return 0;
  len = static_cast<size_t>(w);
  addV(buf, n, len, "map", map_ok, map_v);
  addV(buf, n, len, "kpa", map_ok && MAP_KPA_EST_ENABLED, MAP_KPA_EST_OFFSET + MAP_KPA_EST_SLOPE * map_v);
  addV(buf, n, len, "maf", ref_ok, ref_v);
  addV(buf, n, len, "g19", dac, g19::lastMillivolts() / 1000.0f);
  addV(buf, n, len, "lam", lam_ok, lam_v);
  if (len < n) {
    w = snprintf(buf + len, n - len,
                 ",\"g19m\":%u,\"run\":%s,\"byp\":%s,\"ol\":%s,\"lamon\":%s,\"log\":%s,\"file\":%u,\"fl\":%u,\"mode\":%u}",
                 g19m,
                 sampler::engineRunning() ? "true" : "false", byp ? "true" : "false",
                 settings::onlineLearnOn() ? "true" : "false", settings::lambdaOn() ? "true" : "false", capture::active() ? "true" : "false",
                 capture::currentFileIndex(), static_cast<unsigned>(s.flags), static_cast<unsigned>(s.mode));
    if (w > 0) len += static_cast<size_t>(w);
  }
  return len < n ? len : n - 1;
}

namespace {
struct FastItem {
  uint32_t seq;
  Sample s;
  uint16_t g19_mv;
};
QueueHandle_t s_q = nullptr;
volatile bool s_fast = false;
uint32_t s_seq = 0;   // лише з циклу (ядро 1)
TaskHandle_t s_task = nullptr;

void fastTask(void*) {
  FastItem it;
  char line[96];
  for (;;) {
    if (xQueueReceive(s_q, &it, portMAX_DELAY) != pdTRUE) continue;
    if (!s_fast) continue;   // вимкнули, поки запис стояв у черзі
    char map[8] = "", lam[8] = "";
    if (it.s.map_adc != MAP_NONE) snprintf(map, sizeof(map), "%d", it.s.map_adc);
    if (it.s.lambda_adc != LAMBDA_NONE) snprintf(lam, sizeof(lam), "%d", it.s.lambda_adc);
    const int n = snprintf(line, sizeof(line), "@S %lu,%lu,%lu,%s,%d,%s,%u,%u,%u\n",
                           static_cast<unsigned long>(it.seq), static_cast<unsigned long>(it.s.t_us),
                           static_cast<unsigned long>(it.s.rpm_period_us), map, it.s.ref_adc, lam,
                           static_cast<unsigned>(it.s.flags), static_cast<unsigned>(it.s.mode),
                           static_cast<unsigned>(it.g19_mv));
    if (n > 0) Serial.write(reinterpret_cast<const uint8_t*>(line), static_cast<size_t>(n));
  }
}
}  // namespace

void begin() {
  if (s_q) return;
  s_q = xQueueCreate(PC_FAST_QUEUE, sizeof(FastItem));
  if (s_q && xTaskCreatePinnedToCore(fastTask, "pcfast", 3072, nullptr, 2, &s_task, 0) != pdPASS) {   // ядро 0
    vQueueDelete(s_q);
    s_q = nullptr;
  }
}

void tap(const Sample& s) {
  if (!s_fast || !s_q) return;
  const FastItem it{s_seq++, s, g19::lastMillivolts()};
  xQueueSend(s_q, &it, 0);   // черга повна — запис губиться, ПК побачить пропуск у seq
}

void setFast(bool on) {
  if (!on) { s_fast = false; return; }
  begin();   // лише тепер — черга й задача (пам'ять не займається, доки потоком не користуються)
  if (s_q) xQueueReset(s_q);
  __sync_synchronize();   // s_q видно ядру 1 раніше, ніж s_fast
  s_fast = s_q != nullptr;
}

bool fast() { return s_fast; }

bool allocated() { return s_q != nullptr; }

void release() {
  s_fast = false;
  if (!s_q) return;
  vTaskDelay(pdMS_TO_TICKS(20));   // цикл (ядро 1) міг саме класти запис: даємо йому завершитися (~мкс)
  if (s_task) vTaskDelete(s_task);   // задача чекає на черзі — видаляємо до черги
  s_task = nullptr;
  QueueHandle_t q = s_q;
  s_q = nullptr;
  vQueueDelete(q);
}

void printFastHeader(Print& out) {
  const CaptureFixedMeta m = currentFixedMeta();
  out.printf("{\"fw\":\"%s\",\"period_ms\":%u,\"ads_fsr_v\":%.4f,\"map_div\":%.4f,\"ref_div\":%.4f,"
             "\"ppr\":%.2f,\"lam_fsr_v\":%.4f,\"lam_poll_ms\":%u,\"lam_rich_v\":%.3f,\"kpa_est\":[%.2f,%.3f],"
             "\"fields\":\"seq,t_us,rpm_period_us,map_adc,ref_adc,lambda_adc,flags,mode,g19_mv\"}",
             fwFull(), m.period_ms, m.ads_fsr_v, m.map_divider_ratio, m.ref_divider_ratio, m.rpm_pulses_per_rev,
             ADS_FSR_LAMBDA_V, LAMBDA_POLL_MS, LAMBDA_RICH_V, MAP_KPA_EST_OFFSET, MAP_KPA_EST_SLOPE);
}

void printInfo(Print& out) {
  out.printf("{\"name\":\"" PROJECT_NAME "\",\"fw\":\"%s\",\"n\":%u,\"maps\":%u,\"wifi_mode\":\"%s\",\"online_learn\":%s,\"rpm\":[",
             fwFull(), static_cast<unsigned>(MAP16_N), static_cast<unsigned>(MAP16_MAPS), web::apOn() ? "ap" : "sta",
             settings::onlineLearnOn() ? "true" : "false");
  for (uint8_t c = 0; c < MAP16_N; c++) out.printf("%s%u", c ? "," : "", MAP16_RPM[c]);
  out.print("],\"kpa\":[");
  for (uint8_t r = 0; r < MAP16_N; r++) out.printf("%s%.1f", r ? "," : "", map16::rowKpa(r));
  out.print("],\"map_v\":[");
  for (uint8_t r = 0; r < MAP16_N; r++) out.printf("%s%.3f", r ? "," : "", map16::rowMapV(r));
  out.print("],\"vanko\":[");
  for (uint8_t r = 0; r < MAP16_N; r++)
    for (uint8_t c = 0; c < MAP16_N; c++) out.printf("%s%u", (r || c) ? "," : "", map16::vankoMv(r, c));
  out.printf("],\"kpa_est\":[%.2f,%.3f],\"lam_rich\":%.2f,\"work_crc\":\"%08lX\"}",
             MAP_KPA_EST_OFFSET, MAP_KPA_EST_SLOPE, LAMBDA_RICH_V,
             static_cast<unsigned long>(map16::workCrc()));
}

}  // namespace pc
