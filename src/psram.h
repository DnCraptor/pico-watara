#pragma once

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#define WATARA_PSRAM_BASE ((uintptr_t)0x11000000u)
#define WATARA_PSRAM_MAX_SIZE (16u * 1024u * 1024u)
#define WATARA_PSRAM_DEFAULT_MHZ 133u

#ifdef __cplusplus
extern "C" {
#endif

bool watara_psram_init(void);
bool watara_psram_available(void);
size_t watara_psram_size(void);
void watara_psram_reclock(void);
void watara_psram_set_max_mhz(uint32_t mhz);
uint32_t watara_psram_clock_hz(void);
void watara_psram_prepare_reset(void);

#ifdef __cplusplus
}
#endif
