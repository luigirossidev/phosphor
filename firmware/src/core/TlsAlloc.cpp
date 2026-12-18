#include "TlsAlloc.h"

#include <esp_heap_caps.h>

// The core is built with CONFIG_MBEDTLS_INTERNAL_MEM_ALLOC: every TLS session (the assistant, the weather, the radio's
// https streams) takes ~47 KB of internal RAM, in large blocks the heap often cannot give once Wi-Fi, the display and the
// audio are up ("SSL - Memory allocation failed"). PSRAM first, internal only as the fallback: a session then costs
// ~15 KB of internal RAM (lwIP and Wi-Fi buffers), and the assistant's lowest point rises from ~29 KB to ~58 KB free.
extern "C" int mbedtls_platform_set_calloc_free(void *(*calloc_func)(size_t, size_t), void (*free_func)(void *));

static void *tlsCalloc(size_t n, size_t size)
{
  void *p = heap_caps_calloc(n, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  return p ? p : heap_caps_calloc(n, size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void TlsAlloc_Begin() { mbedtls_platform_set_calloc_free(tlsCalloc, heap_caps_free); }
