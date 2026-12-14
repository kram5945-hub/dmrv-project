// flash_store.h — постійне зберігання логів у внутрішній flash ESP32 (LittleFS).
// Файли: /cap_001.bin, /cap_002.bin, ...
//
// Формат (версія 3):  [заголовок][запис 0][запис 1]...[запис N-1][футер?]
//   - Заголовок пишеться один раз при відкритті файлу.
//   - Записи дописуються в кінець пакетами (див. capture_control), з flush()
//     після кожного пакета, тож при раптовому вимкненні живлення втрачається
//     щонайбільше останній ще не скинутий пакет.
//   - Футер (підсумкові лічильники) пишеться ЛИШЕ при штатному закритті
//     (пауза, ротація на новий файл). Якщо живлення зникло посеред запису —
//     футера немає, і кількість записів визначається з фактичного розміру файлу.
#pragma once
#include <Arduino.h>
#include "sample_store.h"

namespace flash {

// Монтує LittleFS. Порожній розділ (нова плата) форматується автоматично; розділ з
// наявною, але пошкодженою файловою системою — НІ (щоб не стерти логи).
bool begin();
bool mounted();        // чи змонтована файлова система зараз
bool autoFormatted();  // чи було автоформатування порожнього розділу при цьому старті
bool format();         // явне форматування: стирає ВСІ логи. Лише за дією користувача
size_t freeBytes();
size_t totalBytes();

uint16_t lastIndex();         // найбільший номер файлу (включно з відкритим на запис), 0 — немає
uint16_t lastClosedIndex();   // найбільший номер серед уже закритих файлів, 0 — немає
uint16_t currentOpenIndex();  // номер файлу, відкритого на запис зараз, 0 — немає

void list(Print& out);
bool exists(uint16_t index);   // чи є файл з таким номером
bool remove(uint16_t index);   // відкритий на запис файл не видаляється
bool removeAll();              // відкритий на запис файл не видаляється
uint16_t oldestClosed();       // найменший номер закритого файлу (не відкритий і не «зайнятий»), 0 — немає
void setBusy(uint16_t index);  // файл відправляється на NAS: не видаляти (0 — зняти позначку)

// Реальний час початку файлу (мс від 1970 UTC) — окремий файл «/cap_NNN.t».
// Пишеться, коли плата знає час (NTP через домашню мережу).
bool setStartEpochMs(uint16_t index, int64_t epoch_ms);
bool startEpochMs(uint16_t index, int64_t& epoch_ms);

// --- Безперервний запис ---
// Перед створенням нового файлу звільняє місце, видаляючи найстаріші закриті
// файли, доки вільно не стане щонайменше FLASH_RESERVE_BYTES. Повертає номер
// нового файлу або 0, якщо місця не вистачає навіть після чистки.
uint16_t openNewCapture(const CaptureFixedMeta& meta);
bool appendRecords(const Sample* recs, size_t n);   // за потреби теж звільняє місце
void flushOpen();
bool closeCurrent(const CaptureStats& stats);       // пише футер і закриває

// Послідовне читання закритого файлу. Відкритий на запис файл НЕ читається
// (open() поверне false): одночасне читання і запис одного файлу в LittleFS
// ненадійне, а прошивка не має права зависнути чи зіпсувати дані під час руху.
class Reader {
public:
  bool open(uint16_t index);
  const CaptureFixedMeta& fixedMeta() const { return fixed_; }
  const CaptureStats& stats() const { return stats_; }   // count тут завжди достовірний
  bool next(Sample& out);
  // Повний час останнього прочитаного запису, мкс від старту плати (без переповнення
  // 32-бітного t_us через ≈71,6 хв).
  int64_t timeUs() const { return last_us_; }
  void close();
  ~Reader() { close(); }

private:
  CaptureFixedMeta fixed_{};
  CaptureStats stats_{};
  void* file_ = nullptr;
  uint32_t read_ = 0;
  size_t rec_size_ = sizeof(Sample);
  int64_t ref_us_ = 0;
  int64_t last_us_ = 0;
};

// Відновлює повний час із молодших 32 біт: найближче до ref значення (у межах ±35 хв).
// Записи йдуть щонайменше раз на секунду, тож між сусідніми — завжди менше.
inline int64_t unwrapTimeUs(int64_t ref_us, uint32_t low_us) {
  const int32_t delta = static_cast<int32_t>(low_us - static_cast<uint32_t>(ref_us));
  return ref_us + delta;
}

}  // namespace flash
