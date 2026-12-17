// fw_version.h — назва прошивки, яка зараз стоїть (прохання власника 16.12.2026: кожну прошивку,
// що заливається на плату, якось називати й показувати, яка стоїть).
// Повна назва: FW_VERSION + "+" + номер збірки. Номер збірки:
//  - збірка скриптом (tools/build.sh): -DFW_BUILD="РРРРММДД-ГГХХ-<коміт git>[-dirty]";
//  - Arduino IDE (FW_BUILD не задано): "ide-РРРРММДД-ГГХХСС" — дата й час компіляції.
#pragma once
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"

inline const char* fwBuild() {
#ifdef FW_BUILD
  return FW_BUILD;
#else
  static char b[40] = "";   // з запасом (issue #98, п. 8: -Wformat-truncation на 24)
  if (!b[0]) {
    static const char M[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char* d = __DATE__;   // "Dec 16 2026"
    const char* t = __TIME__;   // "21:25:07"
    char mon[4] = {d[0], d[1], d[2], 0};
    const char* p = strstr(M, mon);
    const int m = p ? static_cast<int>((p - M) / 3) + 1 : 0;
    snprintf(b, sizeof(b), "ide-%.4s%02d%02d-%.2s%.2s%.2s", d + 7, m, atoi(d + 4), t, t + 3, t + 6);
  }
  return b;
#endif
}

inline const char* fwFull() {
  static char f[56] = "";
  if (!f[0]) snprintf(f, sizeof(f), "%s+%s", FW_VERSION, fwBuild());
  return f;
}
