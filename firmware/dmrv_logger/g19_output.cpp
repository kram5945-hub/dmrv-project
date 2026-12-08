#include "g19_output.h"
#include "config.h"

// MCP4725, команда «fast write» (2 байти): [0 0 PD1 PD0 D11 D10 D9 D8] [D7..D0].
// PD = 00 — нормальна робота; PD = 11 — вимкнено, вихід через 500 кОм на масу.
// EEPROM (значення після ввімкнення живлення) прошивка НЕ змінює: безпечну напругу
// має визначити власник проєкту.
// Шина спільна з ADS1115: Wire на ESP32 блокує шину на час однієї транзакції,
// тож запис ЦАП із loop() безпечно чергується з читанням ADS1115 у задачі збору.

namespace g19 {
namespace {
TwoWire* s_wire = nullptr;
uint8_t s_addr = 0;
bool s_active = false;
uint16_t s_mv = 0;

constexpr uint8_t PD_NORMAL = 0x0;
constexpr uint8_t PD_500K = 0x3;

bool probe(uint8_t addr) {
  s_wire->beginTransmission(addr);
  return s_wire->endTransmission() == 0;
}

bool fastWrite(uint8_t pd, uint16_t code) {
  if (!s_wire || !s_addr) return false;
  if (code > 4095) code = 4095;
  s_wire->beginTransmission(s_addr);
  s_wire->write(static_cast<uint8_t>((pd << 4) | (code >> 8)));
  s_wire->write(static_cast<uint8_t>(code & 0xFF));
  return s_wire->endTransmission() == 0;
}
}  // namespace

bool begin(TwoWire& wire) {
  s_wire = &wire;
  s_addr = probe(MCP4725_ADDR_1) ? MCP4725_ADDR_1 : (probe(MCP4725_ADDR_2) ? MCP4725_ADDR_2 : 0);
  s_active = false;
  if (!s_addr) return false;
  return fastWrite(PD_500K, 0);   // одразу вимкнути вихід
}

bool present() { return s_addr != 0; }
uint8_t address() { return s_addr; }

bool setTestMillivolts(uint16_t mv) {
  if (!DAC_TEST_ENABLED || !s_addr) return false;
  if (mv > MCP4725_VREF_MV) mv = MCP4725_VREF_MV;
  const uint16_t code =
      static_cast<uint16_t>((static_cast<uint32_t>(mv) * 4095u + MCP4725_VREF_MV / 2) / MCP4725_VREF_MV);
  if (!fastWrite(PD_NORMAL, code)) return false;
  s_mv = mv;
  s_active = true;
  return true;
}

bool off() {
  s_active = false;
  return fastWrite(PD_500K, 0);
}

bool active() { return s_active; }
uint16_t lastMillivolts() { return s_mv; }

}  // namespace g19
