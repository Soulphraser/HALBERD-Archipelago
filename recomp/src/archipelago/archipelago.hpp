// Copyright (C) 2026 HALBERD contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// halberd-recomp: Archipelago mode. What the rest of HALBERD calls.
//
//   ap_state.cpp   the mode, the connection settings (<data>/archipelago/
//                  config.json), each seed's own save file and state
//                  (<data>/archipelago/<seed>_<slot>.json): the items and
//                  slot data last received (so a seed plays offline too),
//                  checks not yet sent, one-off items already given.
//   ap_game.cpp    the game: hooks that make Kirby 64 play the seed, a port
//                  of Silvris's APWorld base patch (k64basepatch.asm).
//   ap_menu.cpp    the menu's Archipelago page and the in-game messages.
//   ap_yaml.cpp    the YAML builder.
//   ap_rando.cpp   the randomizer: the APWorld's item pool and logic, run
//                  here for a seed of one's own (no server), and its
//                  spoiler log.
//   ap_data.inc    tables generated from the APWorld (locations, rules,
//                  consumables, Kirby's colors).
//   ap_kirby.cpp   pictures of Kirby in each color, for the menu.
//   ap_tracker.cpp the tracker window (a second copy of the program, --tracker).
//   ap_client.cpp  the server connection.

#ifndef HALBERD_ARCHIPELAGO_HPP
#define HALBERD_ARCHIPELAGO_HPP

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "json/json.hpp"  // nlohmann/json (RT64's contrib)
#include "recomp.h"        // recomp_context, recomp_func_t


namespace halberd::ap {

// ------------------------------------------------------------ ap_state.cpp

// The game mode, fixed for a run (a change takes a restart).
enum class Mode { Normal = 0, Archipelago = 1, Randomizer = 2 };

// The randomizer's options (the APWorld's, without the multiworld ones).
struct RandoOptions {
    int goal_speed = 0;               // 0 normal, 1 fast
    bool split_power_combos = false;
    int stage_shuffle = 0;            // 0 none, 1 within each world, 2 across all worlds
    int boss_shuffle = 0;             // 0 none, 1 shuffled, 2 full, 3 singularity
    bool boss_requirement_random = false;
    int max_crystals = 30;            // 5-72
    int required_crystals = 50;       // % of them, 1-90
    bool consumables[3] = {};         // 1-Ups, Food, Stars
    int filler_percentage = 50;
    int flavor = 0;                   // Kirby's color: a preset's number (0 the usual pink), -1 random
};
nlohmann::json rando_options_to_json(const RandoOptions& o);
RandoOptions rando_options_from_json(const nlohmann::json& j);

struct Config {
    Mode mode = Mode::Normal;
    std::string server;        // archipelago.gg:38281, localhost, ...
    std::string slot;          // player name in the room
    std::string password;
    bool death_link = false;
    std::string save_key;      // the Archipelago seed save last used: "<seed>_<slot>"
    // Randomizer
    std::string rando_seed;    // what was typed (any text)
    RandoOptions rando;        // the options for the next one generated
    std::string rando_key;     // the randomizer seed save in use: "rando_..."
    // The message box over the game
    bool messages_pinned = false;   // stays up (else each line fades after 7 s)
    bool messages_all = false;      // every message (else only those about you)
    int messages_opacity = 55;      // its background, %
    int messages_lines = 5;         // 1-20
    int messages_corner = 0;        // 0 bottom left, 1 top left, 2 top right, 3 bottom right
};

// Loads config.json (main thread, before the game starts) and, in
// Archipelago mode, connects.
void state_init(const std::filesystem::path& data_dir);
Config config();
void set_config(const Config& c);  // saves config.json

// Archipelago or randomizer mode is on for this run: the game plays the
// seed whose save is loaded (or will be, once a seed is known).
bool active();
Mode run_mode();
// This run is in Archipelago or randomizer mode but has nothing to play yet
// (no seed made, never connected): what to do, for the box over the game.
// Empty when all is well.
std::string setup_problem();
// The save key this run uses ("" before any seed is known).
std::string active_save_key();
// What the connected room's seed/slot would use.
std::string connected_save_key();
// The mode, or the seed, differs from what this run started with: a
// restart applies it.
bool restart_needed(std::string& why);

// The seed's data: from the server when connected, else from the cache.
// What one of our locations holds.
struct LocationItem {
    int64_t item = 0;
    bool ours = true;  // an item for this game (else another player's)
    int flags = 0;     // 1 progression, 2 useful, 4 trap
};

struct SeedData {
    bool valid = false;
    nlohmann::json slot_data;
    std::vector<int64_t> items;   // item IDs in the server's order
    std::vector<int> item_players;
};
SeedData seed_data();
// What a location of ours holds, if known (randomizer: always; Archipelago:
// once the room has been asked, which is cached for playing offline).
bool location_item(int64_t location, LocationItem& out);

// Locations this seed has checked here or on the server (stage clears are
// also kept locally for the stage map).
bool location_done(int64_t location);
void mark_location(int64_t location);  // remembered, and sent when connected
// Zero-Two beaten: the goal (remembered, and reported when connected).
void mark_goal();
bool goal_done();
// One-off items (1-Ups, food, ...) already given to Kirby: the index of the
// next one in the item list.
size_t items_applied();
void set_items_applied(size_t n);

// Game thread, once per game update: sends pending checks, keeps the cache
// current, saves the seed state when it changed.
void state_frame();

// Where Kirby is, for the tracker window: "map:<world>" or
// "stage:<world>:<stage>" (the real stage, 0-based), into live.json.
void set_live_spot(const std::string& spot);
// config.json as it is on disk now (the tracker window follows it).
bool read_config_file(const std::filesystem::path& dir, Config& out);
std::string seed_file_part(const std::string& s);  // a name as it is in a save key

// The runtime's save file for this run (librecomp swaps it at boot).
void select_save_file();

// ------------------------------------------------------------ ap_game.cpp

// Hooks (game_code.cpp's tables).
void game_boot(uint8_t* rdram);                     // first overlay load
void game_update(uint8_t* rdram, recomp_context* ctx);                   // once per game update
void around_level_run(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original,
                      void (*inner)(uint8_t*, recomp_context*, recomp_func_t*));  // func_800F6AD4
void around_inhale_apply(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);  // func_8011E190
void around_stage_states(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);  // func_800B94FC
void around_last_world(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);    // func_8015874C_ovl4
void menu_entered(uint8_t* rdram);  // the planet select (func_80159A54_ovl4) or a planet's map (func_8015531C_ovl4)
void around_stage_shard(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);   // func_80153294_ovl4
void entry_shard_taken(uint8_t* rdram, recomp_context* ctx);                              // func_800B9CB4

// Instruction hooks in the friends' helper scenes (kirby64.toml): without
// that friend's item the helper doesn't help (APWorld base patch, ovl19).
void hook_bridge_dedede(uint8_t* rdram, recomp_context* ctx);
void hook_adeleine(uint8_t* rdram, recomp_context* ctx);
void hook_ceiling_waddle(uint8_t* rdram, recomp_context* ctx);
void hook_match_adeleine(uint8_t* rdram, recomp_context* ctx);
void hook_adeleine_scale(uint8_t* rdram, recomp_context* ctx);
void hook_paint_adeleine(uint8_t* rdram, recomp_context* ctx);
void hook_wall_dedede(uint8_t* rdram, recomp_context* ctx);
void hook_raft_waddle(uint8_t* rdram, recomp_context* ctx);
void hook_sled_waddle(uint8_t* rdram, recomp_context* ctx);
void hook_cart_waddle_a(uint8_t* rdram, recomp_context* ctx);
void hook_cart_waddle_b(uint8_t* rdram, recomp_context* ctx);
// Game functions those hooks call (game_code.cpp binds them).
void bind_functions(recomp_func_t* play_sound, recomp_func_t* func_800AB490, recomp_func_t* func_80122F94,
                    recomp_func_t* func_800FCDC0, recomp_func_t* func_800A8BAC);
// An item object's model (func_80199084_ovl7): a shard or consumable spot
// that holds another item looks like that item, or like Archipelago's logo
// when it's another player's.
void around_item_model(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);
void entry_bridge_visual(uint8_t* rdram, recomp_context* ctx);  // func_8021F0A4_ovl19 starts
void entry_paint_visual(uint8_t* rdram, recomp_context* ctx);   // func_80220F48_ovl19
// The planet map's friends (func_801521AC_ovl4: is friend a0 shown?).
void around_map_friend(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);
void around_map_friends(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);  // func_80152124_ovl4
// Consumables as checks: touched (func_801BD510_ovl7) or swallowed
// (func_801A94D8_ovl7, its effect); a checked one does nothing else.
void around_consumable_touch(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);
void around_consumable_eat(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);
void entry_consumable_effects_done(uint8_t* rdram, recomp_context* ctx);  // func_8019B7D8_ovl7
bool suppress_hp_change();  // change_kirby_hp: skip this one (a checked consumable's)
// DeathLink: Kirby crushed (func_801212A4's wall check, func_8010474C).
void crush_check(bool entering);
void around_collision(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);

// For the menu: a summary of the seed's progress.
struct Progress {
    int shards = 0;               // received
    int next_boss_need = 0;       // shards the next locked boss needs (0: none locked)
    int next_boss_world = 0;      // 1-6
    bool friends[3] = {};         // Waddle Dee, Adeleine, King Dedede
    bool dark_star = false;
    int abilities = 0;            // copy abilities received (of 7)
    bool goal = false;
};
Progress progress();

// ------------------------------------------------------------ ap_menu.cpp

// The menu's Archipelago page (present thread, inside the menu window).
void menu_page();
// Recent messages drawn over the game while the menu is closed.
bool notifications_visible();
void draw_notifications(float font_size);

// ------------------------------------------------------------ ap_yaml.cpp

void yaml_page();

// ------------------------------------------------------------ ap_rando.cpp

// A seed made here: the same pool, logic and slot data as the APWorld's.
struct RandoSeed {
    std::string key;            // the save's name: "rando_<seed>_<options hash>"
    nlohmann::json slot_data;   // as the APWorld's, plus "rando_placements" and "halberd_consumables"
    std::string spoiler;        // the spoiler log
};
// "YYYY-MM-DD HH-MM-SS <key>.txt", local time now.
std::string spoiler_name(const std::string& key);
bool rando_generate(const std::string& seed_text, const RandoOptions& options, RandoSeed& out, std::string& why);
std::string rando_random_seed_text();
// The logic, for the tracker: every location, and whether these items reach it.
struct LogicLocation {
    int64_t id = 0;
    std::string name;
    int kind = 0;        // 0 stage clear, 1 shard, 2 boss, 3 1-Up, 4 food, 5 star
    int stage = 0;       // the real stage 1-22 (0x200 + world for a boss, 0x700 Dark Star)
    int spot_world = 0;  // where that stage is on the planet maps in this seed (0-5, 6 Dark Star)
    int spot_stage = 0;  // 0-based; -1 for bosses and Dark Star
    bool reachable = false;
};
struct LogicView {
    std::vector<LogicLocation> locations;
    int boss_req[6] = {};
    bool dark_star = false;
    bool shuffled = false;  // some stage isn't at its usual spot
};
LogicView logic_view(const nlohmann::json& slot_data, const std::vector<int64_t>& items);
// The randomizer part of the Archipelago page.
void rando_menu_section();
// Names from the APWorld's tables.
std::string local_item_name(int64_t item);
std::string local_location_name(int64_t location);
// The consumable location of a pickup's spot (the base patch's table), or -1.
int64_t consumable_location(uint32_t offset, uint64_t mask);
int consumable_kind(int64_t location);  // 3 1-Up, 4 food, 5 star, else 0
// Kirby's color from slot data, into the ROM (librecomp's copy) at boot.
void apply_flavor(const nlohmann::json& slot_data);
const char* flavor_name(int index, int& preset_id);  // the randomizer's list; nullptr past its end

const uint32_t* flavor_colors(int preset_id);  // its 17 (0xRRGGBB); nullptr: the usual pink
int flavor_id(const std::string& name);         // "blue_poppy" (any case) -> its number; 0 default, -1 random

// ------------------------------------------------------------ ap_kirby.cpp

// Kirby in a preset's colors, drawn from the ROM's own model (0 the usual
// pink, -1 random: one after another).
void draw_kirby(int preset, float x, float y, float size);
void kirby_pictures_prepare();  // before the ROM's Kirby is recolored
std::string flavor_title(const std::string& name);
// A list of colors with those pictures; entry(i, preset) names one.
bool flavor_combo(const char* id, int& index, int count, const std::function<const char*(int, int&)>& entry);

// ------------------------------------------------------------ ap_tracker.cpp

// Opens the tracker in a window of its own (or brings it to the front).
bool tracker_open(Mode mode);
// That window's process (main, --tracker=archipelago|randomizer).
int tracker_main(const std::filesystem::path& data_dir, Mode mode);

} // namespace halberd::ap

#endif
