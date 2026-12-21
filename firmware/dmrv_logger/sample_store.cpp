#include "sample_store.h"
#include "sampler.h"
#include "settings.h"
#include "map16.h"
#include "boot_info.h"

CaptureFixedMeta currentFixedMeta() {
  CaptureFixedMeta m{};
  m.period_ms = sampler::periodMs();
  m.map_divider_ratio = MAP_DIVIDER_RATIO;
  m.ref_divider_ratio = REF_DIVIDER_RATIO;
  m.ads_fsr_v = ADS_FSR_V;
  m.rpm_pulses_per_rev = RPM_PULSES_PER_REV;
  if (settings::lambdaOn()) {
    m.lambda_fsr_v = ADS_FSR_LAMBDA_V;
    m.lambda_poll_ms = LAMBDA_POLL_MS;
    m.lambda_rich_v = LAMBDA_RICH_V;
  }
  m.work_crc = map16::workSavedCrc();   // збережена (програма бере з плати саме її); RAM може бути новішою до 2 хв
  m.work_crc_known = true;
  m.boot_known = true;
  m.boot_reason = boot_info::reason();
  m.boot_prev_known = boot_info::prevKnown();
  m.boot_count = boot_info::bootCount();
  m.boot_prev_s = boot_info::prevUptimeS();
  strlcpy(m.boot_wdt, boot_info::wdtTasks(), sizeof(m.boot_wdt));
  m.ol_info = static_cast<uint16_t>(1u | (settings::onlineLearnOn() ? 2u : 0u) |
                                    ((settings::get().ol_save_min & 0x0Fu) << 4));
  return m;
}

namespace batch {
namespace {
Sample s_buf[CAPACITY];
size_t s_count = 0;
}  // namespace

void clear() { s_count = 0; }

bool push(const Sample& s) {
  if (s_count >= CAPACITY) return false;
  s_buf[s_count++] = s;
  return true;
}

size_t count() { return s_count; }
const Sample* data() { return s_buf; }

}  // namespace batch
