#include "g19_output.h"
#include "config.h"

// MCP4725 (за даташитом):
//  - fast write, 2 байти: [0 0 PD1 PD0 D11..D8] [D7..D0] — лише регістр ЦАП;
//  - write DAC+EEPROM, 3 байти: [0 1 1 x x PD1 PD0 x] [D11..D4] [D3..D0 0 0 0 0];
//  - читання, 5 байтів: [RDY POR x x x PD1 PD0 x] [DAC D11..D4] [DAC D3..D0 ....]
//                       [x PD1 PD0 x D11..D8 (EEPROM)] [D7..D0 (EEPROM)].
// EEPROM має обмежений ресурс записів, тому пишемо лише за явною дією власника і лише коли
// там інше значення.
// Шина спільна з ADS1115. Після begin() у ЦАП пише лише цикл двигуна (service()),
// тож обидва пристрої обслуговує одна задача і транзакції не чекають одна на одну.

namespace g19 {
namespace {
TwoWire* s_wire = nullptr;
uint8_t s_addr = 0;
bool s_active = false;
volatile uint16_t s_mv = 0;
volatile uint16_t s_start_mv = G19_SAFE_MV;
volatile uint16_t s_ee_code = 0;
volatile uint8_t s_ee_pd = 0;
volatile bool s_ee_read = false;
volatile bool s_ee_req = false;
volatile bool s_ee_failed = false;
volatile bool s_bypass_req = false;
volatile bool s_bypass_active = false;
volatile bool s_write_failed = false;

// Запит на зміну виходу: req_mv і req_test пишуться під s_mux, pending — прапорець.
portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
volatile bool s_pending = false;
uint16_t s_req_mv = 0;
bool s_req_test = false;

constexpr uint8_t PD_NORMAL = 0x0;

// mv — напруга, яку має побачити вхід G19 ЕБУ; на виході ЦАП — mv × G19_LOAD_COMP (спад на R8).
uint16_t mvToCode(uint16_t mv) {
  float out_mv = mv * G19_LOAD_COMP;
  if (out_mv > MCP4725_VREF_MV) out_mv = MCP4725_VREF_MV;
  const uint32_t code = static_cast<uint32_t>(out_mv * 4095.0f / MCP4725_VREF_MV + 0.5f);
  return static_cast<uint16_t>(code > 4095 ? 4095 : code);
}

bool probe(uint8_t addr) {
  s_wire->beginTransmission(addr);
  return s_wire->endTransmission() == 0;
}

volatile uint16_t s_code = 0xFFFF;   // останній код, що точно лежить у регістрі ЦАП (для лога: g19_code)

bool fastWrite(uint16_t code) {
  if (!s_wire || !s_addr) return false;
  if (code > 4095) code = 4095;
  s_wire->beginTransmission(s_addr);
  s_wire->write(static_cast<uint8_t>((PD_NORMAL << 4) | (code >> 8)));
  s_wire->write(static_cast<uint8_t>(code & 0xFF));
  const bool ok = s_wire->endTransmission() == 0;
  if (ok) s_code = code;
  return ok;
}

void request(uint16_t mv, bool test) {
  portENTER_CRITICAL(&s_mux);
  s_req_mv = mv;
  s_req_test = test;
  s_pending = true;
  portEXIT_CRITICAL(&s_mux);
}

uint16_t s_dac_code_read = 0;   // регістр ЦАП, прочитаний разом з EEPROM (що зараз на виході)

bool readEeprom(uint16_t& code, uint8_t& pd) {
  if (s_wire->requestFrom(static_cast<uint16_t>(s_addr), static_cast<size_t>(5), true) != 5) return false;
  uint8_t b[5];
  for (uint8_t& x : b) x = s_wire->read();
  s_dac_code_read = static_cast<uint16_t>((b[1] << 4) | (b[2] >> 4));
  pd = (b[3] >> 5) & 0x3;
  code = static_cast<uint16_t>(((b[3] & 0x0F) << 8) | b[4]);
  return true;
}

uint16_t codeToMv(uint16_t code) {
  return static_cast<uint16_t>(code * static_cast<float>(MCP4725_VREF_MV) / 4095.0f / G19_LOAD_COMP + 0.5f);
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

bool begin(TwoWire& wire, uint16_t start_mv, bool keep_output) {
  s_wire = &wire;
  s_start_mv = start_mv;
  s_addr = probe(MCP4725_ADDR_1) ? MCP4725_ADDR_1 : (probe(MCP4725_ADDR_2) ? MCP4725_ADDR_2 : 0);
  s_active = false;
  if (!s_addr) return false;

  uint16_t ee_code = 0;
  uint8_t ee_pd = 0;
  if (readEeprom(ee_code, ee_pd)) {
    s_ee_code = ee_code;
    s_ee_pd = ee_pd;
    s_ee_read = true;
  }
  // Issue #98, п. 1: програмний перезапуск у байпасі — ЦАП не втрачав живлення й тримає робочу напругу;
  // стартове значення НЕ пишемо (провал G19 на ходу). Перший запис зробить байпас після першого читання A1.
  if (keep_output && s_ee_read) {
    s_mv = codeToMv(s_dac_code_read);
    s_code = s_dac_code_read;   // періодичне оновлення регістра писатиме те саме, що вже на виході
    return true;
  }
  // Тут цикл двигуна ще не запущено — пишемо напряму (лише регістр ЦАП, не EEPROM).
  if (!fastWrite(mvToCode(start_mv))) return false;
  s_mv = start_mv;
  return true;
}

bool present() { return s_addr != 0; }

namespace {
uint32_t s_last_probe_ms = 0;
volatile uint32_t s_probe_retries = 0;
}

bool retryProbe(uint32_t now_ms) {
  if (s_addr || !s_wire) return false;
  if (now_ms - s_last_probe_ms < G19_PROBE_RETRY_MS) return false;
  s_last_probe_ms = now_ms;
  s_probe_retries = s_probe_retries + 1;
  const uint8_t a = probe(MCP4725_ADDR_1) ? MCP4725_ADDR_1 : (probe(MCP4725_ADDR_2) ? MCP4725_ADDR_2 : 0);
  if (!a) return false;
  s_addr = a;
  uint16_t ee_code = 0;
  uint8_t ee_pd = 0;
  if (readEeprom(ee_code, ee_pd)) { s_ee_code = ee_code; s_ee_pd = ee_pd; s_ee_read = true; }
  if (fastWrite(mvToCode(s_start_mv))) s_mv = s_start_mv;
  return true;
}

uint32_t probeRetries() { return s_probe_retries; }
uint8_t address() { return s_addr; }

uint16_t startMillivolts() { return s_start_mv; }
void setStartMillivolts(uint16_t mv) { s_start_mv = mv; }

uint16_t eepromMillivolts() {
  if (!s_ee_read) return 0;
  // Назад у напругу на вході ЕБУ (з урахуванням G19_LOAD_COMP), як її задає власник.
  return static_cast<uint16_t>(s_ee_code * static_cast<float>(MCP4725_VREF_MV) / 4095.0f / G19_LOAD_COMP + 0.5f);
}

bool eepromMatchesStart() {
  return s_ee_read && s_ee_pd == PD_NORMAL && s_ee_code == mvToCode(s_start_mv);
}

void requestEepromWrite() {
  if (!s_addr) return;
  if (s_bypass_req || s_bypass_active || mapRequested() || mapActive()) { s_ee_failed = true; return; }   // стоп циклу на 50 мс у байпасі чи режимі карти — ні
  s_ee_failed = false;
  s_ee_req = true;
}

bool eepromBusy() { return s_ee_req; }
bool eepromLastFailed() { return s_ee_failed; }

bool setTestMillivolts(uint16_t mv) {
  if (!DAC_TEST_ENABLED || !s_addr || s_bypass_req || s_bypass_active || mapRequested() || mapActive()) return false;
  if (mv > MCP4725_VREF_MV) mv = MCP4725_VREF_MV;
  request(mv, true);
  return true;
}

bool toSafe() {
  if (!s_addr) return false;
  request(s_start_mv, false);
  return true;
}

namespace {
uint32_t s_last_refresh_ms = 0;
}

void service() {
  // Періодичне оновлення регістра ЦАП тим самим значенням (лише fast write, EEPROM не чіпаємо).
  if (s_addr && !s_pending && !s_ee_req && !s_bypass_active && !mapActive()) {
    const uint32_t now = millis();
    if (now - s_last_refresh_ms >= G19_REFRESH_MS) {
      s_last_refresh_ms = now;
      s_write_failed = !fastWrite(mvToCode(s_mv));
    }
  }
  if (s_ee_req && s_addr) {
    // Явна дія власника: стартове значення в EEPROM (і в регістр ЦАП — вихід стає стартовим).
    const uint16_t code = mvToCode(s_start_mv);
    if (eepromMatchesStart()) {
      s_ee_failed = false;
    } else if (writeDacAndEeprom(code)) {
      s_code = code;
      uint16_t c = 0;
      uint8_t pd = 0;
      if (readEeprom(c, pd)) { s_ee_code = c; s_ee_pd = pd; s_ee_read = true; }
      s_ee_failed = !eepromMatchesStart();
      s_mv = s_start_mv;
      s_active = false;
    } else {
      s_ee_failed = true;
    }
    s_ee_req = false;
  }
  if (!s_pending || !s_addr) return;
  if (mapActive()) { s_pending = false; return; }   // вихід веде карта; запити (dac off тощо) не застосовуються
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

namespace {
volatile bool s_map_req = false, s_map_active = false;
volatile uint32_t s_map_n = 0, s_map_fb = 0;
}
void setMapMode(bool on) { s_map_req = on; }
bool mapRequested() { return s_map_req; }
bool mapActive() { return s_map_active; }
void setMapActive(bool on) { s_map_active = on; if (on) s_active = false; }
void countMap(bool from_map) { if (from_map) s_map_n = s_map_n + 1; else s_map_fb = s_map_fb + 1; }
uint32_t mapCycles() { return s_map_n; }
uint32_t mapFallbackCycles() { return s_map_fb; }

void setBypass(bool on) { s_bypass_req = on; }
bool bypassRequested() { return s_bypass_req; }
bool bypassActive() { return s_bypass_active; }
void setBypassActive(bool on) { s_bypass_active = on; if (on) s_active = false; }

bool writeDirect(uint16_t mv) {
  if (!s_addr) return false;
  if (mv > MCP4725_VREF_MV) mv = MCP4725_VREF_MV;
  if (fastWrite(mvToCode(mv))) {
    s_mv = mv;
    s_write_failed = false;
    return true;
  }
  s_write_failed = true;
  return false;
}

bool active() { return s_active; }
uint16_t lastMillivolts() { return s_mv; }
uint16_t lastCode() { return s_addr ? s_code : 0xFFFF; }

}  // namespace g19
