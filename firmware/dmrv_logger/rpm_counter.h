// rpm_counter.h — вимірювання періоду імпульсів комутатора через переривання GPIO.
#pragma once
#include <Arduino.h>

namespace rpm {

struct Snapshot {
  uint32_t avg_period_us;   // середній період між імпульсами; 0 = сигналу немає
  uint32_t total_pulses;    // усього прийнятих імпульсів з моменту старту
  uint32_t rejected_pulses; // відкинуто як завади (ближче за RPM_MIN_PULSE_GAP_US або 0,6 медіани)
  uint32_t resyncs;         // скільки разів відсів «розлипався» за рівними мітками (п. 14, 21.12.2026)
};

void begin(uint8_t pin, int edge);
Snapshot read();

// Перерахунок. pulses_per_rev передається явно, щоб старі записи рахувалися
// з тим значенням, яке діяло під час запису.
float periodToHz(uint32_t period_us);
float periodToRpm(uint32_t period_us, float pulses_per_rev);

}  // namespace rpm
