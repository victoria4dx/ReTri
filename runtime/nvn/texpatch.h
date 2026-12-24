// Runtime edits of a few of the game's UI textures, made on upload (runtime/nvn/texpatch.c): Xbox / PlayStation
// button prompts, the hidden Hero Mode icon, the tunic colour; also identifies textures for per-draw tints (gold
// Escape Bottle, heart colour). Shared by the Metal and Vulkan backends.
#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "nvn.h"
#include "recolour.h"  // (TEXPATCH_RECOLOUR_BASE)

#define TEXPATCH_UNKNOWN (-2)  // (backend's cached id before the first identification)

// Which of the known textures `t` is (by its contents: the user's own game files are read once to know them), or -1.
int texpatch_identify(const NvnTexture *t);
// The backends' cached marker for `t` (TexBackend.tp): texpatch_identify + 1, or -1 for "checked, none" (0 stays
// "not checked yet"). Kept until the texture's contents change: identifying hashes the data of every texture shaped
// like a Cosmetics recolour (runtime/nvn/recolour.c), too slow to repeat at every upload check.
static inline int texpatch_marker(const NvnTexture *t) {
    int id = texpatch_identify(t);
    return id >= 0 ? id + 1 : -1;
}
// One of the game's own UI textures by name (e.g. "MapMark_05^w") as RGBA8 (malloc'd; NULL if missing)
uint8_t *texpatch_ui_rgba(const char *name, int *w, int *h);
int texpatch_ui_rgba_list(const char *const *names, int n, uint8_t **out, int *w, int *h);  // (each archive read once)
// A draw sampled known texture `id` (the renderer, each draw's textures)
void texpatch_note_draw(int id);
// EoW: the name of the echo or item icon on the HUD's Y slot (IconCopyActor.arc / IconItem.arc), NULL until seen
const char *texpatch_eow_y_icon(void);
const char *texpatch_eow_slot_icon(int slot);  // (0 Y, 1 X, 2 A: Swordfighter Form's)
// texpatch_note_draw, with the draw's vertex uniforms (where a layout pane is drawn)
void texpatch_note_draw_at(int id, const float *ui, uint64_t size);
// What the game shows: 1 the title screen, 2 the file select (drawn in the last few frames), else 0. EoW: 2 its file
// list, 3 a file picked (Start, Copy, Delete under it); 0 with a level loaded.
int texpatch_title_screen(void);
// EoW's file list: the files drawn now, their heights top first (layout units: 1080 high, y up, 0 in the middle), at
// most `max`; and the cursor's height (NAN when not seen). Returns how many.
int texpatch_eow_files(float *ys, int max, float *cursor_y);
// Changes whenever the wanted look of the known textures changes (prompt style, controller, Hero icon setting):
// backends re-upload identified textures when it differs from the value they uploaded with.
uint32_t texpatch_generation(void);
// Rewrites level `lv` of known texture `id` in place: `blocks` = its linear data in the texture's own format
// (rows of 4x4 blocks, `row` bytes apart; RGBA8 rows for uncompressed). No-op for the Nintendo look. Only the
// tunic and Link's skin (Cosmetics tab colours) change levels other than 0.
// Only layer 0 changes, except in EoW's Pictogram sheet (its button glyphs are on layer 2).
void texpatch_apply(int id, uint32_t layer, uint32_t lv, uint8_t *blocks, uint32_t w, uint32_t h, uint32_t row);
// Known texture `id` is a heart of the HUD / file select (full, empty, frame, life-up flash): 1, else 0.
int texpatch_heart_kind(int id);
// The per-draw tint (renderer `ltint`) for a heart draw (`kind` = texpatch_heart_kind) in the Cosmetics tab's heart colour;
// left untouched for the game's own red.
void texpatch_heart_tint(int kind, float tint[8]);
