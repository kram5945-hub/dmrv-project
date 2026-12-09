#include "g19_output.h"
#include "config.h"

// MCP4725 (за даташитом):
//  - fast write, 2 байти: [0 0 PD1 PD0 D11..D8] [D7..D0] — лише регістр ЦАП;
//  - write DAC+EEPROM, 3 байти: [0 1 1 x x PD1 PD0 x] [D11..D4] [D3..D0 0 0 0 0];
//  - читання, 5 байтів: [RDY POR x x x PD1 PD0 x] [DAC D11..D4] [DAC D3..D0 ....]
//                       [x PD1 PD0 x D11..D8 (EEPROM)] [D7..D0 (EEPROM)].
// EEPROM має обмежений ресурс записів, тому пишемо лише коли там інше значення.
// Шина спільна з ADS1115: Wire на ESP32 блокує шину на час однієї транзакції,
// тож звернення до ЦАП із loop() безпечно чергуються з читанням ADS1115.

namespace g19 {
namespace {
TwoWire* s_wire = nullptr;
uint8_t s_addr = 0;
bool s_active = false;
bool s_eeprom_updated = false;
uint16_t s_mv = 0;

constexpr uint8_t PD_NORMAL = 0x0;

uint16_t mvToCode(uint16_t mv) {
  if (mv > MCP4725_VREF_MV) mv = MCP4725_VREF_MV;
  return static_cast<uint16_t>((static_cast<uint32_t>(mv) * 4095u + MCP4725_VREF_MV / 2) / MCP4725_VREF_MV);
}

bool probe(uint8_t addr) {
  s_wire->beginTransmission(addr);
  return s_wire->endTransmission() == 0;
}

bool fastWrite(uint16_t code) {
  if (!s_wire || !s_addr) return false;
  if (code > 4095) code = 4095;
  s_wire->beginTransmission(s_addr);
  s_wire->write(static_cast<uint8_t>((PD_NORMAL << 4) | (code >> 8)));
  s_wire->write(static_cast<uint8_t>(code & 0xFF));
  return s_wire->endTransmission() == 0;
}

bool readEeprom(uint16_t& code, uint8_t& pd) {
  if (s_wire->requestFrom(static_cast<uint16_t>(s_addr), static_cast<size_t>(5), true) != 5) return false;
  uint8_t b[5];
  for (uint8_t& x : b) x = s_wire->read();
  pd = (b[3] >> 5) & 0x3;
  code = static_cast<uint16_t>(((b[3] & 0x0F) << 8) | b[4]);
  return true;
}

bool writeDacAndEeprom(uint16_t code) {
  s_wire->beginTransmission(s_addr);
  s_wire->write(static_cast<uint8_t>(0x60 | (PD_NORMAL << 1)));
  s_wire->write(static_cast<uint8_t>(code >> 4));
  s_wire->write(static_cast<uint8_t>((code & 0x0F) << 4));
  if (s_wire->endTransmission() != 0) return false;
  // Запис EEPROM триває до ~50 мс; чекаємо прапорець RDY (біт 7 першого байта).
  for (int i = 0; i < 20; ++i) {
    delay(5);
    if (s_wire->requestFrom(static_cast<uint16_t>(s_addr), static_cast<size_t>(1), true) == 1 &&
        (s_wire->read() & 0x80))
      return true;
  }
  return false;
}
}  // namespace

bool begin(TwoWire& wire) {
  s_wire = &wire;
  s_addr = probe(MCP4725_ADDR_1) ? MCP4725_ADDR_1 : (probe(MCP4725_ADDR_2) ? MCP4725_ADDR_2 : 0);
  s_active = false;
  s_eeprom_updated = false;
  if (!s_addr) return false;

  const uint16_t safe = mvToCode(G19_SAFE_MV);
  uint16_t ee_code = 0;
  uint8_t ee_pd = 0;
  if (readEeprom(ee_code, ee_pd) && (ee_code != safe || ee_pd != PD_NORMAL)) {
    s_eeprom_updated = writeDacAndEeprom(safe);
    if (s_eeprom_updated) {
      s_mv = G19_SAFE_MV;
      return true;
    }
  }
  return toSafe();
}

bool present() { return s_addr != 0; }
uint8_t address() { return s_addr; }
bool eepromUpdated() { return s_eeprom_updated; }

bool setTestMillivolts(uint16_t mv) {
  if (!DAC_TEST_ENABLED || !s_addr) return false;
  if (mv > MCP4725_VREF_MV) mv = MCP4725_VREF_MV;
  if (!fastWrite(mvToCode(mv))) return false;
  s_mv = mv;
  s_active = true;
  return true;
}

bool toSafe() {
  s_active = false;
  if (!fastWrite(mvToCode(G19_SAFE_MV))) return false;
  s_mv = G19_SAFE_MV;
  return true;
}

bool active() { return s_active; }
uint16_t lastMillivolts() { return s_mv; }

}  // namespace g19
