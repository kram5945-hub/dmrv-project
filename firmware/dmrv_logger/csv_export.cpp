#include "csv_export.h"
#include "config.h"
#include "rpm_counter.h"

namespace csv {
namespace {

float adcToSensorVolts(int16_t raw, float fsr, float ratio) {
  return static_cast<float>(raw) * (fsr / 32768.0f) * ratio;
}

// Лямбда є у файлі, якщо в заголовку задано її діапазон (формат 4, LAMBDA_ENABLED),
// і в цьому записі вона прочитана.
bool lambdaValid(const CaptureFixedMeta& m, const Sample& s) {
  return m.lambda_fsr_v > 0.0f && !(s.flags & FLAG_LAMBDA_ERR);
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
    out.println("# max_cycle_us — найдовше вимірювання (MAP, ДМРВ, RPM; раз на lambda_poll_ms ще й лямбда), "
                "без запису у flash");
  } else {
    out.printf("# period_ms=%u rows=%lu (файл обірвано: зникло живлення, лічильники недоступні)\n",
               m.period_ms, static_cast<unsigned long>(st.count));
  }
  out.printf("# ads_fsr_v=%.3f map_divider_ratio=%.4f ref_divider_ratio=%.4f rpm_pulses_per_rev=%.2f\n",
             m.ads_fsr_v, m.map_divider_ratio, m.ref_divider_ratio, m.rpm_pulses_per_rev);
  if (m.lambda_fsr_v > 0.0f)
    out.printf("# lambda_fsr_v=%.3f lambda_poll_ms=%u — лямбда-зонд: A2 відносно GND, без дільника "
               "(lambda_voltage_v = напруга на A2); опитування раз на lambda_poll_ms, між опитуваннями "
               "повторюється останнє значення; холодний зонд дає недостовірний сигнал\n",
               m.lambda_fsr_v, m.lambda_poll_ms);
  else
    out.println("# лямбда в цьому файлі не записувалась (lambda_adc і lambda_voltage_v порожні)");
  out.println("# timestamp_ms — від увімкнення плати, початок перетворення MAP");
  out.printf("# без імпульсів RPM (двигун не працює) — 1 запис на %lu мс; інакше кожен період\n",
             static_cast<unsigned long>(IDLE_LOG_INTERVAL_MS));
  out.println("# ref_dt_us — на скільки мкс пізніше почалося перетворення ДМРВ (канали послідовні)");
  out.println("# map_kpa порожній: характеристика датчика MAP (Delphi/GM 16137039) не відкалібрована");
  out.println("# flags: 1=MAP ADC err, 2=REF ADC err, 4=RPM no signal, 8=late sample, "
              "16=перед цим записом частину відкинуто (черга повна), 32=лямбда не прочитана");
  out.println("timestamp_ms,rpm,pulse_hz,map_adc,map_voltage_v,map_kpa,reference_adc,"
              "reference_voltage_v,mode,flags,rpm_period_us,ref_dt_us,lambda_adc,lambda_voltage_v");
}

void printRow(Print& out, const CaptureFixedMeta& m, const Sample& s) {
  char buf[192];
  char map_v[16] = "";
  char ref_v[16] = "";
  char lam_adc[8] = "";
  char lam_v[16] = "";
  if (!(s.flags & FLAG_MAP_ADC_ERR))
    snprintf(map_v, sizeof(map_v), "%.4f", adcToSensorVolts(s.map_adc, m.ads_fsr_v, m.map_divider_ratio));
  if (!(s.flags & FLAG_REF_ADC_ERR))
    snprintf(ref_v, sizeof(ref_v), "%.4f", adcToSensorVolts(s.ref_adc, m.ads_fsr_v, m.ref_divider_ratio));
  if (lambdaValid(m, s)) {
    snprintf(lam_adc, sizeof(lam_adc), "%d", s.lambda_adc);
    snprintf(lam_v, sizeof(lam_v), "%.4f", adcToSensorVolts(s.lambda_adc, m.lambda_fsr_v, 1.0f));
  }

  const int n = snprintf(buf, sizeof(buf), "%.3f,%.1f,%.2f,%d,%s,,%d,%s,%u,%u,%lu,%u,%s,%s\n",
                         s.t_us / 1000.0, rpm::periodToRpm(s.rpm_period_us, m.rpm_pulses_per_rev),
                         rpm::periodToHz(s.rpm_period_us), s.map_adc, map_v, s.ref_adc, ref_v,
                         s.mode, s.flags, static_cast<unsigned long>(s.rpm_period_us),
                         static_cast<unsigned>(s.ref_dt_us), lam_adc, lam_v);
  if (n > 0) out.write(reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(n));
}

void printEnd(Print& out, uint32_t rows) {
  out.printf("# END rows=%lu\n", static_cast<unsigned long>(rows));
}

void printLive(Print& out, const CaptureFixedMeta& m, const Sample& s) {
  out.printf("rpm=%7.1f  hz=%7.2f  map=%6d (%.4f V)  ref=%6d (%.4f V)  ",
             rpm::periodToRpm(s.rpm_period_us, m.rpm_pulses_per_rev), rpm::periodToHz(s.rpm_period_us),
             s.map_adc, adcToSensorVolts(s.map_adc, m.ads_fsr_v, m.map_divider_ratio),
             s.ref_adc, adcToSensorVolts(s.ref_adc, m.ads_fsr_v, m.ref_divider_ratio));
  if (lambdaValid(m, s))
    out.printf("lambda=%6d (%.4f V)  ", s.lambda_adc, adcToSensorVolts(s.lambda_adc, m.lambda_fsr_v, 1.0f));
  else
    out.print("lambda=   --- (не прочитана)  ");
  out.printf("mode=%u  flags=%u\n", s.mode, s.flags);
}

}  // namespace csv
