// sampler.h — задача збору даних (ядро 1). Опитує ADS1115 (MAP, ДМРВ)/RPM щоцикл,
// лямбда-зонд (A2) — раз на LAMBDA_POLL_MS, і передає
// кожен запис у capture::onSample() для безперервного логування у flash.
// Сама нічого не знає про файли/паузу — цим керує capture_control.
#pragma once
#include <Arduino.h>
#include "ads1115.h"
#include "sample_store.h"

namespace sampler {

bool begin(Ads1115* ads);

bool setPeriodMs(uint16_t ms);   // краще міняти лише коли логування на паузі (capture::active()==false)
uint16_t periodMs();

void setMode(uint8_t mode);
uint8_t mode();

bool latest(Sample& out);   // останнє вимірювання, завжди доступне (і на паузі)

}  // namespace sampler
