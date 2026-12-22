// Copyright (C) 2026 HALBERD contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// halberd-recomp: Archipelago mode, the game side (archipelago.hpp).
//
// What Silvris's APWorld (Kirby 64 - The Crystal Shards, v0.4.0) expects of
// the game, done with HALBERD's hooks instead of its ROM patch
// (k64basepatch.asm); nothing here runs outside Archipelago mode.
//
//  * Copy abilities: Kirby keeps a swallowed ability only once its item (or,
//    for a Power Combo, both abilities' items -- or the combo's own item
//    with split_power_combos) has been received. func_8011E190 hands the
//    swallowed ability to Kirby; a locked one is cleared first, as the
//    patch's CopyAbilityBlocker does.
//
//  * Unlocks. The game normally derives every stage's state from how far
//    the file has got (func_800B94FC: worlds before the current one cleared,
//    stages before the current one cleared, the current one open). Here the
//    states are written from the seed instead:
//      a world is open once the boss of the one before it is beaten;
//      in an open world every stage is open, cleared once its check is done;
//      the boss opens when enough Crystal Shards have been RECEIVED
//      (slot data boss_requirements);
//      Dark Star opens with all three friends and the shards the last
//      requirement asks for -- and, unless goal_speed is fast, Miracle
//      Matter beaten.
//    The planet select's last planet (func_8015874C_ovl4) follows the same
//    rule, and savePercentComplete reads 100 exactly when Dark Star is open
//    (the game opens it after Miracle Matter at 100%).
//
//  * Checks: a stage cleared (the location is the stage at that spot of the
//    map, slot data player_levels), each Crystal Shard picked up (the
//    actual stage's, as the game records it), a boss beaten (the world's
//    boss location, whichever boss is there), Zero-Two beaten (the goal).
//
//  * Stage shuffle: when a stage starts, the map's choice (D_800D6B98,
//    D_800D6B9C) becomes the stage player_levels puts there; afterwards the
//    game is handed back the map's choice, so it goes on from the right spot.
//
//  * Items: the state ones (abilities, friends, shards) are read from the
//    whole item list whenever needed; one-off ones (1-Up, Maxim Tomato,
//    food, Invincibility Candy, small star) are given in a level, once each
//    (ap_state remembers how many were given).
//
//  * Consumables (options: 1-Ups, food, stars): one of those kinds touched
//    or swallowed is the check of its spot (the base patch's table: the
//    stage, area and spawn index), and does nothing else.
//
//  * Friends: Waddle Dee, Adeleine and King Dedede help in their scenes
//    (ovl19) only once their item is in; until then they're hidden there and
//    a "no" sound plays. The planet map shows the friends received.
//
//  * DeathLink: Kirby is crushed (the wall check, as the base patch does).
//
//  * Kirby's color (kirby_flavor_preset): the ROM's palettes at boot.
//
// Game addresses are from the decomp's symbols (recomp/symbols), names as
// there; the meanings are the decomp's and the APWorld client's.

#include "archipelago/archipelago.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

#include "recomp.h"

#include "archipelago/ap_client.hpp"
#include "halberd.hpp"

namespace halberd::ap {
namespace {

// ---- game RAM

inline uint32_t& word(uint8_t* rdram, uint32_t a) {
    return *reinterpret_cast<uint32_t*>(rdram + (a & 0x00FFFFFC));
}
inline uint8_t& byte_at(uint8_t* rdram, uint32_t a) {
    return rdram[(a & 0x00FFFFFF) ^ 3];
}
inline float float_at(uint8_t* rdram, uint32_t a) {
    float f;
    std::memcpy(&f, &word(rdram, a), 4);
    return f;
}
inline void set_float(uint8_t* rdram, uint32_t a, float f) {
    std::memcpy(&word(rdram, a), &f, 4);
}

constexpr uint32_t kGameState = 0x800BE4F0;       // gGameState
constexpr uint32_t kLevelResult = 0x800BE4F8;     // D_800BE4F8: how the level ended (3 clear, 4 boss, 6 down, 7 final)
constexpr uint32_t kWorld = 0x800BE500;           // D_800BE500: the stage being played: world (0-6)
constexpr uint32_t kStage = 0x800BE504;           // D_800BE504: ... and stage
constexpr uint32_t kRestartStage = 0x800BE530;    // D_800BE530: set with D_800BE504 when a stage is picked
constexpr uint32_t kSaveWorld = 0x800D6B90;       // saveCurrentWorld (1-based, the furthest world)
constexpr uint32_t kSaveLevel = 0x800D6B94;       // saveCurrentLevel (1-based, stages open in it)
constexpr uint32_t kMapWorld = 0x800D6B98;        // D_800D6B98: the world picked on the planet select
constexpr uint32_t kMapStage = 0x800D6B9C;        // D_800D6B9C: the stage picked on the planet's map
constexpr uint32_t kPercent = 0x800D6BA8;         // savePercentComplete
constexpr uint32_t kBossCrystals = 0x800D6BC0;    // D_800D6BC0[8]: a world's boss crystal (by the map's world)
constexpr uint32_t kShardBits = 0x800D6BC8;       // D_800D6BC8[world * 4 + stage]: bit i, shard i
constexpr uint32_t kStageStates = 0x800D6BE0;     // D_800D6BE0[world * 6 + stage]: 0 locked, 1 open, 2 cleared
constexpr uint32_t kLives = 0x800D6E4C;           // gKirbyLives
constexpr uint32_t kHp = 0x800D6E50;              // gKirbyHp (float, 0-6)
constexpr uint32_t kStars = 0x800D6E60;           // small stars (100 = a 1-Up)
constexpr uint32_t kLivesShown = 0x800D6E88;      // the HUD's lives
constexpr uint32_t kHpShown = 0x800D6E8C;         // the HUD's health
constexpr uint32_t kKirbyState = 0x8012E7C0;      // gKirbyState
constexpr uint32_t kCurrentInhale = kKirbyState + 0x94;  // the ability about to be given
constexpr uint32_t kInvincibility = 0x8012E7C9;   // gKirbyState byte: Invincibility Candy

constexpr int kStateInLevel = 15;
constexpr int kStateWorldMenu = 12;

// ---- the seed

constexpr int kWorlds = 6;
constexpr int kRegularStages[kWorlds] = {3, 4, 4, 4, 4, 3};
constexpr int kSlots[kWorlds] = {4, 5, 5, 5, 5, 4};  // with the boss
// The vanilla map: location IDs of each spot (APWorld regions.py default_levels).
constexpr int kDefaultLevels[kWorlds][5] = {
    {0x0001, 0x0002, 0x0003, 0x0200, 0},      {0x0004, 0x0005, 0x0006, 0x0007, 0x0201},
    {0x0008, 0x0009, 0x000A, 0x000B, 0x0202}, {0x000C, 0x000D, 0x000E, 0x000F, 0x0203},
    {0x0010, 0x0011, 0x0012, 0x0013, 0x0204}, {0x0014, 0x0015, 0x0016, 0x0205, 0},
};
constexpr const char* kWorldNames[7] = {"Pop Star", "Rock Star", "Aqua Star", "Neo Star", "Shiver Star", "Ripple Star",
                                        "Dark Star"};

// Items (APWorld items.py).
constexpr int64_t kItemShard = 0x0020, kItemOneUp = 0x0021, kItemTomato = 0x0022, kItemCandy = 0x0023,
                  kItemStar = 0x0024, kItemFoodFirst = 0x0025, kItemFoodLast = 0x0028;
constexpr int64_t kItemWaddleDee = 0x0100, kItemAdeleine = 0x0101, kItemDedede = 0x0102;
constexpr int64_t kItemComboFirst = 0x0200, kItemComboLast = 0x021B;

struct Seed {
    bool valid = false;
    int levels[kWorlds][5] = {};  // location ID at each map spot
    int boss_req[kWorlds] = {};
    bool split_combos = false;
    bool fast_goal = false;
    int shards = 0;
    bool friends[3] = {};
    int consumable_kinds = 0;  // 1 1-Ups, 2 food, 4 stars are checks
    uint64_t abilities = 0;  // bit (ability - 1): Kirby may keep it
    int base_abilities = 0;
    std::vector<int64_t> items;
    std::vector<int> item_players;
};

// The world and stage (0-based) a map location ID is the stage of.
bool stage_of(int location, int& world, int& stage) {
    for (int w = 0; w < kWorlds; w++) {
        for (int s = 0; s < kSlots[w]; s++) {
            if (kDefaultLevels[w][s] == location) {
                world = w;
                stage = s;
                return true;
            }
        }
    }
    return false;
}

// The bit of a Power Combo of base abilities a <= b (1-7): 7 + its index in
// (1,1), (1,2) ... (1,7), (2,2) ... (7,7) -- ability 8 + that index.
int combo_bit(int a, int b) {
    int index = 0;
    for (int i = 1; i <= 7; i++) {
        for (int j = i; j <= 7; j++) {
            if (i == a && j == b) return 7 + index;
            index++;
        }
    }
    return -1;
}

Seed read_seed() {
    Seed seed;
    const SeedData data = seed_data();
    if (!data.valid) return seed;
    const nlohmann::json& sd = data.slot_data;
    for (int w = 0; w < kWorlds; w++) {
        for (int s = 0; s < kSlots[w]; s++) seed.levels[w][s] = kDefaultLevels[w][s];
    }
    try {
        if (sd.contains("player_levels") && sd["player_levels"].is_object()) {
            for (int w = 0; w < kWorlds; w++) {
                const std::string key = std::to_string(w + 1);
                if (!sd["player_levels"].contains(key)) continue;
                const nlohmann::json& list = sd["player_levels"][key];
                for (int s = 0; s < kSlots[w] && s < static_cast<int>(list.size()); s++) {
                    if (list[s].is_number_integer()) seed.levels[w][s] = list[s].get<int>();
                }
            }
        }
        if (sd.contains("boss_requirements") && sd["boss_requirements"].is_array()) {
            for (int w = 0; w < kWorlds && w < static_cast<int>(sd["boss_requirements"].size()); w++) {
                seed.boss_req[w] = sd["boss_requirements"][w].get<int>();
            }
        }
        seed.split_combos = sd.value("split_power_combos", 0) != 0;
        seed.fast_goal = sd.value("goal_speed", 0) != 0;
        seed.consumable_kinds = sd.value("halberd_consumables", 0);
    } catch (const std::exception& e) {
        fprintf(stdout, "[halberd] archipelago: odd slot data (%s)\n", e.what());
    }
    bool base[8] = {};
    for (int64_t it : data.items) {
        if (it == kItemShard) seed.shards++;
        else if (it == kItemWaddleDee) seed.friends[0] = true;
        else if (it == kItemAdeleine) seed.friends[1] = true;
        else if (it == kItemDedede) seed.friends[2] = true;
        else if (it >= 1 && it <= 7) base[it] = true;
        else if (it >= kItemComboFirst && it <= kItemComboLast && seed.split_combos) {
            seed.abilities |= 1ull << (7 + (it - kItemComboFirst));
        }
    }
    for (int a = 1; a <= 7; a++) {
        if (!base[a]) continue;
        seed.base_abilities++;
        seed.abilities |= 1ull << (a - 1);
        if (!seed.split_combos) {
            for (int b = 1; b <= 7; b++) {
                if (base[b]) seed.abilities |= 1ull << combo_bit(std::min(a, b), std::max(a, b));
            }
        }
    }
    seed.items = data.items;
    seed.item_players = data.item_players;
    seed.valid = true;
    return seed;
}

// Cached between updates: rebuilt when the item count or connection changes.
std::mutex g_seed_mutex;
Seed g_seed;
uint64_t g_seed_stamp = ~0ull;

const Seed& seed() {
    // generation() changes with items and slot data; the cache's own item
    // count covers offline play (nothing changes then).
    const uint64_t stamp = generation() * 4 + (status().state == State::Connected ? 1 : 0);
    if (stamp != g_seed_stamp) {
        g_seed_stamp = stamp;
        g_seed = read_seed();
    }
    return g_seed;
}

bool boss_done(const Seed&, int world) {
    return location_done(0x0200 + world);
}

bool world_open(const Seed& s, int world) {
    for (int w = 0; w < world; w++) {
        if (!boss_done(s, w)) return false;
    }
    return true;
}

bool all_friends(const Seed& s) {
    return s.friends[0] && s.friends[1] && s.friends[2];
}

bool dark_star_open(const Seed& s) {
    if (!all_friends(s) || s.shards < s.boss_req[kWorlds - 1]) return false;
    return s.fast_goal || boss_done(s, kWorlds - 1);
}

int last_open_world(const Seed& s) {
    if (dark_star_open(s)) return 6;
    int last = 0;
    for (int w = 1; w < kWorlds; w++) {
        if (world_open(s, w)) last = w;
    }
    return last;
}

// The location of the shard `i` of the stage being played (D_800BE500/504).
int64_t shard_location(int world, int stage, int i) {
    if (world < 0 || world >= kWorlds || stage < 0 || stage >= kRegularStages[world]) return -1;
    const int id = kDefaultLevels[world][stage];
    return 0x0101 + ((id & 0xFF) - 1) * 3 + i;
}

// Write the stage states (and the save's world/level/percent) the seed
// calls for. Game thread.
void sync_progress(uint8_t* rdram, const Seed& s) {
    if (!s.valid) return;
    // Shards the game has recorded (the actual stages'): checks.
    for (int w = 0; w < kWorlds; w++) {
        for (int st = 0; st < kRegularStages[w]; st++) {
            const uint8_t b = byte_at(rdram, kShardBits + w * 4 + st);
            for (int i = 0; i < 3; i++) {
                if (b & (1 << i)) {
                    const int64_t loc = shard_location(w, st, i);
                    if (loc > 0 && !location_done(loc)) mark_location(loc);
                }
            }
        }
    }
    int furthest = 0;
    int open_in_furthest = 1;
    for (int w = 0; w < kWorlds; w++) {
        const bool open = world_open(s, w);
        int open_stages = 0;
        for (int st = 0; st < 6; st++) {
            uint8_t state = 0;
            if (open && st < kSlots[w]) {
                if (st < kRegularStages[w]) {
                    state = location_done(s.levels[w][st]) ? 2 : 1;
                } else if (s.shards >= s.boss_req[w]) {
                    state = boss_done(s, w) ? 2 : 1;
                }
            }
            byte_at(rdram, kStageStates + w * 6 + st) = state;
            if (state != 0) open_stages = st + 1;
        }
        if (open) {
            furthest = w;
            open_in_furthest = std::max(open_stages, 1);
        }
    }
    const bool dark = dark_star_open(s);
    byte_at(rdram, kStageStates + 6 * 6) = dark ? 1 : 0;
    word(rdram, kSaveWorld) = static_cast<uint32_t>(furthest + 1);
    word(rdram, kSaveLevel) = static_cast<uint32_t>(open_in_furthest);
    // After Miracle Matter the game opens Dark Star at 100% (game_tick, case
    // 15/4/5); the planet select is handled by around_last_world.
    const int32_t percent = static_cast<int32_t>(word(rdram, kPercent));
    if (dark) {
        word(rdram, kPercent) = 100;
    } else if (percent >= 100) {
        word(rdram, kPercent) = 99;
    }
}

// ---- one-off items, DeathLink, the tracker key

std::string g_current_level_key;
int g_update_count = 0;

void give_items(uint8_t* rdram, const Seed& s) {
    size_t next = items_applied();
    if (next > s.items.size()) {
        // The server's list is shorter (a different seed's state?): start over.
        next = 0;
    }
    if (next == s.items.size()) return;
    if (static_cast<int32_t>(word(rdram, kGameState)) != kStateInLevel) return;
    if (word(rdram, kHpShown) == 0) return;  // Kirby is down: after he's back
    for (size_t i = next; i < s.items.size(); i++) {
        const int64_t it = s.items[i];
        if (it == kItemOneUp) {
            const int32_t lives = static_cast<int32_t>(word(rdram, kLives));
            word(rdram, kLives) = static_cast<uint32_t>(std::min(lives + 1, 99));
            word(rdram, kLivesShown) = word(rdram, kLives);
        } else if (it == kItemTomato) {
            set_float(rdram, kHp, 6.0f);
            word(rdram, kHpShown) = 6;
        } else if (it >= kItemFoodFirst && it <= kItemFoodLast) {
            const float hp = std::min(std::floor(float_at(rdram, kHp)) + 1.0f, 6.0f);
            set_float(rdram, kHp, hp);
            word(rdram, kHpShown) = static_cast<uint32_t>(hp);
        } else if (it == kItemCandy) {
            byte_at(rdram, kInvincibility) = 1;
        } else if (it == kItemStar) {
            word(rdram, kStars) = word(rdram, kStars) + 1;
        }
    }
    set_items_applied(s.items.size());
}

void update_tracker_key(uint8_t* rdram) {
    const Status st = status();
    if (st.state != State::Connected) return;
    const int32_t gs = static_cast<int32_t>(word(rdram, kGameState));
    std::string value;
    if (gs == kStateWorldMenu) {
        value = std::to_string(word(rdram, kMapWorld)) + "_S";
    } else if (gs == kStateInLevel) {
        value = std::to_string(word(rdram, kWorld)) + "_" + std::to_string(word(rdram, kStage));
    } else {
        return;
    }
    if (value == g_current_level_key) return;
    g_current_level_key = value;
    storage_replace("k64_current_level_" + std::to_string(st.team) + "_" + std::to_string(st.slot), value);
}

std::atomic<bool> g_death_from_link{false};
std::atomic<bool> g_death_pending{false};
std::chrono::steady_clock::time_point g_death_since{};

// For the hooks in game code (no lock there): refreshed each update.
std::atomic<bool> g_playing{false};
std::atomic<int> g_friend_bits{0};   // 1 Waddle Dee, 2 Adeleine, 4 King Dedede
std::atomic<int> g_cons_kinds{0};

void refresh_flags(const Seed& s) {
    const bool on = active() && s.valid;
    g_playing = on;
    g_friend_bits = (s.friends[0] ? 1 : 0) | (s.friends[1] ? 2 : 0) | (s.friends[2] ? 4 : 0);
    g_cons_kinds = s.consumable_kinds;
}

// Friend i (0 Waddle Dee, 1 Adeleine, 2 King Dedede) may help.
bool has_friend(int i) {
    return !g_playing || ((g_friend_bits >> i) & 1) != 0;
}

recomp_func_t* g_play_sound = nullptr;
recomp_func_t* g_func_800AB490 = nullptr;
recomp_func_t* g_func_80122F94 = nullptr;
recomp_func_t* g_func_800FCDC0 = nullptr;  // spawn an entity (test aid)

int32_t call(uint8_t* rdram, const recomp_context* ctx, recomp_func_t* f, uint32_t a0, uint32_t a1 = 0) {
    recomp_context c = *ctx;
    c.r4 = static_cast<gpr>(static_cast<int32_t>(a0));
    c.r5 = static_cast<gpr>(static_cast<int32_t>(a1));
    f(rdram, &c);
    return static_cast<int32_t>(c.r2);
}

// The "can't" sound, at most every 2 s.
void refuse(uint8_t* rdram, const recomp_context* ctx) {
    static std::chrono::steady_clock::time_point last{};
    const auto now = std::chrono::steady_clock::now();
    if (now - last < std::chrono::seconds(2) || g_play_sound == nullptr) return;
    last = now;
    call(rdram, ctx, g_play_sound, 0x26A);
}

constexpr uint32_t kScaleX = 0x800E4550, kScaleY = 0x800E4710, kScaleZ = 0x800E48D0;  // gEntitiesScale*Array

// An object (and those linked to it) drawn at size 0 (the patch's ScaleGObjNone).
void hide_gobj(uint8_t* rdram, uint32_t gobj) {
    for (int n = 0; n < 16 && gobj != 0; n++) {
        const int32_t id = static_cast<int32_t>(word(rdram, gobj));
        if (id <= 0 || id >= 0x70) break;
        set_float(rdram, kScaleX + 4 * id, 0.0f);
        set_float(rdram, kScaleY + 4 * id, 0.0f);
        set_float(rdram, kScaleZ + 4 * id, 0.0f);
        gobj = word(rdram, gobj + 4);
    }
}

inline uint32_t reg(gpr r) {
    return static_cast<uint32_t>(r);
}
inline gpr sreg(uint32_t v) {
    return static_cast<gpr>(static_cast<int32_t>(v));
}
inline uint32_t float_bits(float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    return u;
}

// ---- consumables

constexpr uint32_t kCurrentObj = 0x8004A7C4;  // omCurrentObj
constexpr uint32_t kObjKind = 0x800E7730;     // D_800E7730[id]: 3 an item
constexpr uint32_t kObjType = 0x800E77A0;     // D_800E77A0[id] (u16): 0-4 food, 5 candy, 6 star, 9 1-Up
constexpr uint32_t kObjSpawn = 0x800E76C0;    // D_800E76C0[id]: its index in the area's spawn list
constexpr uint32_t kArea = 0x800BE508;        // D_800BE508: the area of the stage

inline uint16_t half_at(uint8_t* rdram, uint32_t a) {
    return *reinterpret_cast<uint16_t*>(rdram + ((a & 0x00FFFFFE) ^ 2));
}

// The current object, if it's a consumable whose spot is a check: its id and location.
bool consumable_check(uint8_t* rdram, int& id, int64_t& location) {
    if (!g_playing) return false;
    const uint32_t gobj = word(rdram, kCurrentObj);
    if (gobj == 0) return false;
    id = static_cast<int32_t>(word(rdram, gobj));
    if (id < 0 || id >= 0x70) return false;
    if (byte_at(rdram, kObjKind + id) != 3) return false;
    const uint16_t type = half_at(rdram, kObjType + 2 * id);
    const int kinds = g_cons_kinds;
    const bool on = (type < 5 && (kinds & 2)) || (type == 9 && (kinds & 1)) || (type == 6 && (kinds & 4));
    if (!on) return false;
    const uint32_t spawn = byte_at(rdram, kObjSpawn + id);
    if (spawn >= 64) return false;
    const uint32_t offset = word(rdram, kWorld) * 512 + word(rdram, kStage) * 128 + word(rdram, kArea) * 16;
    location = consumable_location(offset, 1ull << spawn);
    return location >= 0;
}

int g_touch_id = -1;         // a checked consumable being touched: its kind, put back after
uint8_t g_touch_kind = 0;
bool g_skip_hp = false;

// ---- DeathLink

bool g_in_crush = false;

bool playing(const Seed& s) {
    return active() && s.valid;
}

} // namespace

// ------------------------------------------------------------ hooks

void game_boot(uint8_t*) {
    static bool done = false;
    if (done) return;
    done = true;
    select_save_file();
    if (active()) {
        const SeedData d = seed_data();
        if (d.valid) apply_flavor(d.slot_data);
    }
}

void test_spawn(uint8_t* rdram, bool in_level);
void copy_icons(uint8_t* rdram, const recomp_context* ctx);

void game_update(uint8_t* rdram, recomp_context* ctx) {
    if (!active()) return;
    // A room joined with no seed save yet: remember it, and restart into it
    // at once while no file is open (the title or the file select).
    {
        const std::string key = connected_save_key();
        if (!key.empty() && active_save_key().empty()) {
            Config c = config();
            if (c.save_key != key) {
                c.save_key = key;
                set_config(c);
                if (static_cast<int32_t>(word(rdram, kGameState)) <= 10) {
                    fprintf(stdout, "[halberd] archipelago: first seed %s, restarting into its save\n", key.c_str());
                    fflush(stdout);
                    halberd::request_restart();
                }
            }
        }
    }
    if (++g_update_count % 6 != 0) return;  // ten times a second is plenty
    state_frame();
    std::lock_guard lock{g_seed_mutex};
    const Seed& s = seed();
    refresh_flags(s);
    if (!playing(s)) return;
    give_items(rdram, s);
    update_tracker_key(rdram);
    // DeathLink from someone else: Kirby is crushed (in a level, while up;
    // around_collision does it).
    const bool in_level = static_cast<int32_t>(word(rdram, kGameState)) == kStateInLevel && word(rdram, kHpShown) != 0;
    if (in_level) copy_icons(rdram, ctx);
    test_spawn(rdram, in_level);
    std::string source, cause;
    if (!g_death_pending && in_level && take_death(source, cause)) {
        g_death_pending = true;
        g_death_since = std::chrono::steady_clock::now();
        fprintf(stdout, "[halberd] archipelago: DeathLink from %s\n", source.c_str());
        fflush(stdout);
    }
    if (g_death_pending && in_level && std::chrono::steady_clock::now() - g_death_since > std::chrono::seconds(3)) {
        // The crush didn't come (Kirby somewhere it isn't checked): his health then.
        fprintf(stdout, "[halberd] archipelago: DeathLink: no crush check came; health to 0\n");
        fflush(stdout);
        g_death_pending = false;
        g_death_from_link = true;
        set_float(rdram, kHp, 0.0f);
        word(rdram, kHpShown) = 0;
    }
}

void around_level_run(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original,
                      void (*inner)(uint8_t*, recomp_context*, recomp_func_t*)) {
    Seed s;
    {
        std::lock_guard lock{g_seed_mutex};
        s = seed();
    }
    const bool on = playing(s);
    const int map_world = static_cast<int>(word(rdram, kMapWorld));
    const int map_stage = static_cast<int>(word(rdram, kMapStage));
    if (on && map_world >= 0 && map_world < kWorlds && map_stage >= 0 && map_stage < kSlots[map_world] &&
        static_cast<int>(word(rdram, kWorld)) == map_world && static_cast<int>(word(rdram, kStage)) == map_stage) {
        // The stage the seed puts at this spot of the map.
        int w = map_world, st = map_stage;
        int location = s.levels[map_world][map_stage];
        if (location >= 0x0200 && location <= 0x0205) {
            w = location - 0x0200;  // a boss: that world's boss stage
            st = kSlots[w] - 1;
        } else if (!stage_of(location, w, st)) {
            w = map_world;
            st = map_stage;
        }
        if (w != map_world || st != map_stage) {
            word(rdram, kWorld) = static_cast<uint32_t>(w);
            word(rdram, kStage) = static_cast<uint32_t>(st);
            word(rdram, kRestartStage) = static_cast<uint32_t>(st);
            fprintf(stdout, "[halberd] archipelago: map %d-%d plays %d-%d\n", map_world + 1, map_stage + 1, w + 1, st + 1);
            fflush(stdout);
        }
    }
    inner(rdram, ctx, original);
    if (!on) return;
    const int32_t result = static_cast<int32_t>(word(rdram, kLevelResult));
    fprintf(stdout, "[halberd] archipelago: level %d-%d ended (%d)\n", map_world + 1, map_stage + 1, result);
    fflush(stdout);
    const int played_world = static_cast<int>(word(rdram, kWorld));
    if (result == 3 && map_world >= 0 && map_world < kWorlds && map_stage >= 0 && map_stage < kRegularStages[map_world]) {
        mark_location(s.levels[map_world][map_stage]);
    } else if (result == 4 && map_world >= 0 && map_world < kWorlds) {
        mark_location(0x0200 + map_world);
        byte_at(rdram, kBossCrystals + map_world) = 1;
    } else if (result == 7) {
        mark_goal();
    } else if (result == 6) {
        if (!g_death_from_link.exchange(false)) {
            const Config c = config();
            const int w = std::clamp(played_world, 0, 6);
            send_death(c.slot + " fell on " + kWorldNames[w] + ".");
        }
    }
    if (result != 6 && map_world >= 0 && map_world <= 6) {
        // Back to the map's choice: game_tick goes on from there (the boss
        // world's special cases, the next stage, the planet's map).
        word(rdram, kWorld) = static_cast<uint32_t>(map_world);
        word(rdram, kStage) = static_cast<uint32_t>(map_stage);
    }
    std::lock_guard lock{g_seed_mutex};
    const Seed& now = seed();
    sync_progress(rdram, now);
    // A boss beaten for the first time opens the next planet: let game_tick
    // see the world before it (it then moves the file on and flies Kirby to
    // the new planet, as after any first boss win).
    if (result == 4 && map_world >= 0 && map_world < kWorlds - 1 &&
        static_cast<int>(word(rdram, kSaveWorld)) == map_world + 2) {
        word(rdram, kSaveWorld) = static_cast<uint32_t>(map_world + 1);
    }
}

void around_inhale_apply(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original) {
    Seed s;
    {
        std::lock_guard lock{g_seed_mutex};
        s = seed();
    }
    if (playing(s)) {
        const uint32_t ability = word(rdram, kCurrentInhale);
        if (ability >= 1 && ability <= 35 && !(s.abilities & (1ull << (ability - 1)))) {
            word(rdram, kCurrentInhale) = 0;  // not received yet: Kirby gets nothing
        }
    }
    original(rdram, ctx);
}

void around_stage_states(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original) {
    std::lock_guard lock{g_seed_mutex};
    const Seed& s = seed();
    if (playing(s)) {
        sync_progress(rdram, s);
        return;
    }
    original(rdram, ctx);
}

void around_last_world(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original) {
    std::lock_guard lock{g_seed_mutex};
    const Seed& s = seed();
    if (playing(s)) {
        ctx->r2 = last_open_world(s);
        return;
    }
    original(rdram, ctx);
}

void menu_entered(uint8_t* rdram) {
    std::lock_guard lock{g_seed_mutex};
    const Seed& s = seed();
    if (playing(s)) sync_progress(rdram, s);
}

void around_stage_shard(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original) {
    // func_80153294_ovl4(world, stage, i): the map's shard marks. With stage
    // shuffle, those of the stage at that spot.
    {
        std::lock_guard lock{g_seed_mutex};
        const Seed& s = seed();
        const int w = static_cast<int>(ctx->r4), st = static_cast<int>(ctx->r5);
        if (playing(s) && w >= 0 && w < kWorlds && st >= 0 && st < kRegularStages[w]) {
            int aw = w, as = st;
            if (stage_of(s.levels[w][st], aw, as) && as < kRegularStages[aw]) {
                ctx->r4 = aw;
                ctx->r5 = as;
            }
        }
    }
    original(rdram, ctx);
}

void entry_shard_taken(uint8_t* rdram, recomp_context* ctx) {
    // func_800B9CB4(fileNum, shard): shard % 3 of the stage being played.
    if (!active()) return;
    const int i = static_cast<int>(static_cast<int32_t>(ctx->r5) % 3);
    const int64_t loc =
        shard_location(static_cast<int>(word(rdram, kWorld)), static_cast<int>(word(rdram, kStage)), i);
    if (loc > 0) mark_location(loc);
}

// ------------------------------------------------------------ items shown in the game

// Free RAM above the game's 4 MB heap (it ends at 0x80400000; the recomp's
// RDRAM is 8 MB): HALBERD's own display lists and a scratch stack.
constexpr uint32_t kScratch = 0x80780000;
constexpr uint32_t kScratchStack = 0x807F0000;  // grows down from here
constexpr uint32_t kItemModels = 0x801C3030;    // D_801C3030_ovl7: each item type's model (kind 3)
constexpr uint32_t kShardSave = 0x800E91E0;     // ((s32 *) &D_800E9020[0x70])[id]: a shard's number

// The model of an item of ours, or 0 when the game has none for it.
uint32_t model_for_item(int64_t item) {
    switch (item) {
        case 0x20: return 0x100CC;  // Crystal Shard
        case 0x21: return 0x100D1;  // 1-Up
        case 0x22: return 0x100C5;  // Maxim Tomato
        case 0x23: return 0x100C6;  // Invincibility Candy
        case 0x24: return 0x100CB;  // Small Star
        case 0x25: return 0x100CA;  // Ice Cream (item type 4)
        case 0x26: return 0x100C8;  // Cake (type 2)
        case 0x27: return 0x100C7;  // Sandwich (type 1)
        case 0x28: return 0x100C9;  // Meat (type 3)
        default: return 0;  // abilities, Power Combos, friends: the game has no object for them
    }
}

// The location of the item object being set up (a shard, or a consumable
// spot that is a check), or -1.
int64_t item_object_location(uint8_t* rdram, int id, uint16_t type) {
    if (type == 7) {
        const int i = static_cast<int>(static_cast<int32_t>(word(rdram, kShardSave + 4 * id)) % 3);
        return shard_location(static_cast<int>(word(rdram, kWorld)), static_cast<int>(word(rdram, kStage)), i);
    }
    if (type < 5 || type == 6 || type == 9) {
        const uint32_t spawn = byte_at(rdram, kObjSpawn + id);
        if (spawn >= 64) return -1;
        const uint32_t offset = word(rdram, kWorld) * 512 + word(rdram, kStage) * 128 + word(rdram, kArea) * 16;
        return consumable_location(offset, 1ull << spawn);
    }
    return -1;
}

// ---- Archipelago's logo: six coloured discs in a ring, each with a white
// rim, as an F3DEX2 display list of HALBERD's own (vertex colours, no
// texture), drawn in place of the item's model.

constexpr uint32_t kLogoDL = kScratch;               // the display list
constexpr uint32_t kLogoVerts = kScratch + 0x1000;   // its vertices
constexpr uint32_t kEmptyDL = kScratch + 0x0FF0;     // a list that draws nothing
constexpr uint32_t kLogoPayload = kScratch + 0x0FC0;  // {1, logo}, {4, 0}: for models whose nodes hold
constexpr uint32_t kEmptyPayload = kScratch + 0x0FE0; // {4, 0}            payload lists (render type D)

void put_vertex(uint8_t* rdram, uint32_t at, float x, float y, float z, uint32_t rgba) {
    auto s16 = [](float v) { return static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(std::lround(v)))); };
    word(rdram, at + 0) = (s16(x) << 16) | s16(y);
    word(rdram, at + 4) = s16(z) << 16;  // flag 0
    word(rdram, at + 8) = 0;             // s, t
    word(rdram, at + 12) = rgba;         // colour, or the normal (x, y, z) when lit
}

// Six spheres in a ring (Archipelago's logo in 3D), lit by the game's
// lights: each vertex carries its normal, and the colour is the sphere's
// primitive colour times the light.
void build_logo(uint8_t* rdram) {
    static const uint32_t kColors[6] = {0xF08A96, 0x96E696, 0xE696F0, 0xF5AA82, 0x8C9BEB, 0xF5E68C};  // top, then clockwise
    static const float kAngles[6] = {90.0f, 30.0f, -30.0f, -90.0f, -150.0f, 150.0f};
    constexpr float kRing = 14.5f, kRadius = 8.0f, kCenterY = 26.0f;
    constexpr int kSegments = 10;                                  // around
    static const float kLatitudes[3] = {-50.0f, 0.0f, 50.0f};      // rings between the poles
    constexpr float kPi = 3.14159265f;
    uint32_t dl = kLogoDL;
    auto cmd = [&](uint32_t w0, uint32_t w1) {
        word(rdram, dl) = w0;
        word(rdram, dl + 4) = w1;
        dl += 8;
    };
    cmd(0xE7000000, 0);                    // pipe sync
    cmd(0xD7000000, 0);                    // texture off
    cmd(0xFC327E64, 0xFFFFFDFE);           // combine: primitive colour x shade (both cycles)
    cmd(0xE200001C, 0x00552078);           // render mode: AA, z-buffered, opaque
    // Geometry: z-buffer, shade, smooth, lighting, back faces culled.
    const uint32_t clear = 0x00000200 | 0x00010000 | 0x00040000 | 0x00080000;  // cull front, fog, texgen
    const uint32_t set = 0x00000001 | 0x00000004 | 0x00000400 | 0x00020000 | 0x00200000;
    cmd(0xD9000000 | (~clear & 0x00FFFFFF), set);
    auto normal = [](float nx, float ny, float nz) {
        auto b = [](float v) { return static_cast<uint32_t>(static_cast<uint8_t>(static_cast<int8_t>(std::lround(v * 127.0f)))); };
        return (b(nx) << 24) | (b(ny) << 16) | (b(nz) << 8) | 0xFF;
    };
    uint32_t v = kLogoVerts;
    for (int d = 0; d < 6; d++) {
        const float a = kAngles[d] * kPi / 180.0f;
        const float cx = kRing * std::cos(a), cy = kCenterY + kRing * std::sin(a);
        const uint32_t first = v;
        // 0: bottom pole, 1..30: three rings of 10, 31: top pole.
        put_vertex(rdram, v, cx, cy - kRadius, 0.0f, normal(0, -1, 0));
        v += 16;
        for (float lat : kLatitudes) {
            const float la = lat * kPi / 180.0f;
            for (int i = 0; i < kSegments; i++) {
                const float lo = 2.0f * kPi * i / kSegments;
                const float nx = std::cos(la) * std::cos(lo), ny = std::sin(la), nz = std::cos(la) * std::sin(lo);
                put_vertex(rdram, v, cx + kRadius * nx, cy + kRadius * ny, kRadius * nz, normal(nx, ny, nz));
                v += 16;
            }
        }
        put_vertex(rdram, v, cx, cy + kRadius, 0.0f, normal(0, 1, 0));
        v += 16;
        const uint32_t c = kColors[d];
        cmd(0xFA000000, (c << 8) | 0xFF);  // primitive colour
        cmd(0x01000000 | (32u << 12) | (32u << 1), first);  // load the 32 vertices at 0
        auto ring = [](int r, int i) { return static_cast<uint32_t>(1 + r * kSegments + ((i % kSegments) + kSegments) % kSegments); };
        std::vector<std::array<uint32_t, 3>> tris;
        for (int i = 0; i < kSegments; i++) {
            // Counter-clockwise seen from outside (the front faces).
            tris.push_back({0u, ring(0, i), ring(0, i + 1)});                       // bottom cap
            tris.push_back({31u, ring(2, i + 1), ring(2, i)});                      // top cap
            for (int r = 0; r < 2; r++) {
                tris.push_back({ring(r, i), ring(r + 1, i + 1), ring(r, i + 1)});
                tris.push_back({ring(r, i), ring(r + 1, i), ring(r + 1, i + 1)});
            }
        }
        for (size_t t = 0; t < tris.size(); t += 2) {
            const auto& p = tris[t];
            const auto& q = tris[t + 1];
            cmd(0x06000000 | ((p[0] * 2) << 16) | ((p[1] * 2) << 8) | (p[2] * 2),
                ((q[0] * 2) << 16) | ((q[1] * 2) << 8) | (q[2] * 2));
        }
    }
    cmd(0xE7000000, 0);
    cmd(0xDF000000, 0);  // end
    word(rdram, kEmptyDL) = 0xDF000000;
    word(rdram, kEmptyDL + 4) = 0;
    word(rdram, kLogoPayload + 0) = 1;
    word(rdram, kLogoPayload + 4) = kLogoDL;
    word(rdram, kLogoPayload + 8) = 4;
    word(rdram, kLogoPayload + 12) = 0;
    word(rdram, kEmptyPayload + 0) = 4;
    word(rdram, kEmptyPayload + 4) = 0;
}

// The model's display lists: `dl` (or its payload list) in the first,
// nothing in the rest.
void show_model(uint8_t* rdram, uint32_t gobj, uint32_t dl, uint32_t payload) {
    // The lists for the other nodes (drawing nothing).
    word(rdram, kEmptyDL) = 0xDF000000;
    word(rdram, kEmptyDL + 4) = 0;
    word(rdram, kEmptyPayload + 0) = 4;
    word(rdram, kEmptyPayload + 4) = 0;
    uint32_t stack[32];
    int n = 0;
    const uint32_t root = word(rdram, gobj + 0x3C);
    if (root) stack[n++] = root;
    bool placed = false;
    for (int guard = 0; n > 0 && guard < 64; guard++) {
        const uint32_t d = stack[--n];
        const uint32_t data = word(rdram, d + 0x50);
        if (data != 0) {
            // A display list (a segment address, or a GBI command first), or a
            // payload list of {kind, display list} ending in kind 4.
            const bool in_ram = (data & 0xFF800000) == 0x80000000;
            const bool is_payload = in_ram && word(rdram, data) < 0x10;
            if (is_payload) {
                word(rdram, d + 0x50) = placed ? kEmptyPayload : payload;
            } else {
                word(rdram, d + 0x50) = placed ? kEmptyDL : dl;
            }
            placed = true;
        }
        const uint32_t next = word(rdram, d + 0x08), child = word(rdram, d + 0x10);
        if (next && n < 31) stack[n++] = next;
        if (child && n < 31) stack[n++] = child;
    }
}

void show_logo(uint8_t* rdram, uint32_t gobj) {
    build_logo(rdram);
    show_model(rdram, gobj, kLogoDL, kLogoPayload);
}

// ---- Copy abilities and Power Combos: a small 3D tile with the ability's
// HUD icon on both faces (two icons side by side for a combo) and its
// colour round the edges, lit by the game's lights.

recomp_func_t* g_load_image = nullptr;  // func_800A8BAC: an image (bank << 16 | index) -> its data
constexpr uint32_t kIconSlots = kScratch + 0x10000;  // 35 slots of 0x2000: texture, vertices, list, payload
constexpr uint32_t kHudIcons[8] = {0x500F1, 0x500F2, 0x500F3, 0x500F8, 0x500F4, 0x500F5, 0x500F6, 0x500F7};  // D_800D5310 (theme 0)
bool g_icon_built[35] = {};
constexpr uint32_t kIconCopies = kScratch + 0x60000;  // the 7 icons (24 x 32 RGBA16 each), copied at a level's start
bool g_icons_copied = false;

// Lit vertex: position, texture coordinate (pixels) and normal.
void put_lit_vertex(uint8_t* rdram, uint32_t at, float x, float y, float z, float s, float t, float nx, float ny,
                    float nz) {
    auto s16 = [](float v) { return static_cast<uint32_t>(static_cast<uint16_t>(static_cast<int16_t>(std::lround(v)))); };
    auto b = [](float v) { return static_cast<uint32_t>(static_cast<uint8_t>(static_cast<int8_t>(std::lround(v * 127.0f)))); };
    word(rdram, at + 0) = (s16(x) << 16) | s16(y);
    word(rdram, at + 4) = s16(z) << 16;
    word(rdram, at + 8) = (s16(s * 32.0f) << 16) | s16(t * 32.0f);
    word(rdram, at + 12) = (b(nx) << 24) | (b(ny) << 16) | (b(nz) << 8) | 0xFF;
}

// The tile for ability a (1-7), or the combo of a and b; its payload list,
// or 0 when the icons can't be had.
// The HUD's ability icons, copied once (from the game update, outside any
// object's set-up: loading an image there can evict what the object uses).
void copy_icons(uint8_t* rdram, const recomp_context* ctx) {
    if (g_icons_copied || g_load_image == nullptr) return;
    for (int a = 1; a <= 7; a++) {
        const uint32_t img = static_cast<uint32_t>(call(rdram, ctx, g_load_image, kHudIcons[a]));
        if ((img & 0xFF800000) != 0x80000000) return;
        // 24 x 32 RGBA16; the white background (reached from the edges) made
        // see-through, so only the icon's shape is left.
        uint16_t px[32][24];
        for (int y = 0; y < 32; y++) {
            for (int x = 0; x < 24; x += 2) {
                const uint32_t w = word(rdram, img + 0x10 + y * 48 + x * 2);
                px[y][x] = static_cast<uint16_t>(w >> 16);
                px[y][x + 1] = static_cast<uint16_t>(w);
            }
        }
        auto whitish = [](uint16_t v) { return ((v >> 11) & 31) >= 25 && ((v >> 6) & 31) >= 25 && ((v >> 1) & 31) >= 25; };
        bool seen[32][24] = {};
        std::vector<std::pair<int, int>> todo;
        for (int y = 0; y < 32; y++) {
            for (int x = 0; x < 24; x++) {
                if ((y == 0 || y == 31 || x == 0 || x == 23) && whitish(px[y][x])) todo.push_back({x, y});
            }
        }
        while (!todo.empty()) {
            auto [x, y] = todo.back();
            todo.pop_back();
            if (x < 0 || y < 0 || x >= 24 || y >= 32 || seen[y][x] || !whitish(px[y][x])) continue;
            seen[y][x] = true;
            px[y][x] = 0;  // transparent
            todo.push_back({x + 1, y});
            todo.push_back({x - 1, y});
            todo.push_back({x, y + 1});
            todo.push_back({x, y - 1});
        }
        for (int y = 0; y < 32; y++) {
            for (int x = 0; x < 24; x += 2) {
                word(rdram, kIconCopies + 0x600 * (a - 1) + y * 48 + x * 2) = (static_cast<uint32_t>(px[y][x]) << 16) | px[y][x + 1];
            }
        }
    }
    g_icons_copied = true;
    if (const char* path = std::getenv("HALBERD_TEST_DUMP_ICONS")) {  // test aid: the raw icons (big-endian RGBA16)
        if (FILE* f = std::fopen(path, "wb")) {
            for (uint32_t i = 0; i < 7 * 0x600; i += 4) {
                const uint32_t w = word(rdram, kIconCopies + i);
                const uint8_t b[4] = {static_cast<uint8_t>(w >> 24), static_cast<uint8_t>(w >> 16), static_cast<uint8_t>(w >> 8),
                                      static_cast<uint8_t>(w)};
                std::fwrite(b, 1, 4, f);
            }
            std::fclose(f);
        }
    }
}

uint32_t icon_tile(uint8_t* rdram, const recomp_context* ctx, int a, int b) {
    const int slot = b == 0 ? a - 1 : 7 + [&] {
        int k = 0;
        for (int x = 1; x <= 7; x++) {
            for (int y = x; y <= 7; y++) {
                if (x == a && y == b) return k;
                k++;
            }
        }
        return 0;
    }();
    const uint32_t base = kIconSlots + 0x2000 * static_cast<uint32_t>(slot);
    const uint32_t tex = base, verts = base + 0xC00, list = base + 0xE00, payload = base + 0x1F00;
    if (g_icon_built[slot]) return payload;
    if (!g_icons_copied) return 0;
    const int width = b == 0 ? 24 : 48;  // pixels
    // The icons (24 x 32, RGBA16, after a 16-byte header) into the texture.
    const int icons[2] = {a, b};
    for (int half = 0; half < (b == 0 ? 1 : 2); half++) {
        const uint32_t img = kIconCopies + 0x600 * static_cast<uint32_t>(icons[half] - 1);
        for (int row = 0; row < 32; row++) {
            for (int w = 0; w < 12; w++) {
                word(rdram, tex + row * width * 2 + half * 48 + w * 4) = word(rdram, img + row * 48 + w * 4);
            }
        }
    }
    // Geometry: the cut-out icon in layers through its thickness. The front
    // (+z) and back (-z) layers are lit and face outwards (the back one reads
    // the right way round from behind); the layers between are darker and
    // two-sided, so the icon's edges show its own colours, shaded.
    constexpr int kLayers = 6;
    const float hw = b == 0 ? 11.0f : 22.0f, hh = 14.5f, hd = 2.5f, cy = 26.0f;
    const float sw = static_cast<float>(width);
    const float l = -hw, r = hw, bo = cy - hh, to = cy + hh;
    uint32_t v = verts;
    put_lit_vertex(rdram, v, l, bo, hd, 0, 32, 0, 0, 1); v += 16;      // 0-3: front
    put_lit_vertex(rdram, v, r, bo, hd, sw, 32, 0, 0, 1); v += 16;
    put_lit_vertex(rdram, v, r, to, hd, sw, 0, 0, 0, 1); v += 16;
    put_lit_vertex(rdram, v, l, to, hd, 0, 0, 0, 0, 1); v += 16;
    put_lit_vertex(rdram, v, r, bo, -hd, 0, 32, 0, 0, -1); v += 16;    // 4-7: back
    put_lit_vertex(rdram, v, l, bo, -hd, sw, 32, 0, 0, -1); v += 16;
    put_lit_vertex(rdram, v, l, to, -hd, sw, 0, 0, 0, -1); v += 16;
    put_lit_vertex(rdram, v, r, to, -hd, 0, 0, 0, 0, -1); v += 16;
    for (int k = 1; k < kLayers - 1; k++) {                               // 8-23: between
        const float z = hd - 2.0f * hd * static_cast<float>(k) / static_cast<float>(kLayers - 1);
        put_lit_vertex(rdram, v, l, bo, z, 0, 32, 0, 0, 1); v += 16;
        put_lit_vertex(rdram, v, r, bo, z, sw, 32, 0, 0, 1); v += 16;
        put_lit_vertex(rdram, v, r, to, z, sw, 0, 0, 0, 1); v += 16;
        put_lit_vertex(rdram, v, l, to, z, 0, 0, 0, 0, 1); v += 16;
    }
    const uint32_t nverts = 8 + 4 * (kLayers - 2);
    uint32_t dl = list;
    auto cmd = [&](uint32_t w0, uint32_t w1) {
        word(rdram, dl) = w0;
        word(rdram, dl + 4) = w1;
        dl += 8;
    };
    cmd(0xE7000000, 0);
    cmd(0xD7000002, 0xFFFFFFFF);  // texture on, full scale
    cmd(0xE3001001, 0x00000000);  // no palette
    cmd(0xE3000C00, 0x00080000);  // perspective correction
    cmd(0xE3001201, 0x00002000);  // bilinear
    cmd(0xE3000F00, 0x00000000);  // LOD: tile
    cmd(0xE3000D01, 0x00000000);  // detail: clamp
    cmd(0xE3001402, 0x00000C00);  // convert: filter (RGB)
    cmd(0xE200001C, 0x00553078);  // render mode: AA, z-buffered, cut out by the texture's alpha
    const uint32_t clear = 0x00000200 | 0x00010000 | 0x00040000 | 0x00080000;
    const uint32_t set = 0x00000001 | 0x00000004 | 0x00000400 | 0x00020000 | 0x00200000;
    cmd(0xD9000000 | (~clear & 0x00FFFFFF), set);  // z, shade, smooth, lit, back faces culled
    cmd(0xFC127E24, 0xFFFFF3F9);  // combine: texel x shade, texel alpha (both cycles)
    // gDPLoadTextureBlock(tex, RGBA, 16b, width, 32, clamp)
    if (width == 24) {
        cmd(0xFD100000, tex);
        cmd(0xF5100000, 0x07080200);
        cmd(0xE6000000, 0);
        cmd(0xF3000000, 0x072FF156);
        cmd(0xE7000000, 0);
        cmd(0xF5100C00, 0x00080200);
        cmd(0xF2000000, 0x0005C07C);
    } else {
        cmd(0xFD100000, tex);
        cmd(0xF5100000, 0x07080200);
        cmd(0xE6000000, 0);
        cmd(0xF3000000, 0x075FF0AB);
        cmd(0xE7000000, 0);
        cmd(0xF5101800, 0x00080200);
        cmd(0xF2000000, 0x000BC07C);
    }
    cmd(0x01000000 | (nverts << 12) | (nverts << 1), verts);
    cmd(0x06000204, 0x00000406);  // front: 0 1 2, 0 2 3
    cmd(0x06080A0C, 0x00080C0E);  // back: 4 5 6, 4 6 7
    // The layers between: unlit, two-sided, the texture darkened.
    cmd(0xD9000000 | (~(0x00000600u | 0x00020000u) & 0x00FFFFFF), 0);
    cmd(0xFC11FE23, 0xFFFFF3F9);  // combine: texel x primitive colour, texel alpha
    cmd(0xFA000000, 0x8C8C8CFF);
    for (uint32_t k = 0; k < kLayers - 2; k++) {
        const uint32_t o = 8 + 4 * k;
        cmd(0x06000000 | ((o * 2) << 16) | (((o + 1) * 2) << 8) | ((o + 2) * 2),
            ((o * 2) << 16) | (((o + 2) * 2) << 8) | ((o + 3) * 2));
    }
    cmd(0xE7000000, 0);
    cmd(0xD7000000, 0);  // texture off
    cmd(0xDF000000, 0);
    word(rdram, payload + 0) = 1;
    word(rdram, payload + 4) = list;
    word(rdram, payload + 8) = 4;
    word(rdram, payload + 12) = 0;
    g_icon_built[slot] = true;
    return payload;
}

// An ability (1-7) or Power Combo (0x200-0x21B) item's tile, as its two
// abilities; false for any other item.
bool ability_of_item(int64_t item, int& a, int& b) {
    if (item >= 1 && item <= 7) {
        a = static_cast<int>(item);
        b = 0;
        return true;
    }
    if (item >= 0x200 && item <= 0x21B) {
        int k = static_cast<int>(item - 0x200);
        for (int x = 1; x <= 7; x++) {
            for (int y = x; y <= 7; y++) {
                if (k-- == 0) {
                    a = x;
                    b = y;
                    return true;
                }
            }
        }
    }
    return false;
}

// Test aid: HALBERD_TEST_SPAWN=<item type>[,<number>] puts that item (bank 3)
// next to Kirby once he's been in a level for 2 s.
void test_spawn(uint8_t* rdram, bool in_level) {
    static const char* spec = std::getenv("HALBERD_TEST_SPAWN");
    static int frames = 0;
    static bool done = false;
    if (spec == nullptr || done || g_func_800FCDC0 == nullptr) return;
    if (!in_level) {
        frames = 0;
        return;
    }
    if (++frames < 20) return;  // (called ten times a second)
    done = true;
    int type = 7, number = 0;
    std::sscanf(spec, "%d,%d", &type, &number);
    const uint32_t pos = kScratch + 0x7F00, angle = pos + 12, scale = pos + 24;
    set_float(rdram, pos, float_at(rdram, 0x800E25D0) + 60.0f);
    set_float(rdram, pos + 4, float_at(rdram, 0x800E2790) + 20.0f);
    set_float(rdram, pos + 8, float_at(rdram, 0x800E2950));
    for (int k = 0; k < 3; k++) {
        set_float(rdram, angle + 4 * k, 0.0f);
        set_float(rdram, scale + 4 * k, 1.0f);
    }
    recomp_context c{};
    c.r29 = sreg(kScratchStack - 0x100);
    c.r4 = sreg(0xFF);
    c.r5 = 3;
    c.r6 = type;
    c.r7 = 0;
    const uint32_t sp = kScratchStack - 0x100;
    word(rdram, sp + 0x10) = 1;  // respawn flag
    word(rdram, sp + 0x14) = 0;
    word(rdram, sp + 0x18) = static_cast<uint32_t>(number);
    word(rdram, sp + 0x1C) = pos;
    word(rdram, sp + 0x20) = angle;
    word(rdram, sp + 0x24) = scale;
    g_func_800FCDC0(rdram, &c);
    fprintf(stdout, "[halberd] archipelago: test: spawned item %d (%d): track %d\n", type, number,
            static_cast<int32_t>(c.r2));
    fflush(stdout);
}

void around_item_model(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original) {
    const uint32_t gobj = word(rdram, kCurrentObj);
    const int id = gobj ? static_cast<int32_t>(word(rdram, gobj)) : -1;
    if (!g_playing || id < 0 || id >= 0x70 || byte_at(rdram, kObjKind + id) != 3) {
        original(rdram, ctx);
        return;
    }
    const uint16_t type = half_at(rdram, kObjType + 2 * id);
    const int64_t loc = item_object_location(rdram, id, type);
    LocationItem li;
    if (loc < 0 || location_done(loc) || !location_item(loc, li)) {
        original(rdram, ctx);
        return;
    }
    const uint32_t model = li.ours ? model_for_item(li.item) : 0;
    if (model != 0 && type < 14) {
        // The game loads its model from the item type's table entry: that
        // item's model, for this object.
        const uint32_t slot = kItemModels + 4 * type;
        const uint32_t before = word(rdram, slot);
        word(rdram, slot) = model;
        original(rdram, ctx);
        word(rdram, slot) = before;
    } else {
        original(rdram, ctx);
        int a = 0, b = 0;
        uint32_t tile = 0;
        if (li.ours && ability_of_item(li.item, a, b)) tile = icon_tile(rdram, ctx, a, b);
        if (tile != 0) {
            show_model(rdram, gobj, word(rdram, tile + 4), tile);  // a copy ability or Power Combo
        } else {
            show_logo(rdram, gobj);  // another player's item, or a friend
        }
    }
    fprintf(stdout, "[halberd] archipelago: item %u at %s holds %s%s\n", type, local_location_name(loc).c_str(),
            li.ours ? local_item_name(li.item).c_str() : "another player's item", model ? "" : " (no model)");
    fflush(stdout);
}

// ------------------------------------------------------------ consumables, DeathLink

void around_consumable_touch(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original) {
    int id = 0;
    int64_t location = -1;
    if (consumable_check(rdram, id, location)) {
        mark_location(location);
        // Nothing else: no health (change_kirby_hp skipped), no sound, star or life
        // (the object's kind hidden until func_8019B7D8_ovl7, right after).
        g_touch_id = id;
        g_touch_kind = byte_at(rdram, kObjKind + id);
        byte_at(rdram, kObjKind + id) = 0;
        g_skip_hp = true;
    }
    original(rdram, ctx);
}

void entry_consumable_effects_done(uint8_t* rdram, recomp_context*) {
    if (g_touch_id >= 0) {
        byte_at(rdram, kObjKind + g_touch_id) = g_touch_kind;
        g_touch_id = -1;
    }
    g_skip_hp = false;
}

bool suppress_hp_change() {
    if (!g_skip_hp) return false;
    g_skip_hp = false;
    return true;
}

void around_consumable_eat(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original) {
    int id = 0;
    int64_t location = -1;
    if (consumable_check(rdram, id, location)) {
        mark_location(location);
        return;  // swallowed: the check, not the food
    }
    original(rdram, ctx);
}

void crush_check(bool entering) {
    g_in_crush = entering;
}

void around_collision(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original) {
    if (g_in_crush && g_death_pending.exchange(false)) {
        g_death_from_link = true;
        ctx->r2 = 1;  // squeezed: Kirby goes down
        fprintf(stdout, "[halberd] archipelago: DeathLink: Kirby crushed\n");
        fflush(stdout);
        return;
    }
    original(rdram, ctx);
}

// ------------------------------------------------------------ friends

void bind_functions(recomp_func_t* play_sound, recomp_func_t* func_800AB490, recomp_func_t* func_80122F94,
                    recomp_func_t* func_800FCDC0, recomp_func_t* func_800A8BAC) {
    g_load_image = func_800A8BAC;
    g_func_800FCDC0 = func_800FCDC0;
    g_play_sound = play_sound;
    g_func_800AB490 = func_800AB490;
    g_func_80122F94 = func_80122F94;
}

// func_8021F0A4_ovl19 (King Dedede's bridge): `sb $t1, 0xC($a0)` (Kirby's action).
void hook_bridge_dedede(uint8_t* rdram, recomp_context* ctx) {
    if (has_friend(2)) {
        byte_at(rdram, reg(ctx->r4) + 0xC) = static_cast<uint8_t>(ctx->r9);
    } else {
        byte_at(rdram, reg(ctx->r4) + 0xC) = 0;
        refuse(rdram, ctx);
    }
}

// func_8021F600_ovl19 (Adeleine): `lw $t8, 0x6E64($t8)`; nonzero skips her.
void hook_adeleine(uint8_t* rdram, recomp_context* ctx) {
    uint32_t v = word(rdram, reg(ctx->r24) + 0x6E64);
    if (v == 0 && !has_friend(1)) {
        v = 1;
        hide_gobj(rdram, reg(ctx->r4));
        refuse(rdram, ctx);
    }
    ctx->r24 = sreg(v);
}

// func_8021FE5C_ovl19 (Waddle Dee on the ceiling): `lui $a2, 0x8013` before
// `c.lt.s $f0, $f4`: without him the test fails. (The jal's delay slot,
// `addiu $a2, $a2, -0x1840`, runs first: $a2 gets its final value here.)
void hook_ceiling_waddle(uint8_t* rdram, recomp_context* ctx) {
    ctx->r6 = sreg(0x8012E7C0);
    if (!has_friend(0) && ctx->f0.fl < ctx->f4.fl) {
        ctx->f4.fl = -3.0e38f;
        refuse(rdram, ctx);
    }
}

// func_80220B40_ovl19 (Adeleine's match game): `jal func_800AB490`.
void hook_match_adeleine(uint8_t* rdram, recomp_context* ctx) {
    int32_t r = g_func_800AB490 ? call(rdram, ctx, g_func_800AB490, reg(ctx->r4)) : 0;
    if (r != 0 && !has_friend(1)) {
        r = 0;
        refuse(rdram, ctx);
    }
    ctx->r2 = sreg(static_cast<uint32_t>(r));
}

// Adeleine's scenes: `swc1 $f0, 0x4550($at)` (her size, then Y and Z from $f0).
void hook_adeleine_scale(uint8_t* rdram, recomp_context* ctx) {
    if (!has_friend(1)) ctx->f0.fl = 0.0f;
    word(rdram, reg(ctx->r1) + 0x4550) = float_bits(ctx->f0.fl);
}

// func_802211A0_ovl19 (Adeleine's painting): `addiu $s4, $zero, 7`, what
// the painting waits for; without her it never comes.
void hook_paint_adeleine(uint8_t*, recomp_context* ctx) {
    ctx->r20 = has_friend(1) ? 7 : 0x7FFF;
}

// func_80222038_ovl19 (King Dedede at a wall): `sb $t9, 0xC($v0)`.
void hook_wall_dedede(uint8_t* rdram, recomp_context* ctx) {
    if (has_friend(2)) {
        byte_at(rdram, reg(ctx->r2) + 0xC) = static_cast<uint8_t>(ctx->r25);
    } else {
        byte_at(rdram, reg(ctx->r2) + 0xC) = 0;
        refuse(rdram, ctx);
    }
}

// func_80228C44_ovl19 (Waddle Dee's raft): `sw $t7, 0xD50($at)`; the action
// (`sb $t9, 0xC($a0)`) comes after: without him it stores what's there.
void hook_raft_waddle(uint8_t* rdram, recomp_context* ctx) {
    word(rdram, reg(ctx->r1) + 0xD50) = reg(ctx->r15);
    if (!has_friend(0)) {
        ctx->r25 = sreg(byte_at(rdram, reg(ctx->r4) + 0xC));
        hide_gobj(rdram, reg(ctx->r3));
        refuse(rdram, ctx);
    }
}

// func_802284EC_ovl19 (Waddle Dee's sled): `swc1 $f0, 0x64D0($at)`; the
// action (`sb $t4, 0xC($a2)`) comes after.
void hook_sled_waddle(uint8_t* rdram, recomp_context* ctx) {
    word(rdram, reg(ctx->r1) + 0x64D0) = float_bits(ctx->f0.fl);
    if (!has_friend(0)) {
        ctx->r12 = sreg(byte_at(rdram, reg(ctx->r6) + 0xC));
        refuse(rdram, ctx);
    }
}

// func_802283A8_ovl19 (Waddle Dee's cart): `andi $a0, $t9, 0xFF`; then the
// action (`sb $t9, 0xC($v0)`) and func_80122F94 (hook_cart_waddle_b).
void hook_cart_waddle_a(uint8_t* rdram, recomp_context* ctx) {
    ctx->r4 = sreg(reg(ctx->r25) & 0xFF);
    if (!has_friend(0)) ctx->r25 = sreg(byte_at(rdram, reg(ctx->r2) + 0xC));
}
void hook_cart_waddle_b(uint8_t* rdram, recomp_context* ctx) {
    if (has_friend(0)) {
        if (g_func_80122F94) call(rdram, ctx, g_func_80122F94, reg(ctx->r4), reg(ctx->r5));
    } else {
        hide_gobj(rdram, word(rdram, reg(ctx->r29) + 0x18));
        refuse(rdram, ctx);
    }
}

void entry_bridge_visual(uint8_t* rdram, recomp_context* ctx) {
    if (!has_friend(2)) hide_gobj(rdram, reg(ctx->r4));
}

void entry_paint_visual(uint8_t* rdram, recomp_context* ctx) {
    if (!has_friend(1)) hide_gobj(rdram, reg(ctx->r4));
}

void around_map_friend(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original) {
    if (!g_playing) {
        original(rdram, ctx);
        return;
    }
    // 0 Kirby, 1 King Dedede, 2 Waddle Dee, 3 Adeleine
    const int who = static_cast<int>(ctx->r4);
    const bool shown = who == 0 ? true : who == 1 ? has_friend(2) : who == 2 ? has_friend(0) : has_friend(1);
    ctx->r2 = shown ? 1 : 0;
}

void around_map_friends(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original) {
    if (!g_playing) {
        original(rdram, ctx);
        return;
    }
    ctx->r2 = 4;  // everyone may be there: around_map_friend decides
}

Progress progress() {
    Progress p;
    std::lock_guard lock{g_seed_mutex};
    const Seed& s = seed();
    if (!s.valid) return p;
    p.shards = s.shards;
    for (int i = 0; i < 3; i++) p.friends[i] = s.friends[i];
    p.dark_star = dark_star_open(s);
    p.abilities = s.base_abilities;
    p.goal = goal_done();
    for (int w = 0; w < kWorlds; w++) {
        if (!boss_done(s, w) && s.shards < s.boss_req[w]) {
            p.next_boss_need = s.boss_req[w];
            p.next_boss_world = w + 1;
            break;
        }
    }
    return p;
}

} // namespace halberd::ap
