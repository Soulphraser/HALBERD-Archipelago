// Copyright (C) 2026 HALBERD contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// halberd-recomp: Archipelago client (ap_client.hpp).
//
// One manager thread owns the socket: it opens it (wss:// then ws:// when the
// address has no scheme), waits for it to close, and reconnects while we
// still want to be connected. IXWebSocket delivers messages on its own
// thread; they are handled there under g_mutex, and replies are sent from
// there too. Everything the game and the menu read is a copy taken under
// that mutex.
//
// The protocol (Archipelago's docs/network protocol.md): the server opens
// with RoomInfo; we ask for the data package of the room's games (names for
// the log) and send Connect; Connected carries our slot, its checked and
// missing locations and its slot data; ReceivedItems sends items (index 0 =
// all of them again); RoomUpdate more checked locations; PrintJSON text;
// Bounced DeathLinks. We send LocationChecks, StatusUpdate (goal), Bounce
// (DeathLink), ConnectUpdate (DeathLink on/off), Set (data storage), Say.

#include "archipelago/ap_client.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <thread>
#include <unordered_map>

#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>

using nlohmann::json;

namespace halberd::ap {
namespace {

constexpr int kDefaultPort = 38281;
constexpr size_t kMaxMessages = 400;

// Colours (Archipelago's own text colours, as its clients draw them).
constexpr uint32_t kColorMe = 0xEE00EE;          // our own name (magenta)
constexpr uint32_t kColorPlayer = 0xFAFAD2;      // other players (light yellow)
constexpr uint32_t kColorProgression = 0xAF99EF; // plum
constexpr uint32_t kColorUseful = 0x6D8BE8;      // slate blue
constexpr uint32_t kColorTrap = 0xFA8072;        // salmon
constexpr uint32_t kColorFiller = 0x00EEEE;      // cyan
constexpr uint32_t kColorLocation = 0x00FF7F;    // spring green
constexpr uint32_t kColorEntrance = 0x6495ED;

struct GameNames {
    std::unordered_map<int64_t, std::string> items;
    std::unordered_map<int64_t, std::string> locations;
};

struct Shared {
    // What we were asked to do.
    bool want = false;
    std::string address, slot_name, password;
    bool death_link = false;
    bool tracker = false;  // set_tracker_client
    uint64_t session = 0;  // bumped on every connect()/disconnect()

    // What we know.
    Status status;
    uint64_t generation = 0;
    std::vector<NetworkItem> items;
    std::set<int64_t> checked, missing;
    std::map<int64_t, NetworkItem> scouts;  // what's at each of our locations (LocationInfo)
    json slot_data;
    std::map<int, std::string> player_names;  // slot -> name (our team)
    std::map<int, std::string> player_games;  // slot -> game
    std::map<std::string, GameNames> games;   // game -> names
    std::vector<std::string> room_games;
    json server_version;
    std::vector<Message> messages;
    size_t messages_total = 0;  // ever added (messages keeps the last kMaxMessages)
    std::vector<std::pair<std::string, std::string>> deaths;  // waiting: source, cause
    double last_death_sent = 0.0;
    std::string uuid;
    bool slot_connected = false;  // Connected arrived on the current socket
    bool refused = false;         // ConnectionRefused on the current socket
};

// Never destroyed: the manager thread outlives main(), and the program can
// exit while it waits on these.
std::mutex& g_mutex = *new std::mutex;
std::condition_variable& g_cv = *new std::condition_variable;
Shared& g = *new Shared;
std::shared_ptr<ix::WebSocket>& g_socket = *new std::shared_ptr<ix::WebSocket>;  // the open (or opening) socket
std::thread g_manager;
std::atomic<bool> g_quit{false};
std::once_flag g_start_once;

double now_seconds() {
    using namespace std::chrono;
    return duration<double>(system_clock::now().time_since_epoch()).count();
}

std::string make_uuid() {
    std::random_device rd;
    std::mt19937_64 rng(rd());
    char buf[33];
    snprintf(buf, sizeof(buf), "%016llx%016llx", static_cast<unsigned long long>(rng()),
             static_cast<unsigned long long>(rng()));
    return buf;
}

void log_line(const char* fmt, const std::string& a = {}) {
    fprintf(stdout, "[halberd] archipelago: ");
    fprintf(stdout, fmt, a.c_str());
    fprintf(stdout, "\n");
    fflush(stdout);
}

void add_message(Message m) {  // g_mutex held
    g.messages.push_back(std::move(m));
    g.messages_total++;
    if (g.messages.size() > kMaxMessages) {
        g.messages.erase(g.messages.begin(), g.messages.begin() + (g.messages.size() - kMaxMessages));
    }
}

void add_text(const std::string& text, uint32_t color = 0) {  // g_mutex held
    Message m;
    m.parts.push_back({text, color});
    add_message(std::move(m));
}

// Where to find trusted CA certificates for wss:// (Windows: its own store).
std::string ca_file() {
#if defined(_WIN32)
    return "SYSTEM";
#else
    static const char* const kBundles[] = {
        "/etc/ssl/certs/ca-certificates.crt",  // Debian, Ubuntu, Arch, Gentoo
        "/etc/pki/tls/certs/ca-bundle.crt",    // Fedora, RHEL
        "/etc/ssl/ca-bundle.pem",              // openSUSE
        "/etc/pki/tls/cacert.pem",             // OpenELEC
        "/etc/ssl/cert.pem",                   // macOS, Alpine, BSDs
    };
    std::error_code ec;
    for (const char* path : kBundles) {
        if (std::filesystem::exists(path, ec)) {
            return path;
        }
    }
    return "NONE";
#endif
}

// "host", "host:port", "ws://host:port", "wss://host:port/path" -> the URLs
// to try, in order.
std::vector<std::string> urls_for(std::string address) {
    auto trim = [](std::string& s) {
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '/')) s.pop_back();
        size_t i = 0;
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t')) i++;
        s.erase(0, i);
    };
    trim(address);
    if (address.empty()) {
        return {};
    }
    // Archipelago's room pages show "/connect archipelago.gg:12345".
    if (address.rfind("/connect ", 0) == 0) {
        address = address.substr(9);
        trim(address);
    }
    std::string scheme;
    if (address.rfind("wss://", 0) == 0) {
        scheme = "wss://";
        address = address.substr(6);
    } else if (address.rfind("ws://", 0) == 0) {
        scheme = "ws://";
        address = address.substr(5);
    }
    // A port, unless one is given (host:port, or [v6]:port).
    const size_t slash = address.find('/');
    std::string host = address.substr(0, slash);
    const std::string path = slash == std::string::npos ? "" : address.substr(slash);
    const size_t close_bracket = host.rfind(']');
    const size_t colon = host.rfind(':');
    const bool has_port = colon != std::string::npos && (close_bracket == std::string::npos || colon > close_bracket);
    if (!has_port) {
        host += ":" + std::to_string(kDefaultPort);
    }
    if (!scheme.empty()) {
        return {scheme + host + path};
    }
    // localhost / LAN servers usually have no TLS: try ws:// first there.
    const bool local = host.rfind("localhost", 0) == 0 || host.rfind("127.", 0) == 0 || host.rfind("192.168.", 0) == 0 ||
                       host.rfind("10.", 0) == 0 || host.rfind("[::1]", 0) == 0;
    if (local) {
        return {"ws://" + host + path, "wss://" + host + path};
    }
    return {"wss://" + host + path, "ws://" + host + path};
}

void send_json(const json& commands) {  // any thread; takes nothing
    std::shared_ptr<ix::WebSocket> s;
    {
        std::lock_guard lock{g_mutex};
        s = g_socket;
    }
    if (s) {
        s->sendText(commands.dump());
    }
}

// ---- messages from the server (IXWebSocket's thread)

std::string name_of_player(int slot) {  // g_mutex held
    auto it = g.player_names.find(slot);
    if (it != g.player_names.end()) return it->second;
    if (slot == 0) return "Server";
    return "Player " + std::to_string(slot);
}
const GameNames* names_of_slot(int slot) {  // g_mutex held
    auto git = g.player_games.find(slot);
    if (git == g.player_games.end()) return nullptr;
    auto it = g.games.find(git->second);
    return it == g.games.end() ? nullptr : &it->second;
}
std::string name_of_item(int64_t item, int owner) {  // g_mutex held
    if (const GameNames* n = names_of_slot(owner)) {
        auto it = n->items.find(item);
        if (it != n->items.end()) return it->second;
    }
    // Our own game's names whoever "owns" it (e.g. before slot_info arrives).
    auto own = g.games.find(kGameName);
    if (own != g.games.end()) {
        auto it = own->second.items.find(item);
        if (it != own->second.items.end()) return it->second;
    }
    return "Item " + std::to_string(item);
}
std::string name_of_location(int64_t location, int owner) {  // g_mutex held
    if (const GameNames* n = names_of_slot(owner)) {
        auto it = n->locations.find(location);
        if (it != n->locations.end()) return it->second;
    }
    return "Location " + std::to_string(location);
}
uint32_t item_color(int flags) {
    if (flags & 1) return kColorProgression;
    if (flags & 2) return kColorUseful;
    if (flags & 4) return kColorTrap;
    return kColorFiller;
}

int64_t as_int(const json& v) {
    if (v.is_number_integer()) return v.get<int64_t>();
    if (v.is_number()) return static_cast<int64_t>(v.get<double>());
    if (v.is_string()) {
        try {
            return std::stoll(v.get<std::string>());
        } catch (...) {
        }
    }
    return 0;
}

void handle_print_json(const json& cmd) {  // g_mutex held
    Message m;
    const int me = g.status.slot;
    if (cmd.contains("receiving") && as_int(cmd["receiving"]) == me) m.about_me = true;
    if (cmd.contains("item") && cmd["item"].is_object() && as_int(cmd["item"].value("player", json(0))) == me) {
        m.about_me = true;
    }
    if (!cmd.contains("data") || !cmd["data"].is_array()) return;
    for (const json& part : cmd["data"]) {
        const std::string type = part.value("type", "text");
        const std::string text = part.contains("text") && part["text"].is_string() ? part["text"].get<std::string>() : "";
        MessagePart p;
        if (type == "player_id") {
            const int slot = static_cast<int>(as_int(part["text"]));
            p.text = name_of_player(slot);
            p.color = slot == me ? kColorMe : kColorPlayer;
        } else if (type == "player_name") {
            p.text = text;
            p.color = kColorPlayer;
        } else if (type == "item_id") {
            p.text = name_of_item(as_int(part["text"]), static_cast<int>(as_int(part.value("player", json(0)))));
            p.color = item_color(static_cast<int>(as_int(part.value("flags", json(0)))));
        } else if (type == "item_name") {
            p.text = text;
            p.color = item_color(static_cast<int>(as_int(part.value("flags", json(0)))));
        } else if (type == "location_id") {
            p.text = name_of_location(as_int(part["text"]), static_cast<int>(as_int(part.value("player", json(0)))));
            p.color = kColorLocation;
        } else if (type == "location_name") {
            p.text = text;
            p.color = kColorLocation;
        } else if (type == "entrance_name") {
            p.text = text;
            p.color = kColorEntrance;
        } else {
            p.text = text;
        }
        m.parts.push_back(std::move(p));
    }
    // Plain chat lines with nothing coloured: keep as they are.
    add_message(std::move(m));
}

void send_connect(ix::WebSocket& ws) {  // g_mutex held
    json version = g.server_version.is_object() ? g.server_version
                                                : json{{"major", 0}, {"minor", 6}, {"build", 7}, {"class", "Version"}};
    version["class"] = "Version";
    json tags = json::array({"AP"});
    if (g.death_link) tags.push_back("DeathLink");
    if (g.tracker) tags = json::array({"Tracker", "NoText"});
    json connect = {
        {"cmd", "Connect"},
        {"password", g.password},
        {"game", kGameName},
        {"name", g.slot_name},
        {"uuid", g.uuid},
        {"version", version},
        {"items_handling", 0b111},
        {"tags", tags},
        {"slot_data", true},
    };
    ws.sendText(json::array({connect}).dump());
}

void handle_command(ix::WebSocket& ws, const json& cmd) {  // g_mutex held
    const std::string name = cmd.value("cmd", "");
    if (name == "RoomInfo") {
        g.server_version = cmd.value("version", json());
        g.room_games.clear();
        if (cmd.contains("games") && cmd["games"].is_array()) {
            for (const json& gname : cmd["games"]) {
                if (gname.is_string()) g.room_games.push_back(gname.get<std::string>());
            }
        }
        if (cmd.contains("seed_name") && cmd["seed_name"].is_string()) {
            g.status.seed = cmd["seed_name"].get<std::string>();
        }
        // Names for the log: the data package of every game in the room
        // (sent before Connect, so it arrives first).
        json games = json::array();
        for (const std::string& gname : g.room_games) {
            if (!g.games.count(gname)) games.push_back(gname);
        }
        if (!games.empty()) {
            ws.sendText(json::array({{{"cmd", "GetDataPackage"}, {"games", games}}}).dump());
        }
        g.status.text = "Joining the room...";
        send_connect(ws);
    } else if (name == "DataPackage") {
        const json& games = cmd["data"]["games"];
        if (games.is_object()) {
            for (auto it = games.begin(); it != games.end(); ++it) {
                GameNames names;
                const json& data = it.value();
                if (data.contains("item_name_to_id") && data["item_name_to_id"].is_object()) {
                    for (auto i = data["item_name_to_id"].begin(); i != data["item_name_to_id"].end(); ++i) {
                        names.items[as_int(i.value())] = i.key();
                    }
                }
                if (data.contains("location_name_to_id") && data["location_name_to_id"].is_object()) {
                    for (auto i = data["location_name_to_id"].begin(); i != data["location_name_to_id"].end(); ++i) {
                        names.locations[as_int(i.value())] = i.key();
                    }
                }
                g.games[it.key()] = std::move(names);
            }
        }
    } else if (name == "Connected") {
        g.slot_connected = true;
        g.status.state = State::Connected;
        g.status.reconnecting = false;
        g.status.team = static_cast<int>(as_int(cmd.value("team", json(0))));
        g.status.slot = static_cast<int>(as_int(cmd.value("slot", json(0))));
        g.status.slot_name = g.slot_name;
        g.player_names.clear();
        if (cmd.contains("players") && cmd["players"].is_array()) {
            for (const json& p : cmd["players"]) {
                if (as_int(p.value("team", json(0))) != g.status.team) continue;
                std::string alias = p.value("alias", std::string());
                if (alias.empty()) alias = p.value("name", std::string());
                g.player_names[static_cast<int>(as_int(p["slot"]))] = alias;
            }
        }
        g.player_games.clear();
        if (cmd.contains("slot_info") && cmd["slot_info"].is_object()) {
            for (auto it = cmd["slot_info"].begin(); it != cmd["slot_info"].end(); ++it) {
                g.player_games[static_cast<int>(as_int(json(it.key())))] = it.value().value("game", std::string());
            }
        }
        g.checked.clear();
        g.missing.clear();
        if (cmd.contains("checked_locations")) {
            for (const json& l : cmd["checked_locations"]) g.checked.insert(as_int(l));
        }
        if (cmd.contains("missing_locations")) {
            for (const json& l : cmd["missing_locations"]) g.missing.insert(as_int(l));
        }
        g.slot_data = cmd.value("slot_data", json::object());
        // What's at our locations, to show it in the game.
        if (!g.tracker) {
            json locs = json::array();
            for (int64_t l : g.checked) locs.push_back(l);
            for (int64_t l : g.missing) locs.push_back(l);
            ws.sendText(json::array({{{"cmd", "LocationScouts"}, {"locations", locs}, {"create_as_hint", 0}}}).dump());
        }
        g.generation++;
        g.status.text = "Connected as " + g.slot_name;
        add_text("Connected to the room as " + g.slot_name + ".", kColorLocation);
        log_line("connected as %s", g.slot_name);
    } else if (name == "ConnectionRefused") {
        std::string why;
        if (cmd.contains("errors") && cmd["errors"].is_array()) {
            for (const json& e : cmd["errors"]) {
                const std::string code = e.is_string() ? e.get<std::string>() : "";
                std::string text = code;
                if (code == "InvalidSlot") text = "No slot with that name in this room";
                else if (code == "InvalidGame") text = "That slot isn't a Kirby 64 slot";
                else if (code == "InvalidPassword") text = "Wrong password";
                else if (code == "IncompatibleVersion") text = "The server's Archipelago version is incompatible";
                else if (code == "InvalidItemsHandling") text = "The server rejected the item settings";
                if (!why.empty()) why += "; ";
                why += text;
            }
        }
        if (why.empty()) why = "Refused by the server";
        g.refused = true;
        g.want = false;
        g.status.state = State::Failed;
        g.status.refused = true;
        g.status.text = why;
        add_text("Connection refused: " + why, kColorTrap);
        log_line("refused: %s", why);
    } else if (name == "ReceivedItems") {
        const int64_t index = as_int(cmd.value("index", json(0)));
        std::vector<NetworkItem> received;
        if (cmd.contains("items") && cmd["items"].is_array()) {
            for (const json& it : cmd["items"]) {
                NetworkItem n;
                n.item = as_int(it.value("item", json(0)));
                n.location = as_int(it.value("location", json(0)));
                n.player = static_cast<int>(as_int(it.value("player", json(0))));
                n.flags = static_cast<int>(as_int(it.value("flags", json(0))));
                received.push_back(n);
            }
        }
        if (index == 0) {
            g.items = std::move(received);
        } else if (static_cast<size_t>(index) == g.items.size()) {
            g.items.insert(g.items.end(), received.begin(), received.end());
        } else {
            // Out of step: ask for everything again.
            ws.sendText(json::array({{{"cmd", "Sync"}}}).dump());
            return;
        }
        g.generation++;
    } else if (name == "LocationInfo") {
        if (cmd.contains("locations") && cmd["locations"].is_array()) {
            for (const json& it : cmd["locations"]) {
                NetworkItem n;
                n.item = as_int(it.value("item", json(0)));
                n.location = as_int(it.value("location", json(0)));
                n.player = static_cast<int>(as_int(it.value("player", json(0))));
                n.flags = static_cast<int>(as_int(it.value("flags", json(0))));
                g.scouts[n.location] = n;
            }
            g.generation++;
            log_line("scouted %s locations", std::to_string(cmd["locations"].size()));
        }
    } else if (name == "RoomUpdate") {
        bool changed = false;
        if (cmd.contains("checked_locations")) {
            for (const json& l : cmd["checked_locations"]) {
                const int64_t id = as_int(l);
                if (g.checked.insert(id).second) changed = true;
                g.missing.erase(id);
            }
        }
        if (cmd.contains("players") && cmd["players"].is_array()) {
            for (const json& p : cmd["players"]) {
                if (as_int(p.value("team", json(0))) != g.status.team) continue;
                std::string alias = p.value("alias", std::string());
                if (alias.empty()) alias = p.value("name", std::string());
                g.player_names[static_cast<int>(as_int(p["slot"]))] = alias;
            }
        }
        if (changed) g.generation++;
    } else if (name == "PrintJSON") {
        handle_print_json(cmd);
    } else if (name == "Bounced") {
        bool death = false;
        if (cmd.contains("tags") && cmd["tags"].is_array()) {
            for (const json& t : cmd["tags"]) {
                if (t.is_string() && t.get<std::string>() == "DeathLink") death = true;
            }
        }
        if (death && g.death_link && cmd.contains("data") && cmd["data"].is_object()) {
            const json& d = cmd["data"];
            const std::string source = d.value("source", std::string("Someone"));
            const double time = d.contains("time") && d["time"].is_number() ? d["time"].get<double>() : 0.0;
            // Our own death coming back to us.
            if (source == g.slot_name && std::fabs(time - g.last_death_sent) < 0.01) return;
            if (source == g.slot_name) return;
            std::string cause = d.contains("cause") && d["cause"].is_string() ? d["cause"].get<std::string>() : "";
            g.deaths.emplace_back(source, cause);
            add_text(cause.empty() ? "DeathLink: " + source + " died." : "DeathLink: " + cause, kColorTrap);
        }
    } else if (name == "InvalidPacket") {
        log_line("server says invalid packet: %s", cmd.dump());
    }
}

void on_message(ix::WebSocket& ws, uint64_t session, const ix::WebSocketMessagePtr& msg) {
    if (msg->type != ix::WebSocketMessageType::Message) return;
    json commands;
    try {
        commands = json::parse(msg->str);
    } catch (const std::exception& e) {
        log_line("bad message from the server: %s", e.what());
        return;
    }
    std::lock_guard lock{g_mutex};
    if (session != g.session) return;
    if (!commands.is_array()) commands = json::array({commands});
    for (const json& cmd : commands) {
        if (!cmd.is_object()) continue;
        try {
            handle_command(ws, cmd);
        } catch (const std::exception& e) {
            log_line("couldn't handle a message: %s", e.what());
        }
    }
}

// ---- the manager thread

void manager() {
    std::unique_lock lock{g_mutex};
    std::string preferred_url;  // the URL that worked last time
    while (!g_quit) {
        g_cv.wait(lock, [] { return g_quit || g.want; });
        if (g_quit) break;
        const uint64_t session = g.session;
        std::vector<std::string> urls = urls_for(g.address);
        if (urls.empty()) {
            g.want = false;
            g.status.state = State::Failed;
            g.status.text = "Enter the server's address";
            continue;
        }
        if (!preferred_url.empty() && std::find(urls.begin(), urls.end(), preferred_url) != urls.end()) {
            std::stable_partition(urls.begin(), urls.end(), [&](const std::string& u) { return u == preferred_url; });
        }
        const bool was_connected = g.status.state == State::Connected || g.status.reconnecting;
        if (!was_connected) {
            g.status.state = State::Connecting;
            g.status.text = "Connecting to " + g.address + "...";
        }
        std::string last_error;
        bool opened_any = false;
        for (const std::string& url : urls) {
            if (g_quit || !g.want || g.session != session) break;
            auto ws = std::make_shared<ix::WebSocket>();
            ws->setUrl(url);
            ws->disableAutomaticReconnection();
            ws->setPingInterval(30);
            ws->setHandshakeTimeout(10);
            ws->enablePerMessageDeflate();  // servers warn clients without it
            ix::SocketTLSOptions tls;
            tls.caFile = ca_file();
            tls.tls = url.rfind("wss://", 0) == 0;
            ws->setTLSOptions(tls);
            struct Flags {
                std::atomic<bool> opened{false}, closed{false};
                std::string error;
                std::mutex m;
            };
            auto flags = std::make_shared<Flags>();
            ix::WebSocket* raw = ws.get();
            ws->setOnMessageCallback([raw, session, flags](const ix::WebSocketMessagePtr& msg) {
                switch (msg->type) {
                    case ix::WebSocketMessageType::Open:
                        flags->opened = true;
                        g_cv.notify_all();
                        break;
                    case ix::WebSocketMessageType::Close:
                        flags->closed = true;
                        g_cv.notify_all();
                        break;
                    case ix::WebSocketMessageType::Error: {
                        {
                            std::lock_guard l{flags->m};
                            flags->error = msg->errorInfo.reason;
                        }
                        flags->closed = true;
                        g_cv.notify_all();
                        break;
                    }
                    case ix::WebSocketMessageType::Message:
                        on_message(*raw, session, msg);
                        break;
                    default:
                        break;
                }
            });
            g_socket = ws;
            g.slot_connected = false;
            g.refused = false;
            lock.unlock();
            log_line("opening %s", url);
            ws->start();
            lock.lock();
            // Wait for it to open (or fail), then for it to close.
            g_cv.wait_for(lock, std::chrono::seconds(15),
                          [&] { return g_quit || flags->opened || flags->closed || g.session != session; });
            if (flags->opened) {
                opened_any = true;
                preferred_url = url;
                g_cv.wait(lock, [&] { return g_quit || flags->closed || g.session != session || !g.want; });
            }
            {
                std::lock_guard l{flags->m};
                if (!flags->error.empty()) last_error = flags->error;
            }
            g_socket.reset();
            lock.unlock();
            ws->stop();
            lock.lock();
            if (opened_any) break;  // it was this URL; don't try the other scheme
        }
        if (g_quit) break;
        if (g.session != session || !g.want) {
            if (!g.want && g.status.state != State::Failed) {
                g.status.state = State::Disconnected;
                g.status.text = "Disconnected";
                g.status.reconnecting = false;
            }
            continue;
        }
        if (g.refused) continue;  // ConnectionRefused set want = false and the text
        // Lost or never reached: keep trying once we've been connected;
        // the first time, give up and say why.
        if (was_connected || g.slot_connected) {
            g.status.reconnecting = true;
            g.status.text = "Connection lost, reconnecting...";
            add_text("Connection to the server lost; reconnecting.", kColorTrap);
            g_cv.wait_for(lock, std::chrono::seconds(5), [&] { return g_quit || g.session != session; });
            continue;
        }
        g.want = false;
        g.status.state = State::Failed;
        g.status.text = opened_any ? "The server closed the connection"
                                   : "Couldn't reach " + g.address + (last_error.empty() ? "" : " (" + last_error + ")");
        log_line("%s", g.status.text);
    }
}

void ensure_started() {
    std::call_once(g_start_once, [] {
        ix::initNetSystem();
        g_manager = std::thread(manager);
        g_manager.detach();  // lives as long as the program
    });
}

} // namespace

void connect(const std::string& address, const std::string& slot_name, const std::string& password, bool death_link) {
    ensure_started();
    std::lock_guard lock{g_mutex};
    g.session++;
    g.want = true;
    g.address = address;
    g.slot_name = slot_name;
    g.password = password;
    g.death_link = death_link;
    if (g.uuid.empty()) g.uuid = make_uuid();
    g.status = Status{};
    g.status.state = State::Connecting;
    g.status.text = "Connecting to " + address + "...";
    g.items.clear();
    g.checked.clear();
    g.missing.clear();
    g.scouts.clear();
    g.slot_data = json();
    g.deaths.clear();
    g.generation++;
    g_cv.notify_all();
}

void disconnect() {
    ensure_started();
    std::lock_guard lock{g_mutex};
    g.session++;
    g.want = false;
    g.status.state = State::Disconnected;
    g.status.text = "Disconnected";
    g.status.reconnecting = false;
    g_cv.notify_all();
}

void set_tracker_client(bool on) {
    std::lock_guard lock{g_mutex};
    g.tracker = on;
}

std::string tls_ca_file() {
    return ca_file();
}

Status status() {
    std::lock_guard lock{g_mutex};
    return g.status;
}

uint64_t generation() {
    std::lock_guard lock{g_mutex};
    return g.generation;
}

std::vector<NetworkItem> items() {
    std::lock_guard lock{g_mutex};
    return g.items;
}
std::set<int64_t> checked_locations() {
    std::lock_guard lock{g_mutex};
    return g.checked;
}
std::set<int64_t> missing_locations() {
    std::lock_guard lock{g_mutex};
    return g.missing;
}
json slot_data() {
    std::lock_guard lock{g_mutex};
    return g.slot_data;
}

void check_locations(const std::vector<int64_t>& locations) {
    json list = json::array();
    {
        std::lock_guard lock{g_mutex};
        if (g.status.state != State::Connected) return;
        for (int64_t l : locations) {
            if (g.checked.count(l)) continue;
            g.checked.insert(l);
            g.missing.erase(l);
            list.push_back(l);
        }
        if (list.empty()) return;
        g.generation++;
    }
    send_json(json::array({{{"cmd", "LocationChecks"}, {"locations", list}}}));
}

void goal_complete() {
    send_json(json::array({{{"cmd", "StatusUpdate"}, {"status", 30}}}));
}

void set_death_link(bool on) {
    json tags = json::array({"AP"});
    {
        std::lock_guard lock{g_mutex};
        if (g.death_link == on) return;
        g.death_link = on;
        if (on) tags.push_back("DeathLink");
        if (g.status.state != State::Connected) return;
    }
    send_json(json::array({{{"cmd", "ConnectUpdate"}, {"tags", tags}}}));
}

bool death_link() {
    std::lock_guard lock{g_mutex};
    return g.death_link;
}

void send_death(const std::string& cause) {
    json bounce;
    {
        std::lock_guard lock{g_mutex};
        if (!g.death_link || g.status.state != State::Connected) return;
        g.last_death_sent = now_seconds();
        bounce = {{"cmd", "Bounce"},
                  {"tags", json::array({"DeathLink"})},
                  {"data", {{"time", g.last_death_sent}, {"source", g.slot_name}, {"cause", cause}}}};
        add_text("DeathLink sent: " + cause, kColorTrap);
    }
    send_json(json::array({bounce}));
}

bool take_death(std::string& source, std::string& cause) {
    std::lock_guard lock{g_mutex};
    if (g.deaths.empty()) return false;
    source = g.deaths.front().first;
    cause = g.deaths.front().second;
    g.deaths.erase(g.deaths.begin());
    return true;
}

void storage_replace(const std::string& key, const json& value) {
    send_json(json::array({{{"cmd", "Set"},
                            {"key", key},
                            {"default", value},
                            {"want_reply", false},
                            {"operations", json::array({{{"operation", "replace"}, {"value", value}}})}}}));
}

std::vector<Message> messages(size_t since, size_t& total) {
    std::lock_guard lock{g_mutex};
    total = g.messages_total;
    const size_t first_kept = g.messages_total - g.messages.size();
    const size_t from = std::max(since, first_kept) - first_kept;
    return std::vector<Message>(g.messages.begin() + static_cast<ptrdiff_t>(std::min(from, g.messages.size())),
                                g.messages.end());
}

void add_local_message(const std::vector<MessagePart>& parts, bool about_me) {
    std::lock_guard lock{g_mutex};
    Message m;
    m.parts = parts;
    m.about_me = about_me;
    add_message(std::move(m));
}

std::map<int64_t, NetworkItem> scouted_locations() {
    std::lock_guard lock{g_mutex};
    return g.scouts;
}

void say(const std::string& text) {
    if (text.empty()) return;
    send_json(json::array({{{"cmd", "Say"}, {"text", text}}}));
}

std::string player_name(int slot) {
    std::lock_guard lock{g_mutex};
    return name_of_player(slot);
}
std::string item_name(int64_t item, int owner_slot) {
    std::lock_guard lock{g_mutex};
    return name_of_item(item, owner_slot);
}
std::string location_name(int64_t location, int owner_slot) {
    std::lock_guard lock{g_mutex};
    return name_of_location(location, owner_slot);
}

std::string describe_received(const NetworkItem& item) {
    std::lock_guard lock{g_mutex};
    std::string s = name_of_item(item.item, g.status.slot);
    if (item.player != g.status.slot && item.player != 0) {
        s += " (from " + name_of_player(item.player) + ")";
    }
    return s;
}

} // namespace halberd::ap
