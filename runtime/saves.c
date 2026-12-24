// Saves: export and import (runtime/saves.h). Runs in the data folder (the working directory).
#include "saves.h"

#include <SDL3/SDL.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <sys/utime.h>
#else
#include <unistd.h>
#include <utime.h>
#endif

#include "i18n_mark.h"
#include "platform.h"
#include "rt.h"
#include "zipfile.h"

#define MANIFEST "retri-saves.txt"
#define FORMAT 1                       // retri-saves.txt's first line: "ReTri saves <FORMAT>"
#define BACKUPS "backups"
#define KEEP_BACKUPS 20
#define SAVE_PARENT "save"
#define SAVE_DIR "save/save_0"         // (runtime/services/fs.c: the game's save mount, save_<type> of save/)
#define BUNDLE_PREFIX "save/save_0/"   // where a saves file keeps it
#define STAGE_SUFFIX ".import"         // the new save folder while it is written (saves_import)
#define ASIDE_SUFFIX ".replaced"       // the old one while the new one takes its place
enum { MAX_ENTRY = 64 << 20 };         // no file of a save folder is bigger (a data's thumb.bin is about 110 KB)
enum { MAX_MANIFEST = 1 << 20 };       // retri-saves.txt: a few lines
enum { MAX_FILES = 1024 };             // the files of one save folder (save.meta and 2 x 6 x 3)
#ifndef MAX_FOLDER_BYTES               // (tools/test_saves.py sets a small one)
#define MAX_FOLDER_BYTES (256LL << 20) // and their size together (about 2.5 MB when full)
#endif
enum { MAX_DEPTH = 3 };                // slotNN/fileNN/main.bin

// ---- small file helpers
static bool is_dir(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}
static long long file_mtime(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode) ? (long long)st.st_mtime : 0;
}
static void mkdirs(const char *path) {
    char p[1100];
    snprintf(p, sizeof p, "%s", path);
    for (char *c = p + 1; *c; c++)
        if (*c == '/') { *c = 0; mkdir(p, 0755); *c = '/'; }
    mkdir(p, 0755);
}
// Written in full and flushed to the disk (a cut-off write never replaces anything: the caller renames it into place)
static bool write_file(const char *path, const void *data, size_t n) {
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    bool ok = fwrite(data, 1, n, f) == n && fflush(f) == 0;
#ifdef _WIN32
    ok = ok && _commit(_fileno(f)) == 0;
#else
    ok = ok && fsync(fileno(f)) == 0;
#endif
    ok &= fclose(f) == 0;
    if (!ok) remove(path);
    return ok;
}
// A file another writer finished (a zip) flushed to the disk, so a rename of it - or what replaces the saves after it -
// never leaves it short after a power cut
static bool sync_file(const char *path) {
#ifdef _WIN32
    int fd = _open(path, _O_RDWR | _O_BINARY);
    bool ok = fd >= 0 && _commit(fd) == 0;
    if (fd >= 0) _close(fd);
#else
    int fd = open(path, O_RDONLY);
    bool ok = fd >= 0 && fsync(fd) == 0;
    if (fd >= 0) close(fd);
#endif
    return ok;
}
static bool replace_file(const char *from, const char *to) {
#ifdef _WIN32
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    return rename(from, to) == 0;
#endif
}
// A folder renamed to a name nothing has (never over another folder). Windows: tried again for a few seconds, as an
// antivirus or the search indexer often holds a file just written for a moment, and the rename fails while it does
static bool rename_dir(const char *from, const char *to) {
#ifdef _WIN32
    for (int i = 0;; i++) {
        if (MoveFileExA(from, to, MOVEFILE_WRITE_THROUGH)) return true;
        DWORD e = GetLastError();
        if (i == 30 || (e != ERROR_ACCESS_DENIED && e != ERROR_SHARING_VIOLATION && e != ERROR_LOCK_VIOLATION)) return false;
        Sleep(100);
    }
#else
    return rename(from, to) == 0;
#endif
}
// A rename lasts only once its folder is on the disk too (as runtime/services/fs.c's; Windows' renames are written
// through: MOVEFILE_WRITE_THROUGH)
static void sync_dir(const char *dir) {
#ifndef _WIN32
    int fd = open(dir, O_RDONLY);
    if (fd >= 0) { fsync(fd); close(fd); }
#else
    (void)dir;
#endif
}
static void sync_dir_of(const char *path) {
    char d[1100];
    snprintf(d, sizeof d, "%s", path);
    char *slash = strrchr(d, '/');
    sync_dir(slash ? (*slash = 0, d) : ".");
}
// A time from a saves file is kept only within what a zip holds (1980-2099): a bogus one (a crafted file, a device with
// a reset clock) would make Windows' stat give -1, and the file keeps the time it was written instead
static void set_mtime(const char *path, long long t) {
    if (t < 315619200 || t > 4102358400LL) return;
#ifdef _WIN32
    struct _utimbuf u = {(time_t)t, (time_t)t};
    _utime(path, &u);
#else
    struct utimbuf u = {(time_t)t, (time_t)t};
    utime(path, &u);
#endif
}
static void say(char *err, size_t n, const char *msg) {
    if (err && n) snprintf(err, n, "%s", msg);
}

// ---- the save itself (docs/save-format.md)
static uint32_t crc32_zlib(const uint8_t *p, size_t n) {
    static uint32_t t[256];
    if (!t[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++) c = c & 1 ? (c >> 1) ^ 0xEDB88320u : c >> 1;
            t[i] = c;
        }
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < n; i++) c = t[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

const char *saves_check(const unsigned char *b, size_t n, long long *when) {  // (the reasons are for the log)
    if (!b || n < 0x30) return "too short for a save";
    if (memcmp(b, "S4\1\0", 4)) return "not a save of this game (tag)";
    if (rd32(b + 8) != n) return "damaged (size)";
    if (crc32_zlib(b + 0x10, n - 0x10) != rd32(b + 0xC)) return "damaged (checksum)";
    if (when) *when = rd32(b + 0x28);
    return NULL;
}
const char *saves_check_meta(const unsigned char *b, size_t n) {
    if (!b || n < 12) return "too short for save.meta";
    if (memcmp(b, "Ms\1\0", 4)) return "not a save.meta of this game";
    if (rd32(b + 8) != n) return "damaged (size)";
    return NULL;
}

// ---- names in a save folder
#ifdef _WIN32
// A Windows device name (CON, NUL, COM1, ... with or without an extension): there it opens the device, not a file
static bool device_name(const char *s, size_t n) {
    size_t b = 0;
    while (b < n && s[b] != '.') b++;
    static const char *const dev[] = {"CON", "PRN", "AUX", "NUL"};
    for (int i = 0; i < 4; i++)
        if (b == 3 && !SDL_strncasecmp(s, dev[i], 3)) return true;
    return b == 4 && (!SDL_strncasecmp(s, "COM", 3) || !SDL_strncasecmp(s, "LPT", 3)) && s[3] >= '1' && s[3] <= '9';
}
#endif
// One part of a path that means the same on every system and stays where it is: no separators or characters Windows
// refuses (a ':' would write an NTFS stream of another file), no dot first ("..", hidden files), no dot or space last
// (Windows drops them: "abc." is "abc"), never a working copy (.pending: runtime/services/fs.c) or ours
static bool part_ok(const char *s, size_t n) {
    if (!n || s[0] == '.' || s[n - 1] == '.' || s[n - 1] == ' ') return false;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x20 || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' ||
            c == '>' || c == '|' || c == 0x7F)
            return false;
    }
#ifdef _WIN32
    if (device_name(s, n)) return false;
#endif
    static const char *const work[] = {".pending", ".tmp", STAGE_SUFFIX, ASIDE_SUFFIX};
    for (int i = 0; i < 4; i++) {
        size_t k = strlen(work[i]);
        if (n > k && !memcmp(s + n - k, work[i], k)) return false;
    }
    return true;
}
// A file's path inside a save folder ("save.meta", "slot00/file03/main.bin"): every part fine, at most MAX_DEPTH deep
static bool rel_ok(const char *rel) {
    if (!*rel || strlen(rel) >= 256) return false;
    int depth = 0;
    for (const char *p = rel;;) {
        const char *sl = strchr(p, '/');
        size_t n = sl ? (size_t)(sl - p) : strlen(p);
        if (!part_ok(p, n) || ++depth > MAX_DEPTH) return false;
        if (!sl) return true;
        p = sl + 1;
    }
}
// File f (0, 1) of a saved data's main.bin ("slot0F/fileNN/main.bin"); -1 when rel isn't one
static int main_bin_file(const char *rel) {
    if (strncmp(rel, "slot0", 5) || rel[5] < '0' || rel[5] >= '0' + SAVES_FILES || strncmp(rel + 6, "/file", 5) ||
        rel[11] < '0' || rel[11] > '9' || rel[12] < '0' || rel[12] > '9' || strcmp(rel + 13, "/main.bin"))
        return -1;
    return rel[5] - '0';
}
// Any saved data's main.bin ("slot.../.../main.bin"): checked before it is written
static bool is_main_bin(const char *rel) {
    size_t k = strlen(rel);
    return !strncmp(rel, "slot", 4) && k >= 9 && !strcmp(rel + k - 9, "/main.bin");
}

// ---- a save folder to read: a saves file's, a zip of one from elsewhere, or one on the disk
typedef struct {
    char rel[256];      // its path in the save folder
    int zi;             // its entry in the zip; -1 on the disk
    long long size, mtime;
} SrcFile;
typedef struct {
    ZipReader *z;       // NULL: the folder dir on the disk
    char dir[1100];
    int n;
    SrcFile *f;
    bool bundle;        // a saves file (retri-saves.txt)
    char app[32], game[48];
} Src;

static void src_close(Src *s) {
    if (s->z) zip_close(s->z);
    free(s->f);
    memset(s, 0, sizeof *s);
}
static SrcFile *src_add(Src *s, const char *rel, long long size, long long mtime) {
    SrcFile *f = realloc(s->f, (size_t)(s->n + 1) * sizeof *f);
    if (!f) return NULL;
    s->f = f;
    f = &f[s->n++];
    memset(f, 0, sizeof *f);
    snprintf(f->rel, sizeof f->rel, "%s", rel);
    f->zi = -1, f->size = size, f->mtime = mtime;
    return f;
}
static void *src_read(Src *s, const SrcFile *f, size_t *sz) {
    *sz = 0;
    if (f->size > MAX_ENTRY) return NULL;
    if (f->zi >= 0) {
        ZipEntry e;
        if (!zip_entry_at(s->z, f->zi, &e) || e.is_dir || e.is_symlink || e.size > MAX_ENTRY) return NULL;
        return zip_read(s->z, f->zi, sz);
    }
    char p[1400];
    snprintf(p, sizeof p, "%s/%s", s->dir, f->rel);
    FILE *in = fopen(p, "rb");
    if (!in) return NULL;
    unsigned char *b = malloc((size_t)f->size + 1);
    size_t k = b ? fread(b, 1, (size_t)f->size + 1, in) : 0;
    fclose(in);
    if (!b || k != (size_t)f->size) { free(b); return NULL; }  // (changed while it was read)
    *sz = k;
    return b;
}

// Every file of the save folder on the disk at dir (rel: the part below it); false: too many or too big, or a folder
// or file of it that can't be read (a backup missing part of the saves would be no backup: the import stops instead)
static bool scan_disk(Src *s, const char *rel, int depth, long long *bytes) {
    char d[1400];
    snprintf(d, sizeof d, *rel ? "%s/%s" : "%s", s->dir, rel);
    DIR *dir = opendir(d);
    if (!dir) {
        if (!*rel && errno == ENOENT) return true;  // (no save folder at all: nothing in it)
        LOG("[saves] %s can't be read (errno %d)\n", d, errno);
        return false;
    }
    struct dirent *e;
    bool ok = true;
    while (ok) {
        errno = 0;  // (a listing cut short ends as one that is done, but with errno set; MinGW's first readdir
                    //  reports a folder it can't list that way too)
        if (!(e = readdir(dir))) {
            if (errno) LOG("[saves] %s can't be listed (errno %d)\n", d, errno), ok = false;
            break;
        }
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char r[600], p[2000];
        if (*rel) snprintf(r, sizeof r, "%s/%s", rel, e->d_name);
        else snprintf(r, sizeof r, "%s", e->d_name);
        snprintf(p, sizeof p, "%s/%s", s->dir, r);
        if (!part_ok(e->d_name, strlen(e->d_name))) {
            size_t k = strlen(e->d_name);
            if (!(k > 8 && !strcmp(e->d_name + k - 8, ".pending"))) LOG("[saves] %s left out (its name)\n", p);
            continue;
        }
        struct stat st;
        if (stat(p, &st) != 0) {
            if (errno == ENOENT) continue;  // (gone since the folder was listed)
            LOG("[saves] %s can't be read (errno %d)\n", p, errno);
            ok = false;
            break;
        }
        if (S_ISDIR(st.st_mode)) {
            if (depth + 1 < MAX_DEPTH) ok = scan_disk(s, r, depth + 1, bytes);
            else LOG("[saves] %s left out (too deep)\n", p);
            continue;
        }
        if (!S_ISREG(st.st_mode) || !rel_ok(r)) continue;
        *bytes += (long long)st.st_size;
        if (s->n >= MAX_FILES || *bytes > MAX_FOLDER_BYTES || st.st_size > MAX_ENTRY) ok = false;
        else if (!src_add(s, r, (long long)st.st_size, (long long)st.st_mtime)) ok = false;
    }
    closedir(dir);
    return ok;
}
static bool src_disk(Src *s, const char *dir) {
    memset(s, 0, sizeof *s);
    snprintf(s->dir, sizeof s->dir, "%s", dir);
    long long bytes = 0;
    if (scan_disk(s, "", 0, &bytes)) return true;
    LOG("[saves] %s: unreadable, or too many files or too big for a save folder\n", dir);
    src_close(s);
    return false;
}

// The manifest's lines: "ReTri saves 1", "app <v>", "game <v>" (and "file <N> <data> <newest>", for people)
static bool read_manifest(ZipReader *z, Src *s, char *err, size_t n) {
    int i = zip_find(z, MANIFEST);
    size_t sz = 0;
    ZipEntry me;
    char *t = i >= 0 && zip_entry_at(z, i, &me) && !me.is_dir && !me.is_symlink && me.size <= MAX_MANIFEST
                  ? zip_read(z, i, &sz)
                  : NULL;
    int fmt = 0;
    if (!t || sscanf(t, "ReTri saves %d", &fmt) != 1) {
        free(t);
        say(err, n, LN("That file isn't a ReTri saves file."));
        return false;
    }
    if (fmt > FORMAT) {
        free(t);
        say(err, n, LN("That saves file is from a newer ReTri. Update ReTri first."));
        return false;
    }
    for (char *line = strtok(t, "\r\n"); line; line = strtok(NULL, "\r\n")) {
        if (!strncmp(line, "app ", 4)) snprintf(s->app, sizeof s->app, "%s", line + 4);
        else if (!strncmp(line, "game ", 5)) snprintf(s->game, sizeof s->game, "%s", line + 5);
    }
    free(t);
    return true;
}

static const char *base_name(const char *p) {
    const char *a = strrchr(p, '/');
#ifdef _WIN32
    const char *b = strrchr(p, '\\');
    if (b && (!a || b > a)) a = b;
#endif
    return a ? a + 1 : p;
}

// The picked file opened as a save folder. false: err says why.
static bool src_open(Src *s, const char *path, char *err, size_t n) {
    memset(s, 0, sizeof *s);
    char why[200];
    ZipReader *z = zip_open(path, why, sizeof why);
    if (!z) {
        // a save.meta picked on its own: its folder (an emulator's save folder on this disk)
        if (!strcmp(base_name(path), "save.meta") && file_mtime(path)) {
            char d[1100];
            snprintf(d, sizeof d, "%.*s", (int)(base_name(path) - path), path);
            size_t k = strlen(d);
            while (k > 1 && (d[k - 1] == '/' || d[k - 1] == '\\')) d[--k] = 0;
            if (!*d) snprintf(d, sizeof d, ".");
            if (src_disk(s, d)) return true;
            say(err, n, LN("That folder isn't a save folder of this game."));
            return false;
        }
        LOG("[saves] %s: %s\n", path, why);
        say(err, n, LN("That file isn't a ReTri saves file."));
        return false;
    }
    s->z = z;
    char prefix[600] = BUNDLE_PREFIX;
    if (zip_find(z, MANIFEST) >= 0) {
        if (!read_manifest(z, s, err, n)) { src_close(s); return false; }
        s->bundle = true;
    } else {
        // an emulator's save folder, zipped: the folder holding save.meta, the one nearest the top (two at the same
        // depth: which one is meant can't be told)
        int best = -1, depth = 1 << 30;
        bool two = false;
        for (int i = 0, k = zip_count(z); i < k; i++) {
            ZipEntry e;
            if (!zip_entry_at(z, i, &e) || e.is_dir || e.is_symlink || strcmp(base_name(e.name), "save.meta")) continue;
            int dd = 0;
            for (const char *c = e.name; *c; c++) dd += *c == '/';
            if (dd < depth) best = i, depth = dd, two = false;
            else if (dd == depth) two = true;
        }
        ZipEntry e;
        if (best < 0 || two || !zip_entry_at(z, best, &e) || strlen(e.name) >= sizeof prefix ||
            strstr(e.name, "..") || strchr(e.name, '\\') || e.name[0] == '/') {
            say(err, n, best < 0 ? LN("There are no saves of this game in that file.")
                                 : LN("That file holds more than one save folder."));
            src_close(s);
            return false;
        }
        snprintf(prefix, sizeof prefix, "%.*s", (int)(base_name(e.name) - e.name), e.name);
    }
    size_t pl = strlen(prefix);
    long long bytes = 0;
    for (int i = 0, k = zip_count(z); i < k; i++) {
        ZipEntry e;
        if (!zip_entry_at(z, i, &e) || e.is_dir || strncmp(e.name, prefix, pl)) continue;
        const char *rel = e.name + pl;
        if (e.is_symlink || !rel_ok(rel)) {
            size_t m = strlen(rel);
            if (!(m > 8 && !strcmp(rel + m - 8, ".pending"))) LOG("[saves] %s in the file left out (its name)\n", e.name);
            continue;
        }
        bytes += (long long)e.size;
        SrcFile *f;
        if (s->n >= MAX_FILES || bytes > MAX_FOLDER_BYTES || e.size > MAX_ENTRY ||
            !(f = src_add(s, rel, (long long)e.size, (long long)e.mtime))) {
            say(err, n, LN("That file is too big for a save folder."));
            src_close(s);
            return false;
        }
        f->zi = i;
        for (int j = 0; j < s->n - 1; j++)
            if (!SDL_strcasecmp(s->f[j].rel, rel)) {  // (one name twice: on Windows and macOS one file)
                say(err, n, LN("That file isn't a ReTri saves file."));
                src_close(s);
                return false;
            }
    }
    return true;
}

// What the save folder holds, each save checked. false: err says why it can't be imported (or exported: here)
static bool inspect(Src *s, SavesInfo *info, bool here, char *err, size_t n) {
    memset(info, 0, sizeof *info);
    snprintf(info->app, sizeof info->app, "%s", s->app);
    snprintf(info->game, sizeof info->game, "%s", s->game);
    info->loose = !s->bundle;
    bool meta = false, bad = false;
    for (int i = 0; i < s->n; i++) {
        SrcFile *f = &s->f[i];
        int file = main_bin_file(f->rel);  // (File 1 or 2: counted; any other slot's main.bin is checked all the same)
        bool is_meta = !strcmp(f->rel, "save.meta");
        if (!is_meta && !is_main_bin(f->rel)) continue;
        size_t sz = 0;
        unsigned char *b = src_read(s, f, &sz);
        long long when = 0;
        const char *why = is_meta ? saves_check_meta(b, sz) : saves_check(b, sz, &when);
        free(b);
        if (why) {
            LOG("[saves] %s: %s\n", f->rel, why);
            bad = true;
            continue;
        }
        if (is_meta) meta = true;
        else if (file >= 0) {
            info->file[file].data++;
            if (when > info->file[file].newest) info->file[file].newest = when;
        }
    }
    int data = 0;
    for (int f = 0; f < SAVES_FILES; f++) data += info->file[f].data;
    if (bad) {
        say(err, n, here ? LN("A save here is damaged, so it can't be exported.") : LN("A save in it is damaged."));
        return false;
    }
    if (!meta || !data) {
        say(err, n, here ? LN("There are no saves to export.") : LN("There are no saves of this game in that file."));
        return false;
    }
    return true;
}

static bool here_src(Src *s) { return is_dir(SAVE_DIR) && src_disk(s, SAVE_DIR); }

bool saves_here(SavesInfo *info) {
    Src s;
    memset(info, 0, sizeof *info);
    if (!here_src(&s)) return false;
    bool ok = inspect(&s, info, true, NULL, 0);
    src_close(&s);
    return ok;
}
bool saves_any(void) {
    Src s;
    if (!here_src(&s)) return false;
    bool any = false;
    for (int i = 0; i < s.n && !any; i++) any = main_bin_file(s.f[i].rel) >= 0;
    src_close(&s);
    return any;
}

bool saves_inspect(const char *path, SavesInfo *info, char *err, size_t n) {
    Src s;
    memset(info, 0, sizeof *info);
    if (!src_open(&s, path, err, n)) return false;
    bool ok = inspect(&s, info, false, err, n);
    src_close(&s);
    return ok;
}

// ---- writing a saves file
static const char *g_app_version = "";
void saves_app_version(const char *v) { g_app_version = v ? v : ""; }
static const char *game_version_shown(void);

// The save folder on the disk (s) into a new saves file at out; info: what it holds (NULL: not checked: a backup)
static bool write_bundle(const char *out, Src *s, const SavesInfo *info) {
    char why[200];
    ZipWriter *w = zip_create(out, why, sizeof why);
    if (!w) { LOG("[saves] %s: %s\n", out, why); return false; }
    char man[1024];
    int used = snprintf(man, sizeof man, "ReTri saves %d\napp %s\ngame %s\n", FORMAT, g_app_version, game_version_shown());
    for (int f = 0; info && f < SAVES_FILES && used > 0 && (size_t)used < sizeof man; f++)
        used += snprintf(man + used, sizeof man - (size_t)used, "file %d %d %lld\n", f + 1, info->file[f].data,
                         info->file[f].newest);
    bool ok = used > 0 && (size_t)used < sizeof man;
    for (int i = 0; ok && i < s->n; i++) {
        char p[1400], name[600];
        snprintf(p, sizeof p, "%s/%s", s->dir, s->f[i].rel);
        snprintf(name, sizeof name, BUNDLE_PREFIX "%s", s->f[i].rel);
        ok = zip_add_file(w, name, p, true);
    }
    ok = ok && zip_add_mem(w, MANIFEST, man, (size_t)used);
    if (!zip_finish(w) || !ok) { remove(out); LOG("[saves] %s couldn't be written\n", out); return false; }
    return true;
}

bool saves_export(const char *zip, char *err, size_t n) {
    Src s;
    if (!here_src(&s)) { say(err, n, LN("There are no saves to export.")); return false; }
    SavesInfo info;
    if (!inspect(&s, &info, true, err, n)) { src_close(&s); return false; }
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s.part", zip);
    bool ok = write_bundle(tmp, &s, &info);
    src_close(&s);
    if (!ok || !sync_file(tmp) || !replace_file(tmp, zip)) {
        remove(tmp);
        say(err, n, LN("Couldn't write the saves file."));
        return false;
    }
    sync_dir_of(zip);
    LOG("[saves] exported to %s\n", zip);
    return true;
}

// ---- import
// Backups by age, oldest first: saves-<date>-<time>.zip (UTC, so a clock change for summer time or a new time zone
// never makes a newer backup look older), then -2.zip, -3.zip, ... made in the same second
static int backup_number(const char *name) {
    const char *dash = strlen(name) > 21 ? name + 21 : "";  // (after "saves-YYYYMMDD-HHMMSS")
    return *dash == '-' ? atoi(dash + 1) : 1;
}
static int backup_order(const void *a, const void *b) {
    int c = strncmp(a, b, 21);
    return c ? c : backup_number(a) - backup_number(b);
}
// Only the names backup() makes: saves-YYYYMMDD-HHMMSS.zip or saves-YYYYMMDD-HHMMSS-N.zip (never a file of the player's)
static bool backup_name(const char *n) {
    if (strncmp(n, "saves-", 6)) return false;
    for (int i = 6; i < 21; i++)
        if (i == 14 ? n[i] != '-' : (n[i] < '0' || n[i] > '9')) return false;
    const char *t = n + 21;
    if (*t == '-') {
        if (t[1] < '0' || t[1] > '9') return false;
        for (t++; *t >= '0' && *t <= '9'; t++) {}
    }
    return !strcmp(t, ".zip");
}
// Backups by age as far as the names tell: one named after the backup just made was made before the clock went back,
// so it counts as older than every one named before it (RA's follow-up to #895)
static const char *g_prune_keep;
static int prune_order(const void *a, const void *b) {
    bool ahead_a = backup_order(a, g_prune_keep) > 0, ahead_b = backup_order(b, g_prune_keep) > 0;
    return ahead_a != ahead_b ? (ahead_a ? -1 : 1) : backup_order(a, b);
}
// The oldest backups past KEEP_BACKUPS removed; never keep (the one just made), and with the clock behind the backups
// the earlier imports made while it was behind stay too (by age as prune_order has it, not by name alone)
static void prune_backups(const char *keep) {
    DIR *d = opendir(BACKUPS);
    if (!d) return;
    const char *keep_name = strrchr(keep, '/') ? strrchr(keep, '/') + 1 : keep;
    char names[256][64];
    int k = 0;
    struct dirent *e;
    while ((e = readdir(d)) && k < 256)
        if (backup_name(e->d_name) && strlen(e->d_name) < 64 && strcmp(e->d_name, keep_name))
            snprintf(names[k++], 64, "%s", e->d_name);
    closedir(d);
    if (k < KEEP_BACKUPS) return;  // (k: the others; with the new one, KEEP_BACKUPS stay)
    g_prune_keep = keep_name;
    qsort(names, (size_t)k, 64, prune_order);
    for (int i = 0; i < k - (KEEP_BACKUPS - 1); i++) {
        char p[100];
        snprintf(p, sizeof p, BACKUPS "/%s", names[i]);
        remove(p);
    }
}
// The save folder here, as it is (damaged saves too: it is what the player had), zipped into backups/saves-<date>.zip.
// Nothing there: no backup, true. made: the backup's path ("" none).
static bool backup(char *made, size_t made_n) {
    made[0] = 0;
    Src s;
    if (!is_dir(SAVE_DIR)) return true;
    if (!src_disk(&s, SAVE_DIR)) return false;
    if (!s.n) { src_close(&s); return true; }
    mkdir(BACKUPS, 0755);
    time_t now = time(NULL);
    struct tm tm;  // (UTC: prune_order compares the names)
#ifdef _WIN32
    gmtime_s(&tm, &now);
#else
    gmtime_r(&now, &tm);
#endif
    char p[100];
    for (int k = 1; k < 100; k++) {  // (two in the same second: the second one numbered)
        int m = snprintf(p, sizeof p, BACKUPS "/saves-%04d%02d%02d-%02d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1,
                         tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
        snprintf(p + m, sizeof p - (size_t)m, k > 1 ? "-%d.zip" : ".zip", k);
        if (!file_mtime(p)) break;
    }
    SavesInfo info;
    bool checked = inspect(&s, &info, true, NULL, 0);  // (the manifest's File lines, when they check out)
    bool ok = write_bundle(p, &s, checked ? &info : NULL);
    src_close(&s);
    if (!ok || !sync_file(p)) { remove(p); LOG("[saves] backup %s failed\n", p); return false; }
    sync_dir(BACKUPS);
    snprintf(made, made_n, "%s", p);
    prune_backups(p);
    return true;
}

static bool remove_tree(const char *dir) { return !is_dir(dir) || plat_remove_tree(dir); }

// A save folder as a cut-off import left it, made whole before anything reads or replaces it. The import writes the
// new folder as <dir>.import, renames <dir> to <dir>.replaced, then <dir>.import to <dir>:
// - <dir> there: whatever is left of the other two is removed (cut off before the swap, or after it)
// - <dir> missing and <dir>.replaced there: cut off between the two renames; the old saves are put back
void saves_finish_dir(const char *d) {
    char stage[1100], aside[1100];
    snprintf(stage, sizeof stage, "%s" STAGE_SUFFIX, d);
    snprintf(aside, sizeof aside, "%s" ASIDE_SUFFIX, d);
    bool there = is_dir(d);
    if (!there && is_dir(aside)) {
        if (rename_dir(aside, d)) LOG("[saves] %s: an import was cut off; the saves before it are back\n", d);
        else LOG("[saves] %s: an import was cut off, and %s couldn't be put back (errno %d)\n", d, aside, errno);
        sync_dir_of(d);
    } else if (there && is_dir(aside) && remove_tree(aside)) LOG("[saves] %s: removed the saves an import replaced\n", d);
    if (is_dir(stage) && remove_tree(stage)) LOG("[saves] %s: removed a cut-off import\n", d);
}
void saves_recover(void) { saves_finish_dir(SAVE_DIR); }

#ifdef SAVES_TEST
int saves_test_cut;  // (tools/test_saves.c: saves_import stops dead after this many steps, as if cut off)
#define CUT() do { if (saves_test_cut > 0 && --saves_test_cut == 0) { src_close(&s); return false; } } while (0)
#else
#define CUT() do {} while (0)
#endif

bool saves_import(const char *path, char *err, size_t n) {
    saves_finish_dir(SAVE_DIR);  // (a cut-off import made whole first, so the backup holds the saves whole)
    Src s;
    SavesInfo info;
    if (!src_open(&s, path, err, n)) return false;
    if (!inspect(&s, &info, false, err, n)) { src_close(&s); return false; }
    // a cut-off import's folder that can't be removed would mix into the new saves: stop before the backup, so tries
    // that can only fail never push older backups out
    const char *stage = SAVE_DIR STAGE_SUFFIX, *aside = SAVE_DIR ASIDE_SUFFIX;
    if (!remove_tree(stage) || is_dir(stage)) {
        LOG("[saves] %s can't be removed\n", stage);
        src_close(&s);
        say(err, n, LN("Couldn't write a save. Nothing was changed."));
        return false;
    }
    char made[200] = "";
    if (!backup(made, sizeof made)) {
        src_close(&s);
        say(err, n, LN("Couldn't back up your saves first. Nothing was changed."));
        return false;
    }
    if (*made) LOG("[saves] backed up the saves being replaced: %s\n", made);
    // the new save folder next to the old one: every file read again (the file may have changed since it was
    // inspected: a save that doesn't check out now stops the import), written in full and flushed
    mkdirs(SAVE_PARENT);
    mkdirs(stage);
    bool ok = is_dir(stage);
    if (!ok) LOG("[saves] %s can't be made\n", stage), say(err, n, LN("Couldn't write a save. Nothing was changed."));
    for (int i = 0; ok && i < s.n; i++) {
        const SrcFile *f = &s.f[i];
        size_t sz = 0;
        unsigned char *b = src_read(&s, f, &sz);
        if (!b || (!strcmp(f->rel, "save.meta") && saves_check_meta(b, sz)) ||
            (is_main_bin(f->rel) && saves_check(b, sz, NULL))) {
            free(b);
            say(err, n, LN("That file changed. Pick it again."));
            ok = false;
            break;
        }
        char p[1400];
        snprintf(p, sizeof p, "%s/%s", stage, f->rel);
        char *sl = strrchr(p, '/');
        *sl = 0, mkdirs(p), *sl = '/';
        ok = write_file(p, b, sz);
        free(b);
        if (ok) set_mtime(p, f->mtime), sync_dir_of(p);
        else say(err, n, LN("Couldn't write a save. Nothing was changed."));
        CUT();
    }
    if (ok) {  // every folder of it on the disk (the files' own were synced as they were written)
        for (int i = 0; i < s.n; i++) {
            char p[1400];
            snprintf(p, sizeof p, "%s/%s", stage, s.f[i].rel);
            for (char *sl; (sl = strrchr(p, '/')) && sl > p + strlen(stage);) *sl = 0, sync_dir(p);
        }
        sync_dir(stage);
    }
    // the swap: the old folder aside, the new one in its place, the old one removed (saves_finish_dir does the same
    // for one cut off partway)
    bool had = ok && is_dir(SAVE_DIR);
    if (had && !(ok = rename_dir(SAVE_DIR, aside))) say(err, n, LN("Couldn't write a save. Nothing was changed."));
    if (ok) sync_dir(SAVE_PARENT);
    if (ok) CUT();
    if (ok && !(ok = rename_dir(stage, SAVE_DIR))) {
        // the old folder back; failing that, saves_finish_dir tries again, and every later mount does too
        if (had && !rename_dir(aside, SAVE_DIR)) saves_finish_dir(SAVE_DIR);
        say(err, n, LN("Couldn't write a save. Nothing was changed."));
    }
    sync_dir(SAVE_PARENT);
    if (ok) CUT();
    remove_tree(ok ? aside : stage);
    src_close(&s);
    if (ok) LOG("[saves] imported %s (File 1: %d data, File 2: %d data)\n", path, info.file[0].data, info.file[1].data);
    return ok;
}

// ---- the game version, for the manifest
#include "game_addresses.h"
static const char *game_version_shown(void) {
    static char v[48];
    if (!v[0]) {
        const GameVersion *g = game_version_of("extracted");
        snprintf(v, sizeof v, "%s", g ? g->label : "");
    }
    return v;
}
