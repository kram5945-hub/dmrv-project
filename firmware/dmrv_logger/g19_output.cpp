#include "g19_output.h"
#include "config.h"

namespace g19 {
namespace {
bool s_active = false;
uint16_t s_mv = 0;
// Номінал ESP32 DAC: 8 біт, ~0..3,3 В. Реальна характеристика нелінійна, не каліброване.
constexpr uint16_t DAC_NOMINAL_FULL_MV = 3300;
}

void begin() {
  pinMode(PIN_DAC_OUT, INPUT);   // високоомний стан, DAC не ввімкнений
  s_active = false;
}

bool setTestMillivolts(uint16_t mv) {
  if (!DAC_TEST_ENABLED) return false;
  if (mv > DAC_NOMINAL_FULL_MV) mv = DAC_NOMINAL_FULL_MV;
  const uint8_t code = static_cast<uint8_t>((static_cast<uint32_t>(mv) * 255u + DAC_NOMINAL_FULL_MV / 2) /
                                            DAC_NOMINAL_FULL_MV);
  dacWrite(PIN_DAC_OUT, code);
  s_mv = mv;
  s_active = true;
  return true;
}

void off() {
  dacDisable(PIN_DAC_OUT);
  pinMode(PIN_DAC_OUT, INPUT);
  s_active = false;
}

bool active() { return s_active; }
uint16_t lastMillivolts() { return s_mv; }

}  // namespace g19
