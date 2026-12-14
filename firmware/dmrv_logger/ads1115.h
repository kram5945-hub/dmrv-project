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
  static float rawToVolts(int16_t raw);   // напруга на виводі ADS1115

private:
  bool writeReg(uint8_t reg, uint16_t value);
  bool readReg(uint8_t reg, uint16_t& value);
  TwoWire* wire_ = nullptr;
  uint8_t addr_ = 0x48;
};
