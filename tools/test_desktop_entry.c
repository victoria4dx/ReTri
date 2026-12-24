// The Linux AppImage's app menu entry (runtime/desktop_entry.c) against a scratch home: add, the AppImage
// moved (refresh), another tool's entry, an eowrecomp.desktop that isn't ours, portable mode, remove (and the icon's
// empty folders), $XDG_DATA_HOME, APPIMAGE_EXTRACT_AND_RUN.
//   clang -O1 -I runtime tools/test_desktop_entry.c runtime/desktop_entry.c -o build/test-desktop-entry
//   build/test-desktop-entry <empty scratch folder>
// (LARECOMP_DESKTOP_TEST=1: $APPIMAGE / $APPDIR taken as set here, without a real mount.) Exit 0: all passed.
#include "desktop_entry.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int g_fail;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); g_fail++; } } while (0)

static char *slurp(const char *p) {
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    static char b[1 << 16];
    size_t n = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[n] = 0;
    return b;
}
static void put(const char *p, const char *s) {
    FILE *f = fopen(p, "wb");
    if (!f) { perror(p); exit(2); }
    fputs(s, f);
    fclose(f);
}
static bool exists(const char *p) { return access(p, F_OK) == 0; }
static void mk(const char *p) { mkdir(p, 0755); }

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: %s <empty folder>\n", argv[0]); return 2; }
    char root[4096], home[4200], appdir[4200], ai[4200], ai2[4200], p[4400], entry[4400], icon[4400], apps[4400];
    if (!realpath(argv[1], root)) { perror(argv[1]); return 2; }
    snprintf(home, sizeof home, "%s/home", root);
    snprintf(appdir, sizeof appdir, "%s/mount", root);
    mk(home), mk(appdir);
    snprintf(p, sizeof p, "%s/usr", appdir), mk(p);
    snprintf(p, sizeof p, "%s/usr/bin", appdir), mk(p);
    snprintf(p, sizeof p, "%s/usr/bin/icon.svg", appdir), put(p, "<svg>one</svg>\n");
    snprintf(p, sizeof p, "%s/eowrecomp.desktop", appdir);
    // (tools/linux/eowrecomp.desktop's lines)
    put(p, "[Desktop Entry]\nType=Application\nName=ReTri\nComment=The Legend of Zelda: Echoes of Wisdom, recompiled "
           "(bring your own game files)\nExec=eowrecomp\nIcon=eowrecomp\nCategories=Game;\nTerminal=false\n");
    // a path with a space, a quote, a dollar and a percent: Exec's quoting
    snprintf(p, sizeof p, "%s/My Games", root), mk(p);
    snprintf(ai, sizeof ai, "%s/My Games/Re\"T$r%%i.AppImage", root);
    put(ai, "");
    setenv("LARECOMP_DESKTOP_TEST", "1", 1);
    setenv("HOME", home, 1);
    unsetenv("XDG_DATA_HOME");
    unsetenv("APPIMAGE_EXTRACT_AND_RUN");
    setenv("APPDIR", appdir, 1);
    snprintf(entry, sizeof entry, "%s/.local/share/applications/eowrecomp.desktop", home);
    snprintf(icon, sizeof icon, "%s/.local/share/icons/hicolor/scalable/apps/eowrecomp.svg", home);
    snprintf(apps, sizeof apps, "%s/.local/share/applications", home);

    // not an AppImage: nothing
    unsetenv("APPIMAGE");
    CHECK(desktop_entry_state() == DESKTOP_NONE);
    CHECK(!desktop_entry_add());
    setenv("APPIMAGE", "relative.AppImage", 1);
    CHECK(desktop_entry_state() == DESKTOP_NONE);

    // add
    setenv("APPIMAGE", ai, 1);
    CHECK(desktop_entry_state() == DESKTOP_ABSENT);
    CHECK(desktop_entry_add());
    CHECK(desktop_entry_state() == DESKTOP_OURS);
    char *t = slurp(entry);
    CHECK(t);
    if (t) {
        printf("--- entry\n%s---\n", t);
        char want[4500];
        snprintf(want, sizeof want, "\nExec=\"%s/My Games/Re\\\\\"T\\\\$r%%%%i.AppImage\"\n", root);
        CHECK(strstr(t, want));
        snprintf(want, sizeof want, "\nTryExec=%s/My Games/Re\"T$r%%i.AppImage\n", root);
        CHECK(strstr(t, want));
        CHECK(!strstr(t, "Exec=eowrecomp"));
        CHECK(strstr(t, "\nName=ReTri\n") && strstr(t, "\nIcon=eowrecomp\n") && strstr(t, "\nTerminal=false\n"));
        CHECK(strstr(t, "\nComment=The Legend of Zelda: Echoes of Wisdom, recompiled (bring your own game files)\n"));
        CHECK(strstr(t, "\nStartupWMClass=eowrecomp\n") && strstr(t, "\nX-ReTri-AppImage=1\n"));
    }
    t = slurp(icon);
    CHECK(t && !strcmp(t, "<svg>one</svg>\n"));
    struct stat st;
    CHECK(stat(entry, &st) == 0 && (st.st_mode & 0777) == 0644);

    // moved and renamed, new icon: refreshed on the next start
    snprintf(ai2, sizeof ai2, "%s/ReTri-0.3.0.AppImage", root);
    put(ai2, "");
    setenv("APPIMAGE", ai2, 1);
    snprintf(p, sizeof p, "%s/usr/bin/icon.svg", appdir), put(p, "<svg>two</svg>\n");
    CHECK(desktop_entry_state() == DESKTOP_OURS);
    desktop_entry_refresh();
    t = slurp(entry);
    CHECK(t && strstr(t, "ReTri-0.3.0.AppImage\"\n") && !strstr(t, "My Games"));
    t = slurp(icon);
    CHECK(t && !strcmp(t, "<svg>two</svg>\n"));

    // remove: both files gone, and the icon folders it made (empty); applications/ stays
    CHECK(desktop_entry_remove());
    CHECK(!exists(entry) && !exists(icon));
    snprintf(p, sizeof p, "%s/.local/share/icons", home);
    CHECK(!exists(p) && exists(apps));
    // another icon in hicolor: that folder stays
    CHECK(desktop_entry_add());
    snprintf(p, sizeof p, "%s/.local/share/icons/hicolor/48x48", home), mk(p);
    CHECK(desktop_entry_remove());
    snprintf(p, sizeof p, "%s/.local/share/icons/hicolor/scalable", home);
    CHECK(!exists(icon) && !exists(p));
    snprintf(p, sizeof p, "%s/.local/share/icons/hicolor/48x48", home);
    CHECK(exists(p));
    rmdir(p);

    // started with APPIMAGE_EXTRACT_AND_RUN=1 (no FUSE): the entry sets it; a start without it drops it again
    setenv("APPIMAGE_EXTRACT_AND_RUN", "1", 1);
    CHECK(desktop_entry_add());
    t = slurp(entry);
    CHECK(t && strstr(t, "\nExec=env APPIMAGE_EXTRACT_AND_RUN=1 \"") && strstr(t, "ReTri-0.3.0.AppImage\"\n"));
    unsetenv("APPIMAGE_EXTRACT_AND_RUN");
    desktop_entry_refresh();
    t = slurp(entry);
    CHECK(t && strstr(t, "\nExec=\"") && !strstr(t, "EXTRACT_AND_RUN"));
    CHECK(desktop_entry_remove());
    CHECK(desktop_entry_state() == DESKTOP_ABSENT);

    // another tool's entry runs this AppImage: in the menu already
    snprintf(p, sizeof p, "%s/appimagekit_0123-ReTri.desktop", apps);
    char other[4500];
    snprintf(other, sizeof other, "[Desktop Entry]\nName=ReTri\nExec=%s %%U\n", ai2);
    put(p, other);
    CHECK(desktop_entry_state() == DESKTOP_OTHER);
    CHECK(!desktop_entry_add() && !exists(entry));
    unlink(p);

    // a eowrecomp.desktop without our mark: never changed or removed
    put(entry, "[Desktop Entry]\nName=Mine\nExec=/opt/eowrecomp\n");
    CHECK(desktop_entry_state() == DESKTOP_OTHER);
    CHECK(!desktop_entry_add());
    desktop_entry_refresh();
    CHECK(!desktop_entry_remove());
    t = slurp(entry);
    CHECK(t && strstr(t, "Name=Mine"));
    unlink(entry);

    // portable mode: <file>.AppImage.home next to it
    snprintf(p, sizeof p, "%s.home", ai2), mk(p);
    CHECK(desktop_entry_state() == DESKTOP_NONE);
    rmdir(p);

    // $XDG_DATA_HOME: there, not ~/.local/share; a relative one is ignored
    char xdg[4300];
    snprintf(xdg, sizeof xdg, "%s/xdg", root);
    setenv("XDG_DATA_HOME", xdg, 1);
    CHECK(desktop_entry_add());
    snprintf(p, sizeof p, "%s/applications/eowrecomp.desktop", xdg);
    CHECK(exists(p) && !exists(entry));
    snprintf(p, sizeof p, "%s/icons/hicolor/scalable/apps/eowrecomp.svg", xdg);
    CHECK(exists(p));
    CHECK(desktop_entry_remove());
    snprintf(p, sizeof p, "%s/icons", xdg);
    CHECK(!exists(p));
    setenv("XDG_DATA_HOME", "rel/xdg", 1);
    CHECK(desktop_entry_add() && exists(entry));
    CHECK(desktop_entry_remove());

    // an AppImage from before this change (no icon.svg inside): nothing offered
    unsetenv("XDG_DATA_HOME");
    snprintf(p, sizeof p, "%s/usr/bin/icon.svg", appdir), unlink(p);
    CHECK(desktop_entry_state() == DESKTOP_NONE);

    // without the test switch, outside a real mount: nothing (a build started from an AppImage's process tree)
    unsetenv("LARECOMP_DESKTOP_TEST");
    snprintf(p, sizeof p, "%s/usr/bin/icon.svg", appdir), put(p, "<svg/>");
    CHECK(desktop_entry_state() == DESKTOP_NONE);

    printf(g_fail ? "%d FAILED\n" : "all passed\n", g_fail);
    return g_fail != 0;
}
