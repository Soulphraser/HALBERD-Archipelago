// Copyright (C) 2026 HALBERD contributors
// SPDX-License-Identifier: GPL-3.0-or-later
//
// halberd-recomp: little pictures of Kirby in the colors of
// kirby_flavor_preset, for the randomizer's options and the YAML page.
//
// Nothing of Kirby's is in HALBERD: the pictures are drawn here, when first
// shown, from the player's own ROM. Model 0x300B8 (the stage select's Kirby)
// is made of a body with a 32 x 32 face (picture 0x303A2, palette 0x303A3)
// and arms and feet of one color each, set in place by offsets alone. Its
// triangles are drawn in software with the preset's colors where the APWorld
// puts them (ap_rando.cpp's apply_flavor): 1-15 the palette's, 5 the arms'
// too, 17 the feet's. The pictures live in ImGui's font texture.

#include "archipelago/archipelago.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <span>
#include <vector>

#include "imgui.h"
#include "imgui_internal.h"

#include "librecomp/game.hpp"

#include "rom_files.hpp"

namespace halberd::ap {
namespace {

using namespace halberd::rom_files;

constexpr uint32_t kModel = 0xB8, kFace = 0x3A2, kFacePalette = 0x3A3;  // bank 3
constexpr uint32_t kArmsRom = 0x9CC898, kFeetRom = 0x9CC6C8;            // the usual pink one's
constexpr int kSize = 96;                                               // a picture's, pixels
constexpr int kFine = kSize * 2;                                        // as drawn, then halved

struct Colors {
    std::array<uint32_t, 16> face{};  // 0xRRGGBB
    uint32_t arms = 0, feet = 0;
};

struct Vertex {
    float x = 0, y = 0, z = 0, u = 0, v = 0, light = 0;
};
enum Kind : uint8_t { kBody, kArm, kFoot };
struct Triangle {
    Kind kind = kBody;
    Vertex v[3];
};

struct Model {
    bool tried = false;
    bool good = false;
    std::vector<Triangle> triangles;
    std::array<uint8_t, 32 * 32> face{};
    Colors usual;
};

std::mutex g_mutex;  // apply_flavor is another thread's
Model g_model;

uint32_t rgb24(std::span<const uint8_t> rom, size_t at) {
    return uint32_t(rom[at]) << 16 | uint32_t(rom[at + 1]) << 8 | rom[at + 2];
}

float real(uint32_t bits) {
    float f;
    std::memcpy(&f, &bits, sizeof(f));
    return f;
}

// Turned a little to the side, as the pictures show him.
void turn(float& x, float& y, float& z) {
    constexpr float kYaw = -0.45f, kPitch = 0.12f;
    const float cy = std::cos(kYaw), sy = std::sin(kYaw), cp = std::cos(kPitch), sp = std::sin(kPitch);
    const float x1 = x * cy + z * sy, z1 = -x * sy + z * cy;
    const float y1 = y * cp - z1 * sp;
    z = y * sp + z1 * cp;
    x = x1;
    y = y1;
}

bool read_model(std::span<const uint8_t> rom, Model& m) {
    Tables files;
    if (rom.size() < 0x2000000 || !files.read(rom, kUsaTableRom, kTable)) return false;
    const Range at = files.file(rom, 3, kModels, kModel);
    const Range face = files.file(rom, 3, kPictures, kFace), palette = files.file(rom, 3, kPictures, kFacePalette);
    if (!good(at, rom.size()) || !good(face, rom.size()) || !good(palette, rom.size())) return false;
    if (face.to - face.from < 512 || palette.to - palette.from < 32) return false;
    const std::span<const uint8_t> d = rom.subspan(at.from, at.to - at.from);
    for (size_t i = 0; i < 512; i++) {
        m.face[i * 2] = rom[face.from + i] >> 4;
        m.face[i * 2 + 1] = rom[face.from + i] & 15;
    }
    for (size_t i = 0; i < 16; i++) {
        const uint32_t v = uint32_t(rom[palette.from + 2 * i]) << 8 | rom[palette.from + 2 * i + 1];
        const auto wide = [](uint32_t c) { return (c & 31) * 255 / 31; };
        m.usual.face[i] = wide(v >> 11) << 16 | wide(v >> 6) << 8 | wide(v >> 1);
    }
    m.usual.arms = rgb24(rom, kArmsRom);
    m.usual.feet = rgb24(rom, kFeetRom);

    // Its parts (model_files.cpp): kind, display list, offset.
    std::array<std::array<float, 3>, 20> place{};
    int limbs = 0;
    for (uint32_t part = be32(d, 0) & 0xFFFFFF; part + 0x2C <= d.size(); part += 0x2C) {
        const uint32_t depth = be32(d, part);
        if (depth == 0x12) break;
        if (depth > 0x12) return false;
        for (uint32_t k = 0; k < 3; k++) {
            place[depth][k] = real(be32(d, part + 8 + 4 * k)) + (depth > 0 ? place[depth - 1][k] : 0.0f);
        }
        const uint32_t list = be32(d, part + 4);
        if (list == 0) continue;
        // The body is the one in the middle; the feet are the limbs below it.
        const std::array<float, 3>& p = place[depth];
        const Kind kind = std::fabs(p[0]) < 1.0f ? kBody : p[1] < 60.0f ? kFoot : kArm;
        limbs++;
        std::array<Vertex, 32> loaded{};
        std::vector<uint32_t> back;  // where the lists that called this one go on
        uint32_t o = list & 0xFFFFFF;
        const auto triangle = [&](uint32_t w) {
            Triangle t;
            t.kind = kind;
            for (int k = 0; k < 3; k++) t.v[k] = loaded[((w >> (16 - 8 * k)) & 0xFF) / 2 % 32];
            m.triangles.push_back(t);
        };
        for (int steps = 0; steps < 4000 && o + 8 <= d.size(); steps++) {
            const uint32_t a = be32(d, o), b = be32(d, o + 4), op = a >> 24;
            o += 8;
            if (op == 0x01) {
                const uint32_t n = (a >> 12) & 0xFF, end = (a >> 1) & 0x7F, from = b & 0xFFFFFF;
                if (n > end || end > 32 || from + 16 * n > d.size()) return false;
                for (uint32_t k = 0; k < n; k++) {
                    const uint8_t* q = &d[from + 16 * k];
                    const auto half = [&](int i) { return static_cast<float>(static_cast<int16_t>(q[i] << 8 | q[i + 1])); };
                    Vertex v;
                    v.x = half(0) + p[0];
                    v.y = half(2) + p[1] - 100.0f;
                    v.z = half(4) + p[2];
                    v.u = half(8) / 32.0f;
                    v.v = half(10) / 32.0f;
                    turn(v.x, v.y, v.z);
                    float nx = static_cast<int8_t>(q[12]), ny = static_cast<int8_t>(q[13]), nz = static_cast<int8_t>(q[14]);
                    turn(nx, ny, nz);
                    const float length = std::sqrt(nx * nx + ny * ny + nz * nz) + 1e-6f;
                    const float facing = (nx * -0.35f + ny * 0.6f + nz * 0.72f) / length;
                    v.light = std::min(1.0f, 0.62f + 0.45f * std::max(0.0f, facing));
                    loaded[end - n + k] = v;
                }
            } else if (op == 0x05) {
                triangle(a);
            } else if (op == 0x06) {
                triangle(a);
                triangle(b);
            } else if (op == 0xDE && (b >> 24) == 4 && back.size() < 8) {
                if (((a >> 16) & 0xFF) == 0) back.push_back(o);
                o = b & 0xFFFFFF;
            } else if (op == 0xDF) {
                if (back.empty()) break;
                o = back.back();
                back.pop_back();
            }
        }
    }
    return limbs == 5 && m.triangles.size() > 100;
}

// Before anything recolors the ROM: the usual pink is read from it too.
void read_once() {  // g_mutex held
    if (g_model.tried) return;
    const std::span<const uint8_t> rom = recomp::get_rom();
    if (rom.empty()) return;
    g_model.tried = true;
    g_model.good = read_model(rom, g_model);
    if (!g_model.good) fprintf(stdout, "[halberd] archipelago: no pictures of Kirby's colors (his model isn't as expected)\n");
}

std::vector<uint32_t> render(const Model& m, const Colors& c) {  // RGBA bytes, kSize x kSize
    std::vector<float> depth(static_cast<size_t>(kFine) * kFine, -1e9f);
    std::vector<uint32_t> fine(depth.size(), 0);
    constexpr float kScale = kFine / 250.0f;
    for (const Triangle& t : m.triangles) {
        float x[3], y[3];
        for (int k = 0; k < 3; k++) {
            x[k] = kFine * 0.5f + t.v[k].x * kScale;
            y[k] = kFine * 0.45f - t.v[k].y * kScale;
        }
        const float area = (x[1] - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (y[1] - y[0]);
        if (std::fabs(area) < 1e-6f) continue;
        const int x0 = std::max(0, static_cast<int>(std::min({x[0], x[1], x[2]}))), x1 = std::min(kFine - 1, static_cast<int>(std::max({x[0], x[1], x[2]})) + 1);
        const int y0 = std::max(0, static_cast<int>(std::min({y[0], y[1], y[2]}))), y1 = std::min(kFine - 1, static_cast<int>(std::max({y[0], y[1], y[2]})) + 1);
        for (int py = y0; py <= y1; py++) {
            for (int px = x0; px <= x1; px++) {
                const float qx = px + 0.5f, qy = py + 0.5f;
                const float w1 = ((qx - x[0]) * (y[2] - y[0]) - (x[2] - x[0]) * (qy - y[0])) / area;
                const float w2 = ((x[1] - x[0]) * (qy - y[0]) - (qx - x[0]) * (y[1] - y[0])) / area;
                const float w0 = 1.0f - w1 - w2;
                if (w0 < 0 || w1 < 0 || w2 < 0) continue;
                const auto mix = [&](float Vertex::*f) { return w0 * t.v[0].*f + w1 * t.v[1].*f + w2 * t.v[2].*f; };
                const size_t at = static_cast<size_t>(py) * kFine + static_cast<size_t>(px);
                const float z = mix(&Vertex::z);
                if (z <= depth[at]) continue;
                depth[at] = z;
                uint32_t color = t.kind == kArm ? c.arms : c.feet;
                if (t.kind == kBody) {
                    const int u = std::clamp(static_cast<int>(mix(&Vertex::u)), 0, 31), v = std::clamp(static_cast<int>(mix(&Vertex::v)), 0, 31);
                    color = c.face[m.face[static_cast<size_t>(v * 32 + u)]];
                }
                const float light = mix(&Vertex::light);
                const auto lit = [&](int shift) { return static_cast<uint32_t>(std::min(255.0f, static_cast<float>((color >> shift) & 0xFF) * light)); };
                fine[at] = IM_COL32(lit(16), lit(8), lit(0), 255);
            }
        }
    }
    std::vector<uint32_t> out(static_cast<size_t>(kSize) * kSize, 0);
    for (int py = 0; py < kSize; py++) {
        for (int px = 0; px < kSize; px++) {
            uint32_t sum[4] = {};
            for (int k = 0; k < 4; k++) {
                const uint32_t v = fine[static_cast<size_t>(py * 2 + k / 2) * kFine + static_cast<size_t>(px * 2 + k % 2)];
                if (v == 0) continue;
                sum[0] += (v >> IM_COL32_R_SHIFT) & 0xFF;
                sum[1] += (v >> IM_COL32_G_SHIFT) & 0xFF;
                sum[2] += (v >> IM_COL32_B_SHIFT) & 0xFF;
                sum[3]++;
            }
            if (sum[3] == 0) continue;
            out[static_cast<size_t>(py) * kSize + static_cast<size_t>(px)] =
                IM_COL32(sum[0] / sum[3], sum[1] / sum[3], sum[2] / sum[3], sum[3] * 255 / 4);
        }
    }
    return out;
}

Colors colors_of(const Model& m, int preset) {
    const uint32_t* p = flavor_colors(preset);
    if (p == nullptr) return m.usual;
    Colors c;
    c.face[0] = m.usual.face[0];  // (not in the face)
    for (size_t i = 1; i < 16; i++) c.face[i] = p[i - 1];
    c.arms = p[4];
    c.feet = p[16];
    return c;
}

// The preset's picture in the font texture (made the first time).
bool picture_of(int preset, ImFontAtlasRect& r) {
    static std::map<int, ImFontAtlasRectId> made;
    static ImFontAtlas* made_in = nullptr;
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    if (made_in != atlas) {
        made.clear();
        made_in = atlas;
    }
    if (const auto it = made.find(preset); it != made.end()) return atlas->GetCustomRect(it->second, &r);
    std::vector<uint32_t> px;
    {
        std::lock_guard lock{g_mutex};
        read_once();
        if (!g_model.good) return false;
        px = render(g_model, colors_of(g_model, preset));
    }
    const ImFontAtlasRectId id = atlas->AddCustomRect(kSize, kSize, &r);
    if (id == ImFontAtlasRectId_Invalid) return false;
    ImTextureData* tex = atlas->TexData;
    if (tex == nullptr || tex->Format != ImTextureFormat_RGBA32) return false;
    for (int y = 0; y < kSize; y++) {
        std::memcpy(tex->GetPixelsAt(r.x, r.y + y), &px[static_cast<size_t>(y) * kSize], static_cast<size_t>(kSize) * 4);
    }
    ImFontAtlasTextureBlockQueueUpload(atlas, tex, r.x, r.y, kSize, kSize);
    made[preset] = id;
    return true;
}

} // namespace

void kirby_pictures_prepare() {
    std::lock_guard lock{g_mutex};
    read_once();
}

void draw_kirby(int preset, float x, float y, float size) {
    if (preset < 0) {  // random: one after another
        int id = 0, n = 0;
        while (flavor_name(n + 2, id) != nullptr) n++;
        const int step = static_cast<int>(ImGui::GetTime() / 0.6);
        if (n > 0) flavor_name(2 + (step * 23) % n, preset);
    }
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImFontAtlasRect r;
    if (picture_of(preset, r)) {
        dl->AddImage(ImGui::GetIO().Fonts->TexRef, ImVec2(x, y), ImVec2(x + size, y + size), r.uv0, r.uv1);
        return;
    }
    // Without his model: the body's color, and the feet's.
    const uint32_t* c = flavor_colors(preset);
    const auto color = [](uint32_t v) { return IM_COL32((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF, 255); };
    dl->AddRectFilled(ImVec2(x + size * 0.1f, y + size * 0.15f), ImVec2(x + size * 0.62f, y + size * 0.85f), color(c ? c[4] : 0xF7A5B5), size * 0.12f, ImDrawFlags_RoundCornersLeft);
    dl->AddRectFilled(ImVec2(x + size * 0.62f, y + size * 0.15f), ImVec2(x + size * 0.9f, y + size * 0.85f), color(c ? c[16] : 0xFF2500), size * 0.12f, ImDrawFlags_RoundCornersRight);
}

// "blue_poppy" -> "Blue Poppy".
std::string flavor_title(const std::string& name) {
    std::string out;
    bool start = true;
    for (char c : name) {
        if (c == '_') c = ' ';
        out += start && c >= 'a' && c <= 'z' ? static_cast<char>(c - 32) : c;
        start = c == ' ';
    }
    return out;
}

bool flavor_combo(const char* id, int& index, int count, const std::function<const char*(int, int&)>& entry) {
    const float line = ImGui::GetTextLineHeight();
    const float small = line * 2.4f, big = line * 3.4f, gap = ImGui::GetStyle().ItemInnerSpacing.x;
    bool changed = false;
    int preset = 0;
    std::string shown = flavor_title(entry(index, preset));
    // The one picked, beside the list.
    const ImVec2 at = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(big, big));
    draw_kirby(preset, at.x, at.y, big);
    ImGui::SameLine();
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() + (big - ImGui::GetFrameHeight()) * 0.5f);
    ImGui::SetNextItemWidth(-ImGui::GetFontSize() * 0.5f);
    if (ImGui::BeginCombo(id, shown.c_str(), ImGuiComboFlags_HeightLarge)) {
        for (int i = 0; i < count; i++) {
            const char* name = entry(i, preset);
            ImGui::PushID(i);
            const ImVec2 row = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##pick", i == index, 0, ImVec2(0, small)) && i != index) {
                index = i;
                changed = true;
            }
            if (i == index && ImGui::IsWindowAppearing()) {
                ImGui::SetItemDefaultFocus();
                ImGui::SetScrollHereY();
            }
            if (ImGui::IsItemVisible()) {
                draw_kirby(preset, row.x, row.y, small);
                ImGui::GetWindowDrawList()->AddText(ImVec2(row.x + small + gap, row.y + (small - line) * 0.5f),
                                                    ImGui::GetColorU32(ImGuiCol_Text), flavor_title(name).c_str());
            }
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    return changed;
}

} // namespace halberd::ap
