// HD Rumble (Controls > Rumble > HD Rumble; Windows): the game's vibration - two bands per hand, each with an amplitude
// and a frequency, every 5 ms - played by RenHDrum (third_party/renhdrum) on the controllers it knows: Switch Pro
// Controller, DualSense, Xbox, DualShock 4, Steam Controller (2026), Flydigi Apex 5 (grips and force triggers).
// SDL_RumbleGamepad only has two strengths, so there the frequencies are lost.
//
// renhdrum.dll is loaded from the program's folder when the game's controller is one of those. Without the DLL, with the
// setting off or with any other controller nothing is claimed and input.c rumbles through SDL as before.
//
// The bridge plays its samples on every pad it is given, so it only gets the one the game reads (hd_rumble_pad).
// Its own settings (strength, Bluetooth mode, ...) live in renhdrum.ini beside the program; the menu shows the
// connected controller's (runtime/ui/controls_ui.mm).
#ifdef _WIN32
#include <SDL3/SDL.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include "../hd_rumble.h"
#include "../hle.h"
#include "../i18n_mark.h"
#include "../settings.h"
#include "../../third_party/renhdrum/renhdrum_recomp_bridge.h"

static SDL_Gamepad *hd_pad;           // the game's controller, given to the bridge (UI thread)
static _Atomic(SDL_Gamepad *) hd_on;  // the same once the bridge plays it (any thread)
static bool hd_quit, hd_applied;      // (UI thread) the process is ending; the setting as the bridge has it

// ---- what the bridge asks of its host
void hos_log(const char *fmt, ...) {
    char m[512];
    va_list a;
    va_start(a, fmt);
    vsnprintf(m, sizeof m, fmt, a);
    va_end(a);
    LOG("[rumble] %s\n", m);
}
int64_t hos_now_ns(void) { return (int64_t)SDL_GetTicksNS(); }
int hos_sdl_init(uint32_t subsystems) { return SDL_InitSubSystem(subsystems); }

// The controller's group in RenHDrum's settings table (RenHdcOption.devices); 0: it doesn't know the controller
static uint32_t device_bit(SDL_Gamepad *g) {
    uint16_t v = SDL_GetGamepadVendor(g), p = SDL_GetGamepadProduct(g);
    if (v == 0x057E && (p == 0x2009 || p == 0x2069)) return 1;
    if (v == 0x054C && (p == 0x0CE6 || p == 0x0DF2)) return 2;
    if (v == 0x28DE && p >= 0x1302 && p <= 0x1304) return 8;
    SDL_GamepadType t = SDL_GetRealGamepadType(g);
    if (t == SDL_GAMEPAD_TYPE_PS4) return 16;
    if (v == 0x37D7 || t == SDL_GAMEPAD_TYPE_XBOX360 || t == SDL_GAMEPAD_TYPE_XBOXONE) return 4;
    return 0;
}

static void apply(void) {
    hd_applied = g_settings.hd_rumble;
    atomic_store(&hd_on, NULL);
    if (hd_quit) return;
    if (!hd_applied) { rh_set_enabled(0); return; }
    if (!hd_pad || !device_bit(hd_pad)) return;
    rh_set_switch_gen(1);  // (a Switch 1 game: its amplitudes are the first HD Rumble's)
    if (!rh_load()) return;
    rh_set_enabled(1);
    if (!rh_is_active(hd_pad)) rh_attach(hd_pad);
}

void hd_rumble_pad(SDL_Gamepad *g) {
    if (g == hd_pad) return;
    atomic_store(&hd_on, NULL);
    if (hd_pad) rh_detach(hd_pad);
    hd_pad = g;
    apply();
}
void hd_rumble_poll(void) {
    if (g_settings.hd_rumble != hd_applied) apply();
    // (a DualSense is ready once its audio stream or its Bluetooth link is up, and falls back when that goes away)
    atomic_store(&hd_on, hd_applied && hd_pad && !hd_quit && rh_is_active(hd_pad) ? hd_pad : NULL);
}
bool hd_rumble_active(void) { return atomic_load(&hd_on) != NULL; }
void hd_rumble_send(int side, float low_amp, float low_hz, float high_amp, float high_hz) {
    if (hd_rumble_active()) rh_vibration(side, low_amp, low_hz, high_amp, high_hz);
}
// (a trigger effect and the speaker's level stay in the controller after the program: handed back here)
void hd_rumble_quit(void) {
    if (hd_quit) return;
    hd_quit = true;
    atomic_store(&hd_on, NULL);
    rh_shutdown();
}

const char *hd_rumble_status(void) {
    if (!hd_pad) return "";
    if (!device_bit(hd_pad)) return LN("This controller has no HD Rumble: it uses the standard rumble.");
    if (!rh_load()) return LN("renhdrum.dll is missing or another version: the controller uses the standard rumble.");
    return rh_status_line();
}

int hd_rumble_rows(HdRumbleRow *out, int cap) {
    uint32_t dev = hd_pad && hd_applied ? device_bit(hd_pad) : 0;
    int n = 0, total = dev ? rh_option_count() : 0;
    int link = hd_pad && SDL_GetGamepadConnectionState(hd_pad) == SDL_JOYSTICK_CONNECTION_WIRELESS ? 2 : 1;
    for (int i = 0; i < total && n < cap; i++) {
        const RenHdcOption *o = rh_option_at(i);
        if (!o || !(o->devices & dev) || (o->link && o->link != link)) continue;
        if (o->flags & (RENHDRUM_OPT_NEEDS_GAME_LAYER | RENHDRUM_OPT_NEEDS_GAME_AUDIO)) continue;  // (nothing here drives them)
        if (!strcmp(o->key, "enable_hd_rumble")) continue;                                          // (our own row)
        // the basic ones, and the strength of motors the game's levels may be too weak for
        if (o->tier != 0 && strcmp(o->key, "xbox_strength") && strcmp(o->key, "ds4_strength")) continue;
        if (o->requires_row >= 0) {
            const RenHdcOption *need = rh_option_at(o->requires_row);
            if (need && !hd_rumble_get(need->key, need->def)) continue;
        }
        out[n++] = (HdRumbleRow){o->key, o->label, o->help, o->kind, o->min, o->max, o->step, o->def, o->choices};
    }
    return n;
}
int hd_rumble_get(const char *key, int def) {
    int v = def;
    return rh_option_get(key, &v) == RENHDRUM_OK ? v : def;
}
void hd_rumble_set(const char *key, int value) { rh_option_set(key, value); }
#endif
