// ads1115.h — мінімальний драйвер ADS1115 (одиночні перетворення, без сторонніх бібліотек).
#pragma once
#include <Arduino.h>
#include <Wire.h>

class Ads1115 {
public:
  bool begin(TwoWire& wire, uint8_t addr);
  bool present();
  // Одиночне перетворення каналу AINx відносно GND. Блокує ~1,2–1,9 мс.
  bool readSingle(uint8_t channel, int16_t& raw);
  // Те саме з власним діапазоном PGA (біти 11:9 регістра конфігурації, напр. ADS_PGA_LAMBDA_BITS).
  // Конфігурація пишеться повністю в кожному перетворенні, тож readSingle(ch, raw) і далі на ADS_PGA_BITS.
  bool readSingle(uint8_t channel, int16_t& raw, uint16_t pga_bits);
  // Те саме, розділене на два кроки (лямбда між циклами): startSingle() лише запускає перетворення
  // (~0,1 мс), readStarted() потім дочікується готовності й забирає результат. Між ними не можна
  // звертатися до ADS1115 з іншим каналом — новий запис конфігурації перерве перетворення.
  bool startSingle(uint8_t channel, uint16_t pga_bits);
  bool readStarted(int16_t& raw);
  // Безперервний режим на одному каналі (для байпасу): АЦП сам міряє ADS_DR_BITS разів/с,
  // readLast() лише забирає останній результат (~0,1 мс на I²C 400 кГц). Вихід із режиму —
  // будь-який readSingle() (він пише повну конфігурацію з одиночним режимом).
  bool startContinuous(uint8_t channel);
  bool readLast(int16_t& raw);
  // Чи АЦП досі в безперервному режимі на цьому каналі (issue #98, п. 2): після скидання (просідання
  // живлення) ADS1115 відповідає по I²C, але вже в одиночному режимі за замовчуванням і нічого не міряє.
  // false — конфігурація не збігається або регістр не прочитався.
  bool continuousOk(uint8_t channel);
  static float rawToVolts(int16_t raw);   // напруга на виводі ADS1115

private:
  bool writeReg(uint8_t reg, uint16_t value);
  bool readReg(uint8_t reg, uint16_t& value);
  TwoWire* wire_ = nullptr;
  uint8_t addr_ = 0x48;
};
