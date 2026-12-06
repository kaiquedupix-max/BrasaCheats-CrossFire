// ESP drawing on the ImGui background draw list.
// Projection is the engine's own view/projection pair, so a box lands exactly
// on the player the game drew - no basis guessing anywhere.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <math.h>
#include <stdio.h>
#include "imgui.h"
#include "esp.h"
#include "skeleton.h"

static ImU32 player_color(const Player& p, const GameData& gd, const EspConfig& cfg)
{
    if (cfg.team_colors && p.team == gd.local_team && gd.local_team > 0)
        return cfg.mate_color;
    return p.visible ? cfg.box_color : cfg.invis_color;
}

static ImU32 skeleton_color(const Player& p, const GameData& gd,
                            const EspConfig& cfg)
{
    const bool teammate = p.team == gd.local_team && gd.local_team > 0;
    return cfg.team_colors && teammate ? cfg.skel_mate_color
                                       : cfg.skel_enemy_color;
}

static ImFont* esp_font(const EspConfig& cfg)
{
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    if (atlas && cfg.text_font >= 0 && cfg.text_font < atlas->Fonts.Size)
        return atlas->Fonts[cfg.text_font];
    return ImGui::GetFont();
}

static ImVec2 esp_text_size(ImFont* font, float size, const char* text)
{
    return font ? font->CalcTextSizeA(size, 4096.0f, 0.0f, text)
                : ImGui::CalcTextSize(text);
}

static void text_shadow(ImDrawList* dl, ImFont* font, float size,
                        float x, float y, ImU32 col, const char* text)
{
    dl->AddText(font, size, ImVec2(x + 1.0f, y + 1.0f),
                IM_COL32(0, 0, 0, 210), text);
    dl->AddText(font, size, ImVec2(x, y), col, text);
}

// Corner-only box: four L-shaped brackets instead of a full rectangle.
static void corner_box(ImDrawList* dl, float l, float t, float r, float b,
                       ImU32 col, float thick)
{
    float c = fminf(r - l, b - t) * 0.30f;
    if (c < 2.0f) c = 2.0f;

    dl->AddLine(ImVec2(l, t), ImVec2(l + c, t), col, thick);
    dl->AddLine(ImVec2(l, t), ImVec2(l, t + c), col, thick);

    dl->AddLine(ImVec2(r - c, t), ImVec2(r, t), col, thick);
    dl->AddLine(ImVec2(r, t), ImVec2(r, t + c), col, thick);

    dl->AddLine(ImVec2(l, b), ImVec2(l + c, b), col, thick);
    dl->AddLine(ImVec2(l, b - c), ImVec2(l, b), col, thick);

    dl->AddLine(ImVec2(r - c, b), ImVec2(r, b), col, thick);
    dl->AddLine(ImVec2(r, b - c), ImVec2(r, b), col, thick);
}

static void draw_box(ImDrawList* dl, float l, float t, float r, float b,
                     ImU32 color, int style, float thickness)
{
    const ImU32 shadow = IM_COL32(0, 0, 0, 190);
    if (style == 1 || style == 3) {
        ImVec4 fill = ImGui::ColorConvertU32ToFloat4(color);
        fill.w *= 0.16f;
        dl->AddRectFilled(ImVec2(l, t), ImVec2(r, b),
                          ImGui::ColorConvertFloat4ToU32(fill));
    }

    if (style == 0 || style == 1) {
        dl->AddRect(ImVec2(l + 1.0f, t + 1.0f),
                    ImVec2(r + 1.0f, b + 1.0f),
                    shadow, 0.0f, 0, thickness + 1.2f);
        dl->AddRect(ImVec2(l, t), ImVec2(r, b),
                    color, 0.0f, 0, thickness);
        return;
    }

    corner_box(dl, l, t, r, b, shadow, thickness + 1.2f);
    corner_box(dl, l, t, r, b, color, thickness);
}

// The extracted Pose uses the named semantic indices from skeleton.h.
static void draw_skeleton(ImDrawList* dl, const Player& p, const GameData& gd,
                          const EspConfig& cfg, float sw, float sh)
{
    const ImU32 color = skeleton_color(p, gd, cfg);
    for (const auto& e : cf_skeleton::kConnections) {
        if (e[0] < 0 || e[1] < 0 || e[0] >= CF_MAX_BONES || e[1] >= CF_MAX_BONES)
            continue;
        if (!p.bone_ok[e[0]] || !p.bone_ok[e[1]]) continue;

        float ax = 0, ay = 0, ad = 0;
        float bx = 0, by = 0, bd = 0;
        if (!cf_world_to_screen(p.bones[e[0]], gd.cam, sw, sh,
                                cfg.vp_x, cfg.vp_y, ax, ay, ad))
            continue;
        if (!cf_world_to_screen(p.bones[e[1]], gd.cam, sw, sh,
                                cfg.vp_x, cfg.vp_y, bx, by, bd))
            continue;
        if (ad <= 0.1f || bd <= 0.1f) continue;

        dl->AddLine(ImVec2(ax, ay), ImVec2(bx, by),
                    IM_COL32(0, 0, 0, 170), cfg.skeleton_thickness + 1.0f);
        dl->AddLine(ImVec2(ax, ay), ImVec2(bx, by),
                    color, cfg.skeleton_thickness);
    }

    if (p.bone_ok[cf_skeleton::kHead]) {
        float hx = 0, hy = 0, hd = 0;
        if (cf_world_to_screen(p.bones[cf_skeleton::kHead], gd.cam, sw, sh,
                               cfg.vp_x, cfg.vp_y, hx, hy, hd) && hd > 0.1f)
            dl->AddCircleFilled(ImVec2(hx, hy), 2.5f, color);
    }
}

// Diagnostic: draw every validated pose node as a dot with its index, so one
// screenshot maps index -> body part without guessing.
static void draw_bone_labels(ImDrawList* dl, const Player& p, const GameData& gd,
                             const EspConfig& cfg, float sw, float sh)
{
    const ImU32 color = skeleton_color(p, gd, cfg);
    for (int i = 0; i < CF_MAX_BONES; ++i) {
        if (!p.bone_ok[i]) continue;
        float x = 0, y = 0, d = 0;
        if (!cf_world_to_screen(p.bones[i], gd.cam, sw, sh,
                                cfg.vp_x, cfg.vp_y, x, y, d))
            continue;
        if (d <= 0.1f) continue;

        dl->AddCircleFilled(ImVec2(x, y), 2.0f, color);
        char tag[8];
        snprintf(tag, sizeof(tag), "%d", i);
        dl->AddText(ImVec2(x + 3.0f, y - 6.0f), IM_COL32(0, 0, 0, 220), tag);
        dl->AddText(ImVec2(x + 2.0f, y - 7.0f), color, tag);
    }
}

void esp_draw_frame(ImDrawList* dl, const GameData& gd, const EspConfig& cfg,
                    float screen_w, float screen_h)
{
    if (!dl || !cfg.enabled || !gd.in_game || !gd.cam.valid) return;

    for (int i = 0; i < gd.count; ++i) {
        const Player& p = gd.players[i];
        if (!p.valid || p.dead) continue;
        if (p.is_local && !cfg.draw_local) continue;
        if (!cfg.show_teammates && gd.local_team > 0 &&
            p.team == gd.local_team)
            continue;
        if (cfg.max_distance > 0.0f && gd.local_slot >= 0 && p.dist > cfg.max_distance)
            continue;
        if (cfg.visible_only && !p.visible) continue;

        float fx = 0, fy = 0, fd = 0;   // feet
        float hx = 0, hy = 0, hd = 0;   // head
        if (!cf_world_to_screen(p.feet, gd.cam, screen_w, screen_h,
                                cfg.vp_x, cfg.vp_y, fx, fy, fd))
            continue;
        if (!cf_world_to_screen(p.head, gd.cam, screen_w, screen_h,
                                cfg.vp_x, cfg.vp_y, hx, hy, hd))
            continue;
        if (fd <= 0.1f || hd <= 0.1f) continue;

        // View check: skip rendering this player when their head is off-screen.
        if (cfg.view_check) {
            const float margin = screen_w * 0.3f;
            if (hx < -margin || hx > screen_w + margin ||
                hy < -margin || hy > screen_h + margin)
                continue;
        }

        float top = fminf(fy, hy);
        float bottom = fmaxf(fy, hy);
        float height = bottom - top;
        if (height < 3.0f || height > screen_h * 3.0f) continue;

        float width = height * cfg.box_width;
        if (width < 4.0f) width = 4.0f;
        if (width > 500.0f) width = 500.0f;

        const float cx = (fx + hx) * 0.5f;
        const float left = cx - width * 0.5f;
        const float right = cx + width * 0.5f;

        const ImU32 col = player_color(p, gd, cfg);

        if (cfg.box) {
            draw_box(dl, left, top, right, bottom, col,
                     cfg.box_style, cfg.box_thickness);
        }

        if (cfg.head_dot) {
            const float r = fmaxf(2.0f, width * 0.06f);
            dl->AddCircleFilled(ImVec2(hx, hy), r, cfg.head_color);
        }

        if (cfg.skeleton && p.bones_ok)
            draw_skeleton(dl, p, gd, cfg, screen_w, screen_h);
        if (cfg.skel_labels && p.bones_ok)
            draw_bone_labels(dl, p, gd, cfg, screen_w, screen_h);

        if (cfg.health_bar && p.health_real) {
            float frac = p.dead ? 0.0f : (float)p.health / 100.0f;
            if (frac < 0.0f) frac = 0.0f;
            if (frac > 1.0f) frac = 1.0f;
            const float bar_w = 3.0f;
            const float bx = left - 6.0f;
            dl->AddRectFilled(ImVec2(bx, top), ImVec2(bx + bar_w, bottom),
                              IM_COL32(35, 35, 35, 210));
            const ImU32 hp = frac > 0.6f ? IM_COL32(60, 220, 80, 235)
                            : frac > 0.3f ? IM_COL32(235, 190, 50, 235)
                                          : IM_COL32(235, 60, 60, 235);
            dl->AddRectFilled(ImVec2(bx, bottom - (bottom - top) * frac),
                              ImVec2(bx + bar_w, bottom), hp);
        }

        // Text anchors use the same target-height-relative offsets as the
        // draggable preview in the Visual tab.
        ImFont* font = esp_font(cfg);
        const float text_size = cfg.text_size > 1.0f ? cfg.text_size : 14.0f;
        if (cfg.player_name && p.name[0]) {
            const ImVec2 ts = esp_text_size(font, text_size, p.name);
            const float x = cx + cfg.name_offset_x * height - ts.x * 0.5f;
            const float y = top + cfg.name_offset_y * height;
            text_shadow(dl, font, text_size, x, y, cfg.name_color, p.name);
        }

        char label[128] = {};
        int used = 0;
        if (cfg.team_label)
            used += snprintf(label + used, sizeof(label) - used, "%s",
                             p.team == 1 ? "GR" : p.team == 2 ? "BL" : "??");
        if (cfg.distance && gd.local_slot >= 0)
            used += snprintf(label + used, sizeof(label) - used, "%s%.0fm",
                             used ? "  " : "", p.dist * 0.01f);
        if (used > 0) {
            const ImVec2 ts = esp_text_size(font, text_size, label);
            const float x = cx + cfg.info_offset_x * height - ts.x * 0.5f;
            const float y = top + cfg.info_offset_y * height;
            text_shadow(dl, font, text_size, x, y, cfg.info_color, label);
        }
        if (cfg.weapon_label && p.weapon_name[0]) {
            const ImVec2 ts = esp_text_size(font, text_size, p.weapon_name);
            const float x = cx + cfg.weapon_offset_x * height - ts.x * 0.5f;
            const float y = top + cfg.weapon_offset_y * height;
            text_shadow(dl, font, text_size, x, y, cfg.weapon_color,
                        p.weapon_name);
        }
    }
}

void esp_draw_target_line(ImDrawList* dl, const GameData& gd, const EspConfig& cfg,
                          float screen_w, float screen_h, int target_slot)
{
    if (!dl || !cfg.aim_line || target_slot < 0 || target_slot >= gd.count) return;
    const Player& p = gd.players[target_slot];
    if (!p.valid) return;

    float sx = 0, sy = 0, d = 0;
    if (!cf_world_to_screen(p.head, gd.cam, screen_w, screen_h,
                            cfg.vp_x, cfg.vp_y, sx, sy, d))
        return;
    if (d <= 0.1f) return;

    float cx = 0.0f, cy = 0.0f;
    cf_view_center(gd.cam, screen_w, screen_h, cfg.vp_x, cfg.vp_y, cx, cy);
    dl->AddLine(ImVec2(cx, cy), ImVec2(sx, sy), cfg.aim_line_color, 1.2f);
    dl->AddCircle(ImVec2(sx, sy), 6.0f, IM_COL32(255, 90, 90, 220), 0, 1.4f);
}
