#pragma once
#include "game.h"
#include "imgui.h"

static constexpr float CF_ESP_MAX_DISTANCE = 1000000.0f;

struct EspConfig {
    bool  enabled       = true;
    bool  box           = true;
    bool  head_dot      = true;
    bool  health_bar    = true;
    bool  team_label    = true;
    bool  distance      = true;
    bool  player_name   = true;
    bool  draw_local    = false;
    bool  show_teammates = false;
    bool  team_colors   = true;
    bool  aim_line      = true;   // line to the current aim target
    bool  skeleton      = false;  // draw the verified named-node BR rig
    bool  skel_labels   = false;  // draw every pose node as a numbered dot
    bool  view_check    = false;  // skip drawing players that are off-screen
    bool  visible_only  = false;  // skip drawing players the camera cannot see
    bool  weapon_label  = false;  // only shown when the reader has a verified name
    float max_distance  = CF_ESP_MAX_DISTANCE;
    float box_width     = 0.45f;  // width / height ratio
    float head_height   = 72.0f;  // fallback feet->head, world units
    int   box_style     = 2;      // outline, filled, corners, or filled corners
    float box_thickness = 1.4f;
    float skeleton_thickness = 1.4f;
    float text_size = 14.0f;
    int   text_font = 0;          // 0 default, 1 Arial, 2 Consolas (when installed)
    // Text anchors are offsets relative to the target box height, centered on
    // the horizontal anchor. The Visual preview edits these by dragging labels.
    float name_offset_x = 0.0f, name_offset_y = -0.045f;
    float info_offset_x = 0.0f, info_offset_y = -0.095f;
    float weapon_offset_x = 0.0f, weapon_offset_y = 1.02f;

    ImU32 box_color      = IM_COL32(235, 60, 75, 245);   // visible state
    ImU32 invis_color    = IM_COL32(130, 130, 130, 170); // invisible state
    ImU32 mate_color     = IM_COL32(70, 190, 255, 245);
    ImU32 text_color     = IM_COL32(245, 240, 240, 250);
    ImU32 name_color     = IM_COL32(245, 240, 240, 250);
    ImU32 info_color     = IM_COL32(245, 240, 240, 250);
    ImU32 weapon_color   = IM_COL32(225, 215, 240, 245);
    ImU32 head_color     = IM_COL32(255, 210, 90, 250);
    ImU32 aim_line_color = IM_COL32(255, 60, 60, 130);
    ImU32 skel_enemy_color = IM_COL32(245, 245, 245, 205);
    ImU32 skel_mate_color  = IM_COL32(70, 190, 255, 220);

    // Game viewport inside the overlay (windowed mode).
    float vp_x = 0.0f, vp_y = 0.0f;
};

void esp_draw_frame(ImDrawList* dl, const GameData& gd, const EspConfig& cfg,
                    float screen_w, float screen_h);

void esp_draw_target_line(ImDrawList* dl, const GameData& gd, const EspConfig& cfg,
                          float screen_w, float screen_h, int target_slot);
