// csv_export.h — перетворення сирих записів у CSV.
#pragma once
#include <Arduino.h>
#include "sample_store.h"

namespace csv {

// Службові рядки починаються з '#': у pandas читати з comment='#'.
// start_local — реальний час початку файлу текстом (якщо відомий), інакше nullptr.
void printBegin(Print& out, const CaptureFixedMeta& m, const CaptureStats& st, const char* source,
                const char* start_local = nullptr);
// t_us — повний час запису (flash::Reader::timeUs()), мкс від старту плати.
void printRow(Print& out, const CaptureFixedMeta& m, const Sample& s, int64_t t_us);
void printEnd(Print& out, uint32_t rows);

// Короткий рядок для режиму live (не CSV).
void printLive(Print& out, const CaptureFixedMeta& m, const Sample& s);

}  // namespace csv
