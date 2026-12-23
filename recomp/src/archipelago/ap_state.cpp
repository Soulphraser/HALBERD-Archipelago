// Copyright (C) 2026 HALBERD contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// halberd-recomp: Archipelago mode's state (archipelago.hpp).
//
// Files, in <data>/archipelago/:
//   config.json        the mode and the connection settings
//   <seed>_<slot>.json  one seed: its slot data and items as last received
//                      (the seed plays offline from these), the locations
//                      checked here and those not yet sent, and how many
//                      one-off items (1-Ups, food, ...) Kirby already got
// and the seed's game save in <data>/saves/archipelago/<seed>_<slot>.bin,
// so normal saves are never touched.
//
// Randomizer mode uses the same files: rando_<seed>_<hash>.json holds the
// seed made here (slot data, and where every item is), the locations checked
// in the order they were (the items received are theirs, in that order).
//
// The mode and the seed are fixed for a run: the save file is picked at boot
// (select_save_file), before the game reads it. Turning the mode on or off,
// or joining a room with another seed, takes a restart, which the menu
// offers (and does by itself while no save file is open yet).

#include "archipelago/archipelago.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>

#include "archipelago/ap_client.hpp"
#include "ultramodern/ultramodern.hpp"

using nlohmann::json;

namespace halberd::ap {
namespace {

std::mutex g_mutex;
std::filesystem::path g_dir;  // <data>/archipelago
Config g_config;
Mode g_run_mode = Mode::Normal;  // this run's mode
std::string g_run_key;         // the seed save this run uses

// The seed's state (g_run_key's file).
struct SeedState {
    bool loaded = false;
    json slot_data;
    std::vector<int64_t> items;
    std::vector<int> item_players;
    std::set<int64_t> done;     // checked here (or seen checked on the server)
    std::set<int64_t> pending;  // checked here, not yet sent
    size_t applied = 0;
    bool goal = false;
    std::vector<int64_t> order;               // randomizer: checks, in the order they were made
    std::map<int64_t, int64_t> placements;    // randomizer: location -> item
    std::map<int64_t, LocationItem> scouts;   // Archipelago: what's at our locations
    bool dirty = false;
} g_seed;
uint64_t g_goal_sent_session = 0;  // the connection the goal was last reported on
uint64_t g_connection_count = 0;
uint64_t g_seen_generation = ~0ull;
std::chrono::steady_clock::time_point g_last_save{};

void log(const std::string& s) {
    fprintf(stdout, "[halberd] archipelago: %s\n", s.c_str());
    fflush(stdout);
}

std::string sanitize(const std::string& s) {
    std::string out;
    for (char c : s) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-';
        out += ok ? c : '_';
    }
    if (out.size() > 60) out.resize(60);
    return out;
}

bool read_json(const std::filesystem::path& p, json& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    try {
        out = json::parse(f);
        return true;
    } catch (const std::exception& e) {
        log("couldn't read " + p.string() + ": " + e.what());
        return false;
    }
}

bool write_json(const std::filesystem::path& p, const json& j) {
    std::error_code ec;
    std::filesystem::create_directories(p.parent_path(), ec);
    const std::filesystem::path tmp = p.string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << j.dump(2);
        if (!f) return false;
    }
    std::filesystem::rename(tmp, p, ec);
    if (ec) {
        std::filesystem::remove(p, ec);
        std::filesystem::rename(tmp, p, ec);
    }
    return !ec;
}

json scouts_json() {  // g_mutex held
    json o = json::object();
    for (const auto& [loc, li] : g_seed.scouts) o[std::to_string(loc)] = json::array({li.item, li.ours ? 1 : 0, li.flags});
    return o;
}

void config_from_json(const json& j, Config& c) {
    if (j.contains("mode") && j["mode"].is_number_integer()) {
        c.mode = static_cast<Mode>(std::clamp(j["mode"].get<int>(), 0, 2));
    } else {
        c.mode = j.value("enabled", false) ? Mode::Archipelago : Mode::Normal;
    }
    c.server = j.value("server", std::string());
    c.slot = j.value("slot", std::string());
    c.password = j.value("password", std::string());
    c.death_link = j.value("death_link", false);
    c.save_key = j.value("save_key", std::string());
    c.rando_seed = j.value("rando_seed", std::string());
    c.rando = rando_options_from_json(j.value("rando_options", json::object()));
    c.rando_key = j.value("rando_key", std::string());
    c.messages_pinned = j.value("messages_pinned", false);
    c.messages_all = j.value("messages_all", false);
    c.messages_opacity = std::clamp(j.value("messages_opacity", 55), 0, 100);
    c.messages_lines = std::clamp(j.value("messages_lines", 5), 1, 20);
    c.messages_corner = std::clamp(j.value("messages_corner", 0), 0, 3);
}

void save_config_locked() {
    json j = {
        {"mode", static_cast<int>(g_config.mode)},
        {"enabled", g_config.mode == Mode::Archipelago},  // (older builds read this)
        {"server", g_config.server},
        {"slot", g_config.slot},
        {"password", g_config.password},
        {"death_link", g_config.death_link},
        {"save_key", g_config.save_key},
        {"rando_seed", g_config.rando_seed},
        {"rando_options", rando_options_to_json(g_config.rando)},
        {"rando_key", g_config.rando_key},
        {"messages_pinned", g_config.messages_pinned},
        {"messages_all", g_config.messages_all},
        {"messages_opacity", g_config.messages_opacity},
        {"messages_lines", g_config.messages_lines},
        {"messages_corner", g_config.messages_corner},
    };
    if (!write_json(g_dir / "config.json", j)) log("couldn't write config.json");
}

std::filesystem::path seed_path(const std::string& key) {
    return g_dir / (key + ".json");
}

void load_seed_locked() {
    g_seed = SeedState{};
    g_seed.loaded = true;
    if (g_run_key.empty()) return;
    json j;
    if (!read_json(seed_path(g_run_key), j) || !j.is_object()) return;
    try {
        g_seed.slot_data = j.value("slot_data", json());
        if (j.contains("items") && j["items"].is_array()) {
            for (const json& it : j["items"]) {
                if (it.is_array() && it.size() >= 2) {
                    g_seed.items.push_back(it[0].get<int64_t>());
                    g_seed.item_players.push_back(it[1].get<int>());
                }
            }
        }
        if (j.contains("done")) for (const json& l : j["done"]) g_seed.done.insert(l.get<int64_t>());
        if (j.contains("pending")) for (const json& l : j["pending"]) g_seed.pending.insert(l.get<int64_t>());
        g_seed.applied = j.value("applied", static_cast<size_t>(0));
        g_seed.goal = j.value("goal", false);
        if (j.contains("order")) for (const json& l : j["order"]) g_seed.order.push_back(l.get<int64_t>());
        if (j.contains("scouts") && j["scouts"].is_object()) {
            for (const auto& [loc, v] : j["scouts"].items()) {
                if (!v.is_array() || v.size() < 3) continue;
                LocationItem li;
                li.item = v[0].get<int64_t>();
                li.ours = v[1].get<int>() != 0;
                li.flags = v[2].get<int>();
                g_seed.scouts[std::stoll(loc)] = li;
            }
        }
        if (g_seed.slot_data.is_object() && g_seed.slot_data.contains("rando_placements")) {
            for (const auto& [loc, item] : g_seed.slot_data["rando_placements"].items()) {
                g_seed.placements[std::stoll(loc)] = item.get<int64_t>();
            }
        }
        log("seed " + g_run_key + ": " + std::to_string(g_seed.items.size()) + " items, " +
            std::to_string(g_seed.done.size()) + " checks, " + std::to_string(g_seed.pending.size()) + " to send");
    } catch (const std::exception& e) {
        log(std::string("seed state unreadable, starting over: ") + e.what());
        g_seed = SeedState{};
        g_seed.loaded = true;
    }
}

void save_seed_locked() {
    if (g_run_key.empty()) return;
    json items = json::array();
    for (size_t i = 0; i < g_seed.items.size(); i++) {
        items.push_back(json::array({g_seed.items[i], i < g_seed.item_players.size() ? g_seed.item_players[i] : 0}));
    }
    json j = {
        {"slot_data", g_seed.slot_data},
        {"items", items},
        {"done", std::vector<int64_t>(g_seed.done.begin(), g_seed.done.end())},
        {"pending", std::vector<int64_t>(g_seed.pending.begin(), g_seed.pending.end())},
        {"applied", g_seed.applied},
        {"goal", g_seed.goal},
        {"order", g_seed.order},
        {"scouts", scouts_json()},
    };
    if (write_json(seed_path(g_run_key), j)) {
        g_seed.dirty = false;
    } else {
        log("couldn't write the seed state");
    }
}

// The connection is to this run's seed (or this run has no seed yet).
bool connected_to_run_seed() {
    if (g_run_mode != Mode::Archipelago) return false;
    const Status s = status();
    if (s.state != State::Connected) return false;
    return !g_run_key.empty() && connected_save_key() == g_run_key;
}

} // namespace

void state_init(const std::filesystem::path& data_dir) {
    {
        std::lock_guard lock{g_mutex};
        g_dir = data_dir / "archipelago";
        json j;
        if (read_json(g_dir / "config.json", j) && j.is_object()) {
            config_from_json(j, g_config);
        }
        // Test aid: HALBERD_RANDO_GENERATE=<seed text> makes that randomizer
        // seed (options: config.json's, or HALBERD_RANDO_OPTIONS as JSON) and
        // plays it; the spoiler log goes to archipelago/spoilers/.
        if (const char* text = std::getenv("HALBERD_RANDO_GENERATE"); text != nullptr && *text) {
            RandoOptions o = g_config.rando;
            if (const char* oj = std::getenv("HALBERD_RANDO_OPTIONS"); oj != nullptr && *oj) {
                try {
                    o = rando_options_from_json(json::parse(oj));
                } catch (const std::exception&) {
                }
            }
            RandoSeed seed;
            std::string why;
            if (rando_generate(text, o, seed, why)) {
                std::error_code ec;
                if (!std::filesystem::exists(seed_path(seed.key), ec)) {
                    write_json(seed_path(seed.key), json{{"slot_data", seed.slot_data}, {"order", json::array()}});
                }
                std::filesystem::create_directories(g_dir / "spoilers", ec);
                std::ofstream(g_dir / "spoilers" / spoiler_name(seed.key), std::ios::binary) << seed.spoiler;
                g_config.mode = Mode::Randomizer;
                g_config.rando_key = seed.key;
                g_config.rando_seed = text;
                g_config.rando = o;
                log("test: made randomizer seed " + seed.key);
            } else {
                log("test: no seed: " + why);
            }
        }
        g_run_mode = g_config.mode;
        g_run_key = g_run_mode == Mode::Archipelago   ? g_config.save_key
                    : g_run_mode == Mode::Randomizer ? g_config.rando_key
                                                     : std::string();
        load_seed_locked();
        if (g_run_mode == Mode::Archipelago) {
            log("Archipelago mode" + (g_run_key.empty() ? std::string(" (no seed yet)") : ", seed save " + g_run_key));
        } else if (g_run_mode == Mode::Randomizer) {
            log("randomizer mode" + (g_run_key.empty() ? std::string(" (no seed yet)") : ", seed save " + g_run_key));
        }
    }
    const Config c = config();
    if (c.mode == Mode::Archipelago && !c.server.empty() && !c.slot.empty()) {
        connect(c.server, c.slot, c.password, c.death_link);
    }
}

Config config() {
    std::lock_guard lock{g_mutex};
    return g_config;
}

void set_config(const Config& c) {
    std::lock_guard lock{g_mutex};
    g_config = c;
    save_config_locked();
}

bool read_config_file(const std::filesystem::path& dir, Config& out) {
    json j;
    if (!read_json(dir / "config.json", j) || !j.is_object()) return false;
    try {
        config_from_json(j, out);
    } catch (const std::exception&) {
        return false;
    }
    return true;
}

std::string seed_file_part(const std::string& s) {
    return sanitize(s);
}

void set_live_spot(const std::string& spot) {
    std::lock_guard lock{g_mutex};
    if (g_run_key.empty()) return;
    write_json(g_dir / "live.json", json{{"key", g_run_key}, {"spot", spot}});
}

bool active() {
    std::lock_guard lock{g_mutex};
    return g_run_mode != Mode::Normal;
}

Mode run_mode() {
    std::lock_guard lock{g_mutex};
    return g_run_mode;
}

bool location_item(int64_t location, LocationItem& out) {
    std::lock_guard lock{g_mutex};
    if (g_run_key.empty()) return false;
    if (g_run_mode == Mode::Randomizer) {
        auto it = g_seed.placements.find(location);
        if (it == g_seed.placements.end()) return false;
        out = LocationItem{it->second, true, 0};
        return true;
    }
    auto it = g_seed.scouts.find(location);
    if (it == g_seed.scouts.end()) return false;
    out = it->second;
    return true;
}

std::string setup_problem() {
    Mode mode;
    bool have_seed;
    {
        std::lock_guard lock{g_mutex};
        mode = g_run_mode;
        have_seed = !g_run_key.empty() && g_seed.slot_data.is_object() && !g_seed.slot_data.empty();
    }
    if (have_seed) return {};
    if (mode == Mode::Randomizer) {
        return "Not randomized yet: press Esc, open the AP tab, choose your settings and press "
               "\"Make this seed and play it\".";
    }
    if (mode == Mode::Archipelago && status().state != State::Connected) {
        return "Not connected to Archipelago: press Esc, open the AP tab, fill in the room and press Connect.";
    }
    return {};
}

std::string active_save_key() {
    std::lock_guard lock{g_mutex};
    return g_run_key;
}

std::string connected_save_key() {
    const Status s = status();
    if (s.state != State::Connected || s.seed.empty()) return {};
    return sanitize(s.seed) + "_" + sanitize(s.slot_name);
}

bool restart_needed(std::string& why) {
    const std::string connected_key = connected_save_key();
    std::lock_guard lock{g_mutex};
    if (g_config.mode != g_run_mode) {
        why = g_config.mode == Mode::Archipelago  ? "Restart to start Archipelago mode."
              : g_config.mode == Mode::Randomizer ? "Restart to start the randomizer."
                                                  : "Restart to go back to the normal game.";
        return true;
    }
    if (g_run_mode == Mode::Randomizer && g_config.rando_key != g_run_key) {
        why = "Restart to play the new seed.";
        return true;
    }
    if (g_run_mode == Mode::Archipelago && !connected_key.empty() && connected_key != g_run_key) {
        why = g_run_key.empty() ? "Restart to load this seed's save." : "This room is a different seed: restart to load its save.";
        return true;
    }
    return false;
}

SeedData seed_data() {
    SeedData d;
    if (!active()) return d;
    if (connected_to_run_seed()) {
        d.valid = true;
        d.slot_data = slot_data();
        for (const NetworkItem& it : items()) {
            d.items.push_back(it.item);
            d.item_players.push_back(it.player);
        }
        if (!d.slot_data.is_object() || d.slot_data.empty()) d.valid = false;
        if (d.valid) {
            std::lock_guard lock{g_mutex};
            if (g_seed.slot_data.is_object() && g_seed.slot_data.contains("halberd_consumables")) {
                d.slot_data["halberd_consumables"] = g_seed.slot_data["halberd_consumables"];
            }
            return d;
        }
    }
    std::lock_guard lock{g_mutex};
    if (g_run_key.empty() || !g_seed.slot_data.is_object() || g_seed.slot_data.empty()) return d;
    d.valid = true;
    d.slot_data = g_seed.slot_data;
    if (g_run_mode == Mode::Randomizer) {
        for (int64_t loc : g_seed.order) {
            auto it = g_seed.placements.find(loc);
            if (it == g_seed.placements.end()) continue;
            d.items.push_back(it->second);
            d.item_players.push_back(1);
        }
        return d;
    }
    d.items = g_seed.items;
    d.item_players = g_seed.item_players;
    return d;
}

bool location_done(int64_t location) {
    {
        std::lock_guard lock{g_mutex};
        if (g_seed.done.count(location)) return true;
    }
    if (connected_to_run_seed()) {
        return checked_locations().count(location) != 0;
    }
    return false;
}

void mark_location(int64_t location) {
    int64_t found = -1;
    {
        std::lock_guard lock{g_mutex};
        if (g_run_key.empty()) return;
        if (!g_seed.done.insert(location).second) return;
        g_seed.dirty = true;
        log("check " + std::to_string(location));
        if (g_run_mode == Mode::Randomizer) {
            g_seed.order.push_back(location);
            auto it = g_seed.placements.find(location);
            if (it != g_seed.placements.end()) found = it->second;
        } else {
            g_seed.pending.insert(location);
        }
    }
    if (found >= 0) {
        add_local_message({{"Found ", 0}, {local_item_name(found), 0xEE00EE}, {" (" + local_location_name(location) + ")", 0}},
                          true);
    }
}

void mark_goal() {
    std::lock_guard lock{g_mutex};
    if (!g_seed.goal) {
        g_seed.goal = true;
        g_seed.dirty = true;
        g_goal_sent_session = 0;
        log("goal reached");
        if (g_run_mode == Mode::Randomizer) add_local_message({{"Zero-Two is beaten: the seed is complete!", 0x00FF7F}}, true);
    }
}

bool goal_done() {
    std::lock_guard lock{g_mutex};
    return g_seed.goal;
}

size_t items_applied() {
    std::lock_guard lock{g_mutex};
    return g_seed.applied;
}

void set_items_applied(size_t n) {
    std::lock_guard lock{g_mutex};
    if (g_seed.applied != n) {
        g_seed.applied = n;
        g_seed.dirty = true;
    }
}

void state_frame() {
    if (!active()) return;
    const bool connected = connected_to_run_seed();
    std::vector<int64_t> to_send;
    {
        std::lock_guard lock{g_mutex};
        if (connected && !g_seed.pending.empty()) {
            to_send.assign(g_seed.pending.begin(), g_seed.pending.end());
            g_seed.pending.clear();
            g_seed.dirty = true;
        }
    }
    if (!to_send.empty()) {
        check_locations(to_send);
    }
    // The goal, once per connection (the server ignores repeats).
    {
        static bool was_connected = false;
        if (connected && !was_connected) g_connection_count++;
        was_connected = connected;
        bool send_goal = false;
        {
            std::lock_guard lock{g_mutex};
            if (connected && g_seed.goal && g_goal_sent_session != g_connection_count) {
                g_goal_sent_session = g_connection_count;
                send_goal = true;
            }
        }
        if (send_goal) goal_complete();
    }
    if (connected) {
        const uint64_t gen = generation();
        if (gen != g_seen_generation) {
            g_seen_generation = gen;
            const json sd = slot_data();
            const std::vector<NetworkItem> its = items();
            const std::set<int64_t> checked = checked_locations();
            const std::map<int64_t, NetworkItem> scouted = scouted_locations();
            const int my_slot = status().slot;
            std::lock_guard lock{g_mutex};
            for (const auto& [loc, n] : scouted) {
                LocationItem li;
                li.item = n.item;
                li.ours = n.player == my_slot;
                li.flags = n.flags;
                g_seed.scouts[loc] = li;
            }
            if (sd.is_object() && !sd.empty()) g_seed.slot_data = sd;
            if (its.size() >= g_seed.items.size()) {
                g_seed.items.clear();
                g_seed.item_players.clear();
                for (const NetworkItem& it : its) {
                    g_seed.items.push_back(it.item);
                    g_seed.item_players.push_back(it.player);
                }
            }
            for (int64_t l : checked) g_seed.done.insert(l);
            // Which consumables are checks: the room has their locations
            // (the slot data doesn't say).
            if (g_seed.slot_data.is_object()) {
                int kinds = 0;
                std::set<int64_t> all = missing_locations();
                all.insert(checked.begin(), checked.end());
                for (int64_t l : all) {
                    const int k = consumable_kind(l);
                    if (k == 3) kinds |= 1;
                    if (k == 4) kinds |= 2;
                    if (k == 5) kinds |= 4;
                }
                g_seed.slot_data["halberd_consumables"] = kinds;
            }
            g_seed.dirty = true;
        }
    }
    std::lock_guard lock{g_mutex};
    const auto now = std::chrono::steady_clock::now();
    if (g_seed.dirty && now - g_last_save > std::chrono::seconds(2)) {
        g_last_save = now;
        save_seed_locked();
    }
}

void select_save_file() {
    std::string key;
    {
        std::lock_guard lock{g_mutex};
        if (g_run_mode == Mode::Normal) return;
        key = g_run_key.empty() ? std::string("no-seed-yet") : g_run_key;
    }
    ultramodern::change_save_file(u8"archipelago", std::u8string(key.begin(), key.end()));
    log("save file: saves/archipelago/" + key + ".bin");
}

} // namespace halberd::ap
