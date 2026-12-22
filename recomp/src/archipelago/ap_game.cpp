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
// Game addresses are from the decomp's symbols (recomp/symbols), names as
// there; the meanings are the decomp's and the APWorld client's.

#include "archipelago/archipelago.hpp"

#include <algorithm>
#include <array>
#include <atomic>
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
}

void game_update(uint8_t* rdram) {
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
    if (!playing(s)) return;
    give_items(rdram, s);
    update_tracker_key(rdram);
    // DeathLink from someone else: Kirby goes down (in a level, while up).
    std::string source, cause;
    if (static_cast<int32_t>(word(rdram, kGameState)) == kStateInLevel && word(rdram, kHpShown) != 0 &&
        take_death(source, cause)) {
        g_death_from_link = true;
        set_float(rdram, kHp, 0.0f);
        word(rdram, kHpShown) = 0;
        fprintf(stdout, "[halberd] archipelago: DeathLink from %s\n", source.c_str());
        fflush(stdout);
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
