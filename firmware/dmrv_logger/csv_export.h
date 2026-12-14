// csv_export.h — перетворення сирих записів у CSV.
#pragma once
#include <Arduino.h>
#include "sample_store.h"

namespace csv {

// Службові рядки починаються з '#': у pandas читати з comment='#'.
// start_local — реальний час початку файлу текстом (якщо відомий), інакше nullptr.
// g19_first_ms — мс від старту прошивки до першого запису в ЦАП (лише перший файл після
// ввімкнення плати), -1 — не друкувати.
void printBegin(Print& out, const CaptureFixedMeta& m, const CaptureStats& st, const char* source,
                const char* start_local = nullptr, int32_t g19_first_ms = -1);
void printRow(Print& out, const CaptureFixedMeta& m, const Sample& s);
void printEnd(Print& out, uint32_t rows);

// Короткий рядок для режиму live (не CSV).
void printLive(Print& out, const CaptureFixedMeta& m, const Sample& s);

}  // namespace csv
