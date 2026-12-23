// HD Rumble through RenHDrum (third_party/renhdrum; Windows): runtime/hle/hd_rumble.c
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <SDL3/SDL_gamepad.h>

#ifdef __cplusplus
extern "C" {
#endif
// (tests that include input.c: HD_RUMBLE_TEST - tools/test_rumble.c brings its own; HD_RUMBLE_NONE - no HD Rumble, as off Windows)
#if (defined(_WIN32) && !defined(HD_RUMBLE_NONE)) || defined(HD_RUMBLE_TEST)
void hd_rumble_pad(SDL_Gamepad *g);  // the controller the game reads (NULL: none). UI thread
bool hd_rumble_active(void);         // that controller plays HD Rumble now (SDL's rumble stays off it)
void hd_rumble_send(int side, float low_amp, float low_hz, float high_amp, float high_hz);  // any thread
void hd_rumble_poll(void);           // UI thread: the setting's changes
void hd_rumble_quit(void);           // before the process ends: motors, speaker and triggers released
#else
static inline void hd_rumble_pad(SDL_Gamepad *g) { (void)g; }
static inline bool hd_rumble_active(void) { return false; }
static inline void hd_rumble_send(int side, float la, float lf, float ha, float hf) { (void)side, (void)la, (void)lf, (void)ha, (void)hf; }
static inline void hd_rumble_poll(void) {}
static inline void hd_rumble_quit(void) {}
#endif
#ifdef _WIN32
const char *hd_rumble_status(void);  // one line for the menu
// The rows RenHDrum has for the connected controller (its own settings, saved in renhdrum.ini); returns how many
typedef struct { const char *key, *label, *help; int kind, min, max, step, def; const char *choices; } HdRumbleRow;
int hd_rumble_rows(HdRumbleRow *out, int cap);
int hd_rumble_get(const char *key, int def);
void hd_rumble_set(const char *key, int value);
#endif
#ifdef __cplusplus
}
#endif
