// HarmonyOS Game Controller Kit -> SDL3 Virtual Gamepad bridge.
#pragma once

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifdef __OHOS__
typedef void (*ohos_gamepad_log_fn)(const char *msg);

void ohos_gamepad_set_logger(ohos_gamepad_log_fn fn);
void ohos_gamepad_set_verbose(bool verbose);
void ohos_gamepad_init(void);
void ohos_gamepad_pump(void);
void ohos_gamepad_shutdown(void);
#else
static inline void ohos_gamepad_init(void) {}
static inline void ohos_gamepad_pump(void) {}
static inline void ohos_gamepad_shutdown(void) {}
#endif

#ifdef __cplusplus
}
#endif
