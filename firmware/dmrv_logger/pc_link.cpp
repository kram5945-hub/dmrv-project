// pc_link.cpp — див. pc_link.h.
#include "pc_link.h"
#include "config.h"
#include "sampler.h"
#include "sample_store.h"
#include "rpm_counter.h"
#include "g19_output.h"
#include "engine_state.h"
#include "capture_control.h"
#include "map16.h"
#include "settings.h"
#include "fw_version.h"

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
  // g19m: 0 — ЦАП не знайдено, 1 — стартове значення, 2 — тест (dac), 3 — байпас
  const unsigned g19m = !dac ? 0u : byp ? 3u : g19::active() ? 2u : 1u;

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
                 ",\"g19m\":%u,\"eng\":%u,\"run\":%s,\"byp\":%s,\"lamon\":%s,\"log\":%s,\"file\":%u,\"fl\":%u,\"mode\":%u}",
                 g19m, static_cast<unsigned>((s.flags & FLAG_ENGINE_MASK) >> FLAG_ENGINE_SHIFT),
                 sampler::engineRunning() ? "true" : "false", byp ? "true" : "false",
                 settings::lambdaOn() ? "true" : "false", capture::active() ? "true" : "false",
                 capture::currentFileIndex(), static_cast<unsigned>(s.flags), static_cast<unsigned>(s.mode));
    if (w > 0) len += static_cast<size_t>(w);
  }
  return len < n ? len : n - 1;
}

void printInfo(Print& out) {
  out.printf("{\"name\":\"" PROJECT_NAME "\",\"fw\":\"%s\",\"n\":%u,\"maps\":%u,\"rpm\":[", fwFull(),
             static_cast<unsigned>(MAP16_N), static_cast<unsigned>(MAP16_MAPS));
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
