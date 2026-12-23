// Copyright (C) 2026 HALBERD contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// halberd-recomp: the menu's YAML page (archipelago.hpp): builds a player
// options file for Silvris's "Kirby 64 - The Crystal Shards" APWorld
// (v0.4.0, options.py) and saves it to <data>/archipelago/yamls/, ready to
// hand to whoever generates the multiworld (or to put in your own
// Archipelago's Players folder).

#include "archipelago/archipelago.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include <SDL2/SDL.h>

#include "imgui.h"

#include "archipelago/ap_client.hpp"
#include "halberd.hpp"

namespace halberd::ap {
namespace {

// options.py, in its order.
const char* const kGoalSpeed[] = {"normal", "fast"};
const char* const kGoalSpeedText[] = {"Normal: beat the 6 bosses", "Fast: enough Crystal Shards"};
const char* const kStageShuffle[] = {"none", "same_world", "shuffled"};
const char* const kStageShuffleText[] = {"None", "Within each world", "Across all worlds"};
const char* const kBossShuffle[] = {"none", "shuffled", "full", "singularity"};
const char* const kBossShuffleText[] = {"None", "Shuffled", "Full (random bosses)", "Singularity (one boss everywhere)"};
const char* const kAccessibility[] = {"full", "minimal"};
const char* const kAccessibilityText[] = {"Full: every location reachable", "Minimal: only what the goal needs"};
// kirby_flavor_preset's names (options.py), "random" first.
const char* const kFlavors[] = {
    "random",     "default",  "bubblegum",  "cherry",      "blueberry", "lemon",     "kiwi",      "grape",
    "chocolate",  "marshmallow", "licorice", "watermelon", "orange",    "lime",      "lavender",  "miku",
    "nostalgic",  "kusamochi", "carbon",    "snow",        "sapphire",  "emerald",   "ivory",     "canary",
    "citrus",     "wafer",    "ice",        "cream",       "rose",      "daisy",     "lilac",     "bright",
    "snowcone",   "blue_poppy", "dedede",   "waddle_dee",  "susie",     "mogeko",    "link",      "callie",
    "marie",      "pearl",    "marina",     "ocean",       "halloween", "chalk",     "gameboy",   "mirror",
    "fuschia",    "cotton_candy", "chocomint", "cheeseburger", "rin",     "len",       "luka",      "MEIKO",
    "KAITO",
};
constexpr int kFlavorCount = static_cast<int>(sizeof(kFlavors) / sizeof(kFlavors[0]));

struct Yaml {
    char name[64] = "Kirby";
    int goal_speed = 0;
    bool split_power_combos = false;
    int stage_shuffle = 0;
    int boss_shuffle = 0;
    bool boss_requirement_random = false;
    int max_crystals = 30;
    int required_crystals = 50;
    bool consumables[3] = {false, false, false};  // 1-Ups, Food, Stars
    int filler_percentage = 50;
    int flavor = 1;  // default
    bool death_link = false;
    int progression_balancing = 50;
    int accessibility = 0;
    bool loaded = false;
} g_yaml;

std::string g_saved_path;
std::string g_save_error;

std::string quoted(const std::string& s) {
    std::string out = "\"";
    for (char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        out += c;
    }
    return out + "\"";
}

std::string build() {
    const Yaml& y = g_yaml;
    std::ostringstream o;
    o << "# Kirby 64 - The Crystal Shards, made by HALBERD Archipelago's YAML page\n";
    o << "# (Silvris's APWorld, v0.4.0 or later, generates it).\n";
    o << "name: " << quoted(y.name[0] ? y.name : "Kirby") << "\n";
    o << "game: " << kGameName << "\n";
    o << "requires:\n  version: 0.6.7\n";
    o << kGameName << ":\n";
    o << "  progression_balancing: " << y.progression_balancing << "\n";
    o << "  accessibility: " << kAccessibility[y.accessibility] << "\n";
    o << "  goal_speed: " << kGoalSpeed[y.goal_speed] << "\n";
    o << "  split_power_combos: " << (y.split_power_combos ? "true" : "false") << "\n";
    o << "  stage_shuffle: " << kStageShuffle[y.stage_shuffle] << "\n";
    o << "  boss_shuffle: " << kBossShuffle[y.boss_shuffle] << "\n";
    o << "  boss_requirement_random: " << (y.boss_requirement_random ? "true" : "false") << "\n";
    o << "  max_crystals: " << y.max_crystals << "\n";
    o << "  required_crystals: " << y.required_crystals << "\n";
    o << "  consumables: [";
    const char* const kCons[3] = {"1-Ups", "Food", "Stars"};
    bool first = true;
    for (int i = 0; i < 3; i++) {
        if (!y.consumables[i]) continue;
        o << (first ? "" : ", ") << quoted(kCons[i]);
        first = false;
    }
    o << "]\n";
    o << "  filler_percentage: " << y.filler_percentage << "\n";
    o << "  kirby_flavor_preset: " << kFlavors[y.flavor] << "\n";
    o << "  death_link: " << (y.death_link ? "true" : "false") << "\n";
    return o.str();
}

std::filesystem::path yaml_dir() {
    return halberd::options().data_dir / "archipelago" / "yamls";
}

std::string file_name_for(const std::string& name) {
    std::string out;
    for (char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                        c == '_';
        out += ok ? c : '_';
    }
    if (out.empty()) out = "Kirby";
    return out + ".yaml";
}

void save_yaml() {
    g_saved_path.clear();
    g_save_error.clear();
    std::error_code ec;
    std::filesystem::create_directories(yaml_dir(), ec);
    const std::filesystem::path p = yaml_dir() / file_name_for(g_yaml.name);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    f << build();
    if (!f) {
        g_save_error = "Couldn't write " + p.string();
        return;
    }
    g_saved_path = p.string();
    fprintf(stdout, "[halberd] archipelago: YAML saved to %s\n", g_saved_path.c_str());
    fflush(stdout);
}

// An option's name, and its help over the name or its control (the item drawn
// before the next label, or before last_help()).
const char* g_help = nullptr;
void show_help(const char* text) {
    if (text == nullptr || !ImGui::IsItemHovered() || !ImGui::BeginTooltip()) return;
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}
void last_help() {
    show_help(g_help);
    g_help = nullptr;
}

void label(const char* text, const char* help = nullptr) {
    last_help();
    g_help = help;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    show_help(help);
    ImGui::SameLine(ImGui::GetFontSize() * 12.0f);
    ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 0.5f);
}

void combo(const char* id, int& value, const char* const* items, int count) {
    if (ImGui::BeginCombo(id, items[value])) {
        for (int i = 0; i < count; i++) {
            if (ImGui::Selectable(items[i], i == value)) value = i;
            if (i == value) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
}

} // namespace

void yaml_page() {
    Yaml& y = g_yaml;
    if (!y.loaded) {
        y.loaded = true;
        const Config c = config();
        if (!c.slot.empty()) {
            std::strncpy(y.name, c.slot.c_str(), sizeof(y.name) - 1);
        }
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.75f, 0.70f, 0.80f, 1.0f));
    ImGui::TextWrapped(
        "Your options for an Archipelago multiworld. Save the file and send it to whoever generates the game "
        "(they need Silvris's Kirby 64 APWorld). Hover a name for what it does.");
    ImGui::PopStyleColor();
    ImGui::Spacing();

    label("Player name", "Your slot name in the room (16 characters at most).");
    ImGui::InputText("##y_name", y.name, 17);
    label("Goal", "Normal: Dark Star opens after all 6 bosses. Fast: as soon as you have the shards and friends.");
    combo("##y_goal", y.goal_speed, kGoalSpeedText, 2);
    label("Required shards %", "The share of the Crystal Shards in the pool Ripple Star's boss and Dark Star need.");
    ImGui::SliderInt("##y_req", &y.required_crystals, 1, 100, "%d%%");
    label("Crystal Shards", "How many Crystal Shards are in the item pool (5 to 72).");
    ImGui::SliderInt("##y_max", &y.max_crystals, 5, 72);
    label("Filler %", "The share of the shards that aren't required which become 1-Ups, food and candy instead.");
    ImGui::SliderInt("##y_filler", &y.filler_percentage, 0, 100, "%d%%");
    label("Random boss costs", "Each boss needs a random number of shards (up to its world's share).");
    ImGui::Checkbox("##y_bossrand", &y.boss_requirement_random);
    label("Split Power Combos", "Every Power Combo is its own item (otherwise you get them with both abilities).");
    ImGui::Checkbox("##y_split", &y.split_power_combos);
    label("Stage shuffle", "Which stage each spot on the planet maps leads to.");
    combo("##y_stage", y.stage_shuffle, kStageShuffleText, 3);
    label("Boss shuffle", "Which boss waits at the end of each world.");
    combo("##y_boss", y.boss_shuffle, kBossShuffleText, 4);
    label("Extra checks", "Pickups that become checks too.");
    ImGui::Checkbox("1-Ups", &y.consumables[0]);
    ImGui::SameLine();
    ImGui::Checkbox("Food", &y.consumables[1]);
    ImGui::SameLine();
    ImGui::Checkbox("Stars", &y.consumables[2]);
    label("Kirby's color", "The color Kirby has in the game. Only for looks. Random: a surprise.");
    flavor_combo("##y_flavor", y.flavor, kFlavorCount, [](int i, int& preset) {
        preset = flavor_id(kFlavors[i]);
        return kFlavors[i];
    });
    label("DeathLink", "When Kirby falls, everyone with DeathLink falls too (and the other way round).");
    ImGui::Checkbox("##y_dl", &y.death_link);
    label("Progression balancing", "How early important items tend to come (0 off, 50 normal, 99 most).");
    ImGui::SliderInt("##y_pb", &y.progression_balancing, 0, 99);
    label("Accessibility", "Full: everything can be reached. Minimal: only what beating the goal needs is sure to be.");
    combo("##y_acc", y.accessibility, kAccessibilityText, 2);
    last_help();

    ImGui::Spacing();
    if (ImGui::Button("Save YAML")) save_yaml();
    ImGui::SameLine();
    if (ImGui::Button("Open folder")) {
        std::error_code ec;
        std::filesystem::create_directories(yaml_dir(), ec);
        const std::string url = "file:///" + yaml_dir().generic_string();
        SDL_OpenURL(url.c_str());
    }
    ImGui::SameLine();
    static Yaml before;
    static bool can_undo = false;
    static std::string after_reset;
    if (can_undo && build() != after_reset) can_undo = false;  // edited since
    if (ImGui::Button("Reset to defaults")) {
        const std::string was = build();
        Yaml fresh;
        fresh.loaded = true;
        std::memcpy(fresh.name, y.name, sizeof(fresh.name));
        const Yaml old = y;
        y = fresh;
        if (build() != was) {
            before = old;
            can_undo = true;
            after_reset = build();
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Every option goes back to its default. Your player name stays.");
    if (can_undo) {
        ImGui::SameLine();
        if (ImGui::Button("Undo reset")) {
            y = before;
            can_undo = false;
        }
    }
    if (!g_saved_path.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.95f, 0.55f, 1.0f));
        ImGui::TextWrapped("Saved: %s", g_saved_path.c_str());
        ImGui::PopStyleColor();
    }
    if (!g_save_error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.5f, 0.45f, 1.0f));
        ImGui::TextWrapped("%s", g_save_error.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
    ImGui::TextUnformatted("Preview:");
    const std::string text = build();
    ImGui::InputTextMultiline("##y_preview", const_cast<char*>(text.c_str()), text.size() + 1,
                              ImVec2(-1, ImGui::GetTextLineHeight() * 18), ImGuiInputTextFlags_ReadOnly);
}

} // namespace halberd::ap
