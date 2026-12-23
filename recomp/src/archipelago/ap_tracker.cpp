// Copyright (C) 2026 HALBERD contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// halberd-recomp: the tracker (archipelago.hpp), in a window of its own.
//
// "Open PopTracker" on the AP page starts a second copy of this program with
// --tracker=<mode>, which runs only this file: an SDL window drawn with
// ImGui. It stays open beside the game (on another screen too) and follows
// it by itself:
//   randomizer   the seed's own file (<data>/archipelago/rando_*.json, saved
//                as Kirby plays): the checks made and the items they held.
//   Archipelago  its own connection to the room (tag "Tracker") with the
//                server, slot name and password of config.json; without one,
//                the seed's file as the game last saved it.
// live.json says which planet or stage Kirby is on.
//
// The pictures, maps and layout are Run_In_A_Week's PopTracker pack, "Kirby
// 64 AP Tracker" (https://github.com/RunInAWeek/Kirby-64-Archipelago-Tracker).
// It isn't part of HALBERD: the pack (v1.1, known by its SHA-256) is
// downloaded from its own release page the first time and kept in
// <data>/archipelago/tracker/. PopTracker itself (black-sliver) isn't used:
// this reads the pack's JSON, and what can be reached comes from the
// APWorld's logic (ap_rando.cpp), which knows shuffled stages too.

#include "archipelago/archipelago.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <regex>
#include <set>
#include <thread>

#include <SDL2/SDL.h>

#include <ixwebsocket/IXHttpClient.h>
#include <ixwebsocket/IXNetSystem.h>
#include <mbedtls/sha256.h>

#include "imgui.h"
#include "backends/imgui_impl_sdlrenderer2.h"
#include "imgui/imgui_impl_sdl2_custom.h"  // RT64's copy, built into it
#include "miniz.h"
#undef compress  // (zlib's names, which miniz takes)
#include "stb/stb_image.h"

#include "archipelago/ap_client.hpp"
#include "halberd.hpp"
#include "menu.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

using nlohmann::json;

namespace halberd::ap {

bool tracker_open(Mode mode) {
    return halberd::launch_copy(mode == Mode::Randomizer ? "--tracker=randomizer" : "--tracker=archipelago");
}

namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

constexpr const char* kPackUrl =
    "https://github.com/RunInAWeek/Kirby-64-Archipelago-Tracker/releases/download/v1.1/Kirby64_AP_v1.1.zip";
constexpr const char* kPackPage = "https://github.com/RunInAWeek/Kirby-64-Archipelago-Tracker/releases";
constexpr const char* kPackFile = "Kirby64_AP_v1.1.zip";
constexpr const char* kPackSha256 = "b7e71d95ade3d381d7372068cfbd93fac98656a3737d3edb34e4578509dde70e";

constexpr int kWorlds = 6;
const char* const kWorldNames[kWorlds] = {"Pop Star", "Rock Star", "Aqua Star", "Neo Star", "Shiver Star", "Ripple Star"};
const char* const kMapIds[kWorlds] = {"pop_star", "rock_star", "aqua_star", "neo_star", "shiver_star", "ripple_star"};
constexpr int kFirstStage[kWorlds + 1] = {1, 4, 8, 12, 16, 20, 23};

int home_world(int stage) {  // the planet a real stage (1-22) is normally on
    for (int w = 0; w < kWorlds; w++) {
        if (stage < kFirstStage[w + 1]) return w;
    }
    return -1;
}

std::string stage_name(int stage) {
    const int w = home_world(stage);
    return w < 0 ? "?" : std::string(kWorldNames[w]) + " " + std::to_string(stage - kFirstStage[w] + 1);
}

std::string lower(std::string s) {
    for (char& c : s) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    return s;
}

bool read_file(const fs::path& p, std::string& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

json read_json_file(const fs::path& p) {
    std::string text;
    if (!read_file(p, text)) return json();
    json j = json::parse(text, nullptr, false);
    return j.is_discarded() ? json() : j;
}

bool write_file(const fs::path& p, const std::string& data) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    fs::path tmp = p;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(data.data(), static_cast<std::streamsize>(data.size()));
        if (!f) return false;
    }
    fs::rename(tmp, p, ec);
    if (ec) {
        fs::remove(p, ec);
        fs::rename(tmp, p, ec);
    }
    return !ec;
}

// ------------------------------------------------------------ one window

// Held while the window is open. A second "Open PopTracker" finds it taken
// and leaves a request instead: the open window comes to the front.
class OnlyOne {
public:
    explicit OnlyOne(const fs::path& p) {
#if defined(_WIN32)
        handle_ = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
        taken_ = handle_ == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION;
#else
        fd_ = open(p.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0644);
        taken_ = fd_ >= 0 && flock(fd_, LOCK_EX | LOCK_NB) != 0;
#endif
    }
    ~OnlyOne() {
#if defined(_WIN32)
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
#else
        if (fd_ >= 0) close(fd_);
#endif
    }
    OnlyOne(const OnlyOne&) = delete;
    OnlyOne& operator=(const OnlyOne&) = delete;
    bool taken() const { return taken_; }

private:
    bool taken_ = false;
#if defined(_WIN32)
    HANDLE handle_ = INVALID_HANDLE_VALUE;
#else
    int fd_ = -1;
#endif
};

// ------------------------------------------------------------ the pack

std::string sha256_hex(const std::string& data) {
    unsigned char out[32] = {};
    if (mbedtls_sha256(reinterpret_cast<const unsigned char*>(data.data()), data.size(), out, 0) != 0) return {};
    std::string hex;
    char b[3];
    for (unsigned char c : out) {
        snprintf(b, sizeof(b), "%02x", c);
        hex += b;
    }
    return hex;
}

// The pack's JSON has // comments and commas before closing brackets.
json parse_jsonc(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool quoted = false;
    for (size_t i = 0; i < s.size(); i++) {
        const char c = s[i];
        if (quoted) {
            out += c;
            if (c == '\\' && i + 1 < s.size()) out += s[++i];
            else if (c == '"') quoted = false;
        } else if (c == '"') {
            quoted = true;
            out += c;
        } else if (c == '/' && i + 1 < s.size() && s[i + 1] == '/') {
            while (i + 1 < s.size() && s[i + 1] != '\n') i++;
        } else if (c == '}' || c == ']') {
            size_t e = out.find_last_not_of(" \t\r\n");
            if (e != std::string::npos && out[e] == ',') out.erase(e, 1);
            out += c;
        } else {
            out += c;
        }
    }
    json j = json::parse(out, nullptr, false);
    return j.is_discarded() ? json() : j;
}

struct PackItem {
    std::string name;
    std::string image;
};

struct Marker {
    int64_t location = 0;
    int map = 0;
    float x = 0, y = 0;  // on the map's picture
    std::string note;    // "Any Bomb"
    std::string image;   // of what it needs
};

struct Pack {
    std::map<std::string, std::string> files;               // path in the pack -> bytes
    std::map<std::string, PackItem> items;                  // code (lower case)
    std::map<std::string, std::vector<std::vector<std::string>>> grids;  // layouts/items.jsonc
    std::vector<Marker> markers;
    std::string maps[kWorlds];

    bool load(const std::string& zip_bytes, std::string& why);
};

bool Pack::load(const std::string& bytes, std::string& why) {
    mz_zip_archive zip{};
    if (!mz_zip_reader_init_mem(&zip, bytes.data(), bytes.size(), 0)) {
        why = "the pack isn't a zip file";
        return false;
    }
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&zip); i++) {
        mz_zip_archive_file_stat st;
        if (!mz_zip_reader_file_stat(&zip, i, &st) || st.m_is_directory || st.m_uncomp_size > (16u << 20)) continue;
        std::string name = st.m_filename;
        const size_t slash = name.find('/');  // everything is in one folder
        if (slash != std::string::npos) name.erase(0, slash + 1);
        std::string data(static_cast<size_t>(st.m_uncomp_size), '\0');
        if (data.empty() || mz_zip_reader_extract_to_mem(&zip, i, data.data(), data.size(), 0)) files[name] = std::move(data);
    }
    mz_zip_reader_end(&zip);
    try {
        for (const json& it : parse_jsonc(files["items/items.jsonc"])) {
            items[lower(it.value("codes", std::string()))] = {it.value("name", std::string()), it.value("img", std::string())};
        }
        const json layout = parse_jsonc(files["layouts/items.jsonc"]);
        for (const auto& [key, grid] : layout.items()) {
            for (const json& row : grid.at("rows")) {
                std::vector<std::string> codes;
                for (const json& code : row) codes.push_back(lower(code.get<std::string>()));
                grids[key].push_back(std::move(codes));
            }
        }
        for (const json& m : parse_jsonc(files["maps/maps.jsonc"])) {
            for (int w = 0; w < kWorlds; w++) {
                if (m.value("name", std::string()) == kMapIds[w]) maps[w] = m.value("img", std::string());
            }
        }
        // Archipelago's location numbers for the pack's section names.
        std::map<std::string, int64_t> numbers;
        const std::string& lua = files["scripts/autotracking/location_mapping.lua"];
        const std::regex entry("\\[(\\d+)\\]\\s*=\\s*\\{\\s*\"(@[^\"]+)\"");
        for (std::sregex_iterator it(lua.begin(), lua.end(), entry), end; it != end; ++it) {
            numbers[(*it)[2].str()] = std::stoll((*it)[1].str());
        }
        for (const json& group : parse_jsonc(files["locations/locations.jsonc"])) {
            const std::string group_name = group.value("name", std::string());
            for (const json& place : group.value("children", json::array())) {
                for (const json& section : place.value("sections", json::array())) {
                    const std::string note = section.value("name", std::string());
                    Marker m;
                    const auto number = numbers.find("@" + group_name + "/" + place.value("name", std::string()) + "/" + note);
                    if (number != numbers.end()) {
                        m.location = number->second;
                    } else {
                        for (int w = 0; w < kWorlds; w++) {
                            if (group_name == std::string(kWorldNames[w]) + " Boss") m.location = 0x200 + w;
                        }
                    }
                    if (m.location == 0) continue;
                    m.note = note;
                    if (!note.empty()) m.image = section.value("chest_unopened_img", std::string());
                    for (const json& at : place.value("map_locations", json::array())) {
                        for (int w = 0; w < kWorlds; w++) {
                            if (at.value("map", std::string()) != kMapIds[w]) continue;
                            m.map = w;
                            m.x = at.value("x", 0.0f);
                            m.y = at.value("y", 0.0f);
                            markers.push_back(m);
                        }
                    }
                }
            }
        }
    } catch (const std::exception& e) {
        why = std::string("the pack couldn't be read: ") + e.what();
        return false;
    }
    if (markers.empty() || items.empty() || grids.empty()) {
        why = "the pack couldn't be read";
        return false;
    }
    return true;
}

// Finds the pack on disk, or downloads it, on a thread of its own.
class PackLoader {
public:
    enum class State { Working, Ready, Failed };

    ~PackLoader() { stop(); }

    void start(const fs::path& dir) {
        stop();
        dir_ = dir;
        percent = 0;
        state = State::Working;
        args_ = std::make_shared<ix::HttpRequestArgs>();
        args_->cancel = false;
        thread_ = std::thread([this] { run(); });
    }
    void stop() {
        if (args_) args_->cancel = true;
        if (thread_.joinable()) thread_.join();
    }

    std::atomic<State> state{State::Working};
    std::atomic<int> percent{0};
    // Once state isn't Working:
    std::string bytes;
    std::string why;

private:
    void run() {
        const fs::path file = dir_ / kPackFile;
        std::string data;
        if (read_file(file, data) && sha256_hex(data) == kPackSha256) {
            bytes = std::move(data);
            state = State::Ready;
            return;
        }
        fprintf(stdout, "[halberd] tracker: downloading %s\n", kPackUrl);
        ix::initNetSystem();
        ix::HttpClient client;
        ix::SocketTLSOptions tls;
        tls.tls = true;
        tls.caFile = tls_ca_file();
        client.setTLSOptions(tls);
        args_->connectTimeout = 15;
        args_->transferTimeout = 120;
        args_->compress = false;
        args_->extraHeaders["User-Agent"] = "HALBERD-Archipelago";
        args_->onProgressCallback = [this](int now, int total) {
            if (total > 0) percent = static_cast<int>(100.0 * now / total);
            return true;
        };
        const ix::HttpResponsePtr r = client.get(kPackUrl, args_);
        if (r->errorCode != ix::HttpErrorCode::Ok || r->statusCode != 200) {
            why = r->errorCode != ix::HttpErrorCode::Ok ? r->errorMsg : "the site answered " + std::to_string(r->statusCode);
            fprintf(stdout, "[halberd] tracker: download failed: %s\n", why.c_str());
            if (const size_t at = why.find(" / error : "); at != std::string::npos) why.erase(0, at + 11);
            state = State::Failed;
            return;
        }
        data = r->body;
        if (sha256_hex(data) != kPackSha256) {
            why = "what came isn't the pack this was made for (its checksum differs)";
            state = State::Failed;
            return;
        }
        write_file(file, data);
        bytes = std::move(data);
        state = State::Ready;
    }

    fs::path dir_;
    ix::HttpRequestArgsPtr args_;
    std::thread thread_;
};

// ------------------------------------------------------------ pictures

struct Picture {
    SDL_Texture* color = nullptr;
    SDL_Texture* gray = nullptr;  // not found yet
    float w = 0, h = 0;           // of the file
};

class Pictures {
public:
    Pictures(SDL_Renderer* r, const Pack& p) : renderer_(r), pack_(p) {}
    ~Pictures() {
        for (auto& [name, p] : cache_) {
            if (p.color) SDL_DestroyTexture(p.color);
            if (p.gray) SDL_DestroyTexture(p.gray);
        }
    }
    Pictures(const Pictures&) = delete;
    Pictures& operator=(const Pictures&) = delete;

    const Picture& get(const std::string& path, bool map = false) {
        auto it = cache_.find(path);
        if (it != cache_.end()) return it->second;
        Picture& p = cache_[path];
        const auto file = pack_.files.find(path);
        if (file == pack_.files.end()) return p;
        int w = 0, h = 0, n = 0;
        stbi_uc* px = stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(file->second.data()),
                                            static_cast<int>(file->second.size()), &w, &h, &n, 4);
        if (px == nullptr) return p;
        std::vector<uint8_t> rgba(px, px + static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        stbi_image_free(px);
        p.w = static_cast<float>(w);
        p.h = static_cast<float>(h);
        if (map) {
            enlarge(rgba, w, h, 4);  // drawn large: keep its pixels crisp
        } else {
            while (std::max(w, h) > 260) halve(rgba, w, h);  // drawn small: without shimmer
        }
        p.color = texture(rgba, w, h);
        if (!map) {
            for (size_t i = 0; i + 3 < rgba.size(); i += 4) {
                const int l = (rgba[i] * 30 + rgba[i + 1] * 59 + rgba[i + 2] * 11) / 100;
                rgba[i] = rgba[i + 1] = rgba[i + 2] = static_cast<uint8_t>(l * 60 / 100);
                rgba[i + 3] = static_cast<uint8_t>(rgba[i + 3] * 75 / 100);
            }
            p.gray = texture(rgba, w, h);
        }
        return p;
    }

private:
    static void halve(std::vector<uint8_t>& px, int& w, int& h) {
        const int nw = w / 2, nh = h / 2;
        std::vector<uint8_t> out(static_cast<size_t>(nw) * static_cast<size_t>(nh) * 4);
        for (int y = 0; y < nh; y++) {
            for (int x = 0; x < nw; x++) {
                int sum[4] = {};
                for (int k = 0; k < 4; k++) {
                    const uint8_t* s = &px[(static_cast<size_t>(y * 2 + k / 2) * static_cast<size_t>(w) + static_cast<size_t>(x * 2 + k % 2)) * 4];
                    for (int c = 0; c < 3; c++) sum[c] += s[c] * s[3];
                    sum[3] += s[3];
                }
                uint8_t* d = &out[(static_cast<size_t>(y) * static_cast<size_t>(nw) + static_cast<size_t>(x)) * 4];
                for (int c = 0; c < 3; c++) d[c] = static_cast<uint8_t>(sum[3] ? sum[c] / sum[3] : 0);
                d[3] = static_cast<uint8_t>(sum[3] / 4);
            }
        }
        px = std::move(out);
        w = nw;
        h = nh;
    }
    static void enlarge(std::vector<uint8_t>& px, int& w, int& h, int by) {
        std::vector<uint8_t> out(px.size() * static_cast<size_t>(by * by));
        for (int y = 0; y < h * by; y++) {
            for (int x = 0; x < w * by; x++) {
                std::memcpy(&out[(static_cast<size_t>(y) * static_cast<size_t>(w * by) + static_cast<size_t>(x)) * 4],
                            &px[(static_cast<size_t>(y / by) * static_cast<size_t>(w) + static_cast<size_t>(x / by)) * 4], 4);
            }
        }
        px = std::move(out);
        w *= by;
        h *= by;
    }
    SDL_Texture* texture(const std::vector<uint8_t>& rgba, int w, int h) {
        SDL_Texture* t = SDL_CreateTexture(renderer_, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
        if (t == nullptr) return nullptr;
        SDL_UpdateTexture(t, nullptr, rgba.data(), w * 4);
        SDL_SetTextureBlendMode(t, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(t, SDL_ScaleModeLinear);
        return t;
    }

    SDL_Renderer* renderer_;
    const Pack& pack_;
    std::map<std::string, Picture> cache_;
};

// ------------------------------------------------------------ the seed

struct Seed {
    bool valid = false;
    json slot_data;
    std::map<int64_t, int> items;  // item -> how many
    std::vector<int64_t> item_list;
    std::set<int64_t> done;
    std::set<int64_t> exists;      // the consumable checks this seed has
    bool goal = false;
    LogicView logic;
    bool split = false;
    int required = 0;
};

enum class Light { Good, Busy, Bad };

class Follower {
public:
    Follower(fs::path dir, Mode mode) : dir_(std::move(dir)), mode_(mode) { set_tracker_client(true); }

    Mode mode() const { return mode_; }
    void set_mode(Mode m) {
        if (m == mode_) return;
        if (mode_ == Mode::Archipelago) disconnect();
        mode_ = m;
        joined_.clear();
        last_ = {};
        seed = Seed{};
        signature_.clear();
    }
    void retry() { joined_.clear(); last_ = {}; }

    // Now and then: looks at the files and the connection. True when
    // something changed.
    bool update() {
        const auto now = Clock::now();
        if (now - last_ < std::chrono::milliseconds(250)) return false;
        last_ = now;
        Config c;
        read_config_file(dir_, c);
        const std::string before = text + std::to_string(static_cast<int>(light)) + spot;
        bool changed = mode_ == Mode::Randomizer ? from_file(c.rando_key, "") : archipelago(c, now);
        if (mode_ == Mode::Randomizer) {
            title = c.rando_seed.empty() ? "Randomizer" : "Randomizer: " + c.rando_seed;
            if (c.rando_key.empty()) {
                light = Light::Busy;
                text = "No seed yet: make one on HALBERD Archipelago's AP tab.";
            } else if (!seed.valid) {
                light = Light::Bad;
                text = "The seed's file can't be read.";
            } else {
                light = Light::Good;
                text = "Following your seed";
                if (seed.slot_data.contains("rando_seed") && seed.slot_data["rando_seed"].is_string()) {
                    title = "Randomizer: " + seed.slot_data["rando_seed"].get<std::string>();
                }
            }
        }
        const json live = read_json_file(dir_ / "live.json");
        spot = live.is_object() && live.value("key", std::string()) == key_ ? live.value("spot", std::string()) : "";
        return changed || before != text + std::to_string(static_cast<int>(light)) + spot;
    }

    Seed seed;
    std::string spot;   // live.json's
    std::string title;
    std::string text;
    Light light = Light::Busy;

private:
    void finish() {
        seed.items.clear();
        for (int64_t i : seed.item_list) seed.items[i]++;
        seed.logic = logic_view(seed.slot_data, seed.item_list);
        seed.split = false;
        seed.required = 0;
        if (seed.slot_data.contains("split_power_combos")) {
            const json& s = seed.slot_data["split_power_combos"];
            seed.split = s.is_boolean() ? s.get<bool>() : s.is_number() && s.get<int>() != 0;
        }
        if (seed.slot_data.contains("required_crystals") && seed.slot_data["required_crystals"].is_number()) {
            seed.required = seed.slot_data["required_crystals"].get<int>();
        }
    }

    // The seed as the game last saved it.
    bool from_file(const std::string& key, const std::string&) {
        key_ = key;
        if (key.empty()) {
            const bool had = seed.valid;
            seed = Seed{};
            signature_.clear();
            return had;
        }
        std::string bytes;
        if (!read_file(dir_ / (key + ".json"), bytes)) {
            const bool had = seed.valid;
            seed = Seed{};
            signature_.clear();
            return had;
        }
        const std::string signature = key + ":" + std::to_string(std::hash<std::string>{}(bytes));
        if (signature == signature_) return false;
        const json j = json::parse(bytes, nullptr, false);
        if (j.is_discarded() || !j.is_object()) return false;  // (being written)
        Seed s;
        try {
            s.slot_data = j.value("slot_data", json::object());
            if (!s.slot_data.is_object() || s.slot_data.empty()) return false;
            for (const json& l : j.value("done", json::array())) s.done.insert(l.get<int64_t>());
            s.goal = j.value("goal", false);
            if (s.slot_data.contains("rando_placements")) {
                const json& at = s.slot_data["rando_placements"];
                for (const json& l : j.value("order", json::array())) {
                    const std::string loc = std::to_string(l.get<int64_t>());
                    s.done.insert(l.get<int64_t>());
                    if (at.contains(loc)) s.item_list.push_back(at[loc].get<int64_t>());
                }
                for (const auto& [loc, item] : at.items()) s.exists.insert(std::stoll(loc));
            } else {
                for (const json& it : j.value("items", json::array())) s.item_list.push_back(it.at(0).get<int64_t>());
                for (const auto& [loc, v] : j.value("scouts", json::object()).items()) s.exists.insert(std::stoll(loc));
            }
            s.valid = true;
        } catch (const std::exception&) {
            return false;
        }
        signature_ = signature;
        seed = std::move(s);
        finish();
        return true;
    }

    bool archipelago(const Config& c, Clock::time_point now) {
        title = c.slot.empty() ? "Archipelago" : "Archipelago: " + c.slot;
        const std::string part = seed_file_part(c.slot);
        const bool ours = !c.save_key.empty() && !part.empty() && c.save_key.size() > part.size() &&
                          c.save_key.compare(c.save_key.size() - part.size(), part.size(), part) == 0;
        if (c.server.empty() || c.slot.empty()) {
            light = Light::Busy;
            text = "Fill in the server and slot name on HALBERD Archipelago's AP tab.";
            return from_file("", "");
        }
        const std::string want = c.server + "\n" + c.slot + "\n" + c.password;
        const Status st = status();
        const bool again = st.state == State::Failed && !st.refused && now - tried_ > std::chrono::seconds(15);
        if (want != joined_ || again) {
            joined_ = want;
            tried_ = now;
            connect(c.server, c.slot, c.password, false);
            return true;
        }
        if (st.state == State::Connected) {
            light = st.reconnecting ? Light::Busy : Light::Good;
            text = st.text;
            key_ = seed_file_part(st.seed) + "_" + seed_file_part(st.slot_name);
            const std::string signature = "room:" + std::to_string(generation());
            if (signature == signature_) return false;
            Seed s;
            s.slot_data = slot_data();
            if (!s.slot_data.is_object()) return false;
            for (const NetworkItem& it : items()) s.item_list.push_back(it.item);
            s.done = checked_locations();
            s.exists = missing_locations();
            s.exists.insert(s.done.begin(), s.done.end());
            s.valid = true;
            const json saved = read_json_file(dir_ / (key_ + ".json"));
            s.goal = saved.is_object() && saved.value("goal", false);
            signature_ = signature;
            seed = std::move(s);
            finish();
            return true;
        }
        const bool changed = from_file(ours ? c.save_key : std::string(), "");
        light = st.state == State::Failed ? Light::Bad : Light::Busy;
        text = st.text;
        if (const size_t at = text.find(" ("); st.state == State::Failed && !st.refused && at != std::string::npos) text.resize(at);
        if (st.state == State::Failed && !st.refused) text += " - trying again soon";
        if (seed.valid) text += " (showing what the game last saved)";
        return changed;
    }

    fs::path dir_;
    Mode mode_;
    std::string key_;
    std::string signature_;
    std::string joined_;
    Clock::time_point tried_{};
    Clock::time_point last_{};
};

// ------------------------------------------------------------ drawing

constexpr ImU32 kReach = IM_COL32(60, 220, 90, 255);
constexpr ImU32 kBlocked = IM_COL32(225, 55, 60, 255);
constexpr ImU32 kDone = IM_COL32(120, 118, 125, 255);
constexpr ImU32 kOutline = IM_COL32(25, 10, 25, 255);
constexpr ImU32 kStarYellow = IM_COL32(255, 210, 60, 255);
const ImVec4 kMuted(0.80f, 0.66f, 0.76f, 1.0f);

struct Settings {
    int x = SDL_WINDOWPOS_CENTERED, y = SDL_WINDOWPOS_CENTERED, w = 1180, h = 760;
    bool follow = true;   // the map goes where Kirby goes
    bool reveal = false;  // say where shuffled stages are
    bool combos_split = true;   // the Power Combos section, for seeds where combos are items...
    bool combos_plain = false;  // ...and for those where they come with their abilities
};

struct ItemState {
    bool on = false;
    bool faint = false;  // yours, but something else is missing to use it
    int count = -1;  // a number on it, if >= 0
    std::string more;
};

class Window {
public:
    Window(const Pack& pack, Pictures& pictures, Follower& follower, Settings& settings)
        : pack_(pack), pics_(pictures), follow_(follower), set_(settings) {}

    void draw(float width, float height) {
        font_ = std::clamp(std::min(width / 66.0f, height / 43.0f), 11.0f, 40.0f);
        if (std::fabs(font_ - themed_) > 0.01f) {
            themed_ = font_;
            halberd::menu_theme(font_ / 18.0f);
            ImGuiStyle& st = ImGui::GetStyle();
            st.WindowRounding = 0.0f;
            st.WindowBorderSize = 0.0f;
            st.WindowPadding = ImVec2(font_ * 0.6f, font_ * 0.5f);
            st.ItemSpacing = ImVec2(font_ * 0.5f, font_ * 0.4f);
        }
        ImGui::PushFont(nullptr, font_);
        ImGui::SetNextWindowPos(ImVec2(0, 0));
        ImGui::SetNextWindowSize(ImVec2(width, height));
        ImGui::Begin("##tracker", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                                               ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
        header();
        by_id_.clear();
        for (const LogicLocation& l : follow_.seed.logic.locations) by_id_[l.id] = &l;
        const float footer = ImGui::GetFrameHeightWithSpacing();
        const float body = ImGui::GetContentRegionAvail().y - footer;
        const float gap = ImGui::GetStyle().ItemSpacing.y;
        const float left = font_ * 14.0f;
        ImGui::BeginChild("##left", ImVec2(left, body), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
        // Nine rows under four headings, sharing the height.
        const float gap_y = ImGui::GetStyle().ItemSpacing.y;
        const float row = std::max(font_, (body - 4.0f * (ImGui::GetTextLineHeight() + ImGui::GetStyle().SeparatorTextPadding.y * 2.0f + gap_y) - 9.5f * gap_y) / 9.5f);
        group("Abilities and friends", "items", left, row * 1.15f);
        group("Items", "filler", left, row * 0.9f);
        shards(left, row * 1.1f);
        group("Bosses", "bosses", left, row);
        ImGui::EndChild();
        ImGui::SameLine();
        if (combos_shown()) {
            const float mid = font_ * 14.5f;
            ImGui::BeginChild("##combos", ImVec2(mid, body), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar);
            int usable = 0;
            for (int i = 0; i < 28; i++) usable += combo(i).usable;
            const std::string heading_text = usable > 0 ? "Power Combos (" + std::to_string(usable) + ")" : "Power Combos";
            group(heading_text.c_str(), "combos", mid, std::min((body - font_ * 5.0f) / 7.0f - gap, font_ * 2.6f));
            ImGui::EndChild();
            ImGui::SameLine();
        }
        ImGui::BeginChild("##maps", ImVec2(0, body), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
        maps();
        ImGui::EndChild();
        footer_row();
        ImGui::End();
        ImGui::PopFont();
    }

private:
    const Seed& seed() const { return follow_.seed; }

    bool& combos_shown() { return seed().split ? set_.combos_split : set_.combos_plain; }

    // A Power Combo, 0-27 in the item numbers' order (1+1, 1+2, ... 7+7).
    struct Combo {
        int a = 1, b = 1;
        bool item = false;    // split seeds: its own item is yours
        bool usable = false;  // you can make it with what you have
    };
    Combo combo(int index) const {
        Combo c;
        int i = index;
        for (c.a = 1; c.a <= 7; c.a++) {
            if (i < 8 - c.a) break;
            i -= 8 - c.a;
        }
        c.b = c.a + i;
        const bool a = seed().items.count(c.a) != 0, b = seed().items.count(c.b) != 0;
        c.item = seed().items.count(0x200 + index) != 0;
        c.usable = seed().split ? c.item && (a || b) : a && b;
        return c;
    }

    void header() {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(follow_.title.c_str());
        ImGui::SameLine(0, font_ * 1.2f);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        const float r = font_ * 0.32f;
        ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(at.x + r, at.y + ImGui::GetTextLineHeight() * 0.5f), r,
                                                    follow_.light == Light::Good ? kReach
                                                    : follow_.light == Light::Bad ? kBlocked : kStarYellow);
        ImGui::Dummy(ImVec2(r * 2.0f, 1.0f));
        ImGui::SameLine();
        if (follow_.mode() == Mode::Archipelago && follow_.light == Light::Bad) {
            if (ImGui::SmallButton("Try again")) follow_.retry();
            ImGui::SameLine();
        }
        ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
        ImGui::TextUnformatted(follow_.text.c_str());
        ImGui::PopStyleColor();
    }

    ItemState state_of(const std::string& code) const {
        const Seed& s = seed();
        ItemState st;
        const auto has = [&](int64_t id) { return s.items.count(id) ? s.items.at(id) : 0; };
        static const std::map<std::string, int64_t> kIds = [] {
            std::map<std::string, int64_t> m = {
                {"burning", 1}, {"stone", 2}, {"ice", 3}, {"needle", 4}, {"bomb", 5}, {"spark", 6}, {"cutter", 7},
                {"waddle_dee", 0x100}, {"adeline", 0x101}, {"dedede", 0x102}};
            const char* const combos[28] = {
                "phoenix", "volcano", "burning_ice_cube", "fire_arrow", "fireworks", "tinder_sheet", "flame_sword",
                "mega_stone", "curling_stone", "drill", "dynamite", "geokinesis", "stone_friends", "snowball",
                "snowflake", "exploding_snowman", "refrigerator", "ice_skates", "clutter_needle", "exploding_gordo",
                "lightning_rod", "bear_trap", "rocket_launcher", "lightbulb", "exploding_shuriken", "electrical_field",
                "lightsaber", "great_cutter"};
            for (int i = 0; i < 28; i++) m[combos[i]] = 0x200 + i;
            return m;
        }();
        static const std::map<std::string, std::vector<int64_t>> kCounts = {
            {"1up", {0x21}}, {"max", {0x22}}, {"invinciblity candy", {0x23}}, {"small star", {0x24}},
            {"food", {0x25, 0x26, 0x27, 0x28}}, {"crystal_shard", {0x20}}};
        static const char* const kBosses[kWorlds] = {"whispy_woods", "pix", "acro", "magman", "hr_h", "miracle_matter"};
        if (const auto id = kIds.find(code); id != kIds.end()) {
            st.on = has(id->second) > 0;
            st.more = st.on ? "Yours" : "Not found yet";
            static const char* const kAbility[8] = {"", "Burning", "Stone", "Ice", "Needle", "Bomb", "Spark", "Cutter"};
            if (id->second >= 0x200) {
                const Combo c = combo(static_cast<int>(id->second - 0x200));
                const std::string a = kAbility[c.a], b = kAbility[c.b];
                st.on = c.usable || c.item;
                st.faint = st.on && !c.usable;
                st.more = a + " + " + b + "\n";
                if (c.usable) st.more += "You can make this now";
                else if (c.item) st.more += "Yours, but it needs " + (c.a == c.b ? a : a + " or " + b) + " too";
                else if (s.split) st.more += "Not found yet";
                else if (has(c.a) || has(c.b)) st.more += "Still needs " + (has(c.a) ? b : a);
                else st.more += "Needs " + (c.a == c.b ? a : a + " and " + b);
            } else if (id->second <= 7) {  // an ability: what it makes now
                std::string made;
                for (const auto& [name, number] : kIds) {
                    if (number < 0x200) continue;
                    const Combo c = combo(static_cast<int>(number - 0x200));
                    if (!c.usable || (c.a != id->second && c.b != id->second)) continue;
                    const auto known = pack_.items.find(name);
                    made += "\n  " + (known == pack_.items.end() ? name : known->second.name) + " (" + kAbility[c.a] + " + " + kAbility[c.b] + ")";
                }
                if (!made.empty()) st.more += "\nCombos you can make with it:" + made;
            }
            return st;
        }
        if (const auto c = kCounts.find(code); c != kCounts.end()) {
            st.count = 0;
            for (int64_t id : c->second) st.count += has(id);
            st.on = st.count > 0;
            st.more = std::to_string(st.count) + " received";
            return st;
        }
        for (int w = 0; w < kWorlds; w++) {
            if (code != kBosses[w]) continue;
            const bool beaten = s.done.count(0x200 + w) != 0;
            st.on = !beaten;  // as in the pack: grey once beaten
            const int need = s.logic.boss_req[w];
            st.more = std::string(kWorldNames[w]) + "'s boss: ";
            if (beaten) {
                st.more += "beaten";
            } else {
                if (s.valid) st.count = need;
                st.more += "opens at " + std::to_string(need) + " Crystal Shards";
            }
        }
        return st;
    }

    // Returns its bottom right corner.
    ImVec2 picture(const Picture& p, bool on, ImVec2 at, ImVec2 box, ImU32 tint = IM_COL32_WHITE) {
        SDL_Texture* t = on ? p.color : p.gray;
        if (t == nullptr) return ImVec2(at.x + box.x, at.y + box.y);
        const float k = std::min(box.x / p.w, box.y / p.h);
        const ImVec2 size(p.w * k, p.h * k);
        const ImVec2 a(at.x + (box.x - size.x) * 0.5f, at.y + (box.y - size.y) * 0.5f);
        ImGui::GetWindowDrawList()->AddImage(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(t)), a,
                                             ImVec2(a.x + size.x, a.y + size.y), ImVec2(0, 0), ImVec2(1, 1), tint);
        return ImVec2(a.x + size.x, a.y + size.y);
    }

    void number(const std::string& text, ImVec2 corner) {  // its bottom right corner
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const float size = font_ * 1.05f;
        const ImVec2 t = ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, text.c_str());
        const ImVec2 a(corner.x - t.x, corner.y - t.y);
        const float o = std::max(1.0f, size * 0.08f);
        for (int i = 0; i < 8; i++) {
            const float x = std::cos(static_cast<float>(i) * 0.785398f) * o, y = std::sin(static_cast<float>(i) * 0.785398f) * o;
            dl->AddText(nullptr, size, ImVec2(a.x + x, a.y + y), kOutline, text.c_str());
        }
        dl->AddText(nullptr, size, a, IM_COL32_WHITE, text.c_str());
    }

    void item(const std::string& code, const ItemState& st, ImVec2 cell) {
        const auto it = pack_.items.find(code);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy(cell);
        if (it == pack_.items.end()) return;
        const ImVec2 corner = picture(pics_.get(it->second.image), st.on && !st.faint, at, cell);
        if (st.faint) picture(pics_.get(it->second.image), true, at, cell, IM_COL32(255, 255, 255, 110));
        if (st.count >= 0) number(std::to_string(st.count), ImVec2(corner.x + font_ * 0.25f, corner.y + font_ * 0.15f));
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("%s\n%s", it->second.name.c_str(), st.more.c_str());
        }
    }

    // One of the pack's item grids (layouts/items.jsonc), its rows centered.
    void group(const char* title, const char* grid, float width, float cell_h) {
        heading(title);
        const auto rows = pack_.grids.find(grid);
        if (rows == pack_.grids.end()) return;
        const float gap = ImGui::GetStyle().ItemSpacing.x;
        for (const std::vector<std::string>& row : rows->second) {
            const float n = static_cast<float>(row.size());
            const float cell_w = std::min((width - gap * (n + 1.0f)) / n, cell_h * (n > 3.5f ? 1.7f : 1.35f));
            const float all = cell_w * n + gap * (n - 1.0f);
            ImGui::SetCursorPosX(std::max(0.0f, (width - all) * 0.5f));
            for (size_t i = 0; i < row.size(); i++) {
                if (i > 0) ImGui::SameLine();
                item(row[i], state_of(row[i]), ImVec2(cell_w, std::max(cell_h, font_)));
            }
        }
    }

    void heading(const char* title) {
        ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
        ImGui::SeparatorText(title);
        ImGui::PopStyleColor();
    }

    // Shards received, and how many the goal needs.
    void shards(float width, float cell_h) {
        heading("Crystal Shards");
        const float cell_w = width * 0.36f;
        ImGui::SetCursorPosX(width * 0.12f);
        ItemState got = state_of("crystal_shard");
        item("crystal_shard", got, ImVec2(cell_w, cell_h));
        ImGui::SameLine();
        ItemState need;
        need.on = true;
        if (seed().valid) need.count = seed().required;
        need.more = "needed for Ripple Star's boss and Dark Star";
        item("required_shards", need, ImVec2(cell_w, cell_h));
    }

    // The stage Kirby is in (1-22, 0 none) and the map to show, from live.json.
    int live_stage(int& world) const {
        world = -1;
        int w = -1, s = -1;
        if (std::sscanf(follow_.spot.c_str(), "stage:%d:%d", &w, &s) == 2) {
            if (w < 0 || w >= kWorlds) return 0;
            world = w;
            const int stage = kFirstStage[w] + s;
            return s >= 0 && stage < kFirstStage[w + 1] ? stage : 0;
        }
        if (std::sscanf(follow_.spot.c_str(), "map:%d", &w) == 1 && w >= 0 && w < kWorlds) world = w;
        return 0;
    }

    void maps() {
        int live_world = -1;
        const int live = live_stage(live_world);
        int jump = -1;
        if (follow_.spot != last_spot_) {
            last_spot_ = follow_.spot;
            if (set_.follow && live_world >= 0) jump = live_world;
        }
        const bool short_names = ImGui::GetContentRegionAvail().x < font_ * 52.0f;
        const ImVec2 roomy = ImGui::GetStyle().FramePadding;
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(short_names ? font_ * 0.33f : roomy.x, roomy.y));
        const bool bar = ImGui::BeginTabBar("##worlds", ImGuiTabBarFlags_FittingPolicyShrink);
        if (!bar) {
            ImGui::PopStyleVar();
            return;
        }
        for (int w = 0; w < kWorlds; w++) {
            int open = 0;
            for (const LogicLocation& l : seed().logic.locations) {
                if (!exists(l) || seed().done.count(l.id) || !l.reachable) continue;
                if ((l.kind == 2 ? l.stage - 0x200 : l.stage <= 22 ? home_world(l.stage) : -1) == w) open++;
            }
            std::string planet = kWorldNames[w];
            if (short_names) planet.resize(planet.size() - 5);  // "Rock"
            const std::string name = planet + (open > 0 && seed().valid ? " (" + std::to_string(open) + ")" : "") +
                                     "###world" + std::to_string(w);
            if (ImGui::BeginTabItem(name.c_str(), nullptr, jump == w ? ImGuiTabItemFlags_SetSelected : 0)) {
                map(w, live);
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
        ImGui::PopStyleVar();
    }

    bool exists(const LogicLocation& l) const { return l.kind <= 2 || seed().exists.count(l.id) != 0; }

    ImU32 color_of(const LogicLocation* l) const {
        if (l == nullptr || !seed().valid) return kDone;
        return seed().done.count(l->id) ? kDone : l->reachable ? kReach : kBlocked;
    }

    void map(int w, int live) {
        const Picture& p = pics_.get(pack_.maps[w], true);
        if (p.color == nullptr) return;
        const bool extras = has_extras(w);
        const ImVec2 room = ImGui::GetContentRegionAvail();
        const float below = extras ? font_ * 9.5f : 0.0f;
        const float k = std::min(room.x / p.w, std::max(room.y - below, room.y * 0.5f) / p.h);
        ImVec2 o = ImGui::GetCursorScreenPos();
        o.x += (room.x - p.w * k) * 0.5f;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImGui::SetCursorScreenPos(o);
        ImGui::Dummy(ImVec2(p.w * k, p.h * k));
        const ImVec2 after = ImGui::GetCursorScreenPos();
        dl->AddImageRounded(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(p.color)), o,
                            ImVec2(o.x + p.w * k, o.y + p.h * k), ImVec2(0, 0), ImVec2(1, 1), IM_COL32_WHITE, font_ * 0.5f);
        for (const Marker& m : pack_.markers) {
            if (m.map != w || m.location != live || live == 0) continue;
            // Around the stage's picture, from where its clear's mark is.
            dl->AddRect(ImVec2(o.x + (m.x - 34) * k, o.y + (m.y - 43) * k), ImVec2(o.x + (m.x + 30) * k, o.y + (m.y + 20) * k),
                        kStarYellow, 6.0f * k, 0, 2.0f * k);
        }
        for (const Marker& m : pack_.markers) {
            if (m.map != w) continue;
            const auto found = by_id_.find(m.location);
            const LogicLocation* l = found == by_id_.end() ? nullptr : found->second;

            const float half = m.location >= 0x200 && m.location < 0x206 ? 7.0f * k : 5.0f * k;

            const ImVec2 a(o.x + m.x * k - half, o.y + m.y * k - half), b(o.x + m.x * k + half, o.y + m.y * k + half);
            const bool done = l != nullptr && seed().done.count(l->id) != 0;
            dl->AddRectFilled(ImVec2(a.x - k, a.y - k), ImVec2(b.x + k, b.y + k), kOutline, 2.0f * k);
            dl->AddRectFilled(a, b, color_of(l), 1.5f * k);
            if (done) {  // a tick, so it isn't only the color
                const ImVec2 tick[3] = {ImVec2(a.x + half * 0.45f, a.y + half * 1.05f), ImVec2(a.x + half * 0.85f, a.y + half * 1.45f),
                                        ImVec2(a.x + half * 1.6f, a.y + half * 0.6f)};
                dl->AddPolyline(tick, 3, IM_COL32_WHITE, 0, std::max(1.5f, 1.2f * k));
            } else if (l != nullptr && !l->reachable && seed().valid) {
                dl->AddLine(ImVec2(a.x + half * 0.5f, b.y - half * 0.5f), ImVec2(b.x - half * 0.5f, a.y + half * 0.5f),
                            IM_COL32(255, 255, 255, 170), std::max(1.5f, 1.2f * k));
            }
            ImGui::SetCursorScreenPos(a);
            ImGui::PushID(static_cast<int>(m.location));
            ImGui::InvisibleButton("##mark", ImVec2(half * 2.0f, half * 2.0f));
            if (ImGui::IsItemHovered() && l != nullptr) tooltip(*l, m);
            ImGui::PopID();
        }
        ImGui::SetCursorScreenPos(ImVec2(ImGui::GetWindowPos().x, after.y));
        ImGui::Dummy(ImVec2(1, 0));
        if (extras) extra_checks(w);
    }

    void tooltip(const LogicLocation& l, const Marker& m) {
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(l.name.c_str());
        if (!m.note.empty()) {
            const ImVec2 at = ImGui::GetCursorScreenPos();
            const ImVec2 box(font_ * 2.6f, font_ * 2.6f);
            picture(pics_.get(m.image), true, at, box);
            ImGui::Dummy(box);
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            ImGui::Text("Needs: %s", m.note.c_str());
        }
        if (seed().done.count(l.id)) {
            ImGui::TextUnformatted("Done");
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, l.reachable ? kReach : IM_COL32(255, 130, 130, 255));
            ImGui::TextUnformatted(l.reachable ? "You can get this now" : why_not(l).c_str());
            ImGui::PopStyleColor();
        }
        if (seed().logic.shuffled && l.spot_stage >= 0 && (set_.reveal || seed().done.count(l.stage))) {
            ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
            ImGui::Text("This stage is at %s %d", kWorldNames[std::clamp(l.spot_world, 0, 5)], l.spot_stage + 1);
            ImGui::PopStyleColor();
        }
        ImGui::EndTooltip();
    }

    std::string why_not(const LogicLocation& l) const {
        const int have = seed().items.count(0x20) ? seed().items.at(0x20) : 0;
        const int* req = seed().logic.boss_req;
        const int w = l.spot_world;
        // (Which world a shuffled stage is in would give its spot away.)
        const bool tell = !seed().logic.shuffled || set_.reveal || l.kind == 2;
        if (w >= 1 && w <= 5 && have < req[w - 1]) {
            if (!tell) return "Not yet: its planet isn't open";
            return "Not yet: " + std::string(kWorldNames[w]) + " opens after a boss that needs " + std::to_string(req[w - 1]) + " shards";
        }
        if (l.kind == 2 && w >= 0 && w <= 5 && have < req[w]) return "Not yet: needs " + std::to_string(req[w]) + " Crystal Shards";
        return "Not yet: needs an ability or friend you don't have";
    }

    bool has_extras(int w) const {
        for (const LogicLocation& l : seed().logic.locations) {
            if (l.kind >= 3 && l.stage <= 22 && home_world(l.stage) == w && exists(l)) return true;
        }
        return false;
    }

    // Checks on 1-Ups, food and stars: the pack's maps have no marks for them.
    void extra_checks(int w) {
        heading("1-Ups, food and stars");
        const int n = kFirstStage[w + 1] - kFirstStage[w];
        if (!ImGui::BeginTable("##extras", n, ImGuiTableFlags_SizingStretchSame)) return;
        for (int stage = kFirstStage[w]; stage < kFirstStage[w + 1]; stage++) {
            ImGui::TableNextColumn();
            ImGui::PushID(stage);
            ImGui::BeginChild("##stage", ImVec2(0, font_ * 7.0f), ImGuiChildFlags_None);
            int done = 0, all = 0;
            std::vector<const LogicLocation*> left;
            for (const LogicLocation& l : seed().logic.locations) {
                if (l.kind < 3 || l.stage != stage || !exists(l)) continue;
                all++;
                if (seed().done.count(l.id)) done++;
                else left.push_back(&l);
            }
            ImGui::Text("Stage %d: %d/%d", stage - kFirstStage[w] + 1, done, all);
            std::stable_partition(left.begin(), left.end(), [](const LogicLocation* l) { return l->reachable; });
            const std::string prefix = stage_name(stage) + " - ";
            for (const LogicLocation* l : left) {
                ImGui::PushStyleColor(ImGuiCol_Text, l->reachable ? kReach : IM_COL32(255, 130, 130, 255));
                ImGui::TextUnformatted(l->name.rfind(prefix, 0) == 0 ? l->name.c_str() + prefix.size() : l->name.c_str());
                ImGui::PopStyleColor();
            }
            ImGui::EndChild();
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    void footer_row() {
        ImGui::Checkbox("Follow Kirby", &set_.follow);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("The map changes to the planet Kirby is on.");
        ImGui::SameLine();
        ImGui::Checkbox("Combos", &combos_shown());
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(seed().split ? "Show or hide the Power Combos (each is an item in this seed)."
                                           : "Show or hide the Power Combos: the lit ones are those your abilities can make.");
        }
        if (seed().logic.shuffled) {
            ImGui::SameLine();
            ImGui::Checkbox("Reveal stages", &set_.reveal);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("A spoiler: hover a check to see which spot its stage is at.\nStages you've cleared always say it.");
        }
        ImGui::SameLine(0, font_);
        ImGui::AlignTextToFramePadding();
        const Seed& s = seed();
        const bool friends = s.items.count(0x100) && s.items.count(0x101) && s.items.count(0x102);
        if (!s.valid) {
            ImGui::TextUnformatted("");
        } else if (s.goal) {
            ImGui::PushStyleColor(ImGuiCol_Text, kReach);
            ImGui::TextUnformatted("Goal complete!");
            ImGui::PopStyleColor();
        } else if (s.logic.dark_star) {
            ImGui::PushStyleColor(ImGuiCol_Text, kStarYellow);
            ImGui::TextUnformatted("Dark Star: ready!");
            ImGui::PopStyleColor();
        } else {
            ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
            ImGui::Text("Dark Star: %d shards%s", s.logic.boss_req[5], friends ? "" : " + 3 friends");
            ImGui::PopStyleColor();
        }
        const char* credit = "Tracker pack by Run_In_A_Week";
        const float w = ImGui::CalcTextSize(credit).x;
        ImGui::SameLine(std::max(ImGui::GetCursorPosX(), ImGui::GetWindowWidth() - w - ImGui::GetStyle().WindowPadding.x));
        ImGui::PushStyleColor(ImGuiCol_Text, kMuted);
        ImGui::TextUnformatted(credit);
        ImGui::PopStyleColor();
        if (ImGui::IsItemHovered()) {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("%s", kPackPage);
        }
        if (ImGui::IsItemClicked()) SDL_OpenURL(kPackPage);
    }

    const Pack& pack_;
    Pictures& pics_;
    Follower& follow_;
    Settings& set_;
    std::map<int64_t, const LogicLocation*> by_id_;
    std::string last_spot_;
    float font_ = 18.0f;
    float themed_ = 0.0f;
};

// Before the pack is there: the download, or why it didn't work.
void draw_loading(PackLoader& loader, const fs::path& dir, float width, float height, float& themed) {
    const float font = std::clamp(std::min(width / 60.0f, height / 40.0f), 12.0f, 40.0f);
    if (std::fabs(font - themed) > 0.01f) {
        themed = font;
        halberd::menu_theme(font / 18.0f);
        ImGui::GetStyle().WindowRounding = 0.0f;
        ImGui::GetStyle().WindowBorderSize = 0.0f;
    }
    ImGui::PushFont(nullptr, font);
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImVec2(width, height));
    ImGui::Begin("##loading", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    ImGui::Dummy(ImVec2(0, height * 0.28f));
    if (loader.state == PackLoader::State::Working) {
        ImGui::TextUnformatted("Getting Run_In_A_Week's Kirby 64 tracker pack (1 MB, only this once)...");
        ImGui::ProgressBar(static_cast<float>(loader.percent) / 100.0f, ImVec2(-1, 0));
    } else {
        ImGui::TextWrapped("The tracker pack couldn't be downloaded: %s.", loader.why.c_str());
        ImGui::TextWrapped("Check your internet connection and try again. Or download %s yourself and put it, still zipped, "
                           "in the folder below.", kPackFile);
        if (ImGui::Button("Try again")) loader.start(dir);
        ImGui::SameLine();
        if (ImGui::Button("Open the download page")) SDL_OpenURL(kPackPage);
        ImGui::SameLine();
        if (ImGui::Button("Open the folder")) {
            std::error_code ec;
            fs::create_directories(dir, ec);
            SDL_OpenURL(("file:///" + dir.generic_string()).c_str());
        }
    }
    ImGui::End();
    ImGui::PopFont();
}

Settings load_settings_file(const fs::path& p) {
    Settings s;
    const json j = read_json_file(p);
    if (!j.is_object()) return s;
    try {
        s.x = j.value("x", s.x);
        s.y = j.value("y", s.y);
        s.w = std::clamp(j.value("w", s.w), 640, 7680);
        s.h = std::clamp(j.value("h", s.h), 420, 4320);
        s.follow = j.value("follow", s.follow);
        s.reveal = j.value("reveal", s.reveal);
        s.combos_split = j.value("combos_split", s.combos_split);
        s.combos_plain = j.value("combos_plain", s.combos_plain);
    } catch (const std::exception&) {
        return Settings{};
    }
    // On a screen that is still there?
    const SDL_Rect want{s.x, s.y, s.w, std::min(s.h, 60)};
    bool seen = false;
    for (int i = 0; i < SDL_GetNumVideoDisplays(); i++) {
        SDL_Rect screen;
        if (SDL_GetDisplayUsableBounds(i, &screen) == 0 && SDL_HasIntersection(&screen, &want)) seen = true;
    }
    if (!seen) s.x = s.y = SDL_WINDOWPOS_CENTERED;
    return s;
}

}  // namespace

int tracker_main(const fs::path& data_dir, Mode mode) {
    const fs::path dir = data_dir / "archipelago";
    std::error_code ec;
    fs::create_directories(dir / "tracker", ec);
    const fs::path request = dir / "tracker" / "open.request";
    OnlyOne only(dir / "tracker" / "window.lock");
    if (only.taken()) {
        return write_file(request, mode == Mode::Randomizer ? "randomizer" : "archipelago") ? 0 : 1;
    }
    fs::remove(request, ec);

    SDL_SetMainReady();
#ifdef SDL_HINT_WINDOWS_DPI_AWARENESS
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
#endif
#ifdef SDL_HINT_APP_NAME
    SDL_SetHint(SDL_HINT_APP_NAME, "HALBERD Archipelago tracker");
#endif
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "[halberd] tracker: SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    const fs::path settings_file = dir / "tracker" / "window.json";
    Settings settings = load_settings_file(settings_file);
    SDL_Window* window = SDL_CreateWindow("Kirby 64 Tracker - HALBERD Archipelago", settings.x, settings.y, settings.w, settings.h,
                                          SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (window == nullptr) {
        fprintf(stderr, "[halberd] tracker: no window: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_SetWindowMinimumSize(window, 640, 420);
    halberd::set_window_icon(window);
    SDL_Renderer* renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_PRESENTVSYNC | SDL_RENDERER_ACCELERATED);
    if (renderer == nullptr) renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    if (renderer == nullptr) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "HALBERD Archipelago tracker", SDL_GetError(), window);
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    io.Fonts->AddFontDefaultVector();
    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer2_Init(renderer);

    int exit_code = 0;
    {
        PackLoader loader;
        loader.start(dir / "tracker");
        Pack pack;
        bool pack_ready = false;
        std::unique_ptr<Pictures> pictures;
        std::unique_ptr<Window> view;
        Follower follower(dir, mode);
        float loading_theme = 0.0f;
        // Test aid: HALBERD_TRACKER_SHOT=<file.bmp> saves the window after
        // HALBERD_TRACKER_SHOT_AFTER seconds (4) and quits.
        const char* shot = std::getenv("HALBERD_TRACKER_SHOT");
        const char* shot_after = std::getenv("HALBERD_TRACKER_SHOT_AFTER");
        const auto started = Clock::now();
        auto awake_until = started + std::chrono::seconds(2);
        auto next_request_look = started;
        bool running = true;
        while (running) {
            // Quiet unless something happens: it sits beside a game.
            SDL_Event ev;
            const bool awake = Clock::now() < awake_until;
            bool any = awake ? SDL_PollEvent(&ev) != 0 : SDL_WaitEventTimeout(&ev, 200) != 0;
            while (any) {
                ImGui_ImplSDL2_ProcessEvent(&ev);
                awake_until = Clock::now() + std::chrono::milliseconds(400);
                if (ev.type == SDL_QUIT) running = false;
                if (ev.type == SDL_WINDOWEVENT && ev.window.event == SDL_WINDOWEVENT_CLOSE) running = false;
                any = SDL_PollEvent(&ev) != 0;
            }
            if (!running) break;
            bool redraw = Clock::now() < awake_until;
            if (follower.update()) {
                redraw = true;
                awake_until = Clock::now() + std::chrono::milliseconds(200);
            }
            if (Clock::now() >= next_request_look) {
                next_request_look = Clock::now() + std::chrono::milliseconds(300);
                std::string want;
                if (read_file(request, want)) {
                    fs::remove(request, ec);
                    follower.set_mode(want == "randomizer" ? Mode::Randomizer : Mode::Archipelago);
                    SDL_RestoreWindow(window);
                    SDL_RaiseWindow(window);
                    awake_until = Clock::now() + std::chrono::seconds(1);
                }
            }
            if (!pack_ready) {
                redraw = true;
                if (loader.state == PackLoader::State::Ready) {
                    std::string why;
                    if (pack.load(loader.bytes, why)) {
                        pack_ready = true;
                        loader.bytes = {};
                        pictures = std::make_unique<Pictures>(renderer, pack);
                        view = std::make_unique<Window>(pack, *pictures, follower, settings);
                        awake_until = Clock::now() + std::chrono::seconds(1);
                    } else {
                        loader.why = why;
                        loader.state = PackLoader::State::Failed;
                    }
                }
            }
            const bool take_shot = shot != nullptr && Clock::now() - started > std::chrono::duration<double>(shot_after ? std::atof(shot_after) : 4.0);
            if (!redraw && !take_shot) continue;
            ImGui_ImplSDLRenderer2_NewFrame();
            ImGui_ImplSDL2_NewFrame();
            ImGui::NewFrame();
            if (view) view->draw(io.DisplaySize.x, io.DisplaySize.y);
            else draw_loading(loader, dir / "tracker", io.DisplaySize.x, io.DisplaySize.y, loading_theme);
            ImGui::Render();
            SDL_RenderSetScale(renderer, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
            SDL_SetRenderDrawColor(renderer, 30, 12, 32, 255);
            SDL_RenderClear(renderer);
            ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), renderer);
            if (take_shot) {
                int w = 0, h = 0;
                SDL_GetRendererOutputSize(renderer, &w, &h);
                if (SDL_Surface* s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888)) {
                    SDL_RenderReadPixels(renderer, nullptr, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch);
                    SDL_SaveBMP(s, shot);
                    SDL_FreeSurface(s);
                }
                running = false;
            }
            SDL_RenderPresent(renderer);
            SDL_Delay(4);  // (a driver without vsync)
        }
        if ((SDL_GetWindowFlags(window) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_MINIMIZED)) == 0) {
            SDL_GetWindowPosition(window, &settings.x, &settings.y);
            SDL_GetWindowSize(window, &settings.w, &settings.h);
        }
        write_file(settings_file, json{{"x", settings.x}, {"y", settings.y}, {"w", settings.w}, {"h", settings.h},
                                       {"follow", settings.follow}, {"reveal", settings.reveal},
                                       {"combos_split", settings.combos_split}, {"combos_plain", settings.combos_plain}}.dump(2));
        if (mode == Mode::Archipelago || follower.mode() == Mode::Archipelago) disconnect();
    }
    ImGui_ImplSDLRenderer2_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return exit_code;
}

} // namespace halberd::ap
