#include "engine_state.h"
#include "config.h"

namespace engine {
namespace {

volatile State s_state = UNKNOWN;

float s_idle_rpm = 0;          // згладжені оберти ХХ (експоненційне середнє)
uint32_t s_last_ms = 0;
uint32_t s_idle_ms = 0;        // скільки мс поспіль двигун на ХХ
uint32_t s_low_ms = 0;         // скільки мс поспіль згладжені оберти ХХ не вищі за ENGINE_WARM_IDLE_RPM

// Перемикання лямбди: перетин порогів із гістерезисом, вікно ENGINE_LAMBDA_WINDOW_MS.
int8_t s_lam_side = 0;         // -1 нижче, +1 вище, 0 — ще невідомо
uint32_t s_cross_ms[ENGINE_LAMBDA_WARM_SWITCHES];
uint8_t s_cross_head = 0;
uint8_t s_cross_count = 0;

bool lambdaSwitching(uint32_t now) {
  if (s_cross_count < ENGINE_LAMBDA_WARM_SWITCHES) return false;
  // Найстаріший із останніх N перетинів — у межах вікна.
  const uint32_t oldest = s_cross_ms[s_cross_head];
  return now - oldest <= ENGINE_LAMBDA_WINDOW_MS;
}

}  // namespace

void update(float rpm, float map_v, float lambda_v, uint32_t now) {
  const uint32_t dt = s_last_ms ? now - s_last_ms : 0;
  s_last_ms = now;

  // ХХ: оберти в межах і (якщо ДАД виміряно) розрідження у впускному — дросель закритий.
  // Без ДАД перегазовка на 1500 об/хв виглядала б як ХХ холодного двигуна.
  const bool idle = rpm >= ENGINE_IDLE_MIN_RPM && rpm <= ENGINE_IDLE_MAX_RPM &&
                    (map_v < 0 || (map_v >= ENGINE_IDLE_MAP_MIN_V && map_v <= ENGINE_IDLE_MAP_MAX_V));
  if (idle) {
    // Згладжування з постійною часу ENGINE_IDLE_TAU_MS; перший замір — як є.
    if (s_idle_ms == 0) s_idle_rpm = rpm;
    else s_idle_rpm += (rpm - s_idle_rpm) * (static_cast<float>(dt) / (ENGINE_IDLE_TAU_MS + dt));
    s_idle_ms += dt;
  } else {
    s_idle_ms = 0;
    s_low_ms = 0;
    s_lam_side = 0;   // перетини рахуємо лише всередині одного відрізка ХХ
  }

  // Лямбда: рахуємо перетини лише на ХХ. На перегазовках зонд теж стрибає багата↔бідна
  // (збагачення на газі, відсічка на скиданні) — на холодному двигуні це давало хибний «прогрітий»
  // (лог з авто 15.12.2026).
  // І лише після ENGINE_IDLE_MIN_MS на ХХ — перехідні процеси після скидання газу не рахуються.
  if (lambda_v >= 0 && idle && s_idle_ms >= ENGINE_IDLE_MIN_MS) {
    int8_t side = s_lam_side;
    if (lambda_v > ENGINE_LAMBDA_HIGH_V) side = 1;
    else if (lambda_v < ENGINE_LAMBDA_LOW_V) side = -1;
    if (s_lam_side != 0 && side != s_lam_side) {
      s_cross_ms[s_cross_head] = now;
      s_cross_head = (s_cross_head + 1) % ENGINE_LAMBDA_WARM_SWITCHES;
      if (s_cross_count < ENGINE_LAMBDA_WARM_SWITCHES) s_cross_count++;
    }
    s_lam_side = side;
  }

  if (s_state == WARM) return;   // двигун, що прогрівся, до вимкнення плати не холоне

  // 1) Лямбда регулярно перемикається — прогрітий.
  if (lambdaSwitching(now)) { s_state = WARM; return; }

  // 2) Оберти ХХ — лише після ENGINE_IDLE_MIN_MS спостереження.
  if (s_idle_ms < ENGINE_IDLE_MIN_MS) return;
  if (s_idle_rpm <= ENGINE_WARM_IDLE_RPM) {
    s_low_ms += dt;
    if (s_low_ms >= ENGINE_WARM_STABLE_MS) s_state = WARM;
  } else {
    s_low_ms = 0;
    if (s_idle_rpm >= ENGINE_COLD_IDLE_RPM) s_state = COLD;
  }
}

State state() { return s_state; }

const char* name(State s) {
  switch (s) {
    case COLD: return "холодний";
    case WARM: return "прогрітий";
    default:   return "невідомо";
  }
}

}  // namespace engine
