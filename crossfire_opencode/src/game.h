// Shared runtime state for the CrossFire external cheat.
#pragma once
#include <cstdint>
#include <cmath>
#include <cstring>
#include "offsets.h"

#define CF_MAX_PLAYERS 32
static constexpr int CF_MAX_BONES = 32;
static constexpr int CF_BONE_HEAD = 0;

// ---------------------------------------------------------------- vector math
static inline float cf_dot(const Vector3& a, const Vector3& b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

static inline float cf_len(const Vector3& a)
{
    return sqrtf(a.x * a.x + a.y * a.y + a.z * a.z);
}

static inline bool cf_finite3(const Vector3& v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

// Row-vector matrix * vector, the convention D3D9 and XMVector3Project use:
//   out = in * M
static inline void cf_mul4(const float* m, const float in[4], float out[4])
{
    out[0] = in[0] * m[0] + in[1] * m[4] + in[2] * m[8]  + in[3] * m[12];
    out[1] = in[0] * m[1] + in[1] * m[5] + in[2] * m[9]  + in[3] * m[13];
    out[2] = in[0] * m[2] + in[1] * m[6] + in[2] * m[10] + in[3] * m[14];
    out[3] = in[0] * m[3] + in[1] * m[7] + in[2] * m[11] + in[3] * m[15];
}

// Same product, but for a matrix stored column-major (i.e. out = in * M^T).
static inline void cf_mul4_col(const float* m, const float in[4], float out[4])
{
    for (int j = 0; j < 4; ++j)
        out[j] = in[0] * m[j * 4] + in[1] * m[j * 4 + 1] +
                 in[2] * m[j * 4 + 2] + in[3] * m[j * 4 + 3];
}

// ---------------------------------------------------------------------- camera
// The engine's own view + projection matrices, straight out of ILTDrawPrim.
// No basis guessing, no up-axis hacks: this is what the renderer uses, so a
// world point lands exactly where the game drew it.
struct CameraState {
    float view[16]{};
    float proj[16]{};
    int   vp_x = 0, vp_y = 0, vp_w = 0, vp_h = 0;
    float fov_x_deg = 0.0f;
    float fov_y_deg = 0.0f;
    bool  transposed = false;   // matrices stored column-major
    bool  valid = false;
    uint64_t addr = 0;          // ILTDrawPrim global
};

// ---------------------------------------------------------------------- player
struct Player {
    bool     valid = false;
    bool     is_local = false;
    bool     dead = false;
    bool     health_ok = false;
    uint64_t addr = 0;          // pPlayer*
    uint64_t obj = 0;           // obj* (HOBJECT)
    uint64_t fx = 0;            // pCharacterFx*
    int      layout = 0;        // 1 = foot/head from obj, 2 = bone fallback
    int      client_id = 0;
    int      slot = -1;
    Vector3  pos{};             // obj + AbsolutePosition
    Vector3  feet{};
    Vector3  head{};
    char     name[16]{};        // NUL-terminated copy of the 14-char engine name
    char     weapon_name[32]{}; // populated only by a verified weapon reader
    int      health = 0;
    int      team = 0;
    int      kills = 0;
    int      deaths = 0;
    float    dist = 0.0f;       // world units to the local player
    // Named world-space nodes from the BR build-5473 model rig. `bones` uses
    // the semantic order in skeleton.h, not the engine's node-array indices.
    bool     bones_ok = false;
    Vector3  bones[CF_MAX_BONES]{};
    bool     bone_ok[CF_MAX_BONES]{};    // per-bone validity, so 0,0,0 padding is never drawn
    bool     health_real = false; // true only when a live current-HP field is known
    bool     visible = true;   // legacy name: camera x/y-frustum inclusion, not wall visibility
};

// ------------------------------------------------------------------- frame data
struct GameData {
    DWORD    pid = 0;
    bool     connected = false;
    bool     camera_ok = false;
    bool     entities_ok = false;
    bool     in_game = false;
    int      profile = 0;       // 0 = generic, 1 = full BR SDK, 2 = BR camera-only SDK
    char     map_name[32]{};
    int      count = 0;
    int      local_slot = -1;
    int      local_team = 0;
    int      local_health = 0;
    uint64_t base = 0;          // crossfire.exe image base
    uint64_t shell_base = 0;    // module that hosts the shell (may be the image)
    char     shell_mod[64]{};

    // Resolution diagnostics for the Config diagnostics section.
    uint64_t shell = 0;         // LTClientShell global address
    uint64_t shell_rva = 0;
    int      shell_how = 0;     // 1 = string xref, 2 = data sweep, 3 = cache
    int      shell_score = 0;   // validated entity count at resolve time
    uint64_t drawprim = 0;      // ILTDrawPrim global address
    uint64_t drawprim_rva = 0;
    int      drawprim_how = 0;
    int      modules = 0;

    // Match-state diagnostics, surfaced in the kickstat line so a failed match
    // transition can be diagnosed from the log without opening the menu.
    int      map_len = 0;         // characters of map_name actually read
    int      raw_player_slots = 0; // non-null player pointers in the shell table
    int      raw_local_slot = -1;  // local-slot field before validation
    int      raw_local_fallback = -1;
    bool     local_found = false; // local slot produced a fully valid player
    bool     local_health_ok = false;
    uint64_t raw_local_player = 0; // pointer at raw_local_slot in the shell table
    int      scan_player_count = 0; // valid players before the in-game gate
    int      scan_vtable_ok = 0;
    int      scan_layout_ok = 0;
    int      scan_object_getter_ok = 0;
    int      scan_object_ok = 0;
    int      scan_position_ok = 0;
    int      scan_body_ok = 0;
    int      scan_local_object_count = 0;
    int      scan_stale_player_count = 0;

    uint64_t list_addr = 0;     // shell + EntitySlots
    uint64_t local_addr = 0;    // local pPlayer*
    uint32_t read_fail = 0;
    uint32_t seq = 0;

    // Game viewport inside the overlay, published by the worker so the Debug
    // tab projects with exactly the same numbers the ESP uses.
    float    view_w = 0.0f, view_h = 0.0f, view_x = 0.0f, view_y = 0.0f;
    CameraState cam{};
    Player players[CF_MAX_PLAYERS];
};

// ------------------------------------------------------------------- gameplay
struct AimCfg {
    bool  enabled = false;
    int   key = VK_RBUTTON;      // aim hold key
    bool  toggle_mode = false;   // press once to latch, instead of hold
    float fov_px = 200.0f;       // max pixel radius from the crosshair
    bool  draw_fov = true;       // draw the FOV circle on screen
    float smooth = 0.65f;        // 0.0 (snap) .. 1.0 (maximum smoothing)
    float max_step = 45.0f;      // max pixels of mouse movement per tick
    uint32_t hitbox_mask = 1u << CF_BONE_HEAD;
    bool  ignore_teammates = true;
    bool  visible_only = false;  // filter using Player::visible; frustum by default
    int   target_mode = 0;       // 0 = closest to crosshair, 1 = closest in world
    bool  auto_fire = false;
    int   trigger_key = VK_XBUTTON2; // triggerbot activation key (Mouse 5)
    bool  trigger_toggle = false;    // toggle mode for triggerbot key
    float trigger_radius = 10.0f;    // px around the crosshair
};

// ------------------------------------------------------------------ projection
// XMVector3Project, done by hand:
//   clip = world * view * projection, ndc = clip.xyz / clip.w,
//   x = vp.x + (ndc.x * 0.5 + 0.5) * vp.w
//   y = vp.y + (0.5 - ndc.y * 0.5) * vp.h
// Points whose clip.w is not positive are behind the camera.
static inline bool cf_world_to_screen(const Vector3& world, const CameraState& cam,
                                      float screen_w, float screen_h,
                                      float vp_x, float vp_y,
                                      float& out_x, float& out_y, float& out_depth)
{
    if (!cam.valid) return false;

    const float in[4] = { world.x, world.y, world.z, 1.0f };
    float v[4], clip[4];
    if (cam.transposed) {
        cf_mul4_col(cam.view, in, v);
        cf_mul4_col(cam.proj, v, clip);
    } else {
        cf_mul4(cam.view, in, v);
        cf_mul4(cam.proj, v, clip);
    }

    if (!std::isfinite(clip[0]) || !std::isfinite(clip[1]) ||
        !std::isfinite(clip[3]))
        return false;
    if (clip[3] <= 0.0001f) return false;         // behind / on the eye plane

    const float inv_w = 1.0f / clip[3];
    const float ndc_x = clip[0] * inv_w;
    const float ndc_y = clip[1] * inv_w;
    if (!std::isfinite(ndc_x) || !std::isfinite(ndc_y)) return false;

    float vpw = (float)(cam.vp_w > 0 ? cam.vp_w : (int)screen_w);
    float vph = (float)(cam.vp_h > 0 ? cam.vp_h : (int)screen_h);
    if (vpw <= 1.0f || vph <= 1.0f) return false;

    // The game viewport and the window client can disagree (windowed modes,
    // render-scale). Map through the client size the overlay is drawing into.
    const float render_w = (float)cam.vp_x + vpw;
    const float render_h = (float)cam.vp_y + vph;
    const float scale_x = (screen_w > 1.0f && render_w > 1.0f)
                              ? (screen_w / render_w) : 1.0f;
    const float scale_y = (screen_h > 1.0f && render_h > 1.0f)
                              ? (screen_h / render_h) : 1.0f;

    out_x = vp_x + ((float)cam.vp_x + (ndc_x * 0.5f + 0.5f) * vpw) * scale_x;
    out_y = vp_y + ((float)cam.vp_y + (0.5f - ndc_y * 0.5f) * vph) * scale_y;
    out_depth = clip[3];

    return std::isfinite(out_x) && std::isfinite(out_y);
}

static inline void cf_view_center(const CameraState& cam,
                                  float screen_w, float screen_h,
                                  float vp_x, float vp_y,
                                  float& out_x, float& out_y)
{
    const float w = (float)(cam.vp_w > 0 ? cam.vp_w : (int)screen_w);
    const float h = (float)(cam.vp_h > 0 ? cam.vp_h : (int)screen_h);
    const float render_w = (float)cam.vp_x + w;
    const float render_h = (float)cam.vp_y + h;
    const float sx = (screen_w > 1.0f && render_w > 1.0f)
                         ? screen_w / render_w : 1.0f;
    const float sy = (screen_h > 1.0f && render_h > 1.0f)
                         ? screen_h / render_h : 1.0f;
    out_x = vp_x + ((float)cam.vp_x + w * 0.5f) * sx;
    out_y = vp_y + ((float)cam.vp_y + h * 0.5f) * sy;
}
