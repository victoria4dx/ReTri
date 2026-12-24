// Saves files (runtime/saves.c) on synthetic save folders, without game data: export, inspect and import (backups and
// their pruning, damaged saves, unsafe names, an emulator's save folder zipped or on the disk, size caps, imports cut
// off at every step and made whole again).
//
// python3 tools/test_saves.py (CI too; it builds this with the flags each platform needs)
#include <dirent.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <utime.h>
#ifdef _WIN32
#include <direct.h>
#define mkdir(path, mode) _mkdir(path)
#endif

#include "game_addresses.h"
#include "saves.h"
#include "zipfile.h"

void test_saves_mount(const char *save_dir);  // (tools/test_saves_mount.c: the game's own save mount, runtime/services/fs.c)

const GameVersion *game_version_of(const char *game_dir) { (void)game_dir; return NULL; }  // (no game files here)
// (every platform: no shell; a folder's files, its folders, then itself)
bool plat_remove_tree(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return remove(dir) == 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char p[1200];
        snprintf(p, sizeof p, "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) plat_remove_tree(p);
        else remove(p);
    }
    closedir(d);
    return rmdir(dir) == 0;
}

static int g_fail;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

static uint32_t crc(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
    }
    return ~c;
}
static void put32(uint8_t *p, uint32_t v) { p[0] = v, p[1] = v >> 8, p[2] = v >> 16, p[3] = v >> 24; }
enum { MAIN_SIZE = 0x9d70, META_SIZE = 0xa60 };
// A main.bin that passes the game's checks (docs/save-format.md); tag marks it apart, when is its save time
static void make_main(uint8_t *b, uint8_t tag, uint32_t when) {
    memset(b, 0, MAIN_SIZE);
    memcpy(b, "S4\1\0", 4);
    put32(b + 8, MAIN_SIZE);
    put32(b + 0x28, when);
    b[0x100] = tag;
    b[0x5000] = tag;
    put32(b + 0xC, crc(b + 0x10, MAIN_SIZE - 0x10));
}
static void make_meta(uint8_t *b, uint8_t tag) {
    memset(b, 0, META_SIZE);
    memcpy(b, "Ms\1\0", 4);
    put32(b + 8, META_SIZE);
    b[0x40] = tag;
}
static void mkdirs(const char *path) {
    char p[1024];
    snprintf(p, sizeof p, "%s", path);
    for (char *c = p + 1; *c; c++)
        if (*c == '/') { *c = 0; mkdir(p, 0755); *c = '/'; }
    mkdir(p, 0755);
}
static void write_bytes(const char *path, const void *b, size_t n, long long mtime) {
    char d[1024];
    snprintf(d, sizeof d, "%s", path);
    char *sl = strrchr(d, '/');
    if (sl) *sl = 0, mkdirs(d);
    FILE *f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "can't write %s\n", path); exit(2); }
    fwrite(b, 1, n, f);
    fclose(f);
    if (mtime) {
        struct utimbuf u = {(time_t)mtime, (time_t)mtime};
        utime(path, &u);
    }
}
static unsigned char *read_bytes(const char *p, size_t *n) {
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long k = ftell(f);
    fseek(f, 0, SEEK_SET);
    unsigned char *b = malloc((size_t)k + 1);
    *n = fread(b, 1, (size_t)k, f);
    fclose(f);
    return b;
}
static bool exists(const char *p) {
    struct stat st;
    return stat(p, &st) == 0;
}
static long long mtime_of(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 ? (long long)st.st_mtime : 0;
}
static int count_files(const char *dir) {
    DIR *d = opendir(dir);
    int k = 0;
    struct dirent *e;
    while (d && (e = readdir(d)))
        if (e->d_name[0] != '.') k++;
    if (d) closedir(d);
    return k;
}
// The tag of a save folder's File (slot), data row: its main.bin's tag; -1 missing, -2 not a save
static int tag_of(const char *save0, int slot, int data) {
    char p[600];
    snprintf(p, sizeof p, "%s/slot%02d/file%02d/main.bin", save0, slot, data);
    size_t n = 0;
    unsigned char *b = read_bytes(p, &n);
    int t = !b ? -1 : n == MAIN_SIZE ? b[0x100] : -2;
    free(b);
    return t;
}
static int meta_tag(const char *save0) {
    char p[600];
    snprintf(p, sizeof p, "%s/save.meta", save0);
    size_t n = 0;
    unsigned char *b = read_bytes(p, &n);
    int t = !b ? -1 : n == META_SIZE ? b[0x40] : -2;
    free(b);
    return t;
}

// A save folder at save0: save.meta (meta tag) and data rows in File 1 (n1) and File 2 (n2), main.bin tag base + i,
// with maps.bin and thumb.bin; and a stale working copy, which never goes anywhere
static void make_folder(const char *save0, uint8_t base, int n1, int n2) {
    static uint8_t m[MAIN_SIZE], meta[META_SIZE], side[512];
    char p[700];
    make_meta(meta, base);
    snprintf(p, sizeof p, "%s/save.meta", save0);
    write_bytes(p, meta, sizeof meta, 1700000000);
    for (int slot = 0; slot < 2; slot++)
        for (int i = 0; i < (slot ? n2 : n1); i++) {
            make_main(m, (uint8_t)(base + slot * 10 + i), 1700000000u + (uint32_t)(slot * 100 + i));
            snprintf(p, sizeof p, "%s/slot%02d/file%02d/main.bin", save0, slot, i);
            write_bytes(p, m, sizeof m, 1700000100 + slot * 100 + i);
            memset(side, base + i, sizeof side);
            snprintf(p, sizeof p, "%s/slot%02d/file%02d/maps.bin", save0, slot, i);
            write_bytes(p, side, sizeof side, 1700000100);
            snprintf(p, sizeof p, "%s/slot%02d/file%02d/thumb.bin", save0, slot, i);
            write_bytes(p, side, 100, 1700000100);
        }
    snprintf(p, sizeof p, "%s/save.meta.pending", save0);
    write_bytes(p, "stale", 5, 0);
}
static void clean(void) {
    plat_remove_tree("save");
    plat_remove_tree("backups");
}
// A zip of named entries (name, bytes, size), NULL name ends
typedef struct { const char *name; const void *b; size_t n; } Ent;
static void make_zip(const char *path, const Ent *e) {
    char why[200];
    ZipWriter *w = zip_create(path, why, sizeof why);
    if (!w) { fprintf(stderr, "zip %s: %s\n", path, why); exit(2); }
    for (; e->name; e++) zip_add_mem(w, e->name, e->b, e->n);
    if (!zip_finish(w)) { fprintf(stderr, "zip %s failed\n", path); exit(2); }
}
static bool zip_has(const char *path, const char *name) {
    char why[200];
    ZipReader *z = zip_open(path, why, sizeof why);
    bool yes = z && zip_find(z, name) >= 0;
    if (z) zip_close(z);
    return yes;
}
static int zip_entries(const char *path) {
    char why[200];
    ZipReader *z = zip_open(path, why, sizeof why);
    int k = z ? zip_count(z) : -1;
    if (z) zip_close(z);
    return k;
}

int main(void) {
    char err[200];
    SavesInfo info;
    static uint8_t m[MAIN_SIZE], meta[META_SIZE];
    saves_app_version("v-test");
    // a zone far from UTC, so the backups' UTC names differ from local time here as on a player's machine
#ifdef _WIN32
    _putenv("TZ=JST-9");
#else
    setenv("TZ", "JST-9", 1);
#endif
    tzset();
    clean();

    // nothing here yet
    CHECK(!saves_any());
    CHECK(!saves_export("nothing.zip", err, sizeof err) && !exists("nothing.zip") && !exists("nothing.zip.part"));

    // ---- export
    make_folder("save/save_0", 1, 3, 1);
    CHECK(saves_any());
    CHECK(saves_here(&info) && info.file[0].data == 3 && info.file[1].data == 1);
    CHECK(info.file[0].newest == 1700000002 && info.file[1].newest == 1700000100);
    CHECK(saves_export("out.zip", err, sizeof err));
    CHECK(!exists("out.zip.part"));
    CHECK(zip_has("out.zip", "retri-saves.txt") && zip_has("out.zip", "save/save_0/save.meta"));
    CHECK(zip_has("out.zip", "save/save_0/slot00/file02/thumb.bin") && zip_has("out.zip", "save/save_0/slot01/file00/main.bin"));
    CHECK(!zip_has("out.zip", "save/save_0/save.meta.pending"));
    CHECK(zip_entries("out.zip") == 1 + 1 + 4 * 3);  // (the manifest, save.meta, 4 data of 3 files)
    CHECK(saves_inspect("out.zip", &info, err, sizeof err) && !info.loose && !strcmp(info.app, "v-test"));
    CHECK(info.file[0].data == 3 && info.file[1].data == 1);

    // ---- import into a data folder with no saves: no backup, times kept
    rename("save", "save-src");
    CHECK(saves_import("out.zip", err, sizeof err));
    CHECK(meta_tag("save/save_0") == 1 && tag_of("save/save_0", 0, 2) == 3 && tag_of("save/save_0", 1, 0) == 11);
    CHECK(llabs(mtime_of("save/save_0/slot00/file01/main.bin") - 1700000101) <= 2);  // (a zip keeps times to 2 s)
    CHECK(!exists("save/save_0/save.meta.pending") && !exists("backups"));
    CHECK(!exists("save/save_0.import") && !exists("save/save_0.replaced"));
    plat_remove_tree("save-src");

    // ---- import over other saves: the old folder backed up whole, then gone (a data the file doesn't have too)
    clean();
    make_folder("save/save_0", 50, 6, 6);
    CHECK(saves_import("out.zip", err, sizeof err));
    CHECK(meta_tag("save/save_0") == 1 && tag_of("save/save_0", 0, 0) == 1 && tag_of("save/save_0", 0, 3) == -1);
    CHECK(tag_of("save/save_0", 1, 1) == -1 && count_files("save/save_0/slot01") == 1);
    CHECK(count_files("backups") == 1);
    {
        DIR *d = opendir("backups");
        struct dirent *e;
        char bk[300] = "";
        while (d && (e = readdir(d)))
            if (e->d_name[0] != '.') snprintf(bk, sizeof bk, "backups/%s", e->d_name);
        if (d) closedir(d);
        // the backup is a saves file of the old saves: importing it puts them back (and backs these up)
        CHECK(saves_inspect(bk, &info, err, sizeof err) && info.file[0].data == 6 && info.file[1].data == 6);
        CHECK(saves_import(bk, err, sizeof err));
        CHECK(meta_tag("save/save_0") == 50 && tag_of("save/save_0", 1, 5) == 65);
        CHECK(count_files("backups") == 2);
    }

    // ---- files that can't be imported: nothing changes, no backup
    clean();
    make_folder("save/save_0", 50, 1, 0);
    make_main(m, 7, 1700000000), make_meta(meta, 7);
    uint8_t bad[MAIN_SIZE];
    memcpy(bad, m, sizeof bad), bad[0x3000] ^= 1;  // (the checksum no longer matches)
    Ent damaged[] = {{"retri-saves.txt", "ReTri saves 1\n", 14}, {"save/save_0/save.meta", meta, sizeof meta},
                     {"save/save_0/slot00/file00/main.bin", m, sizeof m}, {"save/save_0/slot01/file00/main.bin", bad, sizeof bad}, {0}};
    make_zip("damaged.zip", damaged);
    CHECK(!saves_inspect("damaged.zip", &info, err, sizeof err) && strstr(err, "damaged"));
    CHECK(!saves_import("damaged.zip", err, sizeof err) && meta_tag("save/save_0") == 50 && !exists("backups"));
    Ent no_meta[] = {{"retri-saves.txt", "ReTri saves 1\n", 14}, {"save/save_0/slot00/file00/main.bin", m, sizeof m}, {0}};
    make_zip("nometa.zip", no_meta);
    CHECK(!saves_import("nometa.zip", err, sizeof err) && meta_tag("save/save_0") == 50);
    Ent no_save[] = {{"retri-saves.txt", "ReTri saves 1\n", 14}, {"save/save_0/save.meta", meta, sizeof meta}, {0}};
    make_zip("nosave.zip", no_save);
    CHECK(!saves_import("nosave.zip", err, sizeof err) && meta_tag("save/save_0") == 50);
    Ent newer[] = {{"retri-saves.txt", "ReTri saves 99\n", 15}, {"save/save_0/save.meta", meta, sizeof meta},
                   {"save/save_0/slot00/file00/main.bin", m, sizeof m}, {0}};
    make_zip("newer.zip", newer);
    CHECK(!saves_inspect("newer.zip", &info, err, sizeof err) && strstr(err, "newer"));
    Ent other_game[] = {{"retri-saves.txt", "ReAwakening saves 1\n", 20}, {"save/save_0/save.meta", meta, sizeof meta}, {0}};
    make_zip("other.zip", other_game);
    CHECK(!saves_inspect("other.zip", &info, err, sizeof err));
    write_bytes("notzip.zip", "hello", 5, 0);
    CHECK(!saves_inspect("notzip.zip", &info, err, sizeof err) && !saves_import("notzip.zip", err, sizeof err));
    CHECK(meta_tag("save/save_0") == 50 && !exists("backups"));
    CHECK(!exists("save/save_0.import") && !exists("save/save_0.replaced"));

    // ---- unsafe names: left out, nothing written outside the save folder
    Ent unsafe[] = {{"retri-saves.txt", "ReTri saves 1\n", 14}, {"save/save_0/save.meta", meta, sizeof meta},
                    {"save/save_0/slot00/file00/main.bin", m, sizeof m}, {"save/save_0/../../escaped.bin", "x", 1},
                    {"save/save_0/slot00/../../../escaped2.bin", "x", 1}, {"save/save_0/slot00/file00/a:b", "x", 1},
                    {"save/save_0/slot00/file00/main.bin.pending", "x", 1}, {"save/save_0/.hidden", "x", 1},
                    {"save/save_0/a/b/c/d.bin", "x", 1}, {"save/save_0/slot00\\file01\\main.bin", "x", 1},
                    {"save/save_0/trailing.", "x", 1}, {"elsewhere/save.meta", meta, sizeof meta}, {0}};
    make_zip("unsafe.zip", unsafe);
    CHECK(saves_import("unsafe.zip", err, sizeof err));
    CHECK(meta_tag("save/save_0") == 7 && tag_of("save/save_0", 0, 0) == 7);
    CHECK(!exists("escaped.bin") && !exists("../escaped.bin") && !exists("escaped2.bin") && !exists("save/escaped.bin"));
    CHECK(count_files("save/save_0") == 2 && count_files("save/save_0/slot00/file00") == 1);  // (save.meta, slot00; main.bin)
    CHECK(!exists("elsewhere"));
    // one name twice (a Windows or macOS folder holds one of them)
    Ent twice[] = {{"retri-saves.txt", "ReTri saves 1\n", 14}, {"save/save_0/save.meta", meta, sizeof meta},
                   {"save/save_0/slot00/file00/main.bin", m, sizeof m}, {"save/save_0/SLOT00/file00/main.bin", m, sizeof m}, {0}};
    make_zip("twice.zip", twice);
    CHECK(!saves_inspect("twice.zip", &info, err, sizeof err));

    // ---- an emulator's save folder: zipped (save.meta at any depth; the nearest the top), or on the disk
    clean();
    make_folder("save/save_0", 50, 1, 0);
    make_main(m, 9, 1700000000), make_meta(meta, 9);
    Ent emu[] = {{"0/save.meta", meta, sizeof meta}, {"0/slot01/file04/main.bin", m, sizeof m},
                 {"0/slot01/file04/thumb.bin", "t", 1}, {"0/backup/save.meta", meta, sizeof meta}, {0}};
    make_zip("emu.zip", emu);
    CHECK(saves_inspect("emu.zip", &info, err, sizeof err) && info.loose && info.file[0].data == 0 && info.file[1].data == 1);
    CHECK(saves_import("emu.zip", err, sizeof err));
    CHECK(meta_tag("save/save_0") == 9 && tag_of("save/save_0", 1, 4) == 9 && tag_of("save/save_0", 0, 0) == -1);
    CHECK(!exists("save/save_0/backup") || count_files("save/save_0/backup") == 1);  // (a folder of it: kept as it is)
    Ent two[] = {{"a/save.meta", meta, sizeof meta}, {"b/save.meta", meta, sizeof meta}, {"a/slot00/file00/main.bin", m, sizeof m}, {0}};
    make_zip("two.zip", two);
    CHECK(!saves_inspect("two.zip", &info, err, sizeof err) && strstr(err, "more than one"));
    Ent none[] = {{"readme.txt", "hi", 2}, {0}};
    make_zip("none.zip", none);
    CHECK(!saves_inspect("none.zip", &info, err, sizeof err));
    make_folder("emu-disk/0", 30, 2, 0);
    CHECK(saves_inspect("emu-disk/0/save.meta", &info, err, sizeof err) && info.loose && info.file[0].data == 2);
    CHECK(saves_import("emu-disk/0/save.meta", err, sizeof err));
    CHECK(meta_tag("save/save_0") == 30 && tag_of("save/save_0", 0, 1) == 31 && !exists("save/save_0/save.meta.pending"));
    CHECK(meta_tag("emu-disk/0") == 30);  // (the folder picked from is left as it was)
    plat_remove_tree("emu-disk");

    // ---- export refuses a damaged save here (a file that couldn't be imported anywhere)
    clean();
    make_folder("save/save_0", 1, 2, 0);
    write_bytes("save/save_0/slot00/file01/main.bin", bad, sizeof bad, 0);
    CHECK(!saves_export("bad-out.zip", err, sizeof err) && strstr(err, "damaged") && !exists("bad-out.zip"));
    // (an import still backs such a folder up, as it is)
    CHECK(saves_import("out.zip", err, sizeof err) && count_files("backups") == 1);

    // ---- backups: the last 20 kept, the player's own files never touched, the new one never removed (clock behind)
    clean();
    mkdirs("backups");
    for (int i = 0; i < 25; i++) {
        char p[100];
        snprintf(p, sizeof p, "backups/saves-2099%02d%02d-120000.zip", 1 + i / 28, 1 + i % 28);
        write_bytes(p, "z", 1, 0);
    }
    write_bytes("backups/saves-mine.zip", "z", 1, 0);
    write_bytes("backups/notes.txt", "z", 1, 0);
    make_folder("save/save_0", 50, 1, 0);
    CHECK(saves_import("out.zip", err, sizeof err));
    CHECK(count_files("backups") == 20 + 2);
    CHECK(exists("backups/saves-mine.zip") && exists("backups/notes.txt"));
    CHECK(!exists("backups/saves-20990101-120000.zip") && exists("backups/saves-20990125-120000.zip"));
    {  // the new one (dated now, before all of 2099's) is kept
        DIR *d = opendir("backups");
        struct dirent *e;
        int now = 0;
        while (d && (e = readdir(d))) now += !strncmp(e->d_name, "saves-20", 8) && strncmp(e->d_name, "saves-2099", 10);
        if (d) closedir(d);
        CHECK(now == 1);
    }
    // the clock behind: the backups named after the new one were made before it went back and go first, so the
    // earlier imports' backups made while it is behind are kept (by name alone, each import removed the one before)
    {
        int before = 0;
        DIR *d = opendir("backups");
        struct dirent *e;
        while (d && (e = readdir(d))) before += !strncmp(e->d_name, "saves-20", 8) && strncmp(e->d_name, "saves-2099", 10);
        if (d) closedir(d);
        make_folder("save/save_0", 52, 1, 0);
        CHECK(saves_import("out.zip", err, sizeof err) && saves_import("out.zip", err, sizeof err));
        int now = 0;
        d = opendir("backups");
        while (d && (e = readdir(d))) now += !strncmp(e->d_name, "saves-20", 8) && strncmp(e->d_name, "saves-2099", 10);
        if (d) closedir(d);
        CHECK(before == 1 && now == 3);  // (every backup made now kept; three of 2099's went instead)
    }
    // two in the same second: numbered, both kept
    make_folder("save/save_0", 51, 1, 0);
    CHECK(saves_import("out.zip", err, sizeof err) && saves_import("out.zip", err, sizeof err));
    CHECK(count_files("backups") == 20 + 2);

    // ---- backups are named in UTC (prune_order compares names; local time goes back an hour every autumn)
    clean();
    make_folder("save/save_0", 50, 1, 0);
    {
        char before[32], after[32];
        time_t t0 = time(NULL);
        strftime(before, sizeof before, "saves-%Y%m%d-%H", gmtime(&t0));
        CHECK(saves_import("out.zip", err, sizeof err));
        time_t t1 = time(NULL);
        strftime(after, sizeof after, "saves-%Y%m%d-%H", gmtime(&t1));
        DIR *d = opendir("backups");
        struct dirent *e;
        int utc = 0;
        while (d && (e = readdir(d))) utc += !strncmp(e->d_name, before, strlen(before)) || !strncmp(e->d_name, after, strlen(after));
        if (d) closedir(d);
        CHECK(utc == 1);
    }

#ifndef _WIN32
    // ---- a save folder that can't be read whole: no partial backup, nothing replaced (as root every folder reads)
    if (geteuid() != 0) {
        clean();
        make_folder("save/save_0", 50, 2, 2);
        chmod("save/save_0/slot01", 0);
        CHECK(!saves_import("out.zip", err, sizeof err) && strstr(err, "back up"));
        chmod("save/save_0/slot01", 0755);
        CHECK(meta_tag("save/save_0") == 50 && tag_of("save/save_0", 1, 1) == 61 && count_files("backups") == 0);
        CHECK(!exists("save/save_0.import") && !exists("save/save_0.replaced"));
        // a cut-off import's folder that can't be removed: never mixed into the new saves, nothing replaced
        make_folder("save/save_0.import/slot01/file05", 90, 0, 0);
        write_bytes("save/save_0.import/slot01/file05/main.bin", "old", 3, 0);
        chmod("save/save_0.import/slot01/file05", 0500);
        int backups = count_files("backups");
        err[0] = 0;
        CHECK(!saves_import("out.zip", err, sizeof err) && *err);
        CHECK(count_files("backups") == backups);  // (stopped before the backup: no older one pushed out)
        CHECK(meta_tag("save/save_0") == 50 && tag_of("save/save_0", 1, 1) == 61 && !exists("save/save_0/slot01/file05"));
        chmod("save/save_0.import/slot01/file05", 0755);
        saves_recover();
        CHECK(!exists("save/save_0.import") && meta_tag("save/save_0") == 50);
    }
#endif

    // ---- size caps (the test's build caps a folder at 1 MB)
    clean();
    make_folder("save/save_0", 50, 1, 0);
    {
        static uint8_t big[600 << 10];
        Ent huge[] = {{"retri-saves.txt", "ReTri saves 1\n", 14}, {"save/save_0/save.meta", meta, sizeof meta},
                      {"save/save_0/slot00/file00/main.bin", m, sizeof m}, {"save/save_0/slot00/file00/a.bin", big, sizeof big},
                      {"save/save_0/slot00/file00/b.bin", big, sizeof big}, {0}};
        make_zip("huge.zip", huge);
        CHECK(!saves_inspect("huge.zip", &info, err, sizeof err) && strstr(err, "too big"));
        CHECK(!saves_import("huge.zip", err, sizeof err) && meta_tag("save/save_0") == 50);
        // too many files
        enum { N = 1100 };
        Ent *many = calloc(N + 4, sizeof *many);
        static char names[N][64];
        many[0] = (Ent){"retri-saves.txt", "ReTri saves 1\n", 14};
        many[1] = (Ent){"save/save_0/save.meta", meta, sizeof meta};
        many[2] = (Ent){"save/save_0/slot00/file00/main.bin", m, sizeof m};
        for (int i = 0; i < N; i++) snprintf(names[i], 64, "save/save_0/x%d", i), many[3 + i] = (Ent){names[i], "x", 1};
        make_zip("many.zip", many);
        free(many);
        CHECK(!saves_inspect("many.zip", &info, err, sizeof err) && strstr(err, "too big"));
        // a manifest past its cap
        char *man = calloc(1, (2 << 20) + 15);
        memcpy(man, "ReTri saves 1\n", 14);
        memset(man + 14, 'a', 2 << 20);
        Ent bigman[] = {{"retri-saves.txt", man, (2 << 20) + 14}, {"save/save_0/save.meta", meta, sizeof meta},
                        {"save/save_0/slot00/file00/main.bin", m, sizeof m}, {0}};
        make_zip("bigman.zip", bigman);
        free(man);
        CHECK(!saves_inspect("bigman.zip", &info, err, sizeof err));
    }

    // ---- imports cut off at every step: made whole again, the saves are the old ones or the new ones, never a mix
    // and never none (the save mount calls saves_finish_dir before it reads anything)
    int steps_done = 0;
    for (int cut = 1; cut < 40; cut++) {
        clean();
        make_folder("save/save_0", 50, 6, 1);
        saves_test_cut = cut;
        bool ok = saves_import("out.zip", err, sizeof err);
        bool cut_off = saves_test_cut == 0;
        saves_test_cut = 0;
        if (!cut_off) { CHECK(ok); steps_done = cut; break; }  // (past the last step: a whole import)
        // made whole by the start screen and then the game's mount (odd cuts), or by the mount alone (even ones: a
        // game started without the start screen, whose mkdir must never make an empty folder in place of the saves)
        if (cut & 1) saves_recover();
        test_saves_mount("save");
        int t = meta_tag("save/save_0");
        CHECK(t == 50 || t == 1);
        if (t == 50) CHECK(tag_of("save/save_0", 0, 5) == 55 && tag_of("save/save_0", 1, 0) == 60);
        if (t == 1) CHECK(tag_of("save/save_0", 0, 2) == 3 && tag_of("save/save_0", 0, 3) == -1 && tag_of("save/save_0", 1, 0) == 11);
        CHECK(!exists("save/save_0.import") && !exists("save/save_0.replaced"));
        // and the import after it works
        CHECK(saves_import("out.zip", err, sizeof err) && meta_tag("save/save_0") == 1);
    }
    CHECK(steps_done > 14);  // (13 files, the two renames: every one of them was cut off once)
    // the same states as made by hand: the folder missing between the renames, and leftovers around a whole one
    clean();
    make_folder("save/save_0.replaced", 50, 1, 0);
    make_folder("save/save_0.import", 1, 1, 0);
    saves_recover();
    CHECK(meta_tag("save/save_0") == 50 && !exists("save/save_0.replaced") && !exists("save/save_0.import"));
    make_folder("save/save_0.replaced", 70, 1, 0);
    make_folder("save/save_0.import", 71, 1, 0);
    saves_finish_dir("save/save_0");
    CHECK(meta_tag("save/save_0") == 50 && !exists("save/save_0.replaced") && !exists("save/save_0.import"));

    clean();
    const char *made[] = {"out.zip", "damaged.zip", "nometa.zip", "nosave.zip", "newer.zip", "other.zip", "notzip.zip",
                          "unsafe.zip", "twice.zip", "emu.zip", "two.zip", "none.zip", "huge.zip", "many.zip", "bigman.zip"};
    for (size_t i = 0; i < sizeof made / sizeof *made; i++) remove(made[i]);
    if (g_fail) { fprintf(stderr, "test_saves: %d failed\n", g_fail); return 1; }
    printf("test_saves: all passed\n");
    return 0;
}
