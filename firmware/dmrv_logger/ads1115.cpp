#include "ads1115.h"
#include "config.h"
#include "esp_timer.h"

namespace {
constexpr uint8_t  REG_CONVERSION = 0x00;
constexpr uint8_t  REG_CONFIG     = 0x01;
constexpr uint16_t CFG_OS_START   = 0x8000;  // запис: почати перетворення; читання: 1 = готово
constexpr uint16_t CFG_MODE_SINGLE = 0x0100;
constexpr uint16_t CFG_COMP_OFF   = 0x0003;
}

bool Ads1115::begin(TwoWire& wire, uint8_t addr) {
  wire_ = &wire;
  addr_ = addr;
  return present();
}

bool Ads1115::present() {
  uint16_t v;
  return readReg(REG_CONFIG, v);
}

bool Ads1115::writeReg(uint8_t reg, uint16_t value) {
  wire_->beginTransmission(addr_);
  wire_->write(reg);
  wire_->write(static_cast<uint8_t>(value >> 8));
  wire_->write(static_cast<uint8_t>(value & 0xFF));
  return wire_->endTransmission(true) == 0;
}

bool Ads1115::readReg(uint8_t reg, uint16_t& value) {
  wire_->beginTransmission(addr_);
  wire_->write(reg);
  if (wire_->endTransmission(true) != 0) return false;
  if (wire_->requestFrom(static_cast<uint16_t>(addr_), static_cast<size_t>(2), true) != 2) return false;
  const uint8_t hi = wire_->read();   // окремо: порядок обчислення в одному виразі не визначений
  const uint8_t lo = wire_->read();
  value = (static_cast<uint16_t>(hi) << 8) | lo;
  return true;
}

bool Ads1115::readSingle(uint8_t channel, int16_t& raw) {
  return readSingle(channel, raw, ADS_PGA_BITS);
}

bool Ads1115::startSingle(uint8_t channel, uint16_t pga_bits) {
  if (channel > 3) return false;
  const uint16_t mux = static_cast<uint16_t>(0x4 + channel) << 12;   // AINx vs GND
  const uint16_t cfg = CFG_OS_START | mux | (pga_bits & 0x0E00) | CFG_MODE_SINGLE | ADS_DR_BITS | CFG_COMP_OFF;
  return writeReg(REG_CONFIG, cfg);
}

bool Ads1115::readStarted(int16_t& raw) {
  const int64_t t0 = esp_timer_get_time();
  uint16_t status = 0;
  for (;;) {
    if (!readReg(REG_CONFIG, status)) return false;
    if (status & CFG_OS_START) break;                          // перетворення завершене
    if (esp_timer_get_time() - t0 > ADS_CONV_TIMEOUT_US) return false;
    delayMicroseconds(50);
  }
  uint16_t value;
  if (!readReg(REG_CONVERSION, value)) return false;
  raw = static_cast<int16_t>(value);
  return true;
}

bool Ads1115::readSingle(uint8_t channel, int16_t& raw, uint16_t pga_bits) {
  if (!startSingle(channel, pga_bits)) return false;

  const int64_t t0 = esp_timer_get_time();
  delayMicroseconds(ADS_FIRST_POLL_US);
  uint16_t status = 0;
  for (;;) {
    if (!readReg(REG_CONFIG, status)) return false;
    if (status & CFG_OS_START) break;                          // перетворення завершене
    if (esp_timer_get_time() - t0 > ADS_CONV_TIMEOUT_US) return false;
    delayMicroseconds(50);
  }

  uint16_t value;
  if (!readReg(REG_CONVERSION, value)) return false;
  raw = static_cast<int16_t>(value);
  return true;
}

bool Ads1115::startContinuous(uint8_t channel) {
  if (channel > 3) return false;
  const uint16_t mux = static_cast<uint16_t>(0x4 + channel) << 12;   // AINx vs GND
  // Біт MODE = 0 — безперервний режим (CFG_MODE_SINGLE не ставимо).
  return writeReg(REG_CONFIG, mux | ADS_PGA_BITS | ADS_DR_BITS | CFG_COMP_OFF);
}

bool Ads1115::continuousOk(uint8_t channel) {
  if (channel > 3) return false;
  uint16_t v = 0;
  if (!readReg(REG_CONFIG, v)) return false;
  const uint16_t mux = static_cast<uint16_t>(0x4 + channel) << 12;
  const uint16_t want = mux | ADS_PGA_BITS | ADS_DR_BITS | CFG_COMP_OFF;
  return (v & 0x7FFF) == (want & 0x7FFF);   // біт 15 (OS) при читанні — стан перетворення, не порівнюємо
}

bool Ads1115::readLast(int16_t& raw) {
  uint16_t value;
  if (!readReg(REG_CONVERSION, value)) return false;
  raw = static_cast<int16_t>(value);
  return true;
}

float Ads1115::rawToVolts(int16_t raw) {
  return static_cast<float>(raw) * (ADS_FSR_V / 32768.0f);
}
