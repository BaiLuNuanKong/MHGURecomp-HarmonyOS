#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Runs Vulkan 1.2, gamepad, OHAudio, and writable sandbox path probes before init_gpu().
void caps_probe_run(void);

// Pauses and resumes the silent OHAudio probe stream across background/foreground transitions.
void caps_probe_on_background(void);
void caps_probe_on_foreground(void);

// Releases probe audio/subsystem resources cleanly on exit.
void caps_probe_shutdown(void);

#ifdef __cplusplus
}
#endif
