// Cosmetics for Echoes of Wisdom (game_other): the Cosmetics page's colour rows as live recolours by draw (recolour.c),
// found in EoW's own files by texture name. Zelda (her default outfit's hood, dress and hair), the HUD's hearts, and
// the overworld's grass, leaves, sand, water, fences, walls and houses. (No shield row: it couldn't be checked in
// game.) The overworld's maps are in three places: sharedtexture/ (one material a file, MI_<area>_<thing>.bntx: only
// the rows' files are read), the areas' own models (map/Field_*.bfres) and the objects' (trees, lawns, fences, houses:
// map/ and actor/).
// The names are the same in 1.0.0, 1.0.1, 1.0.2 and 1.1.0; the hashes come from the player's own files.
#include <dirent.h>
#include <stdio.h>
#include <string.h>

#include "../hle.h"
#include "../settings.h"
#include "recolour.h"

// E_CANOPY: the trees' crowns (MI_Tree*), on the Leaves row but taking its colour as a whole (tint)
enum { E_HAIR = 1, E_CLOAK, E_BODY, E_HEART, E_GRASS, E_LEAVES, E_SAND, E_WATER, E_FENCE, E_WALL, E_HOUSE, E_ROOF, E_DUNE,
       E_CANOPY };

static bool has(const char *t, const char *p) { return strstr(t, p) != NULL; }
static bool pre(const char *t, const char *p) { return !strncmp(t, p, strlen(p)); }

static int zelda(int source, const char *t) {
    (void)source;
    if (!strcmp(t, "MI_head_alb")) return E_HAIR;  // (her hair and face: only the hair's hues move, tint)
    if (!strcmp(t, "MI_cloak_alb")) return E_CLOAK;
    if (!strcmp(t, "MI_body_alb")) return E_BODY;
    return 0;
}

static int hud(int source, const char *t) {  // the hearts: full / quarter chips, the heart container's pop
    (void)source;
    return pre(t, "HpChip_") || !strcmp(t, "HeartUp^w") ? E_HEART : 0;
}

// The overworld's materials by name (a file's own name, or its texture's: <file>_alb). Dungeons, the castle and its
// prison keep their look (the rows are the overworld's).
static int world(const char *t) {
    if (pre(t, "MI_HyruleCastle_11")) return E_LEAVES;  // (the castle garden's hedges, also the field's by the church)
    if (has(t, "Dungeon") || has(t, "Castle") || has(t, "Prison") || pre(t, "MI_SD") || pre(t, "MI_S_") ||
        pre(t, "MI_L_") || pre(t, "MI_BS_") || pre(t, "MI_BdL_") || pre(t, "MI_BdLmini"))
        return 0;
    if (has(t, "lower") || has(t, "Flower") || has(t, "plant") || has(t, "mushroom")) return 0;  // (flowers keep theirs)
    if (pre(t, "MI_Water_a") || pre(t, "MI_Water_b")) return E_WATER;
    if (pre(t, "MI_Bd") && has(t, "House")) return has(t, "_roof_00") ? E_ROOF : E_HOUSE;
    if (has(t, "Fence") || has(t, "fence")) return E_FENCE;
    // (the trees' crowns: their own maps, or the whole tree's with the trunk out of the hue window; MI_Tree*_stem,
    // the dead and desert trees keep theirs. The Hebra trees' crowns are mostly snow, pale blue: whole, it took the
    // colour too - only their leaves move, E_LEAVES)
    if (pre(t, "MI_TreeForest_") || pre(t, "MI_TreeHyrule_00") || pre(t, "MI_TreeJungle") ||
        (pre(t, "MI_Tree") && has(t, "_leaf")))
        return E_CANOPY;
    if (has(t, "_leaf") || has(t, "Leaf_") || pre(t, "MI_TreeHebra_")) return E_LEAVES;
    if (has(t, "SandySoil")) return 0;
    if (pre(t, "MI_Field_Beach_001_06")) return E_GRASS;
    if (pre(t, "MI_Field_Beach_001_02") || pre(t, "MI_Field_Beach_001_03")) return E_SAND;
    if (pre(t, "MI_Field_Beach_001_0") || pre(t, "MI_Field_Beach_edge") || pre(t, "MI_Field_Beach_wall")) return E_WALL;
    // the pale sands (the Hyrule Field paths, the rivers'); the others are deep yellow, like the desert's
    if (pre(t, "MI_Forest_f_road") || pre(t, "MI_Forest_joint_road")) return E_DUNE;  // (Suthorn's dirt paths: the
    // forests' "road" is sand; the field's, MI_Plains_road_00, is the church's paving: kept)
    if (has(t, "_sand"))
        return pre(t, "MI_Plains_f_sand_01") || pre(t, "MI_Plains_joint_w_sand_a_01") || pre(t, "MI_River_") ? E_SAND : E_DUNE;
    if (has(t, "grass") || has(t, "Grass") || pre(t, "MI_Lawn")) return E_GRASS;
    if (has(t, "_wall") || has(t, "_Wall")) return E_WALL;
    return 0;
}

static int shared(int source, const char *t) {
    (void)source;
    size_t n = strlen(t);
    bool alb = n > 4 && !strcmp(t + n - 4, "_alb");
    int c = world(t);
    if (c == E_WATER) return n > 4 && !strcmp(t + n - 4, "_nml") ? c : 0;  // (the water has normal maps only)
    return alb ? c : 0;
}

enum { MAXS = 512 };
static RecolourSource g_src[MAXS];
static char g_path[MAXS][96];

static void sources(void) {
    static bool done;
    if (done) return;
    done = true;
    int n = 0;
    static const char *const zel[] = {"region_common/actor/ZeldaClothes00.bfres", "region_common/actor/Player.bfres"};
    for (int i = 0; i < 2; i++) g_src[n++] = (RecolourSource){zel[i], zelda};
    g_src[n++] = (RecolourSource){"region_common/ui/GameMain.arc", hud};
    char dir[1200];
    snprintf(dir, sizeof dir, "%s/region_common/sharedtexture", g_romfs_dir ? g_romfs_dir : "extracted/romfs");
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d)) && n < MAXS;) {
        size_t l = strlen(e->d_name);
        if (l < 6 || l > 80 || strcmp(e->d_name + l - 5, ".bntx")) continue;
        char stem[96];
        snprintf(stem, sizeof stem, "%.*s", (int)(l - 5), e->d_name);
        if (!world(stem)) continue;
        snprintf(g_path[n], sizeof g_path[n], "region_common/sharedtexture/%s", e->d_name);
        g_src[n] = (RecolourSource){g_path[n], shared};
        n++;
    }
    if (d) closedir(d);
    // the overworld's areas' own models (map/Field_<area>_<n>.bfres): their houses, fences and ground
    snprintf(dir, sizeof dir, "%s/region_common/map", g_romfs_dir ? g_romfs_dir : "extracted/romfs");
    d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d)) && n < MAXS;) {
        size_t l = strlen(e->d_name);
        if (l < 12 || l > 80 || strncmp(e->d_name, "Field_", 6) || strcmp(e->d_name + l - 6, ".bfres")) continue;
        snprintf(g_path[n], sizeof g_path[n], "region_common/map/%s", e->d_name);
        g_src[n] = (RecolourSource){g_path[n], shared};
        n++;
    }
    if (d) closedir(d);
    // the overworld's objects with maps of their own: trees, hedges, grass, lawns, fences and houses (map/, actor/)
    static const char *const objs[] = {"map", "actor"};
    for (int k = 0; k < 2; k++) {
        snprintf(dir, sizeof dir, "%s/region_common/%s", g_romfs_dir ? g_romfs_dir : "extracted/romfs", objs[k]);
        d = opendir(dir);
        for (struct dirent *e; d && (e = readdir(d)) && n < MAXS;) {
            const char *f = e->d_name;
            size_t l = strlen(f);
            if (l < 7 || l > 80 || strcmp(f + l - 6, ".bfres")) continue;
            if (!pre(f, "Tree") && !pre(f, "Grass") && !pre(f, "Lawn") && !pre(f, "Fence") && !has(f, "House")) continue;
            snprintf(g_path[n], sizeof g_path[n], "region_common/%s/%s", objs[k], f);
            g_src[n] = (RecolourSource){g_path[n], shared};
            n++;
        }
        if (d) closedir(d);
    }
    extern RecolourOption g_recolour_eow;
    g_recolour_eow.sources = g_src;
    g_recolour_eow.nsources = n;
}

// Each row's colour is a target for its thing's typical colour as drawn (hue in degrees, saturation, value: measured
// in game screenshots, mostly Hyrule Field by the church). Only hues within `width` (turns) of it move, so what else a
// map holds (skin, wood, flowers) keeps its colour.
typedef struct { float h, s, v, width, min_sat, spread; } Typical;
static const Typical k_typ[] = {
    [E_HAIR] = {48, 0.5f, 0.45f, 0.05f, 0.38f, 0.5f},   // (her fringe under the hood; the face's skin is paler and redder)
    [E_CLOAK] = {210, 0.8f, 0.55f, 0.12f, 0.2f, 0.5f},
    [E_BODY] = {275, 0.5f, 0.6f, 0.1f, 0.2f, 0.5f},     // (the dress; the arms' skin is ~15: out of the window)
    [E_HEART] = {0, 1, 1, 0.1f, 0.3f, 0.5f},
    [E_GRASS] = {150, 0.88f, 0.72f, 0.25f, 0.12f, 0.35f},  // (the south's and the desert's are lime, ~70)
    [E_LEAVES] = {125, 0.95f, 0.4f, 0.17f, 0.12f, 0.35f},  // (the hedges' yellow flowers stay out)
    // (the dirt paths. The church's pale paving is drawn with them, in the same ground draw: it is greyer, ~0.13, and
    // stays below min_sat. Measured from the paths, the colour keeps their grain: from the paving it was too pale, and
    // the paths' saturation was multiplied past 1, flat)
    [E_SAND] = {32, 0.5f, 0.85f, 0.08f, 0.4f, 0.35f},
    [E_WATER] = {200, 0.7f, 0.6f, 0.18f, 0.15f, 0.5f},
    [E_FENCE] = {25, 0.6f, 0.55f, 0.08f, 0.15f, 0.35f},
    [E_WALL] = {40, 0.28f, 0.74f, 0.1f, 0.08f, 0.35f},
    [E_HOUSE] = {22, 0.8f, 0.55f, 0.05f, 0.6f, 0.35f},  // (the roof tiles in the houses' maps; their wood is paler)
    [E_ROOF] = {51, 0.79f, 0.56f, 0.08f, 0.2f, 0.35f},  // (the thatched roofs: Suthorn Village)
    [E_DUNE] = {38, 0.85f, 0.85f, 0.1f, 0.3f, 0.35f},  // (the deep yellow sands: the desert, the forests' paths)
    // (the crowns, whole: hues 35-215 around the leaves' green - their yellow-lit and teal-shaded parts; the trunks,
    // brown, stay out. min_sat and spread: tint)
    [E_CANOPY] = {125, 0.95f, 0.4f, 0.25f, 0, 0.35f},
};

static const CosColour *row(int cls, int *slot) {
    switch (cls) {
    case E_HAIR: *slot = COL_SLOT_HAIR; return &g_settings.hair;
    case E_CLOAK: case E_BODY: *slot = COL_SLOT_TUNIC; return &g_settings.tunic;  // (the Outfit row: larecomp.ini tunic)
    case E_HEART: *slot = COL_SLOT_HEARTS; return &g_settings.hearts;
    case E_GRASS: *slot = COL_SLOT_GRASS; return &g_settings.grass;
    case E_LEAVES: case E_CANOPY: *slot = COL_SLOT_LEAVES; return &g_settings.leaves;
    case E_SAND: case E_DUNE: *slot = COL_SLOT_SAND; return &g_settings.sand;
    case E_WATER: *slot = COL_SLOT_WATER; return &g_settings.water;
    case E_FENCE: *slot = COL_SLOT_FENCES; return &g_settings.fences;
    case E_WALL: *slot = COL_SLOT_WALLS; return &g_settings.walls;
    default: *slot = COL_SLOT_HOUSES; return &g_settings.houses;  // (E_HOUSE, E_ROOF)
    }
}

static bool tint(int cls, float t[8]) {
    int slot;
    const CosColour *c = row(cls, &slot);
    uint32_t rgb;
    if (!col_target(c, slot, &rgb)) return false;
    const Typical *k = &k_typ[cls];
    float sh, sf, vf;
    col_mapping(k->h / 360.0f, k->s, k->v, rgb, &sh, &sf, &vf);
    float min_sat = k->min_sat, spread = k->spread;
    if (cls == E_CANOPY) {
        // (a canopy, as LAS's: every colour of the crown moves, greys included, at least 3/4 of the colour's saturation,
        // its hues pulled closer together, and a brighter colour lifts the shading on a curve rather than clipping the lit
        // tops to white - the shader's whole-map window, recolour_pack min_sat < 0. Only the greens moving left a red
        // canopy washed-out pink)
        float h, ts, tv;
        col_hsv(rgb, &h, &ts, &tv);
        min_sat = -(0.75f * ts + 1e-3f), spread -= 0.15f;
    }
    recolour_pack(t, sh, sf, vf, recolour_deg(k->h), k->width, min_sat, spread);
    return true;
}

RecolourOption g_recolour_eow = {"eow", NULL, 0, E_HAIR, E_CANOPY, tint};
void recolour_eow_sources(void) { sources(); }
