#pragma once
#include "game.h"
#include "esp.h"
#include "aim.h"
#include "features.h"

void menu_set_theme();
// Add the selectable ESP font faces before the active surface initializes its
// ImGui renderer/font atlas.
void menu_add_fonts();

// The menu loads its PNG artwork (mannequin + logo) on the D3D11 device that
// the active overlay surface owns. Call once per frame before menu_draw();
// nullptr (D3D9 rung) simply keeps the vector fallbacks.
void menu_set_device(void* d3d11_device);

void menu_load_config(EspConfig& esp, AimCfg& aim, bool& hide_watermark,
                      bool& stream_mode);
void menu_save_config(const EspConfig& esp, const AimCfg& aim,
                      bool hide_watermark, bool stream_mode);
void menu_draw(const GameData& gd, EspConfig& esp, AimCfg& aim,
               Features& features, const AimResult& ar,
               bool& hide_watermark, bool& stream_mode,
               bool& menu_open, float fps);
bool menu_get_hit_bounds(float* x, float* y, float* w, float* h);
void menu_clear_hit_bounds();
