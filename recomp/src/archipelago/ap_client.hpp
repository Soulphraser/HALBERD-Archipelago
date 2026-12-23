// Copyright (C) 2026 HALBERD contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// halberd-recomp: Archipelago client. Talks to an Archipelago server
// (https://archipelago.gg, protocol in its docs/network protocol.md) over a
// WebSocket on IXWebSocket's own thread; everything here is safe to call
// from any thread (the game thread, the menu's present thread, main).
//
// Silvris's "Kirby 64 - The Crystal Shards" APWorld (v0.4.0) is the world
// this client plays: its item and location IDs, and its slot data
// (player_levels, boss_requirements, split_power_combos, goal_speed,
// required_crystals, kirby_flavor). The game side is archipelago/ap_game.cpp.

#ifndef HALBERD_AP_CLIENT_HPP
#define HALBERD_AP_CLIENT_HPP

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "json/json.hpp"  // nlohmann/json, from RT64's contrib

namespace halberd::ap {

inline constexpr const char* kGameName = "Kirby 64 - The Crystal Shards";

enum class State {
    Disconnected,  // never connected, or disconnected on purpose
    Connecting,    // opening the socket / waiting for the slot
    Connected,     // the slot is ours: items and checks flow
    Failed,        // refused or unreachable (text says why); not retried
};

struct Status {
    State state = State::Disconnected;
    std::string text;       // for the menu
    std::string seed;       // the room's seed name (Connected)
    std::string slot_name;  // our slot's name (Connected)
    int team = 0;
    int slot = 0;
    bool refused = false;       // Failed because the server said no (not: unreachable)
    bool reconnecting = false;  // Connected before, the socket dropped, retrying
};

struct NetworkItem {
    int64_t item = 0;
    int64_t location = 0;
    int player = 0;  // who found it
    int flags = 0;   // 1 progression, 2 useful, 4 trap
};

// One line of the server's text (PrintJSON), in coloured pieces.
struct MessagePart {
    std::string text;
    uint32_t color = 0;  // 0xRRGGBB; 0 = default
};
struct Message {
    std::vector<MessagePart> parts;
    bool about_me = false;  // an item for or from us
};

// Starts connecting (closing any connection first). `address` is
// host[:port] or a ws:// / wss:// URL; without a scheme wss:// is tried
// first, then ws:// (as Archipelago's own clients do). Port 38281 if none.
void connect(const std::string& address, const std::string& slot_name, const std::string& password,
             bool death_link);
void disconnect();
Status status();
// Join as a tracker beside the game's own connection (tags Tracker, NoText).
// Before connect().
void set_tracker_client(bool on);
// Trusted CA certificates for TLS (IXWebSocket's caFile).
std::string tls_ca_file();

// Bumped whenever items, checked locations or slot data change.
uint64_t generation();

// Every item the server has sent us, in its order (index = position).
std::vector<NetworkItem> items();
std::set<int64_t> checked_locations();
std::set<int64_t> missing_locations();
// This slot's slot data (null until Connected).
nlohmann::json slot_data();

// Reports locations as checked (ignored for ones already reported).
void check_locations(const std::vector<int64_t>& locations);
// We reached the goal.
void goal_complete();

// DeathLink.
void set_death_link(bool on);
bool death_link();
void send_death(const std::string& cause);
// A death from someone else, once (returns false when none is waiting).
bool take_death(std::string& source, std::string& cause);

// Data storage (the tracker's current-level key).
void storage_replace(const std::string& key, const nlohmann::json& value);

// The server's text, oldest first; `since` is a count from an earlier call.
std::vector<Message> messages(size_t since, size_t& total);
// What's at our locations (asked for on connecting): location -> item,
// its player (whose item it is) and flags (1 progression, 2 useful, 4 trap).
std::map<int64_t, NetworkItem> scouted_locations();
void say(const std::string& text);  // chat / server commands (!hint ...)
// A message of HALBERD's own in the log (and, about_me, over the game): the
// randomizer's "found" lines.
void add_local_message(const std::vector<MessagePart>& parts, bool about_me);

// Names from the data package (fallbacks when unknown).
std::string player_name(int slot);
std::string item_name(int64_t item, int owner_slot);
std::string location_name(int64_t location, int owner_slot);

// Drop-in text for logs and the HUD: "Ice (from Alice)".
std::string describe_received(const NetworkItem& item);

} // namespace halberd::ap

#endif
