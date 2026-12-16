#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Runs in SDL_main before Vulkan initialization while keeping any reserved 4 GiB window mapped.
void addr_probe_run_runtime_tests(void);

// Returns the currently reserved 4 GiB base address, or 0 if reservation failed.
uint64_t addr_probe_active_base(void);

#ifdef __cplusplus
}
#endif
