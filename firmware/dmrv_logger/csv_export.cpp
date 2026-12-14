#include "csv_export.h"
#include "config.h"
#include "rpm_counter.h"

namespace csv {
namespace {

float adcToSensorVolts(int16_t raw, float fsr, float ratio) {
  return static_cast<float>(raw) * (fsr / 32768.0f) * ratio;
}

}  // namespace

void printBegin(Print& out, const CaptureFixedMeta& m, const CaptureStats& st, const char* source,
                const char* start_local) {
  out.println("# BEGIN");
  out.printf("# fw=%s source=%s\n", FW_VERSION, source);
  if (start_local) out.printf("# start_time=%s (Europe/Kyiv, за NTP; ≈ час першого рядка)\n", start_local);
  if (st.stats_known) {
    out.printf("# period_ms=%u rows=%lu overruns=%lu ads_errors=%lu max_cycle_us=%lu\n", m.period_ms,
               static_cast<unsigned long>(st.count), static_cast<unsigned long>(st.overruns),
               static_cast<unsigned long>(st.ads_errors), static_cast<unsigned long>(st.max_cycle_us));
    out.println("# max_cycle_us — найдовше вимірювання (2 канали ADS1115 + RPM), без запису у flash");
  } else {
    out.printf("# period_ms=%u rows=%lu (файл обірвано: зникло живлення, лічильники недоступні)\n",
               m.period_ms, static_cast<unsigned long>(st.count));
  }
  out.printf("# ads_fsr_v=%.3f map_divider_ratio=%.4f ref_divider_ratio=%.4f rpm_pulses_per_rev=%.2f\n",
             m.ads_fsr_v, m.map_divider_ratio, m.ref_divider_ratio, m.rpm_pulses_per_rev);
  out.println("# timestamp_ms — від увімкнення плати, початок перетворення MAP");
  out.printf("# без імпульсів RPM (двигун не працює) — 1 запис на %lu мс; інакше кожен період\n",
             static_cast<unsigned long>(IDLE_LOG_INTERVAL_MS));
  out.println("# ref_dt_us — на скільки мкс пізніше почалося перетворення ДМРВ (канали послідовні)");
  out.println("# map_kpa порожній: характеристика датчика MAP (Delphi/GM 16137039) не відкалібрована");
  if (m.lambda_fsr_v > 0)
    out.printf("# lambda: A2 відносно GND, PGA ±%.3f В, опитування раз на %u мс; значення лише в рядках з "
               "опитуванням; lambda_rich: 1 — вище %.3f В (багата), 0 — нижче (бідна); холодний зонд недостовірний\n",
               m.lambda_fsr_v, m.lambda_poll_ms, m.lambda_rich_v);
  else
    out.println("# lambda: не записувалась (лямбда-зонд вимкнено в налаштуваннях або старий формат файлу)");
  out.println("# flags: 1=MAP ADC err, 2=REF ADC err, 4=RPM no signal, 8=late sample, "
              "16=перед цим записом частину відкинуто (черга повна), 32=лямбда не прочиталась");
  out.println("# bypass: 1 — програмний байпас (вихід G19 повторює ДМРВ): ДАД і лямбда не вимірювались, "
              "колонки порожні; час — момент запису ДМРВ");
  out.println("# engine_state: 0 — невідомо, 1 — холодний, 2 — прогрітий (оцінка за обертами ХХ і лямбдою; "
              "у старих файлах — 0)");
  out.println("timestamp_ms,rpm,pulse_hz,map_adc,map_voltage_v,map_kpa,reference_adc,"
              "reference_voltage_v,mode,flags,rpm_period_us,ref_dt_us,lambda_adc,lambda_v,lambda_rich,engine_state,bypass");
}

void printRow(Print& out, const CaptureFixedMeta& m, const Sample& s, int64_t t_us) {
  char buf[160];
  const bool bypass = s.map_adc == MAP_NONE;
  char map_adc[8] = "";
  char map_v[16] = "";
  char ref_v[16] = "";
  if (!bypass) snprintf(map_adc, sizeof(map_adc), "%d", s.map_adc);
  if (!bypass && !(s.flags & FLAG_MAP_ADC_ERR))
    snprintf(map_v, sizeof(map_v), "%.4f", adcToSensorVolts(s.map_adc, m.ads_fsr_v, m.map_divider_ratio));
  if (!(s.flags & FLAG_REF_ADC_ERR))
    snprintf(ref_v, sizeof(ref_v), "%.4f", adcToSensorVolts(s.ref_adc, m.ads_fsr_v, m.ref_divider_ratio));

  // Лямбда: порожньо, якщо в цьому рядку не вимірювали або вимір не вдався.
  char lam[32] = ",,";
  if (m.lambda_fsr_v > 0 && s.lambda_adc != LAMBDA_NONE && !(s.flags & FLAG_LAMBDA_ERR)) {
    const float v = adcToSensorVolts(s.lambda_adc, m.lambda_fsr_v, 1.0f);
    snprintf(lam, sizeof(lam), "%d,%.4f,%d", s.lambda_adc, v, v > m.lambda_rich_v ? 1 : 0);
  }

  const int n = snprintf(buf, sizeof(buf), "%.3f,%.1f,%.2f,%s,%s,,%d,%s,%u,%u,%lu,%u,%s,%u,%d\n",
                         t_us / 1000.0, rpm::periodToRpm(s.rpm_period_us, m.rpm_pulses_per_rev),
                         rpm::periodToHz(s.rpm_period_us), map_adc, map_v, s.ref_adc, ref_v,
                         s.mode, static_cast<unsigned>(s.flags & ~FLAG_ENGINE_MASK),
                         static_cast<unsigned long>(s.rpm_period_us), static_cast<unsigned>(s.ref_dt_us), lam,
                         static_cast<unsigned>((s.flags & FLAG_ENGINE_MASK) >> FLAG_ENGINE_SHIFT),
                         bypass ? 1 : 0);
  if (n > 0) out.write(reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(n));
}

void printEnd(Print& out, uint32_t rows) {
  out.printf("# END rows=%lu\n", static_cast<unsigned long>(rows));
}

void printLive(Print& out, const CaptureFixedMeta& m, const Sample& s) {
  out.printf("rpm=%7.1f  hz=%7.2f  map=%6d (%.4f V)  ref=%6d (%.4f V)  mode=%u  flags=%u\n",
             rpm::periodToRpm(s.rpm_period_us, m.rpm_pulses_per_rev), rpm::periodToHz(s.rpm_period_us),
             s.map_adc, adcToSensorVolts(s.map_adc, m.ads_fsr_v, m.map_divider_ratio),
             s.ref_adc, adcToSensorVolts(s.ref_adc, m.ads_fsr_v, m.ref_divider_ratio),
             s.mode, s.flags);
}

}  // namespace csv
