// Copyright (C) 2026 HALBERD contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// halberd-recomp: the randomizer (archipelago.hpp). A seed of one's own,
// made here with no server: the item pool, the stage layout, the boss
// requirements and the logic are those of Silvris's APWorld (v0.4.0:
// __init__.py create_items, regions.py, rules.py; the tables in ap_data.inc
// are generated from it), and the items are placed with an assumed fill as
// Archipelago does for one player. The result is slot data like the
// APWorld's, so the game side (ap_game.cpp) plays it exactly like an
// Archipelago seed; the items come from the locations as they are checked.
//
// The same seed text with the same options always gives the same seed, on
// every computer (the random numbers are HALBERD's own, not the C++
// library's, whose differ between Windows and Linux).

#include "archipelago/archipelago.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <map>
#include <memory>
#include <span>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <SDL2/SDL.h>

#include "imgui.h"
#include "recomp.h"
#include "librecomp/game.hpp"

#include "archipelago/ap_client.hpp"
#include "halberd.hpp"

namespace halberd::ap {
namespace {

// What the logic knows: progression items held, and what they open.
struct LogicState {
    bool ab[8] = {};       // copy abilities 1-7
    bool ev[8] = {};       // an ability can be swallowed somewhere reachable
    bool combo[8][8] = {}; // split_power_combos: the combo's own item (a <= b)
    bool fr[3] = {};       // Waddle Dee, Adeleine, King Dedede
    int shards = 0;        // progression Crystal Shards
    bool split = false;
};

bool combo(const LogicState& s, int a, int b) {
    const int lo = std::min(a, b), hi = std::max(a, b);
    if (s.split) {
        return s.combo[lo][hi] && (s.ab[a] || s.ab[b]) && s.ev[a] && s.ev[b];
    }
    return s.ab[a] && s.ab[b] && s.ev[a] && s.ev[b];
}

#include "archipelago/ap_data.inc"

constexpr int kWorlds = 6;
constexpr int kSlots[kWorlds] = {4, 5, 5, 5, 5, 4};  // with the boss
constexpr int kDefaultLevels[kWorlds][5] = {
    {0x0001, 0x0002, 0x0003, 0x0200, 0},      {0x0004, 0x0005, 0x0006, 0x0007, 0x0201},
    {0x0008, 0x0009, 0x000A, 0x000B, 0x0202}, {0x000C, 0x000D, 0x000E, 0x000F, 0x0203},
    {0x0010, 0x0011, 0x0012, 0x0013, 0x0204}, {0x0014, 0x0015, 0x0016, 0x0205, 0},
};
constexpr const char* kWorldNames[7] = {"Pop Star", "Rock Star", "Aqua Star", "Neo Star", "Shiver Star", "Ripple Star",
                                        "Dark Star"};
constexpr int kItemShard = 0x20;

// ---- random numbers: splitmix64, the same everywhere

struct Rng {
    uint64_t state;
    uint64_t next() {
        uint64_t z = (state += 0x9E3779B97F4A7C15ull);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        return z ^ (z >> 31);
    }
    // 0 .. n-1
    uint64_t below(uint64_t n) {
        if (n <= 1) return 0;
        const uint64_t limit = UINT64_MAX - UINT64_MAX % n;
        uint64_t x;
        do {
            x = next();
        } while (x >= limit);
        return x % n;
    }
    int range(int lo, int hi) {  // lo .. hi
        return lo + static_cast<int>(below(static_cast<uint64_t>(hi - lo + 1)));
    }
    template <typename T>
    void shuffle(std::vector<T>& v) {
        for (size_t i = v.size(); i > 1; i--) std::swap(v[i - 1], v[below(i)]);
    }
};

uint64_t fnv1a(const std::string& s, uint64_t h = 0xCBF29CE484222325ull) {
    for (unsigned char c : s) {
        h ^= c;
        h *= 0x100000001B3ull;
    }
    return h;
}

std::string sanitize(const std::string& s) {
    std::string out;
    for (char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
        out += ok ? c : '_';
    }
    if (out.size() > 40) out.resize(40);
    return out;
}

const LocationInfo* location_info(int64_t id) {
    for (const LocationInfo& l : kLocations) {
        if (l.id == id) return &l;
    }
    return nullptr;
}

const ItemInfo* item_info(int64_t id) {
    for (const ItemInfo& i : kItems) {
        if (i.id == id) return &i;
    }
    return nullptr;
}

struct PoolItem {
    int id;
    bool progression;
};

// ---- the generator

struct Generator {
    const RandoOptions& o;
    Rng rng;
    int levels[kWorlds][5] = {};
    int stage_world[0x17] = {};  // the world (0-5) each real stage is on
    int boss_req[kWorlds] = {};
    int required = 0;
    std::vector<int> locations;          // ids, the seed's
    std::map<int, PoolItem> placed;      // location -> item
    std::string why;

    explicit Generator(const RandoOptions& opts, uint64_t seed) : o(opts), rng{seed} {}

    bool make_levels() {
        for (int w = 0; w < kWorlds; w++) {
            for (int s = 0; s < kSlots[w]; s++) levels[w][s] = kDefaultLevels[w][s];
        }
        if (o.stage_shuffle != 0) {
            // regions.py generate_valid_levels.
            std::vector<int> possible;
            for (int w = 0; w < kWorlds; w++) {
                for (int s = 0; s < kSlots[w] - 1; s++) possible.push_back(kDefaultLevels[w][s]);
            }
            const bool same_world = o.stage_shuffle == 1;
            for (int w = 0; w < kWorlds; w++) {
                for (int s = 0; s < kSlots[w] - 1; s++) {
                    std::vector<int> candidates;
                    for (int c : possible) {
                        bool in_world = false;
                        for (int k = 0; k < kSlots[w] - 1; k++) in_world |= kDefaultLevels[w][k] == c;
                        if (!same_world || in_world) candidates.push_back(c);
                    }
                    bool restrict = false;
                    if (w == 0) {
                        for (int k = 0; k < s; k++) {
                            for (int r : kFirstLevelRestrict) restrict |= levels[0][k] == r;
                        }
                    }
                    int pick = -1;
                    while (!candidates.empty()) {
                        const size_t i = rng.below(candidates.size());
                        const int c = candidates[i];
                        candidates.erase(candidates.begin() + static_cast<ptrdiff_t>(i));
                        bool restricted = false;
                        for (int r : kFirstLevelRestrict) restricted |= r == c;
                        if (restrict && restricted) continue;
                        pick = c;
                        break;
                    }
                    if (pick < 0) {
                        why = "no stage fits " + std::string(kWorldNames[w]) + " " + std::to_string(s + 1);
                        return false;
                    }
                    possible.erase(std::find(possible.begin(), possible.end(), pick));
                    levels[w][s] = pick;
                }
            }
        }
        // Bosses (the APWorld does this only with stage shuffle on; here the
        // option works by itself too).
        if (o.boss_shuffle == 1) {
            std::vector<int> bosses = {0x200, 0x201, 0x202, 0x203, 0x204, 0x205};
            rng.shuffle(bosses);
            for (int w = 0; w < kWorlds; w++) levels[w][kSlots[w] - 1] = bosses[w];
        } else if (o.boss_shuffle == 2) {
            for (int w = 0; w < kWorlds; w++) levels[w][kSlots[w] - 1] = 0x200 + rng.range(0, 5);
        } else if (o.boss_shuffle == 3) {
            const int boss = 0x200 + rng.range(0, 5);
            for (int w = 0; w < kWorlds; w++) levels[w][kSlots[w] - 1] = boss;
        }
        for (int w = 0; w < kWorlds; w++) {
            for (int s = 0; s < kSlots[w] - 1; s++) stage_world[levels[w][s]] = w;
        }
        return true;
    }

    // The world (0-5, 6 Dark Star) a location's region is in.
    int world_of(const LocationInfo& l) const {
        if (l.kind == 2) return l.stage - 0x200;
        if (l.stage == 0x700) return 6;
        if (l.stage >= 1 && l.stage <= 0x16) return stage_world[l.stage];
        return 6;
    }

    bool world_open(const LogicState& s, int w) const {
        if (w == 0) return true;
        if (w <= 5) return s.shards >= boss_req[w - 1];
        return s.shards >= boss_req[5] && s.fr[0] && s.fr[1] && s.fr[2];
    }

    void events(LogicState& s) const {
        for (int a = 1; a <= 7; a++) {
            bool any = false;
            auto scan = [&](const std::vector<int>& stages) {
                for (int st : stages) any |= world_open(s, stage_world[st]);
            };
            scan(kAbilityStages[a]);
            if (s.fr[0]) scan(kWaddleAbilityStages[a]);
            if (s.fr[2]) scan(kDededeAbilityStages[a]);
            s.ev[a] = any;
        }
    }

    bool reachable(const LogicState& s, int id) const {
        const LocationInfo* l = location_info(id);
        if (l == nullptr) return false;
        const int w = world_of(*l);
        if (!world_open(s, w)) return false;
        if (l->kind == 2 && s.shards < boss_req[w]) return false;
        return l->rule == nullptr || l->rule(s);
    }

    static void collect(LogicState& s, const PoolItem& it) {
        if (!it.progression) return;
        if (it.id >= 1 && it.id <= 7) s.ab[it.id] = true;
        else if (it.id >= 0x100 && it.id <= 0x102) s.fr[it.id - 0x100] = true;
        else if (it.id == kItemShard) s.shards++;
        else if (it.id >= 0x200 && it.id <= 0x21B) {
            int index = it.id - 0x200;
            for (int a = 1; a <= 7; a++) {
                for (int b = a; b <= 7; b++) {
                    if (index-- == 0) s.combo[a][b] = true;
                }
            }
        }
    }

    // From `s`, everything reachable among the placed items, repeatedly.
    void sweep(LogicState& s, std::set<int>* reached = nullptr) const {
        std::set<int> got;
        bool more = true;
        while (more) {
            more = false;
            events(s);
            for (const auto& [loc, it] : placed) {
                if (got.count(loc) || !reachable(s, loc)) continue;
                got.insert(loc);
                collect(s, it);
                more = true;
            }
        }
        events(s);
        if (reached) *reached = got;
    }

    bool run() {
        if (!make_levels()) return false;
        // The seed's locations: every stage's clear and shards, the bosses,
        // and the consumables asked for.
        for (const LocationInfo& l : kLocations) {
            if (l.kind <= 2) locations.push_back(l.id);
            else if (l.kind == 3 && o.consumables[0]) locations.push_back(l.id);
            else if (l.kind == 4 && o.consumables[1]) locations.push_back(l.id);
            else if (l.kind == 5 && o.consumables[2]) locations.push_back(l.id);
        }
        // __init__.py create_items.
        std::vector<PoolItem> progression;
        for (int a = 1; a <= 7; a++) progression.push_back({a, true});
        for (int f = 0x100; f <= 0x102; f++) progression.push_back({f, true});
        if (o.split_power_combos) {
            for (int c = 0x200; c <= 0x21B; c++) progression.push_back({c, true});
        }
        const int remaining = static_cast<int>(locations.size()) - static_cast<int>(progression.size());
        const int total = std::min(remaining, std::clamp(o.max_crystals, 5, 72));
        const int percent = std::clamp(o.required_crystals, 1, 90);  // one player: at most 90
        required = std::max(static_cast<int>(std::floor(total * (percent / 100.0))), 5);
        const int filler_items = total - required;
        const int filler_amount = static_cast<int>(std::floor(filler_items * (o.filler_percentage / 100.0)));
        const int non_required = filler_items - filler_amount;
        const int quotient = required / 6;
        std::vector<int> req;
        if (o.boss_requirement_random) {
            for (int i = 1; i <= 5; i++) {
                const int max_stars = quotient * i;
                req.push_back(rng.range(std::min(1, max_stars), max_stars));
            }
            req.push_back(required);
            std::sort(req.begin(), req.end());
        } else {
            for (int i = 1; i <= 5; i++) req.push_back(quotient * i);
            req.push_back(required);
        }
        for (int w = 0; w < kWorlds; w++) boss_req[w] = req[w];
        for (int i = 0; i < required; i++) progression.push_back({kItemShard, true});
        std::vector<PoolItem> rest;
        int weight_total = 0;
        for (const Weight& w : kFillerWeights) weight_total += w.weight;
        if (o.consumables[2]) weight_total += kSmallStarWeight;
        const int filler_count = filler_amount + (remaining - total);
        for (int i = 0; i < filler_count; i++) {
            int r = rng.range(0, weight_total - 1);
            int item = 0x24;  // small star
            if (o.consumables[2]) {
                if (r < kSmallStarWeight) {
                    rest.push_back({item, false});
                    continue;
                }
                r -= kSmallStarWeight;
            }
            for (const Weight& w : kFillerWeights) {
                if (r < w.weight) {
                    item = w.item;
                    break;
                }
                r -= w.weight;
            }
            rest.push_back({item, false});
        }
        for (int i = 0; i < non_required; i++) rest.push_back({kItemShard, false});
        if (static_cast<int>(progression.size() + rest.size()) != static_cast<int>(locations.size())) {
            why = "the item pool doesn't match the locations";
            return false;
        }

        // Assumed fill: each progression item goes where it is reachable
        // with all the others still to place in hand.
        rng.shuffle(progression);
        std::vector<int> empty = locations;
        rng.shuffle(empty);
        while (!progression.empty()) {
            const PoolItem item = progression.back();
            progression.pop_back();
            LogicState s;
            s.split = o.split_power_combos;
            for (const PoolItem& p : progression) collect(s, p);
            sweep(s);
            std::vector<size_t> spots;
            for (size_t i = 0; i < empty.size(); i++) {
                if (reachable(s, empty[i])) spots.push_back(i);
            }
            if (spots.empty()) {
                why = "no room for " + local_item_name(item.id);
                return false;
            }
            const size_t pick = spots[rng.below(spots.size())];
            placed[empty[pick]] = item;
            empty.erase(empty.begin() + static_cast<ptrdiff_t>(pick));
        }
        rng.shuffle(rest);
        for (size_t i = 0; i < empty.size(); i++) placed[empty[i]] = rest[i];

        // Every location reachable, and the goal (accessibility: full).
        LogicState s;
        s.split = o.split_power_combos;
        std::set<int> reached;
        sweep(s, &reached);
        if (reached.size() != locations.size() || !world_open(s, 6)) {
            why = "the check of the finished seed failed";
            return false;
        }
        return true;
    }

    // Spheres: what can be reached at each step, progression items only.
    std::vector<std::vector<int>> spheres() const {
        std::vector<std::vector<int>> out;
        LogicState s;
        s.split = o.split_power_combos;
        std::set<int> got;
        for (int round = 0; round < 200; round++) {
            events(s);
            std::vector<int> now;
            for (const auto& [loc, it] : placed) {
                if (!got.count(loc) && reachable(s, loc)) now.push_back(loc);
            }
            if (now.empty()) break;
            std::vector<int> prog;
            for (int loc : now) {
                got.insert(loc);
                if (placed.at(loc).progression) prog.push_back(loc);
            }
            for (int loc : now) collect(s, placed.at(loc));
            if (!prog.empty()) out.push_back(prog);
        }
        return out;
    }
};

const char* const kGoalText[] = {"Normal (beat all 6 bosses)", "Fast (Crystal Shards only)"};
const char* const kStageShuffleText[] = {"None", "Within each world", "Across all worlds"};
const char* const kBossShuffleText[] = {"None", "Shuffled", "Full (any boss)", "Singularity (one boss)"};

std::string options_text(const RandoOptions& o) {
    std::ostringstream t;
    t << "goal_speed=" << o.goal_speed << " split=" << o.split_power_combos << " stages=" << o.stage_shuffle
      << " bosses=" << o.boss_shuffle << " random_req=" << o.boss_requirement_random << " max=" << o.max_crystals
      << " required=" << o.required_crystals << " cons=" << o.consumables[0] << o.consumables[1] << o.consumables[2]
      << " filler=" << o.filler_percentage;
    return t.str();
}

std::string level_name(int id) {
    if (id >= 0x200 && id <= 0x205) return std::string(kWorldNames[id - 0x200]) + "'s boss";
    std::string n = local_location_name(id);
    const std::string tail = " - Complete";
    if (n.size() > tail.size() && n.compare(n.size() - tail.size(), tail.size(), tail) == 0) n.resize(n.size() - tail.size());
    return n;
}

}  // namespace

// ------------------------------------------------------------ the API

nlohmann::json rando_options_to_json(const RandoOptions& o) {
    return {
        {"goal_speed", o.goal_speed},
        {"split_power_combos", o.split_power_combos},
        {"stage_shuffle", o.stage_shuffle},
        {"boss_shuffle", o.boss_shuffle},
        {"boss_requirement_random", o.boss_requirement_random},
        {"max_crystals", o.max_crystals},
        {"required_crystals", o.required_crystals},
        {"consumables", {o.consumables[0], o.consumables[1], o.consumables[2]}},
        {"filler_percentage", o.filler_percentage},
        {"flavor", o.flavor},
    };
}

RandoOptions rando_options_from_json(const nlohmann::json& j) {
    RandoOptions o;
    if (!j.is_object()) return o;
    try {
        o.goal_speed = std::clamp(j.value("goal_speed", 0), 0, 1);
        o.split_power_combos = j.value("split_power_combos", false);
        o.stage_shuffle = std::clamp(j.value("stage_shuffle", 0), 0, 2);
        o.boss_shuffle = std::clamp(j.value("boss_shuffle", 0), 0, 3);
        o.boss_requirement_random = j.value("boss_requirement_random", false);
        o.max_crystals = std::clamp(j.value("max_crystals", 30), 5, 72);
        o.required_crystals = std::clamp(j.value("required_crystals", 50), 1, 90);
        if (j.contains("consumables") && j["consumables"].is_array()) {
            for (size_t i = 0; i < 3 && i < j["consumables"].size(); i++) o.consumables[i] = j["consumables"][i].get<bool>();
        }
        o.filler_percentage = std::clamp(j.value("filler_percentage", 50), 0, 100);
        o.flavor = j.value("flavor", 0);
    } catch (const std::exception&) {
    }
    return o;
}

std::string local_item_name(int64_t item) {
    const ItemInfo* i = item_info(item);
    return i ? i->name : "Item " + std::to_string(item);
}

std::string local_location_name(int64_t location) {
    const LocationInfo* l = location_info(location);
    return l ? l->name : "Location " + std::to_string(location);
}

int64_t consumable_location(uint32_t offset, uint64_t mask) {
    for (const ConsumableBit& c : kConsumableBits) {
        if (static_cast<uint32_t>(c.offset) == offset && c.mask == mask) return c.location;
    }
    return -1;
}

int consumable_kind(int64_t location) {
    const LocationInfo* l = location_info(location);
    return l && l->kind >= 3 ? l->kind : 0;
}

const char* flavor_name(int index, int& preset_id) {
    // 0: the usual pink, 1: random, then the presets.
    if (index == 0) {
        preset_id = 0;
        return "Default (pink)";
    }
    if (index == 1) {
        preset_id = -1;
        return "Random";
    }
    const int i = index - 2;
    if (i < 0 || i >= static_cast<int>(sizeof(kFlavorPresets) / sizeof(kFlavorPresets[0]))) return nullptr;
    preset_id = kFlavorPresets[i].id;
    return kFlavorPresets[i].name;
}

const uint32_t* flavor_colors(int preset_id) {
    for (const FlavorPreset& p : kFlavorPresets) {
        if (p.id == preset_id) return p.colors;
    }
    return nullptr;
}

int flavor_id(const std::string& name) {
    std::string n = name;
    for (char& c : n) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    if (n == "random") return -1;
    for (const FlavorPreset& p : kFlavorPresets) {
        if (n == p.name) return p.id;
    }
    return 0;
}

void apply_flavor(const nlohmann::json& sd) {
    kirby_pictures_prepare();
    if (!sd.is_object()) return;
    uint32_t colors[17] = {};
    bool have = false;
    try {
        const int preset = sd.value("kirby_flavor_preset", 0);
        if (preset == 0) return;
        for (const FlavorPreset& p : kFlavorPresets) {
            if (p.id == preset) {
                std::memcpy(colors, p.colors, sizeof(colors));
                have = true;
            }
        }
        if (!have && sd.contains("kirby_flavor") && sd["kirby_flavor"].is_object()) {
            // A custom palette: "1".."17" -> "RRGGBB".
            have = true;
            for (int i = 0; i < 17; i++) {
                std::string hex = sd["kirby_flavor"].value(std::to_string(i + 1), std::string("000000"));
                if (!hex.empty() && hex[0] == '#') hex.erase(0, 1);
                colors[i] = static_cast<uint32_t>(std::stoul(hex, nullptr, 16)) & 0xFFFFFF;
            }
        }
    } catch (const std::exception&) {
        return;
    }
    if (!have) return;
    std::span<const uint8_t> rom = recomp::get_rom();
    uint8_t* data = const_cast<uint8_t*>(rom.data());
    uint8_t palette[30];
    for (int i = 0; i < 15; i++) {
        const uint32_t c = colors[i];
        const uint16_t v = static_cast<uint16_t>(((c >> 19) & 0x1F) << 11 | ((c >> 11) & 0x1F) << 6 | ((c >> 3) & 0x1F) << 1 | 1);
        palette[i * 2] = static_cast<uint8_t>(v >> 8);
        palette[i * 2 + 1] = static_cast<uint8_t>(v);
    }
    int written = 0;
    for (uint32_t target : kPaletteTargets) {
        if (target + sizeof(palette) <= rom.size()) {
            std::memcpy(data + target, palette, sizeof(palette));
            written++;
        }
    }
    for (const Color24Target& t : kColor24Targets) {
        if (t.rom + 3 <= rom.size()) {
            const uint32_t c = colors[t.color - 1];
            data[t.rom] = static_cast<uint8_t>(c >> 16);
            data[t.rom + 1] = static_cast<uint8_t>(c >> 8);
            data[t.rom + 2] = static_cast<uint8_t>(c);
        }
    }
    fprintf(stdout, "[halberd] archipelago: Kirby's color applied (%d palettes)\n", written);
    fflush(stdout);
}

std::string rando_random_seed_text() {
    static const char* const kWords[] = {"Star",  "Warp",   "Shard", "Pop",    "Rock",  "Aqua",   "Neo",   "Shiver",
                                         "Ripple", "Dark",  "Ribbon", "Dedede", "Waddle", "Adeleine", "Crystal", "Tomato",
                                         "Cutter", "Spark", "Bomb",  "Needle", "Ice",   "Burning", "Stone", "Halberd"};
    const uint64_t t = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count()) ^
                       static_cast<uint64_t>(std::chrono::system_clock::now().time_since_epoch().count());
    Rng r{t};
    const size_t n = sizeof(kWords) / sizeof(kWords[0]);
    return std::string(kWords[r.below(n)]) + kWords[r.below(n)] + std::to_string(r.range(100, 999));
}

bool rando_generate(const std::string& seed_text, const RandoOptions& options, RandoSeed& out, std::string& why) {
    const std::string text = seed_text.empty() ? std::string("0") : seed_text;
    const std::string opts = options_text(options);
    const uint64_t base = fnv1a(opts, fnv1a(text));
    Generator* done = nullptr;
    std::vector<std::unique_ptr<Generator>> tries;
    for (int attempt = 0; attempt < 50 && !done; attempt++) {
        tries.push_back(std::make_unique<Generator>(options, base + static_cast<uint64_t>(attempt) * 0x632BE59BD9B4E019ull));
        if (tries.back()->run()) done = tries.back().get();
        else why = tries.back()->why;
    }
    if (!done) {
        why = "couldn't make a seed with these options (" + why + ")";
        return false;
    }
    const Generator& g = *done;
    char hash[16];
    snprintf(hash, sizeof(hash), "%08X", static_cast<unsigned>(fnv1a(opts) & 0xFFFFFFFF));
    out.key = "rando_" + sanitize(text) + "_" + hash;

    // Slot data, as the APWorld's fill_slot_data.
    nlohmann::json levels = nlohmann::json::object();
    for (int w = 0; w < kWorlds; w++) {
        nlohmann::json list = nlohmann::json::array();
        for (int s = 0; s < kSlots[w]; s++) list.push_back(g.levels[w][s]);
        levels[std::to_string(w + 1)] = list;
    }
    int flavor = options.flavor;
    if (flavor < 0) {
        Rng r{base ^ 0xF1A7};
        flavor = kFlavorPresets[r.below(sizeof(kFlavorPresets) / sizeof(kFlavorPresets[0]))].id;
    }
    nlohmann::json placements = nlohmann::json::object();
    for (const auto& [loc, it] : g.placed) placements[std::to_string(loc)] = it.id;
    out.slot_data = {
        {"goal_speed", options.goal_speed},
        {"split_power_combos", options.split_power_combos ? 1 : 0},
        {"kirby_flavor_preset", flavor},
        {"player_levels", levels},
        {"required_crystals", g.required},
        {"boss_requirements", std::vector<int>(g.boss_req, g.boss_req + kWorlds)},
        {"halberd_consumables",
         (options.consumables[0] ? 1 : 0) | (options.consumables[1] ? 2 : 0) | (options.consumables[2] ? 4 : 0)},
        {"rando_seed", text},
        {"rando_options", rando_options_to_json(options)},
        {"rando_placements", placements},
    };

    // The spoiler log.
    std::ostringstream s;
    s << "HALBERD Archipelago randomizer spoiler log\n";
    s << "Kirby 64 - The Crystal Shards (logic: Silvris's APWorld v0.4.0)\n\n";
    s << "Seed:                 " << text << "\n";
    s << "Goal:                 " << kGoalText[options.goal_speed] << "\n";
    s << "Split Power Combos:   " << (options.split_power_combos ? "yes" : "no") << "\n";
    s << "Stage shuffle:        " << kStageShuffleText[options.stage_shuffle] << "\n";
    s << "Boss shuffle:         " << kBossShuffleText[options.boss_shuffle] << "\n";
    s << "Crystal Shards:       " << g.required << " needed\n";
    s << "Consumable checks:    " << (options.consumables[0] ? "1-Ups " : "") << (options.consumables[1] ? "Food " : "")
      << (options.consumables[2] ? "Stars" : "")
      << (!options.consumables[0] && !options.consumables[1] && !options.consumables[2] ? "none" : "") << "\n";
    s << "Locations:            " << g.locations.size() << "\n\n";
    s << "Boss requirements (Crystal Shards):\n";
    for (int w = 0; w < kWorlds; w++) s << "  " << kWorldNames[w] << ": " << g.boss_req[w] << "\n";
    s << "  Dark Star: " << g.boss_req[5] << ", and Waddle Dee, Adeleine and King Dedede\n\n";
    s << "Level layout:\n";
    for (int w = 0; w < kWorlds; w++) {
        for (int st = 0; st < kSlots[w]; st++) {
            const bool boss = st == kSlots[w] - 1;
            s << "  " << kWorldNames[w] << " " << (boss ? std::string("boss") : std::to_string(st + 1)) << ": "
              << level_name(g.levels[w][st]) << "\n";
        }
    }
    s << "\nPlaythrough (progression items, in the order they can be reached):\n";
    int n = 1;
    for (const std::vector<int>& sphere : g.spheres()) {
        s << "  Step " << n++ << ":\n";
        for (int loc : sphere) {
            s << "    " << local_location_name(loc) << ": " << local_item_name(g.placed.at(loc).id) << "\n";
        }
    }
    s << "\nAll locations:\n";
    for (const LocationInfo& l : kLocations) {
        auto it = g.placed.find(l.id);
        if (it == g.placed.end()) continue;
        s << "  " << l.name << ": " << local_item_name(it->second.id)
          << (it->second.id == kItemShard && !it->second.progression ? " (extra)" : "") << "\n";
    }
    out.spoiler = s.str();
    return true;
}

LogicView logic_view(const nlohmann::json& sd, const std::vector<int64_t>& items) {
    LogicView v;
    RandoOptions o;
    Generator g(o, 0);
    g.make_levels();
    LogicState s;
    try {
        if (sd.is_object()) {
            if (sd.contains("player_levels") && sd["player_levels"].is_object()) {
                for (int w = 0; w < kWorlds; w++) {
                    const std::string key = std::to_string(w + 1);
                    if (!sd["player_levels"].contains(key)) continue;
                    const nlohmann::json& list = sd["player_levels"][key];
                    for (int i = 0; i < kSlots[w] && i < static_cast<int>(list.size()); i++) {
                        const int id = list[static_cast<size_t>(i)].get<int>();
                        if (i < kSlots[w] - 1 && (id < 1 || id > 0x16)) continue;
                        g.levels[w][i] = id;
                    }
                }
            }
            if (sd.contains("boss_requirements") && sd["boss_requirements"].is_array()) {
                for (size_t w = 0; w < kWorlds && w < sd["boss_requirements"].size(); w++) {
                    g.boss_req[w] = sd["boss_requirements"][w].get<int>();
                }
            }
            if (sd.contains("split_power_combos")) {
                const nlohmann::json& split = sd["split_power_combos"];
                s.split = split.is_boolean() ? split.get<bool>() : split.get<int>() != 0;
            }
        }
    } catch (const std::exception&) {
    }
    int spot[0x17] = {};
    for (int w = 0; w < kWorlds; w++) {
        v.boss_req[w] = g.boss_req[w];
        for (int i = 0; i < kSlots[w] - 1; i++) {
            g.stage_world[g.levels[w][i]] = w;
            spot[g.levels[w][i]] = i;
            v.shuffled |= g.levels[w][i] != kDefaultLevels[w][i];
        }
    }
    for (int64_t id : items) Generator::collect(s, PoolItem{static_cast<int>(id), true});
    g.events(s);
    v.dark_star = g.world_open(s, 6);
    for (const LocationInfo& l : kLocations) {
        LogicLocation out;
        out.id = l.id;
        out.name = l.name;
        out.kind = l.kind;
        out.stage = l.stage;
        out.spot_world = g.world_of(l);
        out.spot_stage = l.stage >= 1 && l.stage <= 0x16 ? spot[l.stage] : -1;
        out.reachable = g.reachable(s, l.id);
        v.locations.push_back(std::move(out));
    }
    return v;
}

// ------------------------------------------------------------ the menu

// A spoiler log's file name: local date and time first (so they sort by when
// they were made), then the seed's key.
std::string spoiler_name(const std::string& key) {
    const std::time_t now = std::time(nullptr);
    std::tm t{};
#ifdef _WIN32
    localtime_s(&t, &now);
#else
    localtime_r(&now, &t);
#endif
    char when[32];
    std::strftime(when, sizeof(when), "%Y-%m-%d %H-%M-%S", &t);
    return std::string(when) + " " + key + ".txt";
}

namespace {

struct Page {
    char seed[64] = "";
    bool loaded = false;
    std::string message;
    bool message_bad = false;
    std::string spoiler_path;
} g_page;

std::filesystem::path spoiler_dir() {
    return halberd::options().data_dir / "archipelago" / "spoilers";
}

bool write_text(const std::filesystem::path& p, const std::string& text) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << text;
    return static_cast<bool>(f);
}

bool write_seed_file(const RandoSeed& seed) {
    const std::filesystem::path p = halberd::options().data_dir / "archipelago" / (seed.key + ".json");
    std::error_code ec;
    if (std::filesystem::exists(p, ec)) {
        // Already made (the same seed and options): keep its progress; only
        // Kirby's color may have changed.
        try {
            nlohmann::json j;
            {
                std::ifstream in(p, std::ios::binary);
                j = nlohmann::json::parse(in);
            }
            j["slot_data"]["kirby_flavor_preset"] = seed.slot_data["kirby_flavor_preset"];
            std::ofstream f(p, std::ios::binary | std::ios::trunc);
            f << j.dump(2);
            return static_cast<bool>(f);
        } catch (const std::exception&) {
            return false;
        }
    }
    nlohmann::json j = {
        {"slot_data", seed.slot_data}, {"items", nlohmann::json::array()}, {"done", nlohmann::json::array()},
        {"pending", nlohmann::json::array()}, {"applied", 0}, {"goal", false}, {"order", nlohmann::json::array()},
    };
    std::filesystem::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << j.dump(2);
    return static_cast<bool>(f);
}

void open_folder(const std::filesystem::path& dir) {
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::string url = "file:///" + dir.generic_string();
    SDL_OpenURL(url.c_str());
}

// What an option does, over its name and its control.
void help(bool over_name, const char* text) {
    if (over_name || ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
        if (ImGui::BeginTooltip()) {
            ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
            ImGui::TextUnformatted(text);
            ImGui::PopTextWrapPos();
            ImGui::EndTooltip();
        }
    }
}

bool slider(const char* label, int* v, int lo, int hi, const char* fmt, const char* what) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    const bool over = ImGui::IsItemHovered();
    ImGui::SameLine(ImGui::GetFontSize() * 12.0f);
    ImGui::SetNextItemWidth(-1);
    std::string id = std::string("##") + label;
    const bool changed = ImGui::SliderInt(id.c_str(), v, lo, hi, fmt);
    help(over, what);
    return changed;
}

bool combo_box(const char* label, int* v, const char* const* items, int count, const char* what) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    const bool over = ImGui::IsItemHovered();
    ImGui::SameLine(ImGui::GetFontSize() * 12.0f);
    ImGui::SetNextItemWidth(-1);
    std::string id = std::string("##") + label;
    bool changed = false;
    const bool open = ImGui::BeginCombo(id.c_str(), items[*v]);
    if (!open) help(over, what);
    if (open) {
        for (int i = 0; i < count; i++) {
            if (ImGui::Selectable(items[i], *v == i)) {
                *v = i;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

}  // namespace

void rando_menu_section() {
    Config c = config();
    if (!g_page.loaded) {
        g_page.loaded = true;
        std::snprintf(g_page.seed, sizeof(g_page.seed), "%s", c.rando_seed.c_str());
    }
    RandoOptions& o = c.rando;
    bool changed = false;

    ImGui::SeparatorText("Seed");
    ImGui::TextWrapped("Any text makes a seed: the same text with the same options is always the same seed, so a "
                       "friend can play yours.");
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFontSize() * 6.0f);
    if (ImGui::InputTextWithHint("##rando_seed", "type anything", g_page.seed, sizeof(g_page.seed))) {
        c.rando_seed = g_page.seed;
        changed = true;
    }
    help(false, "The seed's name. Leave it empty to get a random one.");
    ImGui::SameLine();
    if (ImGui::Button("Random", ImVec2(-1, 0))) {
        const std::string t = rando_random_seed_text();
        std::snprintf(g_page.seed, sizeof(g_page.seed), "%s", t.c_str());
        c.rando_seed = t;
        changed = true;
    }

    ImGui::SeparatorText("Options");
    changed |= combo_box("Goal", &o.goal_speed, kGoalText, 2,
                         "Normal: Dark Star opens after all 6 bosses. Fast: as soon as you have the shards and friends. "
                         "Either way you finish by beating Zero-Two.");
    changed |= combo_box("Stage shuffle", &o.stage_shuffle, kStageShuffleText, 3,
                         "Which stage each spot on the planet maps leads to: the usual ones, mixed within each planet, or "
                         "mixed across all planets.");
    changed |= combo_box("Boss shuffle", &o.boss_shuffle, kBossShuffleText, 4,
                         "Which boss waits at the end of each planet. Shuffled: each boss once. Full: any boss, repeats too. "
                         "Singularity: the same boss on every planet.");
    changed |= ImGui::Checkbox("Split Power Combos (each combo is an item of its own)", &o.split_power_combos);
    help(false, "On: you can only make a Power Combo once you've found its own item, and one of its two abilities. "
                "Off: a combo works as soon as you have both of its abilities.");
    changed |= ImGui::Checkbox("Random boss requirements", &o.boss_requirement_random);
    help(false, "On: each boss needs a random number of Crystal Shards, up to its planet's share. "
                "Off: the numbers go up evenly from planet to planet.");
    changed |= slider("Crystal Shards", &o.max_crystals, 5, 72, "%d in the pool",
                      "How many Crystal Shards are hidden in the seed (5 to 72).");
    changed |= slider("Needed", &o.required_crystals, 1, 90, "%d%% of them",
                      "The share of those shards you need for Ripple Star's boss and Dark Star. Higher is a longer game.");
    changed |= slider("Filler", &o.filler_percentage, 0, 100, "%d%% of the rest",
                      "The shards you don't need: this share of them becomes 1-Ups, food and candy instead.");
    ImGui::TextUnformatted("Checks on consumables:");
    help(false, "Pickups that hold an item of the seed too, for more to find.");
    changed |= ImGui::Checkbox("1-Ups", &o.consumables[0]);
    help(false, "Every 1-Up in the stages holds an item.");
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Food", &o.consumables[1]);
    help(false, "Every Maxim Tomato and other food in the stages holds an item.");
    ImGui::SameLine();
    changed |= ImGui::Checkbox("Stars", &o.consumables[2]);
    help(false, "Every small star in the stages holds an item. There are hundreds: a much longer game.");
    {
        int index = 0, id = 0;
        for (int i = 0;; i++) {
            const char* n = flavor_name(i, id);
            if (!n) break;
            if (id == o.flavor) index = i;
        }
        int count = 0;
        for (int unused = 0; flavor_name(count, unused) != nullptr;) count++;
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Kirby's color");
        const bool over = ImGui::IsItemHovered();
        ImGui::SameLine(ImGui::GetFontSize() * 12.0f);
        if (flavor_combo("##rando_flavor", index, count, [](int i, int& preset) { return flavor_name(i, preset); })) {
            flavor_name(index, o.flavor);
            changed = true;
        }
        help(over, "The color Kirby has in the game. Only for looks. Random picks one for the seed.");
    }
    {
        static RandoOptions before;
        static bool can_undo = false;
        if (changed) can_undo = false;
        ImGui::Spacing();
        if (ImGui::Button("Reset options to defaults")) {
            if (rando_options_to_json(o) != rando_options_to_json(RandoOptions{})) {
                before = o;
                can_undo = true;
                o = RandoOptions{};
                changed = true;
            }
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Every option above goes back to its default. The seed text stays.");
        if (can_undo) {
            ImGui::SameLine();
            if (ImGui::Button("Undo reset")) {
                o = before;
                can_undo = false;
                changed = true;
            }
        }
    }
    if (changed) set_config(c);

    ImGui::Spacing();
    if (ImGui::Button("Make this seed and play it")) {
        RandoSeed seed;
        std::string why;
        if (c.rando_seed.empty()) {
            c.rando_seed = rando_random_seed_text();
            std::snprintf(g_page.seed, sizeof(g_page.seed), "%s", c.rando_seed.c_str());
        }
        if (rando_generate(c.rando_seed, c.rando, seed, why) && write_seed_file(seed)) {
            const std::filesystem::path p = spoiler_dir() / spoiler_name(seed.key);
            write_text(p, seed.spoiler);
            g_page.spoiler_path = p.string();
            c.mode = Mode::Randomizer;
            c.rando_key = seed.key;
            set_config(c);
            g_page.message = "Seed \"" + c.rando_seed + "\" is ready. Its spoiler log is saved; restart to play it.";
            g_page.message_bad = false;
        } else {
            g_page.message = why.empty() ? std::string("couldn't save the seed") : why;
            g_page.message_bad = true;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Save spoiler log")) {
        RandoSeed seed;
        std::string why;
        // The seed being played if there is one, else what the page shows.
        const std::string key = c.rando_key;
        bool ok = false;
        if (!key.empty() && run_mode() == Mode::Randomizer) {
            const SeedData d = seed_data();
            if (d.valid && d.slot_data.contains("rando_seed")) {
                // Remade from its seed text and options: the same seed.
                const RandoOptions played = rando_options_from_json(d.slot_data.value("rando_options", nlohmann::json()));
                ok = rando_generate(d.slot_data["rando_seed"].get<std::string>(), played, seed, why) && seed.key == key;
            }
        }
        if (!ok) ok = rando_generate(c.rando_seed, c.rando, seed, why);
        if (ok) {
            const std::filesystem::path p = spoiler_dir() / spoiler_name(seed.key);
            if (write_text(p, seed.spoiler)) {
                g_page.spoiler_path = p.string();
                g_page.message = "Spoiler log saved.";
                g_page.message_bad = false;
            } else {
                g_page.message = "couldn't write " + p.string();
                g_page.message_bad = true;
            }
        } else {
            g_page.message = why;
            g_page.message_bad = true;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Open spoiler folder")) open_folder(spoiler_dir());
    if (!g_page.message.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, g_page.message_bad ? ImVec4(1.0f, 0.45f, 0.45f, 1.0f)
                                                                 : ImVec4(0.55f, 1.0f, 0.6f, 1.0f));
        ImGui::TextWrapped("%s", g_page.message.c_str());
        ImGui::PopStyleColor();
    }
    if (!g_page.spoiler_path.empty()) ImGui::TextWrapped("%s", g_page.spoiler_path.c_str());
}

} // namespace halberd::ap
