#include "sample_store.h"
#include "sampler.h"
#include "settings.h"
#include "map16.h"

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
  m.work_crc = map16::workCrc();
  m.work_crc_known = true;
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
