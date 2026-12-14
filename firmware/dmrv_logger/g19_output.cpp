#include "g19_output.h"
#include "config.h"
#include "esp_timer.h"

// MCP4725 (за даташитом):
//  - fast write, 2 байти: [0 0 PD1 PD0 D11..D8] [D7..D0] — лише регістр ЦАП;
//  - write DAC+EEPROM, 3 байти: [0 1 1 x x PD1 PD0 x] [D11..D4] [D3..D0 0 0 0 0];
//  - читання, 5 байтів: [RDY POR x x x PD1 PD0 x] [DAC D11..D4] [DAC D3..D0 ....]
//                       [x PD1 PD0 x D11..D8 (EEPROM)] [D7..D0 (EEPROM)].
// EEPROM має обмежений ресурс записів, тому пишемо лише коли там інше значення.
// Шина спільна з ADS1115. Після begin() у ЦАП пише лише цикл двигуна (service()),
// тож обидва пристрої обслуговує одна задача і транзакції не чекають одна на одну.

namespace g19 {
namespace {
TwoWire* s_wire = nullptr;
uint8_t s_addr = 0;
bool s_active = false;
bool s_eeprom_updated = false;
volatile uint16_t s_mv = 0;
volatile bool s_write_failed = false;
int64_t s_first_write_us = 0;

// Запит на зміну виходу: req_mv і req_test пишуться під s_mux, pending — прапорець.
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
volatile bool s_pending = false;
uint16_t s_req_mv = 0;
bool s_req_test = false;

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
  const bool ok = s_wire->endTransmission() == 0;
  if (ok && !s_first_write_us) s_first_write_us = esp_timer_get_time();
  return ok;
}

void request(uint16_t mv, bool test) {
  portENTER_CRITICAL(&s_mux);
  s_req_mv = mv;
  s_req_test = test;
  s_pending = true;
  portEXIT_CRITICAL(&s_mux);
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
  if (!s_first_write_us) s_first_write_us = esp_timer_get_time();   // регістр ЦАП оновлено одразу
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
  // Тут цикл двигуна ще не запущено — пишемо напряму.
  if (!fastWrite(mvToCode(G19_SAFE_MV))) return false;
  s_mv = G19_SAFE_MV;
  return true;
}

bool present() { return s_addr != 0; }
uint8_t address() { return s_addr; }
bool eepromUpdated() { return s_eeprom_updated; }

bool setTestMillivolts(uint16_t mv) {
  if (!DAC_TEST_ENABLED || !s_addr) return false;
  if (mv > MCP4725_VREF_MV) mv = MCP4725_VREF_MV;
  request(mv, true);
  return true;
}

bool toSafe() {
  if (!s_addr) return false;
  request(G19_SAFE_MV, false);
  return true;
}

void service() {
  if (!s_pending || !s_addr) return;
  portENTER_CRITICAL(&s_mux);
  const uint16_t mv = s_req_mv;
  const bool test = s_req_test;
  s_pending = false;
  portEXIT_CRITICAL(&s_mux);
  if (fastWrite(mvToCode(mv))) {
    s_mv = mv;
    s_active = test;
    s_write_failed = false;
  } else {
    s_write_failed = true;
  }
}

bool lastWriteFailed() { return s_write_failed; }
int64_t firstWriteUs() { return s_first_write_us; }

bool active() { return s_active; }
uint16_t lastMillivolts() { return s_mv; }

}  // namespace g19
