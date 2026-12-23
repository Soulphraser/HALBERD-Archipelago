// Copyright (C) 2026 HALBERD contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// halberd-recomp: the menu's Archipelago page, and the item lines shown
// over the game (archipelago.hpp). Present thread (the menu's ImGui frame).

#include "archipelago/archipelago.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <string>

#include "imgui.h"

#include "archipelago/ap_client.hpp"
#include "halberd.hpp"

namespace halberd::ap {
namespace {

const ImVec4 kGood(0.55f, 0.95f, 0.55f, 1.0f);
const ImVec4 kBad(1.0f, 0.5f, 0.45f, 1.0f);
const ImVec4 kBusy(1.0f, 0.85f, 0.4f, 1.0f);
const ImVec4 kDim(0.75f, 0.70f, 0.80f, 1.0f);
const ImVec4 kPink(1.0f, 0.70f, 0.85f, 1.0f);

ImVec4 color_of(uint32_t rgb) {
    if (rgb == 0) return ImGui::GetStyle().Colors[ImGuiCol_Text];
    return ImVec4(((rgb >> 16) & 0xFF) / 255.0f, ((rgb >> 8) & 0xFF) / 255.0f, (rgb & 0xFF) / 255.0f, 1.0f);
}

// The fields, as typed (loaded from config.json the first time).
struct Fields {
    bool loaded = false;
    char server[256] = {};
    char slot[64] = {};
    char password[128] = {};
    char say[256] = {};
} g_fields;

void copy_field(char* dst, size_t n, const std::string& src) {
    std::strncpy(dst, src.c_str(), n - 1);
    dst[n - 1] = '\0';
}

void load_fields() {
    if (g_fields.loaded) return;
    g_fields.loaded = true;
    const Config c = config();
    copy_field(g_fields.server, sizeof(g_fields.server), c.server);
    copy_field(g_fields.slot, sizeof(g_fields.slot), c.slot);
    copy_field(g_fields.password, sizeof(g_fields.password), c.password);
}

void store_fields() {
    Config c = config();
    c.server = g_fields.server;
    c.slot = g_fields.slot;
    c.password = g_fields.password;
    set_config(c);
}

void section(const char* title) {
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, kPink);
    ImGui::SeparatorText(title);
    ImGui::PopStyleColor();
}

// A label on the left, the widget after it, lined up.
void label(const char* text) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(text);
    ImGui::SameLine(ImGui::GetFontSize() * 9.0f);
    ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 0.5f);
}

// One message: its coloured pieces, wrapped word by word at the right edge.
void message_line(const Message& m) {
    const float right = ImGui::GetContentRegionAvail().x;
    const float space = ImGui::CalcTextSize(" ").x;
    float x = 0.0f;
    bool line_started = false;
    for (const MessagePart& p : m.parts) {
        size_t i = 0;
        while (i < p.text.size()) {
            // A word and the spaces after it.
            size_t j = i;
            while (j < p.text.size() && p.text[j] != ' ') j++;
            size_t k = j;
            while (k < p.text.size() && p.text[k] == ' ') k++;
            const std::string word = p.text.substr(i, j - i);
            const float w = ImGui::CalcTextSize(word.c_str()).x;
            if (line_started && x + w > right) {
                x = 0.0f;  // next line
            } else if (line_started) {
                ImGui::SameLine(0.0f, 0.0f);
            }
            if (!word.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, color_of(p.color));
                ImGui::TextUnformatted(word.c_str());
                ImGui::PopStyleColor();
                line_started = true;
                x += w;
            }
            if (k > j) {
                ImGui::SameLine(0.0f, 0.0f);
                ImGui::Dummy(ImVec2(space * static_cast<float>(k - j), 0.0f));
                x += space * static_cast<float>(k - j);
                line_started = true;
            }
            i = k;
        }
    }
    if (!line_started) ImGui::TextUnformatted("");
}

// ---- the lines over the game

struct Note {
    Message message;
    std::chrono::steady_clock::time_point shown;
};
std::deque<Note> g_notes;
size_t g_notes_seen = 0;
constexpr auto kNoteTime = std::chrono::seconds(7);
constexpr size_t kNotesKept = 20;

// The box's settings (config.json), refreshed each frame.
Config g_box;

void poll_notes() {
    size_t total = 0;
    std::vector<Message> fresh = messages(g_notes_seen, total);
    if (g_notes_seen == 0 && total > fresh.size()) {
        // First look: skip what came before.
    }
    g_notes_seen = total;
    const auto now = std::chrono::steady_clock::now();
    for (Message& m : fresh) {
        if (!m.about_me && !g_box.messages_all) continue;
        g_notes.push_back({std::move(m), now});
        while (g_notes.size() > kNotesKept) g_notes.pop_front();
    }
    if (!g_box.messages_pinned) {
        while (!g_notes.empty() && now - g_notes.front().shown > kNoteTime) g_notes.pop_front();
    }
}

std::string g_problem;  // setup_problem(), for the box over the game

} // namespace

bool notifications_visible() {
    if (!active()) return false;
    g_box = config();
    poll_notes();
    g_problem = setup_problem();
    return !g_notes.empty() || !g_problem.empty() || g_box.messages_pinned;
}

void draw_notifications(float font) {
    ImGuiIO& io = ImGui::GetIO();
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_AlwaysAutoResize;
    const float margin = font * 0.6f;
    // Nothing to play yet: say so, at the top.
    if (!g_problem.empty()) {
        const float width = std::min(io.DisplaySize.x * 0.8f, font * 34.0f);
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, margin), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);
        ImGui::SetNextWindowBgAlpha(0.85f);
        ImGui::PushFont(nullptr, font * 0.85f);
        if (ImGui::Begin("##ap_problem", nullptr, flags)) {
            ImGui::PushStyleColor(ImGuiCol_Text, kBusy);
            ImGui::TextWrapped("%s", g_problem.c_str());
            ImGui::PopStyleColor();
        }
        ImGui::End();
        ImGui::PopFont();
    }
    const bool pinned = g_box.messages_pinned;
    if (g_notes.empty() && !pinned) return;
    const auto now = std::chrono::steady_clock::now();
    const float width = std::min(io.DisplaySize.x * 0.6f, font * 30.0f);
    const int corner = g_box.messages_corner;  // 0 bottom left, 1 top left, 2 top right, 3 bottom right
    const bool right = corner == 2 || corner == 3;
    const bool bottom = corner == 0 || corner == 3;
    float top = margin;
    if (!bottom && !g_problem.empty() && !right) top += font * 3.0f;
    ImGui::SetNextWindowPos(ImVec2(right ? io.DisplaySize.x - margin : margin, bottom ? io.DisplaySize.y - margin : top),
                            ImGuiCond_Always, ImVec2(right ? 1.0f : 0.0f, bottom ? 1.0f : 0.0f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(std::clamp(g_box.messages_opacity, 0, 100) / 100.0f);
    ImGui::PushFont(nullptr, font * 0.8f);
    if (ImGui::Begin("##ap_notes", nullptr, flags)) {
        const size_t lines = static_cast<size_t>(std::clamp(g_box.messages_lines, 1, 20));
        const size_t first = g_notes.size() > lines ? g_notes.size() - lines : 0;
        if (g_notes.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, kDim);
            ImGui::TextUnformatted("Archipelago messages");
            ImGui::PopStyleColor();
        }
        for (size_t i = first; i < g_notes.size(); i++) {
            const Note& n = g_notes[i];
            float alpha = 1.0f;
            if (!pinned) {
                const float age = std::chrono::duration<float>(now - n.shown).count();
                alpha = std::clamp(7.0f - age, 0.0f, 1.0f);
            }
            ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
            message_line(n.message);
            ImGui::PopStyleVar();
        }
    }
    ImGui::End();
    ImGui::PopFont();
}

void menu_page() {
    load_fields();
    const Status st = status();
    Config c = config();

    // ---- mode
    // Picking a mode shows its page; the mode itself changes only once there
    // is something to play in it (a seed made, a room connected, or one
    // from before), so it never restarts into a game that isn't set up.
    section("Mode");
    static int shown = -1;
    if (shown < 0) shown = static_cast<int>(c.mode);
    {
        static const char* const kModes[3] = {"Normal", "Archipelago", "Randomizer"};
        for (int i = 0; i < 3; i++) {
            if (i > 0) ImGui::SameLine();
            if (ImGui::RadioButton(kModes[i], shown == i) && shown != i) {
                shown = i;
                const Mode m = static_cast<Mode>(i);
                const bool ready = m == Mode::Normal || (m == Mode::Archipelago && !c.save_key.empty()) ||
                                   (m == Mode::Randomizer && !c.rando_key.empty());
                if (ready && c.mode != m) {
                    c.mode = m;
                    set_config(c);
                }
            }
        }
    }
    const Mode page = static_cast<Mode>(shown);
    ImGui::PushStyleColor(ImGuiCol_Text, kDim);
    ImGui::TextWrapped(page == Mode::Archipelago
                           ? "Archipelago: HALBERD plays the seed of the room below, with its own save for each seed."
                       : page == Mode::Randomizer
                           ? "Randomizer: a seed made here, played offline, with its own save for each seed."
                           : "The normal game with your normal saves (the other modes never touch them).");
    ImGui::PopStyleColor();
    if (page != c.mode) {
        ImGui::PushStyleColor(ImGuiCol_Text, kBusy);
        ImGui::TextWrapped(page == Mode::Randomizer
                               ? "Choose a seed and your settings, then press \"Make this seed and play it\" below."
                               : "Fill in the room below and press Connect.");
        ImGui::PopStyleColor();
    }
    // ---- the tracker, in a window of its own
    if (page != Mode::Normal) {
        const bool ready = page == Mode::Randomizer ? !c.rando_key.empty()
                                                    : g_fields.server[0] != '\0' && g_fields.slot[0] != '\0';
        static bool failed = false;
        ImGui::BeginDisabled(!ready);
        if (ImGui::Button("Open PopTracker")) {
            if (page == Mode::Archipelago) store_fields();
            failed = !tracker_open(page);
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, failed ? kBad : kDim);
        ImGui::TextWrapped("%s", failed ? "Couldn't open the tracker window."
                                 : ready ? "Opens in its own window and connects by itself."
                                 : page == Mode::Randomizer ? "Make a seed first."
                                                            : "Fill in the server and slot name first.");
        ImGui::PopStyleColor();
    }
    std::string why;
    if (restart_needed(why)) {
        ImGui::PushStyleColor(ImGuiCol_Text, kBusy);
        ImGui::TextWrapped("%s", why.c_str());
        ImGui::PopStyleColor();
        if (ImGui::Button("Restart now")) {
            const std::string key = connected_save_key();
            Config now = config();
            if (now.mode == Mode::Archipelago && !key.empty()) now.save_key = key;
            store_fields();
            now.server = g_fields.server;
            now.slot = g_fields.slot;
            now.password = g_fields.password;
            set_config(now);
            halberd::request_restart();
        }
    }

    if (page == Mode::Randomizer) {
        rando_menu_section();
    }
    if (page == Mode::Archipelago) {
    // ---- connection
    section("Room");
    label("Server");
    if (ImGui::InputTextWithHint("##server", "archipelago.gg:38281", g_fields.server, sizeof(g_fields.server))) {
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) store_fields();
    label("Slot name");
    ImGui::InputTextWithHint("##slot", "your name in the room", g_fields.slot, sizeof(g_fields.slot));
    if (ImGui::IsItemDeactivatedAfterEdit()) store_fields();
    label("Password");
    ImGui::InputTextWithHint("##password", "(none)", g_fields.password, sizeof(g_fields.password),
                             ImGuiInputTextFlags_Password);
    if (ImGui::IsItemDeactivatedAfterEdit()) store_fields();
    bool death_link = c.death_link;
    if (ImGui::Checkbox("DeathLink", &death_link)) {
        c.death_link = death_link;
        set_config(c);
        set_death_link(death_link);
    }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, kDim);
    ImGui::TextUnformatted("(when Kirby falls, everyone linked falls too)");
    ImGui::PopStyleColor();

    const bool busy = st.state == State::Connecting || st.state == State::Connected || st.reconnecting;
    if (!busy) {
        ImGui::BeginDisabled(g_fields.server[0] == '\0' || g_fields.slot[0] == '\0');
        if (ImGui::Button("Connect")) {
            store_fields();
            if (config().mode != Mode::Archipelago) {
                Config on = config();
                on.mode = Mode::Archipelago;
                set_config(on);
            }
            connect(g_fields.server, g_fields.slot, g_fields.password, config().death_link);
        }
        ImGui::EndDisabled();
    } else if (ImGui::Button("Disconnect")) {
        disconnect();
    }
    ImGui::SameLine();
    const ImVec4 sc = st.state == State::Connected   ? (st.reconnecting ? kBusy : kGood)
                      : st.state == State::Failed     ? kBad
                      : st.state == State::Connecting ? kBusy
                                                      : kDim;
    ImGui::AlignTextToFramePadding();
    ImGui::PushStyleColor(ImGuiCol_Text, sc);
    ImGui::TextWrapped("%s", st.text.empty() ? "Not connected" : st.text.c_str());
    ImGui::PopStyleColor();
    }  // Archipelago

    // ---- progress
    if (active()) {
        section("Seed");
        const std::string key = active_save_key();
        if (key.empty()) {
            ImGui::TextWrapped(run_mode() == Mode::Randomizer ? "No seed yet: make one above."
                                                              : "No seed yet: connect to a room to start its save.");
        } else {
            const Progress p = progress();
            ImGui::Text("Save: %s", key.c_str());
            ImGui::Text("Crystal Shards received: %d", p.shards);
            if (p.next_boss_world > 0) {
                ImGui::Text("World %d's boss opens at %d shards", p.next_boss_world, p.next_boss_need);
            }
            ImGui::Text("Copy abilities: %d of 7", p.abilities);
            const char* names[3] = {"Waddle Dee", "Adeleine", "King Dedede"};
            ImGui::TextUnformatted("Friends:");
            for (int i = 0; i < 3; i++) {
                ImGui::SameLine();
                ImGui::PushStyleColor(ImGuiCol_Text, p.friends[i] ? kGood : kDim);
                ImGui::Text("%s%s", names[i], p.friends[i] ? "" : " (not yet)");
                ImGui::PopStyleColor();
            }
            ImGui::PushStyleColor(ImGuiCol_Text, p.goal ? kGood : (p.dark_star ? kBusy : kDim));
            ImGui::TextUnformatted(p.goal        ? "Goal complete: Zero-Two beaten!"
                                   : p.dark_star ? "Dark Star is open."
                                                 : "Dark Star: not open yet (all friends, enough shards)");
            ImGui::PopStyleColor();
        }
    }

    if (page == Mode::Normal) return;
    // ---- the server's messages, and the box over the game
    section("Messages");
    {
        Config b = config();
        bool changed = false;
        changed |= ImGui::Checkbox("Keep the message box on screen", &b.messages_pinned);
        if (page == Mode::Archipelago) {
            ImGui::SameLine();
            changed |= ImGui::Checkbox("Show everyone's messages", &b.messages_all);
        }
        label("Box opacity");
        changed |= ImGui::SliderInt("##box_opacity", &b.messages_opacity, 0, 100, "%d%%");
        label("Lines shown");
        changed |= ImGui::SliderInt("##box_lines", &b.messages_lines, 1, 20, "%d");
        static const char* const kCorners[4] = {"Bottom left", "Top left", "Top right", "Bottom right"};
        label("Box position");
        if (ImGui::BeginCombo("##box_corner", kCorners[std::clamp(b.messages_corner, 0, 3)])) {
            for (int i = 0; i < 4; i++) {
                if (ImGui::Selectable(kCorners[i], b.messages_corner == i)) {
                    b.messages_corner = i;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        if (changed) set_config(b);
    }
    size_t total = 0;
    const std::vector<Message> msgs = messages(0, total);
    const float log_h = std::max(ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing() * 1.2f,
                                 ImGui::GetFontSize() * 6.0f);
    ImGui::BeginChild("##ap_log", ImVec2(0, log_h), ImGuiChildFlags_Borders);
    static size_t last_total = 0;
    for (const Message& m : msgs) message_line(m);
    if (total != last_total) {
        ImGui::SetScrollHereY(1.0f);
        last_total = total;
    }
    ImGui::EndChild();
    if (page != Mode::Archipelago) return;
    ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 5.0f);
    const bool sent = ImGui::InputTextWithHint("##say", "chat, or !hint <item>", g_fields.say, sizeof(g_fields.say),
                                               ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    if ((ImGui::Button("Send") || sent) && g_fields.say[0] != '\0') {
        say(g_fields.say);
        g_fields.say[0] = '\0';
    }
}

} // namespace halberd::ap
