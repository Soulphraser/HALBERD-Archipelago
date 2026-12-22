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
//   ap_client.cpp  the server connection.

#ifndef HALBERD_ARCHIPELAGO_HPP
#define HALBERD_ARCHIPELAGO_HPP

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

#include "json/json.hpp"  // nlohmann/json (RT64's contrib)

struct recomp_context;
typedef void(recomp_func_t)(uint8_t* rdram, recomp_context* ctx);

namespace halberd::ap {

// ------------------------------------------------------------ ap_state.cpp

struct Config {
    bool enabled = false;      // Archipelago mode (else the normal game and saves)
    std::string server;        // archipelago.gg:38281, localhost, ...
    std::string slot;          // player name in the room
    std::string password;
    bool death_link = false;
    std::string save_key;      // the seed save last used: "<seed>_<slot>"
};

// Loads config.json (main thread, before the game starts) and, in
// Archipelago mode, connects.
void state_init(const std::filesystem::path& data_dir);
Config config();
void set_config(const Config& c);  // saves config.json

// Archipelago mode is on for this run: the game plays the seed whose save
// is loaded (or will be, once a seed is known).
bool active();
// The save key this run uses ("" before any seed is known).
std::string active_save_key();
// What the connected room's seed/slot would use.
std::string connected_save_key();
// The mode, or the seed, differs from what this run started with: a
// restart applies it.
bool restart_needed(std::string& why);

// The seed's data: from the server when connected, else from the cache.
struct SeedData {
    bool valid = false;
    nlohmann::json slot_data;
    std::vector<int64_t> items;   // item IDs in the server's order
    std::vector<int> item_players;
};
SeedData seed_data();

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

// The runtime's save file for this run (librecomp swaps it at boot).
void select_save_file();

// ------------------------------------------------------------ ap_game.cpp

// Hooks (game_code.cpp's tables).
void game_boot(uint8_t* rdram);                     // first overlay load
void game_update(uint8_t* rdram);                   // once per game update
void around_level_run(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original,
                      void (*inner)(uint8_t*, recomp_context*, recomp_func_t*));  // func_800F6AD4
void around_inhale_apply(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);  // func_8011E190
void around_stage_states(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);  // func_800B94FC
void around_last_world(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);    // func_8015874C_ovl4
void menu_entered(uint8_t* rdram);  // the planet select (func_80159A54_ovl4) or a planet's map (func_8015531C_ovl4)
void around_stage_shard(uint8_t* rdram, recomp_context* ctx, recomp_func_t* original);   // func_80153294_ovl4
void entry_shard_taken(uint8_t* rdram, recomp_context* ctx);                              // func_800B9CB4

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
void draw_notifications(float font_size);
// A text field is focused: keys are text, not menu navigation.
bool menu_wants_text();

// ------------------------------------------------------------ ap_yaml.cpp

void yaml_page();

} // namespace halberd::ap

#endif
