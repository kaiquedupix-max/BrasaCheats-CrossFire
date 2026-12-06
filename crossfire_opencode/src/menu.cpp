// ImGui menu + red theme.
// Tabs: MIRA / VISUAL / CONFIG.  All product copy is Portuguese.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <string>
#include <vector>
#include <winhttp.h>
#include "d3d11.h"
#include "imgui.h"
#include "menu.h"
#include "game.h"
#include "skeleton.h"
#include "offsets.h"
#include "features.h"

#pragma comment(lib, "windowscodecs.lib")

static ImVec2 g_menu_pos{};
static ImVec2 g_menu_size{};
static bool g_menu_bounds_valid = false;
static bool g_visual_config_loaded = false;
static char g_visual_config_path[MAX_PATH] = {};
static int g_overlay_reload_status = 0;

static const float kMenuW = 1000.0f;
static const float kMenuH = 700.0f;

// ---------------------------------------------------------------------------
// Images (mannequin + logo).  Decoded once on the surface's D3D11 device.
// ---------------------------------------------------------------------------
struct MenuTexture {
    ID3D11ShaderResourceView* srv = nullptr;
    UINT w = 0, h = 0;
    bool tried = false;
};

static MenuTexture g_mannequin;
static MenuTexture g_logo;
static MenuTexture g_avatar;
static ID3D11Device* g_menu_device = nullptr;
static ULONGLONG g_image_retry_at = 0;

// Account currently in use, written by the loader to %TEMP%\brasa_user.dat.
static char g_acc_name[128] = {};
static char g_acc_plan[64] = {};
static char g_acc_avatar_url[512] = {};
static int  g_acc_days = 0;
static bool g_acc_loaded = false;
static ULONGLONG g_acc_stamp = 0;
static volatile LONG g_avatar_download_state = 0; // 0 idle, 1 running, 2 ready, 3 failed
static char g_avatar_download_url[512] = {};
static wchar_t g_avatar_cache_path[MAX_PATH] = {};
static int g_selected_esp_label = 0;
static int g_dragging_esp_label = -1;
static bool g_esp_drag_was_active = false;

// The overlay is launched from a temp runtime folder that changes on every
// loader start, so the settings file lives in %LOCALAPPDATA% to actually
// survive a restart.
static const char* visual_config_path()
{
    if (!g_visual_config_path[0]) {
        char dir[MAX_PATH] = {};
        DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", dir, (DWORD)sizeof(dir));
        if (n > 0 && n < (DWORD)sizeof(dir)) {
            char root[MAX_PATH] = {};
            _snprintf_s(root, sizeof(root), _TRUNCATE, "%s\\BrasaCheats", dir);
            CreateDirectoryA(root, nullptr);
            _snprintf_s(dir, sizeof(dir), _TRUNCATE,
                        "%s\\CrossFire", root);
            CreateDirectoryA(dir, nullptr);
            _snprintf_s(g_visual_config_path, sizeof(g_visual_config_path),
                        _TRUNCATE, "%s\\crossfire_menu.ini", dir);
        } else {
            strcpy_s(g_visual_config_path, "crossfire_menu.ini");
        }
    }
    return g_visual_config_path;
}

static bool config_bool(const char* section, const char* key, bool fallback)
{
    return GetPrivateProfileIntA(section, key, fallback ? 1 : 0,
                                visual_config_path()) != 0;
}

static ImU32 config_color(const char* section, const char* key, ImU32 fallback)
{
    char text[32]{};
    char value[32]{};
    _snprintf_s(value, sizeof(value), _TRUNCATE, "%u", (unsigned)fallback);
    GetPrivateProfileStringA(section, key, value, text, sizeof(text),
                             visual_config_path());
    return (ImU32)strtoul(text, nullptr, 10);
}

static void write_profile_value(const char* section, const char* key,
                                unsigned value)
{
    char text[32]{};
    _snprintf_s(text, sizeof(text), _TRUNCATE, "%u", value);
    WritePrivateProfileStringA(section, key, text, visual_config_path());
}

static void write_profile_signed(const char* section, const char* key,
                                 int value)
{
    char text[32]{};
    _snprintf_s(text, sizeof(text), _TRUNCATE, "%d", value);
    WritePrivateProfileStringA(section, key, text, visual_config_path());
}

static void load_visual_config(EspConfig& esp, AimCfg& aim,
                               bool& hide_watermark, bool& stream_mode,
                               bool force = false)
{
    if (g_visual_config_loaded && !force) return;
    const char* path = visual_config_path();

    aim.enabled = config_bool("Aim", "Enabled", aim.enabled);
    aim.key = (int)GetPrivateProfileIntA("Aim", "Key", aim.key, path);
    aim.toggle_mode = config_bool("Aim", "ToggleMode", aim.toggle_mode);
    aim.fov_px = GetPrivateProfileIntA("Aim", "Fov100",
        (int)(aim.fov_px * 100.0f), path) / 100.0f;
    aim.draw_fov = config_bool("Aim", "DrawFov", aim.draw_fov);
    aim.smooth = GetPrivateProfileIntA("Aim", "Smooth1000",
        (int)(aim.smooth * 1000.0f), path) / 1000.0f;
    aim.max_step = GetPrivateProfileIntA("Aim", "MaxStep100",
        (int)(aim.max_step * 100.0f), path) / 100.0f;
    aim.hitbox_mask = (uint32_t)GetPrivateProfileIntA("Aim", "HitboxMask",
        (int)aim.hitbox_mask, path) & ((1u << cf_skeleton::kNodeCount) - 1u);
    if (!aim.hitbox_mask) aim.hitbox_mask = 1u << CF_BONE_HEAD;
    aim.ignore_teammates = config_bool("Aim", "IgnoreTeammates",
                                       aim.ignore_teammates);
    aim.visible_only = config_bool("Aim", "VisibleOnly", aim.visible_only);
    aim.target_mode = (int)GetPrivateProfileIntA("Aim", "TargetMode",
                                                  aim.target_mode, path);
    if (aim.target_mode < 0 || aim.target_mode > 1) aim.target_mode = 0;
    aim.auto_fire = config_bool("Aim", "AutoFire", aim.auto_fire);
    aim.trigger_key = (int)GetPrivateProfileIntA("Aim", "TriggerKey",
        aim.trigger_key, path);
    aim.trigger_toggle = config_bool("Aim", "TriggerToggle", aim.trigger_toggle);
    aim.trigger_radius = GetPrivateProfileIntA("Aim", "TriggerRadius100",
        (int)(aim.trigger_radius * 100.0f), path) / 100.0f;

    esp.enabled = config_bool("Visuals", "Enabled", esp.enabled);
    esp.box = config_bool("Visuals", "Box", esp.box);
    esp.head_dot = config_bool("Visuals", "HeadDot", esp.head_dot);
    esp.health_bar = config_bool("Visuals", "HealthBar", esp.health_bar);
    esp.team_label = config_bool("Visuals", "TeamLabel", esp.team_label);
    esp.distance = config_bool("Visuals", "Distance", esp.distance);
    esp.player_name = config_bool("Visuals", "PlayerName", esp.player_name);
    esp.draw_local = config_bool("Visuals", "DrawLocal", esp.draw_local);
    esp.show_teammates = config_bool("Visuals", "ShowTeammates",
                                     esp.show_teammates);
    esp.team_colors = config_bool("Visuals", "TeamColors", esp.team_colors);
    esp.aim_line = config_bool("Visuals", "AimLine", esp.aim_line);
    esp.skeleton = config_bool("Visuals", "Skeleton", esp.skeleton);
    esp.skel_labels = config_bool("Visuals", "SkeletonLabels", esp.skel_labels);
    esp.view_check = config_bool("Visuals", "ViewCheck", esp.view_check);
    esp.visible_only = config_bool("Visuals", "VisibleOnly", esp.visible_only);
    esp.weapon_label = config_bool("Visuals", "WeaponLabel", esp.weapon_label);
    esp.box_style = (int)GetPrivateProfileIntA("Visuals", "BoxStyle",
                                                esp.box_style, path);
    esp.max_distance = GetPrivateProfileIntA("Visuals", "MaxDistance100",
        (int)(esp.max_distance * 100.0f), path) / 100.0f;
    esp.box_width = GetPrivateProfileIntA("Visuals", "BoxWidth100",
        (int)(esp.box_width * 100.0f), path) / 100.0f;
    const int style = (int)GetPrivateProfileIntA(
        "Visuals", "BoxStyle", esp.box_style, path);
    esp.box_style = style >= 0 && style <= 3 ? style : 2;

    const int box = (int)GetPrivateProfileIntA(
        "Visuals", "BoxThickness100", (int)(esp.box_thickness * 100.0f), path);
    const int skeleton = (int)GetPrivateProfileIntA(
        "Visuals", "SkeletonThickness100",
        (int)(esp.skeleton_thickness * 100.0f), path);
    if (box >= 50 && box <= 500) esp.box_thickness = box / 100.0f;
    if (skeleton >= 50 && skeleton <= 500)
        esp.skeleton_thickness = skeleton / 100.0f;
    const int text_size = (int)GetPrivateProfileIntA(
        "Visuals", "TextSize100", (int)(esp.text_size * 100.0f), path);
    if (text_size >= 800 && text_size <= 3200) esp.text_size = text_size / 100.0f;
    const int font = (int)GetPrivateProfileIntA(
        "Visuals", "TextFont", esp.text_font, path);
    esp.text_font = font >= 0 && font <= 2 ? font : 0;
    auto load_offset = [path](const char* key, float fallback,
                              float min_value, float max_value) {
        const int stored = (int)GetPrivateProfileIntA(
            "Visuals", key, (int)(fallback * 1000.0f), path);
        const float value = stored / 1000.0f;
        return fminf(max_value, fmaxf(min_value, value));
    };
    esp.name_offset_x = load_offset("NameOffsetX1000",
        esp.name_offset_x, -1.5f, 1.5f);
    esp.name_offset_y = load_offset("NameOffsetY1000",
        esp.name_offset_y, -0.3f, 1.3f);
    esp.info_offset_x = load_offset("InfoOffsetX1000",
        esp.info_offset_x, -1.5f, 1.5f);
    esp.info_offset_y = load_offset("InfoOffsetY1000",
        esp.info_offset_y, -0.3f, 1.3f);
    esp.weapon_offset_x = load_offset("WeaponOffsetX1000",
        esp.weapon_offset_x, -1.5f, 1.5f);
    esp.weapon_offset_y = load_offset("WeaponOffsetY1000",
        esp.weapon_offset_y, -0.3f, 1.3f);
    esp.box_color = config_color("Visuals", "BoxColor", esp.box_color);
    esp.invis_color = config_color("Visuals", "InvisibleColor", esp.invis_color);
    esp.mate_color = config_color("Visuals", "TeamColor", esp.mate_color);
    esp.text_color = config_color("Visuals", "TextColor", esp.text_color);
    esp.name_color = config_color("Visuals", "NameColor", esp.name_color);
    esp.info_color = config_color("Visuals", "InfoColor", esp.info_color);
    esp.weapon_color = config_color("Visuals", "WeaponColor", esp.weapon_color);
    esp.head_color = config_color("Visuals", "HeadColor", esp.head_color);
    esp.aim_line_color = config_color("Visuals", "AimLineColor",
                                      esp.aim_line_color);
    esp.skel_enemy_color = config_color("Visuals", "SkeletonEnemyColor",
                                        esp.skel_enemy_color);
    esp.skel_mate_color = config_color("Visuals", "SkeletonTeamColor",
                                       esp.skel_mate_color);
    hide_watermark = config_bool("Config", "HideWatermark", hide_watermark);
    stream_mode = config_bool("Config", "StreamMode", stream_mode);

    g_visual_config_loaded = true;
}

static void save_visual_config(const EspConfig& esp)
{
    char value[24] = {};
    const char* path = visual_config_path();
    _snprintf_s(value, sizeof(value), _TRUNCATE, "%d", esp.box_style);
    WritePrivateProfileStringA("Visuals", "BoxStyle", value, path);
    _snprintf_s(value, sizeof(value), _TRUNCATE, "%d",
                (int)(esp.box_thickness * 100.0f + 0.5f));
    WritePrivateProfileStringA("Visuals", "BoxThickness100", value, path);
    _snprintf_s(value, sizeof(value), _TRUNCATE, "%d",
                (int)(esp.skeleton_thickness * 100.0f + 0.5f));
    WritePrivateProfileStringA("Visuals", "SkeletonThickness100", value, path);
#define SAVE_VIS_BOOL(key, member) \
    write_profile_value("Visuals", key, esp.member ? 1u : 0u)
    SAVE_VIS_BOOL("Enabled", enabled);
    SAVE_VIS_BOOL("Box", box);
    SAVE_VIS_BOOL("HeadDot", head_dot);
    SAVE_VIS_BOOL("HealthBar", health_bar);
    SAVE_VIS_BOOL("TeamLabel", team_label);
    SAVE_VIS_BOOL("Distance", distance);
    SAVE_VIS_BOOL("PlayerName", player_name);
    SAVE_VIS_BOOL("DrawLocal", draw_local);
    SAVE_VIS_BOOL("ShowTeammates", show_teammates);
    SAVE_VIS_BOOL("TeamColors", team_colors);
    SAVE_VIS_BOOL("AimLine", aim_line);
    SAVE_VIS_BOOL("Skeleton", skeleton);
    SAVE_VIS_BOOL("WeaponLabel", weapon_label);
#undef SAVE_VIS_BOOL
    write_profile_value("Visuals", "BoxStyle", (unsigned)esp.box_style);
    write_profile_value("Visuals", "MaxDistance100",
                        (unsigned)(esp.max_distance * 100.0f + 0.5f));
    write_profile_value("Visuals", "BoxWidth100",
                        (unsigned)(esp.box_width * 100.0f + 0.5f));
    write_profile_value("Visuals", "BoxColor", (unsigned)esp.box_color);
    write_profile_value("Visuals", "InvisibleColor", (unsigned)esp.invis_color);
    write_profile_value("Visuals", "TeamColor", (unsigned)esp.mate_color);
    write_profile_value("Visuals", "TextColor", (unsigned)esp.text_color);
    write_profile_value("Visuals", "HeadColor", (unsigned)esp.head_color);
    write_profile_value("Visuals", "AimLineColor", (unsigned)esp.aim_line_color);
    write_profile_value("Visuals", "SkeletonEnemyColor",
                        (unsigned)esp.skel_enemy_color);
    write_profile_value("Visuals", "SkeletonTeamColor",
                        (unsigned)esp.skel_mate_color);
    write_profile_value("Visuals", "TextSize100",
                        (unsigned)(esp.text_size * 100.0f + 0.5f));
    write_profile_value("Visuals", "TextFont", (unsigned)esp.text_font);
    write_profile_signed("Visuals", "NameOffsetX1000",
                         (int)(esp.name_offset_x * 1000.0f));
    write_profile_signed("Visuals", "NameOffsetY1000",
                         (int)(esp.name_offset_y * 1000.0f));
    write_profile_signed("Visuals", "InfoOffsetX1000",
                         (int)(esp.info_offset_x * 1000.0f));
    write_profile_signed("Visuals", "InfoOffsetY1000",
                         (int)(esp.info_offset_y * 1000.0f));
    write_profile_signed("Visuals", "WeaponOffsetX1000",
                         (int)(esp.weapon_offset_x * 1000.0f));
    write_profile_signed("Visuals", "WeaponOffsetY1000",
                         (int)(esp.weapon_offset_y * 1000.0f));
    write_profile_value("Visuals", "NameColor", (unsigned)esp.name_color);
    write_profile_value("Visuals", "InfoColor", (unsigned)esp.info_color);
    write_profile_value("Visuals", "WeaponColor", (unsigned)esp.weapon_color);
}

void menu_load_config(EspConfig& esp, AimCfg& aim, bool& hide_watermark,
                      bool& stream_mode)
{
    load_visual_config(esp, aim, hide_watermark, stream_mode);
}

void menu_save_config(const EspConfig& esp, const AimCfg& aim,
                      bool hide_watermark, bool stream_mode)
{
#define SAVE_BOOL(section, key, value) \
    write_profile_value(section, key, (value) ? 1u : 0u)
    SAVE_BOOL("Aim", "Enabled", aim.enabled);
    write_profile_value("Aim", "Key", (unsigned)aim.key);
    SAVE_BOOL("Aim", "ToggleMode", aim.toggle_mode);
    write_profile_value("Aim", "Fov100", (unsigned)(aim.fov_px * 100.0f + 0.5f));
    SAVE_BOOL("Aim", "DrawFov", aim.draw_fov);
    write_profile_value("Aim", "Smooth1000", (unsigned)(aim.smooth * 1000.0f + 0.5f));
    write_profile_value("Aim", "MaxStep100", (unsigned)(aim.max_step * 100.0f + 0.5f));
    write_profile_value("Aim", "HitboxMask", aim.hitbox_mask);
    SAVE_BOOL("Aim", "IgnoreTeammates", aim.ignore_teammates);
    SAVE_BOOL("Aim", "VisibleOnly", aim.visible_only);
    write_profile_value("Aim", "TargetMode", (unsigned)aim.target_mode);
    SAVE_BOOL("Aim", "AutoFire", aim.auto_fire);
    write_profile_value("Aim", "TriggerKey", (unsigned)aim.trigger_key);
    SAVE_BOOL("Aim", "TriggerToggle", aim.trigger_toggle);
    write_profile_value("Aim", "TriggerRadius100",
                        (unsigned)(aim.trigger_radius * 100.0f + 0.5f));

    SAVE_BOOL("Visuals", "Enabled", esp.enabled);
    SAVE_BOOL("Visuals", "Box", esp.box);
    SAVE_BOOL("Visuals", "HeadDot", esp.head_dot);
    SAVE_BOOL("Visuals", "HealthBar", esp.health_bar);
    SAVE_BOOL("Visuals", "TeamLabel", esp.team_label);
    SAVE_BOOL("Visuals", "Distance", esp.distance);
    SAVE_BOOL("Visuals", "PlayerName", esp.player_name);
    SAVE_BOOL("Visuals", "DrawLocal", esp.draw_local);
    SAVE_BOOL("Visuals", "ShowTeammates", esp.show_teammates);
    SAVE_BOOL("Visuals", "TeamColors", esp.team_colors);
    SAVE_BOOL("Visuals", "AimLine", esp.aim_line);
    SAVE_BOOL("Visuals", "Skeleton", esp.skeleton);
    SAVE_BOOL("Visuals", "SkeletonLabels", esp.skel_labels);
    SAVE_BOOL("Visuals", "ViewCheck", esp.view_check);
    SAVE_BOOL("Visuals", "VisibleOnly", esp.visible_only);
    SAVE_BOOL("Visuals", "WeaponLabel", esp.weapon_label);
    write_profile_value("Visuals", "BoxStyle", (unsigned)esp.box_style);
    write_profile_value("Visuals", "MaxDistance100",
                        (unsigned)(esp.max_distance * 100.0f + 0.5f));
    write_profile_value("Visuals", "BoxWidth100",
                        (unsigned)(esp.box_width * 100.0f + 0.5f));
    write_profile_value("Visuals", "BoxThickness100",
                        (unsigned)(esp.box_thickness * 100.0f + 0.5f));
    write_profile_value("Visuals", "SkeletonThickness100",
                        (unsigned)(esp.skeleton_thickness * 100.0f + 0.5f));
    write_profile_value("Visuals", "BoxColor", (unsigned)esp.box_color);
    write_profile_value("Visuals", "InvisibleColor", (unsigned)esp.invis_color);
    write_profile_value("Visuals", "TeamColor", (unsigned)esp.mate_color);
    write_profile_value("Visuals", "TextColor", (unsigned)esp.text_color);
    write_profile_value("Visuals", "HeadColor", (unsigned)esp.head_color);
    write_profile_value("Visuals", "AimLineColor", (unsigned)esp.aim_line_color);
    write_profile_value("Visuals", "SkeletonEnemyColor",
                        (unsigned)esp.skel_enemy_color);
    write_profile_value("Visuals", "SkeletonTeamColor",
                        (unsigned)esp.skel_mate_color);
    save_visual_config(esp);
    SAVE_BOOL("Config", "HideWatermark", hide_watermark);
    SAVE_BOOL("Config", "StreamMode", stream_mode);
#undef SAVE_BOOL
    g_visual_config_loaded = true;
}

// ---------------------------------------------------------------------------
// PNG decoding + SRV creation
// ---------------------------------------------------------------------------
static void release_texture(MenuTexture& tex)
{
    if (tex.srv) { tex.srv->Release(); tex.srv = nullptr; }
    tex.w = tex.h = 0;
}

static void release_images()
{
    release_texture(g_mannequin);
    release_texture(g_logo);
    release_texture(g_avatar);
    g_mannequin.tried = false;
    g_logo.tried = false;
}

void menu_set_device(void* d3d11_device)
{
    ID3D11Device* dev = reinterpret_cast<ID3D11Device*>(d3d11_device);
    if (dev == g_menu_device) return;
    release_images();
    g_menu_device = dev;
    g_image_retry_at = 0;
}

void menu_add_fonts()
{
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    if (!atlas) return;
    atlas->AddFontDefault();
    atlas->AddFontFromFileTTF("C:\\Windows\\Fonts\\arial.ttf", 16.0f,
                              nullptr, atlas->GetGlyphRangesDefault());
    atlas->AddFontFromFileTTF("C:\\Windows\\Fonts\\consola.ttf", 16.0f,
                              nullptr, atlas->GetGlyphRangesDefault());
}

static bool decode_png(const wchar_t* path, std::vector<BYTE>& rgba,
                       UINT& width, UINT& height)
{
    FILE* f = _wfopen(path, L"rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 32 * 1024 * 1024) { fclose(f); return false; }
    std::vector<BYTE> raw((size_t)size);
    const size_t read = fread(raw.data(), 1, raw.size(), f);
    fclose(f);
    if (read != raw.size()) return false;

    const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool com_owned = SUCCEEDED(com_hr);
    if (FAILED(com_hr) && com_hr != RPC_E_CHANGED_MODE) return false;

    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, raw.size());
    if (!mem) { if (com_owned) CoUninitialize(); return false; }
    void* dst = GlobalLock(mem);
    if (!dst) { GlobalFree(mem); if (com_owned) CoUninitialize(); return false; }
    memcpy(dst, raw.data(), raw.size());
    GlobalUnlock(mem);

    IStream* stream = nullptr;
    IWICImagingFactory* factory = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    HRESULT hr = CreateStreamOnHGlobal(mem, TRUE, &stream);
    if (SUCCEEDED(hr))
        hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr,
                              CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
    if (SUCCEEDED(hr))
        hr = factory->CreateDecoderFromStream(stream, nullptr,
                                              WICDecodeMetadataCacheOnLoad,
                                              &decoder);
    if (SUCCEEDED(hr)) hr = decoder->GetFrame(0, &frame);
    if (SUCCEEDED(hr)) hr = frame->GetSize(&width, &height);
    if (SUCCEEDED(hr)) hr = factory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr))
        hr = converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0,
                                   WICBitmapPaletteTypeCustom);
    if (SUCCEEDED(hr) && width && height &&
        (uint64_t)width * height <= 24u * 1024u * 1024u) {
        rgba.resize((size_t)width * height * 4u);
        hr = converter->CopyPixels(nullptr, width * 4u,
                                   (UINT)rgba.size(), rgba.data());
    } else if (SUCCEEDED(hr)) {
        hr = E_INVALIDARG;
    }

    if (converter) converter->Release();
    if (frame) frame->Release();
    if (decoder) decoder->Release();
    if (factory) factory->Release();
    if (stream) stream->Release();
    if (com_owned) CoUninitialize();
    return SUCCEEDED(hr);
}

static bool load_texture_file(MenuTexture& tex, const wchar_t* path)
{
    tex.tried = true;
    if (!g_menu_device) return false;
    std::vector<BYTE> pixels;
    UINT w = 0, h = 0;
    if (!decode_png(path, pixels, w, h)) return false;

    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA init{};
    init.pSysMem = pixels.data();
    init.SysMemPitch = w * 4u;
    ID3D11Texture2D* texture = nullptr;
    if (FAILED(g_menu_device->CreateTexture2D(&desc, &init, &texture)) || !texture)
        return false;
    const HRESULT hr = g_menu_device->CreateShaderResourceView(
        texture, nullptr, &tex.srv);
    texture->Release();
    if (FAILED(hr)) { tex.srv = nullptr; return false; }
    tex.w = w;
    tex.h = h;
    return true;
}

static bool avatar_cache_path(wchar_t out[MAX_PATH]);

static void try_load_images()
{
    if (!g_menu_device) return;
    const ULONGLONG now = GetTickCount64();
    const bool need_art = !g_mannequin.srv || !g_logo.srv;
    if (need_art && g_image_retry_at && now < g_image_retry_at) return;

    bool loaded = false;
    if (need_art && !g_mannequin.tried) {
        static const wchar_t* names[] = {
            L"manequin.png", L"mannequin.png", L"assets\\manequin.png"
        };
        for (const wchar_t* name : names) {
            if (load_texture_file(g_mannequin, name)) { loaded = true; break; }
        }
    }
    if (need_art && !g_logo.tried) {
        static const wchar_t* names[] = {
            L"brasa_logo.png", L"logo.png", L"assets\\brasa_logo.png"
        };
        for (const wchar_t* name : names) {
            if (load_texture_file(g_logo, name)) { loaded = true; break; }
        }
    }
    if (!loaded && !g_mannequin.srv && !g_logo.srv)
        g_image_retry_at = now + 3000;

    if (!g_avatar.srv &&
        InterlockedCompareExchange(&g_avatar_download_state, 0, 0) == 2) {
        wchar_t path[MAX_PATH]{};
        if (avatar_cache_path(path)) load_texture_file(g_avatar, path);
    }
}

// ---------------------------------------------------------------------------
// Account (written by the loader to %TEMP%\brasa_user.dat)
// ---------------------------------------------------------------------------
static bool avatar_cache_path(wchar_t out[MAX_PATH])
{
    wchar_t root[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", root, MAX_PATH);
    if (!n || n >= MAX_PATH) return false;
    wchar_t product[MAX_PATH]{};
    if (swprintf_s(product, L"%s\\BrasaCheats", root) < 0) return false;
    CreateDirectoryW(product, nullptr);
    wchar_t dir[MAX_PATH]{};
    if (swprintf_s(dir, L"%s\\CrossFire", product) < 0) return false;
    CreateDirectoryW(dir, nullptr);
    if (swprintf_s(out, MAX_PATH, L"%s\\discord_avatar.img", dir) < 0)
        return false;
    return true;
}

static DWORD WINAPI avatar_download_proc(void*)
{
    bool ok = false;
    wchar_t url[2048]{};
    const int n = MultiByteToWideChar(CP_UTF8, 0, g_avatar_download_url, -1,
                                      url, (int)_countof(url));
    if (n > 1) {
        URL_COMPONENTS parts{};
        parts.dwStructSize = sizeof(parts);
        parts.dwSchemeLength = (DWORD)-1;
        parts.dwHostNameLength = (DWORD)-1;
        parts.dwUrlPathLength = (DWORD)-1;
        parts.dwExtraInfoLength = (DWORD)-1;
        if (WinHttpCrackUrl(url, 0, 0, &parts)) {
            std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
            std::wstring path(parts.lpszUrlPath, parts.dwUrlPathLength);
            if (parts.dwExtraInfoLength)
                path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
            if (path.empty()) path = L"/";

            HINTERNET session = WinHttpOpen(L"BrasaCrossFire/1.0",
                WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS, 0);
            if (session) {
                WinHttpSetTimeouts(session, 1800, 1800, 2500, 2500);
                HINTERNET connection = WinHttpConnect(
                    session, host.c_str(), parts.nPort, 0);
                if (connection) {
                    const DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS
                        ? WINHTTP_FLAG_SECURE : 0;
                    HINTERNET request = WinHttpOpenRequest(
                        connection, L"GET", path.c_str(), nullptr,
                        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
                    if (request) {
                        if (WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS,
                                0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                            WinHttpReceiveResponse(request, nullptr)) {
                            DWORD status = 0;
                            DWORD status_size = sizeof(status);
                            if (WinHttpQueryHeaders(request,
                                    WINHTTP_QUERY_STATUS_CODE |
                                        WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &status,
                                    &status_size, WINHTTP_NO_HEADER_INDEX) &&
                                status == 200) {
                                std::vector<BYTE> bytes;
                                BYTE chunk[8192];
                                DWORD available = 0;
                                while (WinHttpQueryDataAvailable(request, &available) &&
                                       available > 0 && bytes.size() < 4u * 1024u * 1024u) {
                                    DWORD want = available;
                                    if (want > sizeof(chunk)) want = sizeof(chunk);
                                    if (bytes.size() + want > 4u * 1024u * 1024u)
                                        want = (DWORD)(4u * 1024u * 1024u - bytes.size());
                                    DWORD read = 0;
                                    if (!want || !WinHttpReadData(request, chunk, want,
                                                                  &read) || !read)
                                        break;
                                    bytes.insert(bytes.end(), chunk, chunk + read);
                                }
                                wchar_t cache[MAX_PATH]{};
                                if (!bytes.empty() && avatar_cache_path(cache)) {
                                    HANDLE file = CreateFileW(cache, GENERIC_WRITE, 0,
                                        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                        nullptr);
                                    if (file != INVALID_HANDLE_VALUE) {
                                        DWORD written = 0;
                                        ok = WriteFile(file, bytes.data(),
                                            (DWORD)bytes.size(), &written, nullptr) &&
                                            written == bytes.size();
                                        CloseHandle(file);
                                    }
                                }
                            }
                        }
                        WinHttpCloseHandle(request);
                    }
                    WinHttpCloseHandle(connection);
                }
                WinHttpCloseHandle(session);
            }
        }
    }
    InterlockedExchange(&g_avatar_download_state, ok ? 2 : 3);
    return 0;
}

static void start_avatar_download()
{
    if (!g_acc_avatar_url[0] ||
        InterlockedCompareExchange(&g_avatar_download_state, 1, 0) != 0)
        return;
    strcpy_s(g_avatar_download_url, g_acc_avatar_url);
    HANDLE thread = CreateThread(nullptr, 0, avatar_download_proc, nullptr, 0, nullptr);
    if (thread) CloseHandle(thread);
    else InterlockedExchange(&g_avatar_download_state, 3);
}

static void load_account()
{
    const ULONGLONG now = GetTickCount64();
    if (g_acc_loaded && now - g_acc_stamp < 5000) return;
    g_acc_stamp = now;

    wchar_t temp[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, temp)) return;
    wchar_t path[MAX_PATH]{};
    if (swprintf_s(path, L"%sbrasa_user.dat", temp) < 0) return;
    FILE* f = _wfopen(path, L"rb");
    if (!f) return;
    char buf[1200]{};
    const size_t rd = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[rd] = 0;

    char* p = buf;
    auto next_line = [&p](char* dst, int cap) {
        if (!p) return;
        char* nl = strchr(p, '\n');
        int n = nl ? (int)(nl - p) : (int)strlen(p);
        if (n >= cap) n = cap - 1;
        if (n < 0) n = 0;
        while (n > 0 && p[n - 1] == '\r') --n;
        memcpy(dst, p, (size_t)n);
        dst[n] = 0;
        p = nl ? nl + 1 : nullptr;
    };
    char plan[64]{}, days[16]{}, avatar_url[512]{};
    next_line(g_acc_name, (int)sizeof(g_acc_name));
    next_line(plan, (int)sizeof(plan));
    next_line(days, (int)sizeof(days));
    next_line(avatar_url, (int)sizeof(avatar_url));
    if (avatar_url[0] && strcmp(g_acc_avatar_url, avatar_url) != 0) {
        strcpy_s(g_acc_avatar_url, avatar_url);
        InterlockedExchange(&g_avatar_download_state, 0);
        g_avatar.tried = false;
        release_texture(g_avatar);
    }
    strcpy_s(g_acc_plan, plan);
    g_acc_days = atoi(days);
    g_acc_loaded = g_acc_name[0] != 0;
    start_avatar_download();
}

// ---------------------------------------------------------------------------
// Config helpers
// ---------------------------------------------------------------------------
bool menu_get_hit_bounds(float* x, float* y, float* w, float* h)
{
    if (!g_menu_bounds_valid) return false;
    if (x) *x = g_menu_pos.x;
    if (y) *y = g_menu_pos.y;
    if (w) *w = g_menu_size.x;
    if (h) *h = g_menu_size.y;
    return true;
}

void menu_clear_hit_bounds()
{
    g_menu_bounds_valid = false;
}

void menu_set_theme()
{
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 10.0f; s.ChildRounding = 8.0f;
    s.FrameRounding = 5.0f;  s.PopupRounding = 7.0f;
    s.ScrollbarRounding = 5.0f; s.GrabRounding = 5.0f;
    s.WindowPadding = ImVec2(13, 11);
    s.FramePadding = ImVec2(8, 5);
    s.ItemSpacing = ImVec2(8, 6);

    ImVec4* c = s.Colors;
    c[ImGuiCol_Text]                 = ImVec4(0.94f, 0.93f, 0.92f, 1.00f);
    c[ImGuiCol_TextDisabled]         = ImVec4(0.55f, 0.53f, 0.54f, 1.00f);
    c[ImGuiCol_WindowBg]             = ImVec4(0.055f, 0.055f, 0.065f, 0.99f);
    c[ImGuiCol_ChildBg]              = ImVec4(0.085f, 0.085f, 0.10f, 1.00f);
    c[ImGuiCol_PopupBg]              = ImVec4(0.09f, 0.085f, 0.095f, 1.00f);
    c[ImGuiCol_Border]               = ImVec4(0.78f, 0.06f, 0.12f, 0.92f);
    c[ImGuiCol_FrameBg]              = ImVec4(0.14f, 0.14f, 0.16f, 1.00f);
    c[ImGuiCol_FrameBgHovered]       = ImVec4(0.25f, 0.10f, 0.12f, 1.00f);
    c[ImGuiCol_FrameBgActive]        = ImVec4(0.34f, 0.08f, 0.12f, 1.00f);
    c[ImGuiCol_CheckMark]            = ImVec4(1.00f, 0.10f, 0.18f, 1.00f);
    c[ImGuiCol_SliderGrab]           = ImVec4(0.83f, 0.08f, 0.15f, 1.00f);
    c[ImGuiCol_SliderGrabActive]     = ImVec4(1.00f, 0.16f, 0.23f, 1.00f);
    c[ImGuiCol_Button]               = ImVec4(0.18f, 0.17f, 0.19f, 1.00f);
    c[ImGuiCol_ButtonHovered]        = ImVec4(0.38f, 0.07f, 0.12f, 1.00f);
    c[ImGuiCol_ButtonActive]         = ImVec4(0.65f, 0.04f, 0.10f, 1.00f);
    c[ImGuiCol_Header]               = ImVec4(0.32f, 0.06f, 0.10f, 0.72f);
    c[ImGuiCol_HeaderHovered]        = ImVec4(0.48f, 0.07f, 0.12f, 0.90f);
    c[ImGuiCol_HeaderActive]         = ImVec4(0.68f, 0.04f, 0.11f, 0.95f);
    c[ImGuiCol_Tab]                  = ImVec4(0.13f, 0.13f, 0.15f, 1.00f);
    c[ImGuiCol_TabHovered]           = ImVec4(0.43f, 0.06f, 0.11f, 1.00f);
    c[ImGuiCol_TabSelected]          = ImVec4(0.30f, 0.055f, 0.085f, 1.00f);
    c[ImGuiCol_TitleBg]              = ImVec4(0.075f, 0.075f, 0.085f, 1.00f);
    c[ImGuiCol_TitleBgActive]        = ImVec4(0.11f, 0.085f, 0.095f, 1.00f);
}

static bool color_edit(const char* label, ImU32& value)
{
    ImVec4 f = ImGui::ColorConvertU32ToFloat4(value);
    if (ImGui::ColorEdit4(label, (float*)&f,
            ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_AlphaBar |
            ImGuiColorEditFlags_NoLabel)) {
        value = ImGui::ColorConvertFloat4ToU32(f);
        return true;
    }
    return false;
}

static const char* key_name(int vk)
{
    switch (vk) {
        case 0:            return "Nenhuma";
        case VK_LBUTTON:   return "Mouse esquerdo";
        case VK_RBUTTON:   return "Mouse direito";
        case VK_MBUTTON:   return "Mouse do meio";
        case VK_XBUTTON1:  return "Mouse 4";
        case VK_XBUTTON2:  return "Mouse 5";
        case VK_SHIFT:     return "Shift";
        case VK_CONTROL:   return "Ctrl";
        case VK_MENU:      return "Alt";
        case VK_SPACE:     return "Espaco";
        case VK_CAPITAL:   return "Caps Lock";
        default:           return "Outra";
    }
}

struct AimJointPick {
    float x, y, radius;
    const char* label;
};

static const AimJointPick kAimJointPick[cf_skeleton::kNodeCount] = {
    { 0.50f, 0.075f, 0.080f, "Cabeca" },
    { 0.50f, 0.155f, 0.060f, "Pescoco" },
    { 0.50f, 0.255f, 0.080f, "Peito" },
    { 0.50f, 0.485f, 0.085f, "Pelve" },
    { 0.345f, 0.235f, 0.075f, "Braco esq. superior" },
    { 0.285f, 0.385f, 0.070f, "Antebraco esq." },
    { 0.235f, 0.525f, 0.075f, "Mao esq." },
    { 0.655f, 0.235f, 0.075f, "Braco dir. superior" },
    { 0.715f, 0.385f, 0.070f, "Antebraco dir." },
    { 0.765f, 0.525f, 0.075f, "Mao dir." },
    { 0.425f, 0.535f, 0.075f, "Coxa esq." },
    { 0.405f, 0.735f, 0.070f, "Panturrilha esq." },
    { 0.385f, 0.945f, 0.075f, "Pe esq." },
    { 0.575f, 0.535f, 0.075f, "Coxa dir." },
    { 0.595f, 0.735f, 0.070f, "Panturrilha dir." },
    { 0.615f, 0.945f, 0.075f, "Pe dir." },
    { 0.500f, 0.365f, 0.065f, "Abdômen" },
    { 0.415f, 0.220f, 0.060f, "Clavicula esq." },
    { 0.585f, 0.220f, 0.060f, "Clavicula dir." },
};

static ImVec2 joint_point(const ImVec2& image_min, float image_w, float image_h,
                          int bone)
{
    const AimJointPick& j = kAimJointPick[bone];
    return ImVec2(image_min.x + j.x * image_w, image_min.y + j.y * image_h);
}

// Draws the mannequin (or the vector fallback) and overlays the joint markers.
static void draw_joint_picker(AimCfg& aim, const AimResult& ar)
{
    ImGui::TextDisabled("CLIQUE EM UMA ARTICULACAO PARA ATIVAR OU DESATIVAR");
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    float image_h = avail.y - 58.0f;
    if (image_h > 340.0f) image_h = 340.0f;
    if (image_h < 170.0f) image_h = 170.0f;

    const float aspect = (g_mannequin.srv && g_mannequin.h)
        ? (float)g_mannequin.w / (float)g_mannequin.h : 0.575f;
    float image_w = image_h * aspect;
    if (avail.x > 8.0f && image_w > avail.x - 8.0f) {
        image_w = avail.x - 8.0f;
        image_h = image_w / aspect;
    }
    const ImVec2 image_min(origin.x + (avail.x - image_w) * 0.5f,
                           origin.y + 4.0f);
    const ImVec2 image_max(image_min.x + image_w, image_min.y + image_h);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->AddRectFilled(ImVec2(origin.x, origin.y),
                      ImVec2(origin.x + avail.x, origin.y + avail.y),
                      IM_COL32(15, 15, 19, 255), 8.0f);

    if (g_mannequin.srv) {
        dl->AddImage((ImTextureID)(intptr_t)g_mannequin.srv, image_min, image_max,
                     ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 255));
    } else {
        // Vector fallback while the PNG is unavailable.
        dl->AddRectFilled(image_min, image_max, IM_COL32(17, 17, 21, 255), 8.0f);
        dl->AddRect(image_min, image_max, IM_COL32(70, 31, 37, 190), 8.0f);
        const float body_width = image_h * 0.055f;
        for (const auto& edge : cf_skeleton::kConnections) {
            const ImVec2 a = joint_point(image_min, image_w, image_h, edge[0]);
            const ImVec2 b = joint_point(image_min, image_w, image_h, edge[1]);
            dl->AddLine(a, b, IM_COL32(51, 54, 62, 255), body_width);
        }
        const ImVec2 head = joint_point(image_min, image_w, image_h, 0);
        const float head_radius = image_h * 0.055f;
        dl->AddCircleFilled(head, head_radius, IM_COL32(51, 54, 62, 255), 24);
        dl->AddCircleFilled(head, head_radius * 0.74f,
                            IM_COL32(77, 80, 89, 255), 24);
    }

    ImGui::SetCursorScreenPos(image_min);
    ImGui::InvisibleButton("##CrossFireHitboxPicker", ImVec2(image_w, image_h));
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    int hover_bone = -1;
    float best_ratio = 1.0f;
    if (hovered) {
        for (int bone = 0; bone < cf_skeleton::kNodeCount; ++bone) {
            const AimJointPick& joint = kAimJointPick[bone];
            const ImVec2 p = joint_point(image_min, image_w, image_h, bone);
            const float dx = mouse.x - p.x;
            const float dy = mouse.y - p.y;
            const float radius = joint.radius * image_h;
            const float ratio = sqrtf(dx * dx + dy * dy) / fmaxf(radius, 1.0f);
            if (ratio < best_ratio) {
                best_ratio = ratio;
                hover_bone = bone;
            }
        }
    }

    if (hovered && ImGui::IsItemClicked(ImGuiMouseButton_Left) &&
        hover_bone >= 0) {
        const uint32_t bit = 1u << hover_bone;
        if (aim.hitbox_mask & bit) {
            if (aim.hitbox_mask & (aim.hitbox_mask - 1u))
                aim.hitbox_mask &= ~bit;
        } else {
            aim.hitbox_mask |= bit;
        }
        write_profile_value("Aim", "HitboxMask", aim.hitbox_mask);
    }

    for (const auto& edge : cf_skeleton::kConnections) {
        const ImVec2 a = joint_point(image_min, image_w, image_h, edge[0]);
        const ImVec2 b = joint_point(image_min, image_w, image_h, edge[1]);
        const bool selected = (aim.hitbox_mask & (1u << edge[1])) != 0;
        if (selected) {
            dl->AddLine(a, b, IM_COL32(255, 55, 75, 130), 9.0f);
            dl->AddLine(a, b, IM_COL32(185, 42, 56, 240), 3.0f);
        } else if (hover_bone == edge[1]) {
            dl->AddLine(a, b, IM_COL32(194, 116, 124, 235), 4.0f);
        }
    }

    int selected_count = 0;
    for (int bone = 0; bone < cf_skeleton::kNodeCount; ++bone) {
        const AimJointPick& joint = kAimJointPick[bone];
        const ImVec2 p = joint_point(image_min, image_w, image_h, bone);
        const bool selected = (aim.hitbox_mask & (1u << bone)) != 0;
        const bool is_hover = hover_bone == bone;
        if (selected) ++selected_count;
        if (selected || is_hover) {
            const ImU32 color = selected ? IM_COL32(255, 66, 82, 245)
                                         : IM_COL32(255, 188, 195, 240);
            const float dot = fmaxf(joint.radius * image_h * 0.40f, 2.0f);
            dl->AddCircleFilled(p, dot, color, 16);
            dl->AddCircle(p, dot * 1.8f, color, 20, 1.5f);
        }
    }
    if (hover_bone >= 0) {
        ImGui::BeginTooltip();
        ImGui::TextUnformatted(kAimJointPick[hover_bone].label);
        ImGui::EndTooltip();
    }

    ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + avail.y - 44.0f));
    ImGui::TextDisabled("%d articulacao(oes) ativa(s)", selected_count);
    if (ar.active_hitbox >= 0 && ar.active_hitbox < cf_skeleton::kNodeCount)
        ImGui::Text("Alvo atual: %s", kAimJointPick[ar.active_hitbox].label);
    else
        ImGui::TextDisabled("Alvo atual: aguardando mira");
}

// ---------------------------------------------------------------------------
// MIRA
// ---------------------------------------------------------------------------
static void aim_tab(AimCfg& aim, EspConfig& esp, const AimResult& ar)
{
    ImGui::BeginChild("##AimControls", ImVec2(370.0f, 0.0f), true);
    ImGui::TextColored(ImVec4(0.72f, 0.07f, 0.13f, 1.0f), "ASSISTENCIA DE MIRA");
    ImGui::Separator();
    ImGui::Checkbox("Ligar aimbot", &aim.enabled);
    ImGui::TextDisabled("TECLA DE ATIVACAO");
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::BeginCombo("##aimkey", key_name(aim.key))) {
        static const int keys[] = { VK_RBUTTON, VK_LBUTTON, VK_MBUTTON,
                                    VK_XBUTTON1, VK_XBUTTON2, VK_SHIFT,
                                    VK_CONTROL, VK_MENU, VK_SPACE, VK_CAPITAL };
        for (int key : keys) {
            if (ImGui::Selectable(key_name(key), aim.key == key))
                aim.key = key;
        }
        ImGui::EndCombo();
    }
    ImGui::Checkbox("Modo toggle (aperta em vez de segurar)", &aim.toggle_mode);
    ImGui::Separator();
    ImGui::SliderFloat("Raio do FOV (px)", &aim.fov_px, 10.0f, 800.0f, "%.0f");
    ImGui::Checkbox("Mostrar circulo do FOV", &aim.draw_fov);
    ImGui::SliderFloat("Suavizacao", &aim.smooth, 0.0f, 1.0f, "%.2f");
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("0 = travado no alvo (instantaneo)\n1 = movimento mais suave e lento");
    ImGui::SliderFloat("Passo maximo (px/tick)", &aim.max_step, 2.0f, 160.0f, "%.0f");
    ImGui::Checkbox("Ignorar companheiros", &aim.ignore_teammates);
    ImGui::Checkbox("Checagem de visao", &aim.visible_only);
    ImGui::Separator();
    ImGui::TextDisabled("LINHA DE MIRA");
    bool aim_line_changed = ImGui::Checkbox("Mostrar linha ate o alvo", &esp.aim_line);
    ImGui::SameLine(250.0f);
    aim_line_changed |= color_edit("##aimline", esp.aim_line_color);
    if (aim_line_changed) {
        write_profile_value("Visuals", "AimLine", esp.aim_line ? 1u : 0u);
        write_profile_value("Visuals", "AimLineColor", (unsigned)esp.aim_line_color);
    }
    ImGui::Separator();
    ImGui::TextDisabled("PRIORIDADE DE ALVO");
    int mode = aim.target_mode;
    if (ImGui::RadioButton("Mais perto da mira", mode == 0)) aim.target_mode = 0;
    if (ImGui::RadioButton("Mais perto no mundo", mode == 1)) aim.target_mode = 1;
    ImGui::Checkbox("Acao automatica", &aim.auto_fire);
    if (aim.auto_fire) {
        ImGui::TextDisabled("TECLA DO TRIGGERBOT");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::BeginCombo("##trigkey", key_name(aim.trigger_key))) {
            static const int keys[] = { VK_XBUTTON2, VK_XBUTTON1, VK_RBUTTON,
                                        VK_MBUTTON, VK_SHIFT, VK_CONTROL,
                                        VK_MENU, VK_CAPITAL };
            for (int key : keys) {
                if (ImGui::Selectable(key_name(key), aim.trigger_key == key))
                    aim.trigger_key = key;
            }
            ImGui::EndCombo();
        }
        ImGui::Checkbox("Toggle (aperta em vez de segurar)", &aim.trigger_toggle);
    }
    ImGui::SliderFloat("Raio do gatilho (px)", &aim.trigger_radius,
                       1.0f, 60.0f, "%.0f");
    if (ar.target_slot >= 0)
        ImGui::TextColored(ImVec4(0.30f, 0.95f, 0.45f, 1.0f),
                           "Alvo: slot %d%s", ar.target_slot,
                           ar.key_down ? "  (tecla pressionada)" : "");
    else
        ImGui::TextDisabled("Alvo: nenhum");
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 10.0f);
    ImGui::BeginChild("##AimHitboxPicker", ImVec2(0.0f, 0.0f), true);
    draw_joint_picker(aim, ar);
    ImGui::EndChild();
}

// ---------------------------------------------------------------------------
// ESP preview drawn on the mannequin (mirrors the selected options)
// ---------------------------------------------------------------------------
static void preview_box(ImDrawList* dl, float l, float t, float r, float b,
                        ImU32 color, int style, float thickness)
{
    const ImU32 shadow = IM_COL32(0, 0, 0, 190);
    auto corners = [&](ImU32 col, float th) {
        float c = fminf(r - l, b - t) * 0.30f;
        if (c < 2.0f) c = 2.0f;
        dl->AddLine(ImVec2(l, t), ImVec2(l + c, t), col, th);
        dl->AddLine(ImVec2(l, t), ImVec2(l, t + c), col, th);
        dl->AddLine(ImVec2(r - c, t), ImVec2(r, t), col, th);
        dl->AddLine(ImVec2(r, t), ImVec2(r, t + c), col, th);
        dl->AddLine(ImVec2(l, b), ImVec2(l + c, b), col, th);
        dl->AddLine(ImVec2(l, b - c), ImVec2(l, b), col, th);
        dl->AddLine(ImVec2(r - c, b), ImVec2(r, b), col, th);
        dl->AddLine(ImVec2(r, b - c), ImVec2(r, b), col, th);
    };
    if (style == 1 || style == 3) {
        ImVec4 fill = ImGui::ColorConvertU32ToFloat4(color);
        fill.w *= 0.16f;
        dl->AddRectFilled(ImVec2(l, t), ImVec2(r, b),
                          ImGui::ColorConvertFloat4ToU32(fill));
    }
    if (style == 0 || style == 1) {
        dl->AddRect(ImVec2(l + 1.0f, t + 1.0f), ImVec2(r + 1.0f, b + 1.0f),
                    shadow, 0.0f, 0, thickness + 1.2f);
        dl->AddRect(ImVec2(l, t), ImVec2(r, b), color, 0.0f, 0, thickness);
        return;
    }
    corners(shadow, thickness + 1.2f);
    corners(color, thickness);
}

static ImFont* selected_esp_font(const EspConfig& esp)
{
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    if (atlas && esp.text_font >= 0 && esp.text_font < atlas->Fonts.Size)
        return atlas->Fonts[esp.text_font];
    return ImGui::GetFont();
}

static ImVec2 label_size(ImFont* font, float size, const char* text)
{
    return font ? font->CalcTextSizeA(size, 4096.0f, 0.0f, text)
                : ImGui::CalcTextSize(text);
}

static void preview_label(ImDrawList* dl, ImFont* font, float size,
                          const ImVec2& anchor, const char* text, ImU32 color,
                          bool selected)
{
    const ImVec2 extent = label_size(font, size, text);
    const ImVec2 p(anchor.x - extent.x * 0.5f, anchor.y);
    const ImVec2 end_pos(p.x + extent.x, p.y + extent.y);
    dl->AddRectFilled(ImVec2(p.x - 4, p.y - 2),
                      ImVec2(end_pos.x + 4, end_pos.y + 2),
                      selected ? IM_COL32(110, 20, 32, 210)
                               : IM_COL32(0, 0, 0, 130), 3.0f);
    dl->AddRect(ImVec2(p.x - 4, p.y - 2),
                ImVec2(end_pos.x + 4, end_pos.y + 2),
                selected ? IM_COL32(255, 90, 105, 240)
                         : IM_COL32(95, 50, 56, 180), 3.0f);
    dl->AddText(font, size, ImVec2(p.x + 1, p.y + 1),
                IM_COL32(0, 0, 0, 220), text);
    dl->AddText(font, size, p, color, text);
}

static void draw_visual_preview(EspConfig& esp, const AimCfg& aim)
{
    ImGui::TextDisabled("PRE-VISUALIZACAO - ARRASTE OS ROTULOS PARA POSICIONAR");
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    float area_h = avail.y - 34.0f;
    if (area_h < 200.0f) area_h = 200.0f;
    const ImVec2 area_max(origin.x + avail.x, origin.y + area_h);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    ImGui::SetCursorScreenPos(origin);
    ImGui::InvisibleButton("##esp_preview_canvas", ImVec2(avail.x, area_h));
    const bool canvas_hovered = ImGui::IsItemHovered();
    const ImVec2 mouse = ImGui::GetIO().MousePos;

    dl->AddRectFilled(origin, area_max, IM_COL32(10, 10, 14, 255), 8.0f);
    dl->AddRect(origin, area_max, IM_COL32(64, 22, 30, 220), 8.0f);
    dl->PushClipRect(origin, area_max, true);

    const float aspect = (g_mannequin.srv && g_mannequin.h)
        ? (float)g_mannequin.w / (float)g_mannequin.h : 0.575f;
    float image_h = area_h - 28.0f;
    float image_w = image_h * aspect;
    if (image_w > avail.x - 16.0f) {
        image_w = avail.x - 16.0f;
        image_h = image_w / aspect;
    }
    const ImVec2 image_min(origin.x + (avail.x - image_w) * 0.5f,
                           origin.y + (area_h - image_h) * 0.5f + 4.0f);
    const ImVec2 image_max(image_min.x + image_w, image_min.y + image_h);

    if (g_mannequin.srv)
        dl->AddImage((ImTextureID)(intptr_t)g_mannequin.srv, image_min, image_max,
                     ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, 255));
    else
        dl->AddRectFilled(image_min, image_max, IM_COL32(20, 20, 26, 255), 8.0f);

    const ImVec2 head = joint_point(image_min, image_w, image_h, 0);
    const ImVec2 foot_l = joint_point(image_min, image_w, image_h, 12);
    const ImVec2 foot_r = joint_point(image_min, image_w, image_h, 15);
    const ImVec2 feet((foot_l.x + foot_r.x) * 0.5f, fmaxf(foot_l.y, foot_r.y));
    const float top = head.y - image_h * 0.035f;
    const float bottom = feet.y + image_h * 0.012f;
    const float height = fmaxf(bottom - top, 1.0f);
    const float width = fmaxf(height * esp.box_width, 4.0f);
    const float cx = (head.x + feet.x) * 0.5f;
    const float left = cx - width * 0.5f;
    const float right = cx + width * 0.5f;

    if (esp.box)
        preview_box(dl, left, top, right, bottom, esp.box_color,
                    esp.box_style, esp.box_thickness);
    if (esp.head_dot)
        dl->AddCircleFilled(head, fmaxf(2.0f, width * 0.06f), esp.head_color);

    if (esp.skeleton) {
        for (const auto& edge : cf_skeleton::kConnections) {
            const ImVec2 a = joint_point(image_min, image_w, image_h, edge[0]);
            const ImVec2 b = joint_point(image_min, image_w, image_h, edge[1]);
            dl->AddLine(a, b, IM_COL32(0, 0, 0, 170),
                        esp.skeleton_thickness + 1.0f);
            dl->AddLine(a, b, esp.skel_enemy_color, esp.skeleton_thickness);
        }
    }

    if (esp.health_bar) {
        const float bar_w = 4.0f;
        const float bx = left - 7.0f;
        dl->AddRectFilled(ImVec2(bx, top), ImVec2(bx + bar_w, bottom),
                          IM_COL32(35, 35, 35, 210));
        dl->AddRectFilled(ImVec2(bx, bottom - (bottom - top) * 0.78f),
                          ImVec2(bx + bar_w, bottom), IM_COL32(60, 220, 80, 235));
    }

    char info[64]{};
    int used = 0;
    if (esp.team_label) used += snprintf(info, sizeof(info), "GR");
    if (esp.distance)
        used += snprintf(info + used, sizeof(info) - used, "%s42m",
                         used ? "  " : "");

    ImFont* font = selected_esp_font(esp);
    const ImVec2 name_anchor(cx + esp.name_offset_x * height,
                             top + esp.name_offset_y * height);
    const ImVec2 info_anchor(cx + esp.info_offset_x * height,
                             top + esp.info_offset_y * height);
    const ImVec2 weapon_anchor(cx + esp.weapon_offset_x * height,
                               top + esp.weapon_offset_y * height);
    const char* sample_name = "jogador";
    const char* sample_weapon = "AK-47 Fenix";

    ImVec2 label_min[3]{}, label_max[3]{};
    bool label_enabled[3] = { esp.player_name, used > 0, esp.weapon_label };
    const char* label_text[3] = { sample_name, info, sample_weapon };
    const ImVec2 anchors[3] = { name_anchor, info_anchor, weapon_anchor };
    const ImU32 colors[3] = { esp.name_color, esp.info_color, esp.weapon_color };
    float* offset_x[3] = { &esp.name_offset_x, &esp.info_offset_x,
                           &esp.weapon_offset_x };
    float* offset_y[3] = { &esp.name_offset_y, &esp.info_offset_y,
                           &esp.weapon_offset_y };
    for (int i = 0; i < 3; ++i) {
        if (!label_enabled[i]) continue;
        const ImVec2 size = label_size(font, esp.text_size, label_text[i]);
        label_min[i] = ImVec2(anchors[i].x - size.x * 0.5f - 4.0f,
                              anchors[i].y - 2.0f);
        label_max[i] = ImVec2(anchors[i].x + size.x * 0.5f + 4.0f,
                              anchors[i].y + size.y + 2.0f);
        const bool selected = g_selected_esp_label == i;
        preview_label(dl, font, esp.text_size, anchors[i], label_text[i],
                      colors[i], selected);
    }

    if (canvas_hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        for (int i = 0; i < 3; ++i) {
            if (label_enabled[i] &&
                mouse.x >= label_min[i].x && mouse.x <= label_max[i].x &&
                mouse.y >= label_min[i].y && mouse.y <= label_max[i].y) {
                g_selected_esp_label = i;
                g_dragging_esp_label = i;
                g_esp_drag_was_active = true;
                break;
            }
        }
    }
    if (g_dragging_esp_label >= 0 &&
        ImGui::IsMouseDown(ImGuiMouseButton_Left) && height > 1.0f) {
        const int i = g_dragging_esp_label;
        *offset_x[i] += ImGui::GetIO().MouseDelta.x / height;
        *offset_y[i] += ImGui::GetIO().MouseDelta.y / height;
        if (*offset_x[i] < -1.5f) *offset_x[i] = -1.5f;
        if (*offset_x[i] > 1.5f) *offset_x[i] = 1.5f;
        if (*offset_y[i] < -0.3f) *offset_y[i] = -0.3f;
        if (*offset_y[i] > 1.3f) *offset_y[i] = 1.3f;
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
        if (g_esp_drag_was_active) save_visual_config(esp);
        g_esp_drag_was_active = false;
        g_dragging_esp_label = -1;
    }

    const ImVec2 center(origin.x + avail.x * 0.5f, origin.y + area_h * 0.5f);
    if (esp.aim_line) {
        dl->AddLine(center, head, esp.aim_line_color, 1.2f);
        dl->AddCircle(head, 6.0f, IM_COL32(255, 90, 90, 220), 0, 1.4f);
    }
    if (aim.enabled && aim.draw_fov && aim.fov_px > 0.0f) {
        const float r = fminf(aim.fov_px, area_h * 0.42f);
        dl->AddCircle(center, r, IM_COL32(255, 255, 255, 60), 64, 1.2f);
    }

    dl->PopClipRect();
    ImGui::SetCursorScreenPos(ImVec2(origin.x, area_max.y + 6.0f));
    ImGui::TextDisabled("Arraste Nome, Time/Distancia ou Arma para ajustar.");
    ImGui::TextDisabled("A arma aparece no preview; o leitor atual nao fornece um nome validado ao ESP.");
}

// ---------------------------------------------------------------------------
// VISUAL: readable vertical options on the left, draggable live preview right.
// ---------------------------------------------------------------------------
static void visuals_tab(EspConfig& esp, Features& features, const AimCfg& aim)
{
    ImGui::BeginChild("##VisualOptions", ImVec2(370.0f, 0.0f), true);
    ImGui::TextColored(ImVec4(0.72f, 0.07f, 0.13f, 1.0f), "ESP");
    ImGui::Separator();
    bool changed = false;
    changed |= ImGui::Checkbox("Ativar ESP", &esp.enabled);
    changed |= ImGui::Checkbox("Caixa", &esp.box);
    static const char* box_styles[] = {
        "Contorno", "Preenchida", "Cantos", "Cantos preenchidos"
    };
    ImGui::Text("Estilo da caixa");
    ImGui::SetNextItemWidth(-1.0f);
    changed |= ImGui::Combo("##boxstyle", &esp.box_style, box_styles,
                            (int)_countof(box_styles));
    ImGui::Text("Cor da caixa");
    changed |= color_edit("##boxcol", esp.box_color);
    ImGui::Text("Cor quando nao visivel");
    changed |= color_edit("##inviscol", esp.invis_color);
    changed |= ImGui::Checkbox("Marcador de cabeca", &esp.head_dot);
    ImGui::Text("Cor do marcador");
    changed |= color_edit("##headcol", esp.head_color);
    changed |= ImGui::Checkbox("Barra de vida", &esp.health_bar);
    changed |= ImGui::Checkbox("Nome", &esp.player_name);
    changed |= ImGui::Checkbox("Time", &esp.team_label);
    changed |= ImGui::Checkbox("Distancia", &esp.distance);
    changed |= ImGui::Checkbox("ESP arma", &esp.weapon_label);
    changed |= ImGui::Checkbox("Jogador local", &esp.draw_local);
    changed |= ImGui::Checkbox("Companheiros", &esp.show_teammates);
    changed |= ImGui::Checkbox("Cores do time", &esp.team_colors);
    changed |= ImGui::Checkbox("Esqueleto", &esp.skeleton);
    ImGui::Text("Cor do esqueleto - inimigo");
    changed |= color_edit("##skelenemy", esp.skel_enemy_color);
    ImGui::Text("Cor do esqueleto - companheiro");
    changed |= color_edit("##skelteam", esp.skel_mate_color);

    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.72f, 0.07f, 0.13f, 1.0f), "TEXTO DO ESP");
    ImGui::Text("Fonte");
    static const char* fonts[] = { "Padrao", "Arial", "Consolas" };
    ImGui::SetNextItemWidth(-1.0f);
    changed |= ImGui::Combo("##espfont", &esp.text_font, fonts, 3);
    changed |= ImGui::SliderFloat("Tamanho da fonte", &esp.text_size,
                                  8.0f, 32.0f, "%.0f px");

    const char* labels[] = { "Nome", "Time / distancia", "Arma" };
    ImGui::Text("Personalizar posicao");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::Combo("##espdraglabel", &g_selected_esp_label, labels, 3);
    float* selected_x[] = { &esp.name_offset_x, &esp.info_offset_x,
                            &esp.weapon_offset_x };
    float* selected_y[] = { &esp.name_offset_y, &esp.info_offset_y,
                            &esp.weapon_offset_y };
    ImGui::SetNextItemWidth(-1.0f);
    changed |= ImGui::SliderFloat("Deslocamento horizontal",
        selected_x[g_selected_esp_label], -1.5f, 1.5f, "%.2f");
    ImGui::SetNextItemWidth(-1.0f);
    changed |= ImGui::SliderFloat("Deslocamento vertical",
        selected_y[g_selected_esp_label], -0.3f, 1.3f, "%.2f");
    ImGui::Text("Cor do nome");
    changed |= color_edit("##namecolor", esp.name_color);
    ImGui::Text("Cor de time / distancia");
    changed |= color_edit("##infocolor", esp.info_color);
    ImGui::Text("Cor da arma");
    changed |= color_edit("##weaponcolor", esp.weapon_color);
    ImGui::TextDisabled("Posicao: arraste o rotulo diretamente no manequim.");
    ImGui::TextDisabled("Arma: o perfil CrossFire ainda nao tem nome de arma validado.");

    ImGui::Separator();
    ImGui::SetNextItemWidth(-1.0f);
    changed |= ImGui::SliderFloat("Distancia maxima (unidades)", &esp.max_distance,
                                  10.0f, CF_ESP_MAX_DISTANCE, "%.0f");
    ImGui::SetNextItemWidth(-1.0f);
    changed |= ImGui::SliderFloat("Largura da caixa", &esp.box_width,
                                  0.15f, 1.0f, "%.2f");
    ImGui::SetNextItemWidth(-1.0f);
    changed |= ImGui::SliderFloat("Espessura da caixa", &esp.box_thickness,
                                  0.5f, 5.0f, "%.1f");
    ImGui::SetNextItemWidth(-1.0f);
    changed |= ImGui::SliderFloat("Espessura do esqueleto",
                                  &esp.skeleton_thickness, 0.5f, 5.0f, "%.1f");
    ImGui::SetNextItemWidth(-1.0f);
    ImGui::SliderInt("Atualizacao", &features.esp_hz, 10, 240, "%d Hz");
    if (ImGui::IsItemDeactivatedAfterEdit())
        features_save_esp_hz(features.esp_hz);
    if (changed) save_visual_config(esp);
    ImGui::EndChild();

    ImGui::SameLine(0.0f, 10.0f);
    ImGui::BeginChild("##VisualPreview", ImVec2(0.0f, 0.0f), true);
    draw_visual_preview(esp, aim);
    ImGui::EndChild();
}

// ---------------------------------------------------------------------------
// CONFIG
// ---------------------------------------------------------------------------
static void config_tab(const GameData& gd, EspConfig& esp, AimCfg& aim,
                       bool& hide_watermark, bool& stream_mode)
{
    load_account();
    ImGui::BeginChild("##ConfigContent", ImVec2(0.0f, 0.0f), true);
    ImGui::TextColored(ImVec4(0.72f, 0.07f, 0.13f, 1.0f), "CONTA");
    ImGui::Separator();

    if (g_avatar.srv && g_avatar.w && g_avatar.h) {
        ImGui::Image((ImTextureID)(intptr_t)g_avatar.srv, ImVec2(64, 64));
    } else {
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddCircleFilled(ImVec2(p.x + 32, p.y + 32), 31,
                            IM_COL32(140, 20, 30, 255), 32);
        char initial[2] = { g_acc_name[0] ? g_acc_name[0] : '?', 0 };
        const ImVec2 ts = ImGui::CalcTextSize(initial);
        dl->AddText(ImVec2(p.x + 32 - ts.x * 0.5f,
                           p.y + 32 - ts.y * 0.5f),
                    IM_COL32(255, 255, 255, 255), initial);
        ImGui::Dummy(ImVec2(64, 64));
    }
    ImGui::SameLine(0.0f, 14.0f);
    ImGui::BeginGroup();
    ImGui::Text("%s", g_acc_name[0] ? g_acc_name : "Conta desconhecida");
    if (g_acc_plan[0]) ImGui::TextDisabled("Plano: %s", g_acc_plan);
    if (g_acc_days > 0)
        ImGui::TextColored(ImVec4(0.30f, 0.95f, 0.45f, 1.0f),
                           "%d dia%s restante%s", g_acc_days,
                           g_acc_days == 1 ? "" : "s",
                           g_acc_days == 1 ? "" : "s");
    else
        ImGui::TextDisabled("Sem dias restantes");
    ImGui::TextDisabled("Foto e dados da conta Discord ativa.");
    ImGui::EndGroup();

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.72f, 0.07f, 0.13f, 1.0f), "ESTADO DO JOGO");
    ImGui::Text("Estado: %s", gd.in_game ? "Partida ativa" : "Aguardando partida");
    ImGui::Text("Mapa: %s", gd.map_name[0] ? gd.map_name : "Aguardando");
    ImGui::Text("Jogadores detectados: %d", gd.in_game ? gd.count : 0);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.72f, 0.07f, 0.13f, 1.0f), "CONFIGURACAO");
    if (ImGui::Checkbox("Modo stream (ocultar na captura)", &stream_mode))
        menu_save_config(esp, aim, hide_watermark, stream_mode);
    if (ImGui::Checkbox("Esconder marca d'agua", &hide_watermark))
        menu_save_config(esp, aim, hide_watermark, stream_mode);
    if (ImGui::Button("Salvar configuracao", ImVec2(-1, 34)))
        menu_save_config(esp, aim, hide_watermark, stream_mode);
    if (ImGui::Button("Carregar configuracao", ImVec2(-1, 34)))
        load_visual_config(esp, aim, hide_watermark, stream_mode, true);
    ImGui::TextWrapped("Arquivo: %s", visual_config_path());

    ImGui::Spacing();
    ImGui::Separator();
    if (ImGui::Button("Reload overlay", ImVec2(-1, 38))) {
        HANDLE reload_event = OpenEventW(
            EVENT_MODIFY_STATE, FALSE,
            L"Local\\BrasaCrossFireOverlay.MatchEnded");
        if (reload_event) {
            g_overlay_reload_status = SetEvent(reload_event) ? 1 : -1;
            CloseHandle(reload_event);
        } else {
            g_overlay_reload_status = -1;
        }
    }
    if (g_overlay_reload_status > 0)
        ImGui::TextDisabled("Reload requested from the loader.");
    else if (g_overlay_reload_status < 0)
        ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.30f, 1.0f),
                           "Loader is unavailable; start it and try again.");
    ImGui::TextDisabled("The overlay process will be stopped and relaunched.");

    ImGui::Spacing();
    ImGui::Separator();
    if (ImGui::Button("Descarregar overlay", ImVec2(-1, 38))) {
        aim_release();
        PostQuitMessage(0);
    }
    ImGui::TextDisabled("Fecha o overlay. O driver continua carregado.");
    ImGui::EndChild();
}

void menu_draw(const GameData& gd, EspConfig& esp, AimCfg& aim,
               Features& features, const AimResult& ar,
               bool& hide_watermark, bool& stream_mode,
               bool& menu_open, float fps)
{
    g_menu_bounds_valid = false;
    load_visual_config(esp, aim, hide_watermark, stream_mode);
    try_load_images();

    ImGui::SetNextWindowBgAlpha(0.99f);
    ImGui::SetNextWindowPos(ImVec2(24, 24), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(kMenuW, kMenuH), ImGuiCond_FirstUseEver);

    if (!ImGui::Begin("Brasa Cheats | CrossFire##CFMenu", &menu_open,
                      ImGuiWindowFlags_NoCollapse)) {
        g_menu_pos = ImGui::GetWindowPos();
        g_menu_size = ImGui::GetWindowSize();
        g_menu_bounds_valid = true;
        ImGui::End();
        return;
    }

    if (g_logo.srv) {
        const float logo_h = 44.0f;
        const float logo_w = logo_h * (float)g_logo.w / (float)g_logo.h;
        ImGui::Image((ImTextureID)(intptr_t)g_logo.srv, ImVec2(logo_w, logo_h));
        ImGui::SameLine(0, 12.0f);
    }
    ImGui::BeginGroup();
    ImGui::TextColored(ImVec4(0.72f, 0.07f, 0.13f, 1.0f), "BRASA CHEATS");
    ImGui::TextDisabled("CROSSFIRE  /  EXTERNO");
    ImGui::EndGroup();

    ImGui::SameLine();
    ImGui::SetCursorPosX(ImGui::GetWindowWidth() - 205.0f);
    if (!gd.connected)
        ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.30f, 1.0f), "AGUARDANDO");
    else if (!gd.in_game)
        ImGui::TextColored(ImVec4(0.95f, 0.70f, 0.30f, 1.0f), "LOBBY / AGUARDANDO");
    else if (!gd.camera_ok)
        ImGui::TextColored(ImVec4(0.95f, 0.70f, 0.30f, 1.0f), "SEM CAMERA");
    else
        ImGui::TextColored(ImVec4(0.30f, 0.95f, 0.45f, 1.0f),
                           "%d jogadores  %.0f fps", gd.count, fps);
    ImGui::Separator();

    if (ImGui::BeginTabBar("##BrasaCrossFireTabs")) {
        if (ImGui::BeginTabItem("MIRA")) {
            aim_tab(aim, esp, ar);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("VISUAL")) {
            visuals_tab(esp, features, aim);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("CONFIG")) {
            config_tab(gd, esp, aim, hide_watermark, stream_mode);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }

    ImGui::Separator();
    ImGui::TextDisabled("INSERT menu  |  END fecha o overlay");

    g_menu_pos = ImGui::GetWindowPos();
    g_menu_size = ImGui::GetWindowSize();
    g_menu_bounds_valid = true;
    ImGui::End();
}
