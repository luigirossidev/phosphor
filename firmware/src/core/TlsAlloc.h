#pragma once

// Points mbedTLS's allocator at PSRAM, before any connection is made. Call once, early in setup().
void TlsAlloc_Begin();
