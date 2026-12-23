#include "csv_export.h"
#include "boot_info.h"
#include "config.h"
#include "fw_version.h"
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
  out.printf("# fw=%s source=%s\n", fwFull(), source);
  // Службові рядки — лише ASCII англійською (рішення власника 16.12.2026: без кирилиці в таблицях,
  // щоб Excel, pandas та інші утиліти не плутали кодування). Ключі key=value — у тому ж форматі, що й раніше.
  if (start_local) out.printf("# start_time=%s (Europe/Kyiv local time from NTP, approx. time of the first row)\n", start_local);
  if (st.stats_known) {
    out.printf("# period_ms=%u rows=%lu overruns=%lu ads_errors=%lu max_cycle_us=%lu\n", m.period_ms,
               static_cast<unsigned long>(st.count), static_cast<unsigned long>(st.overruns),
               static_cast<unsigned long>(st.ads_errors), static_cast<unsigned long>(st.max_cycle_us));
    if (st.stalls_known)     // п. 16.2: затримки циклу за час файлу (і без двигуна)
      out.printf("# stalls: cycles with measurement over %lu us %lu, of them during NVS writes %lu; longest %lu us "
                 "near data row %lu\n", static_cast<unsigned long>(CAPTURE_STALL_US),
                 static_cast<unsigned long>(st.stalls), static_cast<unsigned long>(st.stalls_nvs),
                 static_cast<unsigned long>(st.stall_max_us), static_cast<unsigned long>(st.stall_max_row));
    if (st.rejected_known)   // п. 14: відкинуті імпульси обертів за час цього файлу
      out.printf("# rejected_pulses=%lu (RPM pulses dropped as noise in this file)\n",
                 static_cast<unsigned long>(st.rejected_pulses));
    out.println("# max_cycle_us - longest measurement of one cycle (ADS1115 MAP + MAF reads + RPM)");
  } else {
    out.printf("# period_ms=%u rows=%lu (file truncated: power lost, counters unavailable)\n",
               m.period_ms, static_cast<unsigned long>(st.count));
  }
  // Запуск плати (17.12.2026): причина перезапуску перед ним — лише рядок-коментар, дані не змінюються.
  if (m.boot_known) {
    out.printf("# boot: #%lu since power-on, reset reason=%s", static_cast<unsigned long>(m.boot_count),
               boot_info::reasonEnFor(m.boot_reason));
    if (m.boot_wdt[0]) out.printf(" (running: %s)", m.boot_wdt);
    if (m.boot_prev_known) out.printf(", previous run lasted %lu s", static_cast<unsigned long>(m.boot_prev_s));
    else out.print(", previous run unknown (supply was off)");
    out.println();
  }
  if (m.work_crc_known && m.work_crc)
    out.printf("# work_map_crc32=%08lX (work map in board memory when this file was opened)\n",
               static_cast<unsigned long>(m.work_crc));
  else if (m.work_crc_known)
    out.println("# work_map_crc32=none (work map empty when this file was opened)");
  if (m.ol_info & 1u) {   // крок 4: стан онлайн-навчання, коли файл відкрито
    if (m.ol_info & 2u)
      out.printf("# online_learn=1 k=%.2f step_mv=%d trip_limit_mv=%d total_limit_mv=%d min_w=%.2f mode=error "
                 "save_min=%u\n", OL_K, OL_STEP_MAX_MV, OL_TRIP_LIMIT_MV, OL_TOTAL_LIMIT_MV, OL_MIN_W,
                 static_cast<unsigned>(m.ol_info >> 4));
    else
      out.println("# online_learn=0");
  }
  out.printf("# ads_fsr_v=%.3f map_divider_ratio=%.4f ref_divider_ratio=%.4f rpm_pulses_per_rev=%.2f\n",
             m.ads_fsr_v, m.map_divider_ratio, m.ref_divider_ratio, m.rpm_pulses_per_rev);
  out.println("# timestamp_ms - since board power-up, start of the MAP conversion");
  out.printf("# no RPM pulses (engine stopped): 1 row per %lu ms, otherwise every period; "
             "startup log (file name ends with _start): every period\n",
             static_cast<unsigned long>(IDLE_LOG_INTERVAL_MS));
  out.println("# ref_dt_us - delay in us of the MAF (reference) conversion after MAP (channels are sequential)");
  out.println("# map_kpa empty: MAP sensor (Delphi/GM 16137039) transfer function not calibrated");
  if (m.lambda_fsr_v > 0)
    out.printf("# lambda: A2 vs GND, PGA +/-%.3f V, polled every %u ms (converted after the previous row); "
               "value only in polled rows; lambda_v - raw; lambda_rich: 1 - lambda_v + lambda_offset_mv above %.3f V "
               "(rich), 0 - below (lean); in the first minutes after start the sensor may not switch - not an error\n",
               m.lambda_fsr_v, m.lambda_poll_ms, m.lambda_rich_v);
  else
    out.println("# lambda: not recorded (lambda sensor disabled in settings or old file format)");
  out.println("# flags: 1=MAP ADC err, 2=REF ADC err, 4=RPM no signal, 8=late sample, "
              "16=rows dropped before this one (queue full), 32=lambda read error, "
              "64=G19 output from the work map (g19 map mode; without it in map mode - MAF input fallback), "
              "128=a frame taken by online map learning ends in this row");
  out.println("# bypass: 1 - software bypass (G19 output follows the MAF input): MAP and lambda not measured, "
              "columns empty; time - moment of the MAF read");
  // Крок 2 (21.12.2026): без стану двигуна, три нові колонки в кінці; 19 колонок, програми читають за назвою.
  out.printf("# map_kpa_est=%.2f+%.2f*U (MAP kPa from map_voltage_v, scale of this firmware)\n",
             MAP_KPA_EST_OFFSET, MAP_KPA_EST_SLOPE);
  out.printf("# mcp4725_vref_mv=%u g19_load_comp=%.3f\n", static_cast<unsigned>(MCP4725_VREF_MV), G19_LOAD_COMP);
  out.println("# g19_code - MCP4725 code (0-4095) written in this cycle (start value, bypass or test); "
              "empty - no DAC / unknown (old files)");
  out.println("# ecu_src - what the ECU sees: 1 - native MAF (SA1=1), 3 - DAC (SA1=3), 0 - unknown (old files) "
              "(derived: 3 while G19 work map mode is on - owner keeps SA1 at 3 then, otherwise 1)");
  out.println("# lambda_offset_mv - lambda offset correction now in use (estimated on fuel cut-off); "
              "empty in old files");
  out.println("# phase - engine phase from RPM: STOP, CRANK (starter or below 250 rpm), TRANS (first 2 s above "
              "400 rpm), RUN; empty in old files");
  out.println("# csv_format=3 (20 columns; format 2 had 19 without phase, format 1 had engine_state)");
  out.println("timestamp_ms,rpm,pulse_hz,map_adc,map_voltage_v,map_kpa,reference_adc,"
              "reference_voltage_v,mode,flags,rpm_period_us,ref_dt_us,lambda_adc,lambda_v,lambda_rich,bypass,"
              "g19_code,ecu_src,lambda_offset_mv,phase");
}

void printRow(Print& out, const CaptureFixedMeta& m, const Sample& s, int64_t t_us) {
  char buf[192];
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
    const float off = s.lambda_off_mv != LAMOFF_NONE ? s.lambda_off_mv / 1000.0f : 0.0f;
    snprintf(lam, sizeof(lam), "%d,%.4f,%d", s.lambda_adc, v, v + off > m.lambda_rich_v ? 1 : 0);
  }
  char g19c[8] = "", lamoff[8] = "";
  if (s.g19_code != G19_CODE_NONE) snprintf(g19c, sizeof(g19c), "%u", static_cast<unsigned>(s.g19_code));
  if (s.lambda_off_mv != LAMOFF_NONE) snprintf(lamoff, sizeof(lamoff), "%d", s.lambda_off_mv);

  static const char* const PH[] = {"STOP", "CRANK", "TRANS", "RUN"};
  const char* ph = s.phase < 4 ? PH[s.phase] : "";
  const int n = snprintf(buf, sizeof(buf), "%.3f,%.1f,%.2f,%s,%s,,%d,%s,%u,%u,%lu,%u,%s,%d,%s,%u,%s,%s\n",
                         t_us / 1000.0, rpm::periodToRpm(s.rpm_period_us, m.rpm_pulses_per_rev),
                         rpm::periodToHz(s.rpm_period_us), map_adc, map_v, s.ref_adc, ref_v,
                         s.mode, static_cast<unsigned>(s.flags),
                         static_cast<unsigned long>(s.rpm_period_us), static_cast<unsigned>(s.ref_dt_us), lam,
                         bypass ? 1 : 0, g19c, static_cast<unsigned>(s.ecu_src), lamoff, ph);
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
