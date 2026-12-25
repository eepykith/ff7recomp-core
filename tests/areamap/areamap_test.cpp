// areamap_test.cpp - the area map's items on the game's own fields (tests/areamap/run.sh).
// Builds every field's map with src/ffnx_port/areamap.cpp as it is, then plays md1stin's bodies:
// hidden and moved models, and the two potions either body gives. Then the story's scenes (kind 13):
// when each would play, live in nmkin_5, and with scripts no game has. "dump" prints every item and
// scene instead, to compare two versions of the code.
#include "../../src/ffnx_port/areamap.cpp"

uint8_t g_guest[0x1000000];
test_ff7_externals ff7_externals;
test_common_externals common_externals;
char basedir[1024];
std::string ff7_companion_item_name(unsigned id) { return "item " + std::to_string(id); }
std::string ff7_companion_materia_name(unsigned id) { return "materia " + std::to_string(id); }

static int g_failed = 0;
static void check(bool ok, const std::string &what) {
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what.c_str());
    g_failed += !ok;
}
static bool load(const std::string &name, std::vector<uint8_t> &u) {
    std::vector<uint8_t> raw;
    u.clear();
    if (!g_lgp.entry(name, raw) || raw.size() < 5) return false;
    lzs_decode(raw.data() + 4, raw.size() - 4, [](void *c, const uint8_t *p, size_t k) {
        auto *v = (std::vector<uint8_t> *)c; v->insert(v->end(), p, p + k); }, &u);
    return u.size() > 0x2A;
}
// the moments a scene waits in, with every other variable 0: "[111,120)"
static std::string moments(const Shape &s) {
    std::vector<uint8_t> vars(0x501, 0);
    std::string w;
    int from = -1;
    for (int g = 0; g <= 2000; g++) {
        vars[0] = (uint8_t)g; vars[1] = (uint8_t)(g >> 8);
        const bool y = g < 2000 && scene_waits(s, vars.data());
        if (y && from < 0) from = g;
        if (!y && from >= 0) { w += "[" + std::to_string(from) + "," + std::to_string(g) + ")"; from = -1; }
    }
    return w;
}
static std::string lower(std::string s) { for (char &c : s) c = (char)tolower((unsigned char)c); return s; }

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: areamap_test <game folder> [dump]\n"); return 2; }
    snprintf(basedir, sizeof basedir, "%s", argv[1]);
    g_lgp.open();
    if (g_lgp.maps.empty()) { fprintf(stderr, "no flevel.lgp in %s\n", argv[1]); return 2; }
    g_lgp.seen_read = true;
    const bool dump = argc > 2;
    std::map<std::string, AreaMap> all;
    std::map<std::string, int> ids;
    std::vector<uint8_t> u;
    for (int id = 1; id < (int)g_lgp.maps.size(); id++) {
        const std::string nm = lower(g_lgp.maps[id]);
        if (!load(nm, u)) continue;
        AreaMap m;
        build(Field{u.data(), u.size()}, id, m);
        if (dump) for (const Shape &s : m.s) {
            if (s.kind == 13) {
                printf("%s kind 13 at %d,%d %s%s %s\n", nm.c_str(), s.v[0], s.v[1], s.lines.empty() ? "tile" : "line", s.advances ? " moves the story" : "", moments(s).c_str());
            } else if (s.kind == 5 || s.kind == 10 || s.kind == 11) {
                std::string t;
                for (int b : s.taken) t += " " + std::to_string(b / 8) + "." + std::to_string(b % 8);
                printf("%s kind %d at %d,%d model %d \"%s\"%s\n", nm.c_str(), s.kind, s.v[0], s.v[1], s.model, s.label.c_str(), t.c_str());
            }
        }
        all[nm] = m; ids[nm] = id;
    }
    if (dump) return 0;
    printf("%zu fields\n", all.size());
    auto items = [&](const char *f) { int k = 0; for (const Shape &s : all[f].s) k += s.kind == 5; return k; };
    // people who hand something over are not items; bodies and things are
    check(items("blin62_1") == 0, "blin62_1: Domino is a person");
    check(items("ujunon1") == 0, "ujunon1: Priscilla is a person");
    check(items("tin_1") == 0, "tin_1: the beggar is a person");
    check(items("mds7_w2") == 2, "mds7_w2: the teacher is a person, the materia and the chest are items");
    check(items("md1stin") == 3, "md1stin: the guards' bodies are items");
    check(items("junmin5") == 1, "junmin5: the 1/35 soldier (a guard's model) is an item");
    check(items("nmkin_1") == 1, "nmkin_1: the chest is an item");

    // an item another entity's script hands over, and still not a person's
    check(items("nmkin_5") == 1, "nmkin_5: the Restore materia, given by Cloud's script");
    check(lower(g_lgp.maps[1]).rfind("wm", 0) == 0 && g_lgp.place(1) == "World map", "an exit to field.tbl's wm entries leads to the world map");

    // the story's scenes
    auto scenes = [&](const char *f, bool tile) { std::string w; for (const Shape &s : all[f].s) if (s.kind == 13 && s.lines.empty() == tile) w += moments(s); return w; };
    int nline = 0, ntile = 0, nmoves = 0;
    for (auto &a : all) for (const Shape &s : a.second.s) if (s.kind == 13 && !moments(s).empty()) { (s.lines.empty() ? ntile : nline)++; nmoves += !s.lines.empty() && s.advances; }
    check(ntile == 4 && nline == 26 && nmoves == 19, "scenes by the moment alone: " + std::to_string(ntile) + " tiles, " + std::to_string(nline) + " lines, " + std::to_string(nmoves) + " of them move the story");
    check(scenes("nmkin_5", false) == "[111,120)", "nmkin_5: the line before the reactor, 0x6F <= moment < 0x78: " + scenes("nmkin_5", false));
    check(scenes("nmkin_5", true) == "[0,27)[123,124)", "nmkin_5: the valve's tile, until each bomb is set: " + scenes("nmkin_5", true));
    check(scenes("md1stin", true) == "[1,2)", "md1stin: a tile at the start only: " + scenes("md1stin", true));

    // scripts no game has: cut short, going nowhere, asking for what is not known
    {
        const std::vector<uint8_t> whole = { 0x16, 0x20, 0, 0, 0x6F, 0, 4, 11, 0x16, 0x20, 0, 0, 0x78, 0, 3, 3, 0x33, 1, 0 };
        std::vector<uint8_t> vars(0x501, 0);
        vars[0] = 0x70;
        Shape s{13, {0, 0, 0, 0}};
        s.script = whole;
        check(scene_plays(s, vars.data(), -1) && !scene_plays(s, vars.data(), 0x78) && !scene_plays(s, vars.data(), 0x6E), "a scene between two moments");
        bool none = true;
        for (size_t n = 0; n < 16; n++) { s.script.assign(whole.begin(), whole.begin() + n); s.script.shrink_to_fit(); none &= !scene_plays(s, vars.data(), -1); }
        check(none, "a test cut short is no scene");
        s.script.assign(4096, 0x10);                         // JMPF by 0x10, over and over
        check(!scene_plays(s, vars.data(), -1), "jumps without end");
        s.script = { 0x16, 0x20, 0, 0, 0, 0, 4, 1, 0x12, 9 };
        check(!scene_plays(s, vars.data(), -1), "a jump back is a loop that waits, no scene");
        s.script = { 0x14, 0x50, 7, 1, 0, 1, 0x33, 1 };
        check(!scene_plays(s, vars.data(), -1), "a temporary variable that is not known");
        s.script = { 0x18, 0x70, 0xFF, 0, 0, 0, 0, 1, 0x33, 1 };
        check(!scene_plays(s, vars.data(), -1), "the last variable of all is read, and is not the moment");
    }

    // md1stin, played: three guards, models 7, 8 and 9
    load("md1stin", u);
    byte *ld = u.data();
    WORD fid = (WORD)ids["md1stin"], n = 10;
    short pm = 0;
    static uint8_t savemap[0x1100];
    ff7_externals = { &ld, &pm, &n, savemap };
    common_externals = { &fid };
    const uint32_t models = 0x100000;
    memcpy(g_guest + k_models_ptr, &models, 4);
    auto place = [&](int i, int x, int y, bool shown) {
        uint8_t *r = g_guest + models + 0x88 * i;
        const int32_t fx = x * 4096, fy = y * 4096;
        memcpy(r + 0x0C, &fx, 4); memcpy(r + 0x10, &fy, 4);
        r[0x62] = shown;
    };
    ff7_areamap_tick();
    std::vector<size_t> it(10, 0);
    for (size_t i = 0; i < g_map.s.size(); i++) if (g_map.s[i].kind == 5) it[g_map.s[i].model] = i;
    auto part = [](const std::string &j, const char *key) {      // the array after "key":
        const std::string k = std::string("\"") + key + "\":";
        const size_t a = j.find(k);
        if (a == std::string::npos) return std::string("(none)");
        size_t p = a + k.size(), d = 0, q = p;
        do { d += j[q] == '['; d -= j[q] == ']'; q++; } while (d && q < j.size());
        return j.substr(p, q - p);
    };
    std::string scene;                          // its scene of the story: off too, the moment being 0
    for (size_t i = 0; i < g_map.s.size(); i++) if (g_map.s[i].kind == 13) scene += "," + std::to_string(i);
    const std::string i8 = std::to_string(it[8]), i9 = std::to_string(it[9]);
    place(7, 3596, 27777, false);               // the first guard hidden (script 3's VISI 0)
    place(8, 3767, 27722, true);                // the second where the first fell (script 4)
    place(9, 3920, 29160, true);                // the third where its script puts it
    std::string j = ff7_areamap_live();
    check(part(j, "off") == "[" + std::to_string(it[7]) + scene + "]", "a hidden body leaves the map: off " + part(j, "off"));
    char want[64];
    snprintf(want, sizeof want, "[[%zu,%d,%d,", it[8], g_map.tx(3767, 27722), g_map.tz(3767, 27722));
    check(part(j, "at").rfind(want, 0) == 0 && part(j, "at").find("],[") == std::string::npos,
          "a body is drawn where it lies, one that did not move needs nothing: at " + part(j, "at"));
    check(part(j, "open") == "[]", "nothing taken: open " + part(j, "open"));
    savemap[k_vars + 1056] = 1;
    check(part(ff7_areamap_live(), "open") == "[]", "one potion taken: either body still has the other");
    savemap[k_vars + 1056] = 3;
    j = ff7_areamap_live();
    check(part(j, "open") == "[" + i8 + "," + i9 + "]" && part(j, "off") == "[" + std::to_string(it[7]) + scene + "]",
          "both taken: the bodies are outlines: open " + part(j, "open"));

    // nmkin_5, played: the two scenes come and go with the moment, and with the line's switch
    std::vector<uint8_t> u5;
    load("nmkin_5", u5);
    ld = u5.data(); fid = (WORD)ids["nmkin_5"];
    memset(savemap, 0, sizeof savemap);
    ff7_areamap_tick();
    size_t line = 0, tile = 0;
    int owner = 0;
    for (size_t i = 0; i < g_map.s.size(); i++) if (g_map.s[i].kind == 13) { if (g_map.s[i].lines.empty()) tile = i; else { line = i; owner = g_map.s[i].lines[0]; } }
    auto waits = [&](size_t i, int moment) {
        savemap[k_vars] = (uint8_t)moment; savemap[k_vars + 1] = (uint8_t)(moment >> 8);
        std::string off = part(ff7_areamap_live(), "off");
        off.front() = off.back() = ',';
        return off.find("," + std::to_string(i) + ",") == std::string::npos;
    };
    check(line && tile && !waits(line, 0x6E) && waits(line, 0x6F) && waits(line, 0x77) && !waits(line, 0x78), "nmkin_5, live: the line's scene is off outside its moments");
    check(waits(tile, 0x7B) && !waits(tile, 0x7F), "nmkin_5, live: the valve waits until the bomb is set");
    const int16_t one = 1;
    memcpy(g_guest + k_line_count, &one, 2);
    g_guest[k_entity_line + owner] = 0;
    g_guest[k_lines + 0x0C] = 0;
    check(!waits(line, 0x70), "nmkin_5, live: its line switched off, no scene");
    g_guest[k_lines + 0x0C] = 1;
    check(waits(line, 0x70), "nmkin_5, live: and on again");
    char spot[64];
    snprintf(spot, sizeof spot, "[13,0,%d,%d,0,0]", g_map.s[line].v[0], g_map.s[line].v[1]);
    check(geometry_json(g_map, 1).find(spot) != std::string::npos, std::string("nmkin_5: the geometry sends ") + spot);
    printf(g_failed ? "%d failed\n" : "all passed\n", g_failed);
    return g_failed != 0;
}
