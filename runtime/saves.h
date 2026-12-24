// Saves: export and import (runtime/saves.c; the start screen's Settings > System rows, runtime/ui/saves_ui.mm).
// Ported from ReAwakening's (peiikai/LASRecomp#895); the save layout is Echoes of Wisdom's (docs/save-format.md).
//
// A saves file is a .zip laid out as the data folder is, so it can also be unpacked by hand:
//   retri-saves.txt                               what made it (format, app and game version) and what each File holds
//   save/save_0/save.meta                         the game's list of every saved data (the file select reads it)
//   save/save_0/slotNN/fileNN/main.bin, ...       File 1 and File 2, each with up to six saved data
// The save folder is one piece: save.meta describes the data of both Files, so it is exported and imported whole,
// never one File or one data alone (the file select would show what isn't there).
//
// Import checks every save first (save.meta's header and size; each main.bin's tag, size and checksum), zips the save
// folder it replaces into backups/ (the last 20 are kept), writes the new one next to it (save/save_0.import) and
// swaps the two folders, so a cut-off import leaves either the old saves or the new ones, never a mix. It runs on the
// start screen only, where the game holds no save open; every save mount makes a cut-off import whole first.
//
// Loose saves: a .zip without retri-saves.txt (an emulator's save folder, zipped), or a save.meta picked on its own
// (its folder), is imported the same way: the folder holding save.meta is the save folder.

#pragma once
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { SAVES_FILES = 2, SAVES_DATA = 6 };  // File 1 and File 2 (slot00, slot01), six saved data each (file00-file05)

typedef struct {
    int data;                       // saved data in it (0: the File is empty)
    long long newest;               // the newest one's save time (seconds since 1970; 0 not known)
} SavesFile;

typedef struct {
    SavesFile file[SAVES_FILES];
    char app[32], game[48];         // what made it (a saves file's retri-saves.txt; "" for one from elsewhere)
    bool loose;                     // a save folder from elsewhere (an emulator's: no retri-saves.txt)
} SavesInfo;

// NULL when the bytes are a main.bin of this game that checks out, else why not ("damaged (checksum)", ...); *when its
// save time (may be NULL)
const char *saves_check(const unsigned char *b, size_t n, long long *when);
// NULL when the bytes are a save.meta of this game, else why not
const char *saves_check_meta(const unsigned char *b, size_t n);

// The save folder into a new saves file at zip. false: err says why (nothing is left at zip).
bool saves_export(const char *zip, char *err, size_t n);
// What is in the save folder here (the Export and Import windows show it). false: no saves here.
bool saves_here(SavesInfo *info);
// Any save at all in the data folder (Export has something to do)
bool saves_any(void);

// What the picked file holds: a saves file (Export saves), a .zip of a save folder from elsewhere, or a save.meta (its
// folder). Every save checked. false: err says why (English, for L()); nothing can be imported from it.
bool saves_inspect(const char *path, SavesInfo *info, char *err, size_t n);
// The save folder of the picked file (saves_inspect of the same file) in place of this one: the one it replaces zipped
// into backups/ first. false: err says why; the saves here are as they were.
bool saves_import(const char *path, char *err, size_t n);

// The data folder's save folders as a cut-off import left them, made whole (the start screen, before any game runs)
void saves_recover(void);
// One save folder (save/save_0, or another mount's) made whole the same way: runtime/services/fs.c calls it on every
// save mount before it reads anything, so a game started without the start screen never finds the folder missing
void saves_finish_dir(const char *dir);
// The app's version, written into saves files (the start screen sets it)
void saves_app_version(const char *v);
#ifdef SAVES_TEST
// (tools/test_saves.c: an import cut off after this many steps; 0 never. Not in the app)
extern int saves_test_cut;
#endif

#ifdef __cplusplus
}
#endif
