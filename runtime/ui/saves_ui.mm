// The start screen's saves rows and windows (runtime/ui/saves_ui.h). Ported from ReAwakening's; Echoes of Wisdom's
// save folder is one piece (runtime/saves.h), so both windows show what it holds and ask once.
#include "saves_ui.h"

#include <SDL3/SDL.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <string>
#include <vector>

#include "imgui.h"
#include "i18n.h"
#include "option_rows.h"
#include "plastic.h"
#include "../i18n_mark.h"
#include "../platform.h"
#include "../platform/ios_sdl.h"  // (iOS: SDL's file dialogs as the Files app's)
#include "../paths.h"
#include "../saves.h"
#ifdef __ANDROID__
#include "../platform/android_storage.h"
#endif

static SavesUiHost g_h;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;  // (pickers and threads call back on any thread)

enum { S_NONE, S_WORKING, S_IMPORT_ASK, S_EXPORT_ASK, S_MESSAGE };
static int g_state;                      // (main thread)
static bool g_open;                      // the popup is open (main thread)
static SavesInfo g_info;                 // the picked file's saves (S_IMPORT_ASK), or the ones here (S_EXPORT_ASK)
static SavesInfo g_here;                 // the saves here, shown beside the file's (S_IMPORT_ASK)
static bool g_have_here;
static std::string g_import_path;        // the file being imported
static std::string g_msg;                // S_MESSAGE's text (English, for L_line)
static bool g_msg_bad;

// filled by callbacks / threads (g_mu), taken by saves_popups
static std::string g_picked_import, g_picked_export, g_done_msg;
static bool g_has_import, g_has_export, g_has_done, g_done_bad;
static bool g_bg;                        // a thread is working (g_mu): rows wait

static void finish(const char *msg, bool bad) {  // (any thread) the work's end: a message, or none
    pthread_mutex_lock(&g_mu);
    g_bg = false;
    if (msg) g_done_msg = msg, g_done_bad = bad, g_has_done = true;
    else g_has_done = true, g_done_msg.clear();
    pthread_mutex_unlock(&g_mu);
}
static bool run(void *(*fn)(void *)) {
    pthread_mutex_lock(&g_mu);
    g_bg = true;
    pthread_mutex_unlock(&g_mu);
    pthread_t th;
    if (pthread_create(&th, NULL, fn, NULL) != 0) { finish(LN("Couldn't start."), true); return false; }
    pthread_detach(th);
    return true;
}

static void got_import(const char *path) {  // (any thread) NULL / empty: nothing picked
    pthread_mutex_lock(&g_mu);
    g_picked_import = path ? path : "";
    g_has_import = !g_picked_import.empty();
    pthread_mutex_unlock(&g_mu);
}

void saves_ui_init(const SavesUiHost &host) {
    static bool done;
    g_h = host;
    saves_app_version(host.app_version);
    if (done) return;
    done = true;
    saves_recover();
    // (test) LARECOMP_SAVES_EXPORT=<zip>: Export saves to that file at once, the result in the log
    const char *x = getenv("LARECOMP_SAVES_EXPORT");
    if (x && *x) {
        char err[200] = "";
        bool ok = saves_export(x, err, sizeof err);
        fprintf(stderr, "[saves] test export to %s: %s\n", x, ok ? "done" : err);
    }
    // (test) LARECOMP_SAVES_IMPORT=<file>: as if picked for Import saves; LARECOMP_SAVES_IMPORT_YES=1 presses Import
    const char *t = getenv("LARECOMP_SAVES_IMPORT");
    if (t && *t) got_import(t);
}

// ---- export
static std::string export_name(void) {
    time_t now = time(NULL);
    struct tm tm;
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char b[100];
    snprintf(b, sizeof b, "ReTri saves %04d-%02d-%02d.zip", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday);
    return b;
}
#if defined(__ANDROID__) || PLAT_IOS
// Mobile: written in the cache first, then the system's own picker puts a copy where the player chooses
static std::string g_export_tmp;
static void exported(int r) {  // (any thread)
    remove(g_export_tmp.c_str());
    finish(r > 0 ? LN("Saves exported.") : r < 0 ? LN("Couldn't save the file there.") : NULL, r < 0);
}
static void *export_thread(void *) {
    char err[200];
    mkdir("cache", 0755);
    g_export_tmp = std::string(rt_data_root()) + "/cache/" + export_name();
    if (!saves_export(g_export_tmp.c_str(), err, sizeof err)) { finish(err, true); return NULL; }
#ifdef __ANDROID__
    if (!android_export_saves(g_export_tmp.c_str(), export_name().c_str(), exported)) exported(-1);
#else
    std::string *p = new std::string(g_export_tmp);  // (the picker shows on the main thread)
    SDL_RunOnMainThread([](void *u) {
        std::string *s = (std::string *)u;
        ios_export_file(*g_h.win, s->c_str(), exported);
        delete s;
    }, p, false);
#endif
    return NULL;
}
static void start_export(void) { run(export_thread); }
#else
static void SDLCALL picked_export(void *, const char *const *files, int) {
    pthread_mutex_lock(&g_mu);
    if (files && files[0]) g_picked_export = files[0], g_has_export = true;
    pthread_mutex_unlock(&g_mu);
}
static void *export_thread(void *) {
    pthread_mutex_lock(&g_mu);
    std::string to = g_picked_export;
    pthread_mutex_unlock(&g_mu);
    size_t k = to.size();
    struct stat st;  // (".zip" added only where it replaces nothing: the dialog asked about the name without it)
    if ((k < 4 || SDL_strcasecmp(to.c_str() + k - 4, ".zip")) && stat((to + ".zip").c_str(), &st) != 0) to += ".zip";
    char err[200];
    bool ok = saves_export(to.c_str(), err, sizeof err);
    finish(ok ? LN("Saves exported.") : err, !ok);
    return NULL;
}
static void start_export(void) {
    static SDL_DialogFileFilter f[] = {{"Zip", "zip"}};
    std::string def = export_name();
    SDL_ShowSaveFileDialog(picked_export, NULL, *g_h.win, f, 1, def.c_str());
}
#endif

// ---- import
#ifdef __ANDROID__
static void picked_import_android(const char *const *files) {
    if (!files) finish(LN("The file picker couldn't open."), true);
    got_import(files ? files[0] : NULL);
}
#else
static void SDLCALL picked_import(void *, const char *const *files, int) { got_import(files ? files[0] : NULL); }
#endif
static void start_import(void) {
#ifdef __ANDROID__
    if (!android_pick_saves(picked_import_android)) finish(LN("The file picker couldn't open."), true);
#else
    // (a saves file, a .zip of a save folder from elsewhere, or that folder's save.meta)
    static SDL_DialogFileFilter f[] = {{"Saves", "zip;meta"}, {"All files", "*"}};
    SDL_ShowOpenFileDialog(picked_import, NULL, *g_h.win, f, 2, NULL, false);
#endif
}
// Android: the picked file is a copy in the app's cache (ReTriActivity's PICK_SAVES: .../picked-saves/<n>/<name>),
// removed once it's used
static void drop_picked(void) {
#ifdef __ANDROID__
    size_t k = g_import_path.rfind("/picked-saves/");
    if (k != std::string::npos) plat_remove_tree(g_import_path.substr(0, k + 13).c_str());
#endif
    g_import_path.clear();
}
static void *import_thread(void *) {
    char err[200];
    bool ok = saves_import(g_import_path.c_str(), err, sizeof err);
    drop_picked();
    finish(ok ? LN("Saves imported.") : err, !ok);
    return NULL;
}
static void open_picked(const std::string &picked) {
    char err[200];
    g_import_path = picked;
    if (!saves_inspect(picked.c_str(), &g_info, err, sizeof err)) {
        g_msg = err, g_msg_bad = true, g_state = S_MESSAGE, drop_picked();
        return;
    }
    g_have_here = saves_here(&g_here);
    g_state = S_IMPORT_ASK;
}
static void start_export_ask(void) {
    if (!saves_here(&g_info)) {
        // (why: damaged, or nothing there)
        char err[200];
        bool any = saves_any();
        snprintf(err, sizeof err, "%s", any ? LN("A save here is damaged, so it can't be exported.") : LN("There are no saves to export."));
        g_msg = err, g_msg_bad = true, g_state = S_MESSAGE;
        return;
    }
    g_state = S_EXPORT_ASK;
}

void saves_rows(bool busy) {
    pthread_mutex_lock(&g_mu);
    bool bg = g_bg;
    pthread_mutex_unlock(&g_mu);
    bool off = busy || bg || g_state != S_NONE;
    opt_section("Saves");
    static bool any;  // (looked up once a second, not every frame: it reads the save folder)
    static Uint64 any_at;
    // (not while a thread works: an import renames the save folder, which a scan of it would hold open on Windows)
    if (!bg && (!any_at || SDL_GetTicks() - any_at > 1000)) any = saves_any(), any_at = SDL_GetTicks();
    if (off || !any) opt_disable_next();
    if (opt_action("Export saves", "Export...", "File 1 and File 2, with all their saved data, in one file."))
        start_export_ask();
    if (off) opt_disable_next();
    if (opt_action("Import saves", "Import...", "A file from Export saves, or a save folder from elsewhere (zipped). "
                   "The saves it replaces are backed up first."))
        start_import();
#ifndef __ANDROID__  // (Android: other apps can't open the app's own folder)
#if PLAT_IOS
    const char *show = LN("Open in Files");
#elif defined(_WIN32)
    const char *show = LN("Show in Explorer");
#elif defined(__linux__)
    const char *show = LN("Open folder");
#else
    const char *show = LN("Show in Finder");
#endif
    if (opt_action("Saves folder", L(show), "Opens the folder with your saves.") && g_h.reveal) g_h.reveal(rt_data_root());
#endif
}

// "File 1", "3 saved data, last saved 2026-12-22 14:05" (or "Empty")
static std::string file_line(const SavesFile &f) {
    if (!f.data) return L("Empty");
    char when[64] = "";
    if (f.newest > 0) {
        time_t t = (time_t)f.newest;
        struct tm tm;
#ifdef _WIN32
        localtime_s(&tm, &t);
#else
        localtime_r(&t, &tm);
#endif
        snprintf(when, sizeof when, "%04d-%02d-%02d %02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour,
                 tm.tm_min);
    }
    char b[200];
    snprintf(b, sizeof b, f.data == 1 ? L("1 saved data") : L("%d saved data"), f.data);
    std::string s = b;
    if (*when) {
        snprintf(b, sizeof b, L("last saved %s"), when);
        s += std::string(", ") + b;
    }
    return s;
}

// A recessed panel (the settings panes' well) around what is drawn next; inside: its content's size
static float well_pad(float sc) { return 18 * sc; }
static ImVec2 well_begin(ImVec2 inside, float sc) {
    float m = well_pad(sc);
    ImVec2 p = ImGui::GetCursorScreenPos();
    plastic_well(ImGui::GetWindowDrawList(), p, ImVec2(p.x + inside.x + 2 * m, p.y + inside.y + 2 * m), sc);
    ImGui::SetCursorScreenPos(ImVec2(p.x + m, p.y + m));
    return p;
}
static float well_end(ImVec2 p, ImVec2 inside, float sc) {  // the well's width
    float m = well_pad(sc);
    ImGui::SetCursorScreenPos(p);
    ImGui::Dummy(ImVec2(inside.x + 2 * m, inside.y + 2 * m));
    return inside.x + 2 * m;
}
// What a save folder holds, in a well: one row a File (and the saves here beside the file's, when here is given).
// Its width.
static float files_table(const SavesInfo &info, const SavesInfo *here, float sc) {
    const ImGuiStyle &st = ImGui::GetStyle();
    const ImVec4 dim = ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled);
    static const char *const names[SAVES_FILES] = {LN("File 1"), LN("File 2")};
    int ncol = here ? 3 : 2;
    float col[3] = {0, 0, 0};
    const char *head[3] = {"", here ? L("In the file") : "", here ? L("Here now") : ""};
    for (int f = 0; f < SAVES_FILES; f++) {
        col[0] = SDL_max(col[0], ImGui::CalcTextSize(L(names[f])).x);
        col[1] = SDL_max(col[1], ImGui::CalcTextSize(file_line(info.file[f]).c_str()).x);
        if (here) col[2] = SDL_max(col[2], ImGui::CalcTextSize(file_line(here->file[f]).c_str()).x);
    }
    for (int c = 1; c < ncol; c++) col[c] = SDL_max(col[c], ImGui::CalcTextSize(head[c]).x);
    float gap = 24 * sc, row_h = ImGui::GetTextLineHeightWithSpacing() + st.CellPadding.y * 2;
    int rows = SAVES_FILES + (here ? 1 : 0);
    ImVec2 in(col[0] + col[1] + col[2] + gap * (ncol - 1) + st.CellPadding.x * 2 * ncol, rows * row_h);
    ImVec2 at = well_begin(in, sc);
    ImGui::PushTextWrapPos(-1.0f);  // (one line a row: the columns are sized to their text)
    if (ImGui::BeginTable("##files", ncol, ImGuiTableFlags_SizingFixedFit, in)) {
        for (int c = 0; c < ncol; c++)
            ImGui::TableSetupColumn("##c", ImGuiTableColumnFlags_WidthFixed, col[c] + (c + 1 < ncol ? gap : 0));
        if (here) {
            ImGui::TableNextRow();
            for (int c = 0; c < ncol; c++) ImGui::TableNextColumn(), ImGui::TextColored(dim, "%s", head[c]);
        }
        for (int f = 0; f < SAVES_FILES; f++) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(L(names[f]));
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(file_line(info.file[f]).c_str());
            if (here) ImGui::TableNextColumn(), ImGui::TextColored(dim, "%s", file_line(here->file[f]).c_str());
        }
        ImGui::EndTable();
    }
    ImGui::PopTextWrapPos();
    return well_end(at, in, sc);
}
// Two buttons sharing width w: the first (ok). 1 first, 2 second (or Esc / B), 0 none
static int two_buttons(const char *ok, const char *cancel, float w, bool esc) {
    float bw = SDL_max((w - ImGui::GetStyle().ItemSpacing.x) * 0.5f, ImGui::CalcTextSize(L(ok)).x + 40);
    int r = 0;
    if (ImGui::Button(L(ok), ImVec2(bw, 0))) r = 1;
    ImGui::SameLine();
    ImGui::SetItemDefaultFocus();
    if (ImGui::Button(L(cancel), ImVec2(bw, 0)) || esc) r = 2;
    return r;
}

void saves_popups(float s) {
    // what the callbacks and threads left
    pthread_mutex_lock(&g_mu);
    if (g_has_done) {
        g_has_done = false;
        if (!g_done_msg.empty()) g_msg = g_done_msg, g_msg_bad = g_done_bad, g_state = S_MESSAGE;
        else if (g_state == S_WORKING) g_state = S_NONE;
    }
    if (g_has_export && g_state == S_NONE) { g_has_export = false; pthread_mutex_unlock(&g_mu); run(export_thread); pthread_mutex_lock(&g_mu); g_state = S_WORKING; }
    if (g_has_import && g_state == S_NONE) {
        g_has_import = false;
        std::string picked = g_picked_import;
        pthread_mutex_unlock(&g_mu);
        open_picked(picked);
        pthread_mutex_lock(&g_mu);
    }
    pthread_mutex_unlock(&g_mu);
    if (g_state == S_NONE || g_state == S_WORKING) {
        if (g_open && g_state == S_NONE) g_open = false;
        if (g_state == S_NONE) return;
    }

    float sc = s * 720.0f / 1080.0f;
    if (!g_open) ImGui::OpenPopup("##saves"), g_open = true;
    ImVec2 ds = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(ds.x * 0.5f, ds.y * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("##saves", NULL, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        g_open = false;
        return;
    }
    const ImVec4 red = plastic_col(plastic_theme().warn), gold(0.93f, 0.76f, 0.33f, 1);
    ImVec2 bw(240 * sc, 0);
    ImGui::PushFont(*g_h.font_small);
    ImGui::PushTextWrapPos(900 * sc);
    bool esc = ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight, false) || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    int next = g_state;
    auto title = [&](const char *t) {
        ImGui::PushFont(*g_h.font_menu);
        ImGui::TextColored(gold, "%s", t);
        ImGui::PopFont();
    };
    if (g_state == S_WORKING) {
        title(L("Saves"));
        ImGui::TextUnformatted(L("Working..."));
    } else if (g_state == S_MESSAGE) {
        title(L("Saves"));
        if (g_msg_bad) ImGui::TextColored(red, "%s", L_line(g_msg.c_str()).c_str());
        else ImGui::TextUnformatted(L_line(g_msg.c_str()).c_str());
        ImGui::Spacing();
        ImGui::SetItemDefaultFocus();
        if (ImGui::Button(L("OK"), bw) || esc) next = S_NONE;
    } else if (g_state == S_IMPORT_ASK) {
        title(L("Import saves"));
        float w = files_table(g_info, g_have_here ? &g_here : NULL, sc);
        ImGui::Spacing();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + SDL_max(w, 520 * sc));
        if (g_info.loose) ImGui::TextDisabled("%s", L("A save folder from elsewhere."));
        if (g_have_here)
            ImGui::TextColored(gold, "%s", L("These saves replace all of yours, both Files. A backup goes to the backups folder."));
        ImGui::PopTextWrapPos();
        ImGui::Spacing();
        int r = two_buttons("Import", "Cancel", w, esc);
        static bool test_yes = getenv("LARECOMP_SAVES_IMPORT_YES") != NULL;  // (test: Import pressed, once)
        if (test_yes) r = 1, test_yes = false;
        if (r == 1) next = S_WORKING, run(import_thread);
        if (r == 2) next = S_NONE, drop_picked();
    } else if (g_state == S_EXPORT_ASK) {
        title(L("Export saves"));
        float w = files_table(g_info, NULL, sc);
        ImGui::Spacing();
        int r = two_buttons("Export", "Cancel", w, esc);
        if (r == 1) next = S_NONE, start_export();
        if (r == 2) next = S_NONE;
    }
    ImGui::PopTextWrapPos();
    ImGui::PopFont();
    if (next == S_NONE) ImGui::CloseCurrentPopup(), g_open = false;
    g_state = next;
    ImGui::EndPopup();
}
