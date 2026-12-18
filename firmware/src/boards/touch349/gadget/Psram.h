#pragma once

// Big static arrays that only drawing or sound staging touches, kept in PSRAM (about 7 MB free) rather than in the
// internal RAM that Wi-Fi, TLS and DMA buffers need. The array keeps its type, so the code using it does not change:
//
//   static uint16_t (&sky)[ROWS][COLS] = psramStatic<uint16_t[ROWS][COLS]>();
//
// Zeroed like a static. Only for trivial types (plain data: no constructors). Not for buffers a DMA engine reads or
// an interrupt touches. Internal RAM if PSRAM is missing.

#include <esp_heap_caps.h>
#include <stdlib.h>
#include <type_traits>

template <typename T> T &psramStatic()
{
  static_assert(std::is_trivial<typename std::remove_all_extents<T>::type>::value, "psramStatic: plain data only");
  void *p = heap_caps_calloc(1, sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = calloc(1, sizeof(T));
  return *static_cast<T *>(p);
}
