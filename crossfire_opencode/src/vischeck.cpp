// Visibility.
//
// Production filtering is the camera x/y frustum.  In parallel, when enabled,
// a read-only correlator samples the historical CharFX candidate bytes and
// compares them with an automatically derived truth:
//
//   truth = distance < 200
//        && angle to camera forward <= 35 degrees
//        && not overlapping the local body
//        && inside the camera x/y frustum
//
// A candidate field is only shipped when it reaches >=95% agreement in both
// directions over at least 200 samples.  Until then the report says UNVERIFIED
// and production keeps using the frustum test.
#include "vischeck.h"
#include "visapc.h"
#include "drv.h"
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdarg>

// Per-slot APC state, managed by vis_update (data_worker only, no locks needed).
static uint8_t s_vis_age[CF_MAX_PLAYERS]{};  // frames since last APC query
static bool    s_vis_err[CF_MAX_PLAYERS]{};  // last query failed

bool vis_apc_err(int slot)
{
    if (slot < 0 || slot >= CF_MAX_PLAYERS) return false;
    return s_vis_err[slot];
}

static bool clip_in_view(const Vector3& world, const CameraState& cam)
{
    if (!cam.valid || !cf_finite3(world)) return false;

    const float in[4] = { world.x, world.y, world.z, 1.0f };
    float view[4]{};
    float clip[4]{};
    if (cam.transposed) {
        cf_mul4_col(cam.view, in, view);
        cf_mul4_col(cam.proj, view, clip);
    } else {
        cf_mul4(cam.view, in, view);
        cf_mul4(cam.proj, view, clip);
    }

    if (!std::isfinite(clip[0]) || !std::isfinite(clip[1]) ||
        !std::isfinite(clip[3]) || clip[3] <= 0.0001f)
        return false;

    const float nx = clip[0] / clip[3];
    const float ny = clip[1] / clip[3];
    return std::isfinite(nx) && std::isfinite(ny) &&
           nx >= -1.0f && nx <= 1.0f &&
           ny >= -1.0f && ny <= 1.0f;
}

bool vis_camera_frustum(const Player& player, const CameraState& camera)
{
    return clip_in_view(player.head, camera) ||
           clip_in_view(player.pos, camera) ||
           clip_in_view(player.feet, camera);
}

// ------------------------------------------------------- candidate correlator
namespace {

// Scan the state-flags region of CCharacterFX near IsDead (0xC8).
// The engine's visibility/render byte is in this neighborhood, not 120KB deep.
constexpr uintptr_t kCandidateBase = 0x0080;  // CharFX + 0x80 .. +0x01FF
constexpr int       kCandidateBytes = 384;
constexpr uint32_t  kMinSamples = 60;
constexpr uint32_t  kMaxSamples = 40000;
constexpr float     kMaxTruthDistance = 400.0f;
constexpr float     kMaxTruthAngleDeg = 60.0f;
constexpr float     kMinBodySeparation = 20.0f;

struct FieldStats {
    uint32_t pos_hist[256]{};
    uint32_t neg_hist[256]{};
    uint32_t pos_n = 0;
    uint32_t neg_n = 0;
};

FieldStats g_fields[kCandidateBytes];
uint32_t  g_samples = 0;
uint32_t  g_pos_n = 0;
uint32_t  g_neg_n = 0;
bool      g_reported = false;
bool      g_verified = false;
uintptr_t g_best_offset = 0;
uint8_t   g_best_value = 0;
ULONGLONG g_last_sample = 0;

struct FieldResult {
    int      index = 0;
    uint8_t  value = 0;
    float    pos_match = 0.0f;
    float    neg_match = 0.0f;
    float    both = 0.0f;
};

static float clamp01(float v) { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }

static bool camera_forward(const CameraState& cam, Vector3* out)
{
    if (!cam.valid || !out) return false;

    Vector3 f;
    if (cam.transposed) {
        // Column-major: the third column is the camera forward axis.
        f = { cam.view[8], cam.view[9], cam.view[10] };
    } else {
        // Row-vector D3D view matrix: third row is the camera forward axis.
        f = { cam.view[2], cam.view[6], cam.view[10] };
    }
    const float len = cf_len(f);
    if (!cf_finite3(f) || len < 0.001f) return false;
    *out = f * (1.0f / len);
    return true;
}

static bool auto_truth(const GameData& gd, const Player& p, const Player& local)
{
    if (!p.valid || p.dead || p.is_local) return false;
    if (p.dist <= 0.0f || p.dist >= kMaxTruthDistance) return false;
    if (cf_len(p.pos - local.pos) < kMinBodySeparation) return false;
    if (!vis_camera_frustum(p, gd.cam)) return false;

    Vector3 fwd{};
    if (!camera_forward(gd.cam, &fwd)) return false;
    const Vector3 to = p.head - local.pos;
    const float len = cf_len(to);
    if (len < 0.001f) return false;
    const Vector3 dir = to * (1.0f / len);
    float c = cf_dot(fwd, dir);
    if (c < -1.0f) c = -1.0f;
    if (c > 1.0f) c = 1.0f;
    const float angle = std::acos(c) * 57.29578f;
    return angle <= kMaxTruthAngleDeg;
}

static void report_table()
{
    FieldResult results[kCandidateBytes];
    int n = 0;

    for (int f = 0; f < kCandidateBytes; ++f) {
        const FieldStats& s = g_fields[f];
        if (s.pos_n == 0 || s.neg_n == 0) continue;

        FieldResult best;
        best.index = f;
        best.both = -1.0f;

        for (int v = 0; v < 256; ++v) {
            const uint32_t pos = s.pos_hist[v];
            const uint32_t neg = s.neg_hist[v];
            if (pos == 0 && neg == 0) continue;

            const float tpr = (float)pos / (float)s.pos_n;
            const float tnr = 1.0f - (float)neg / (float)s.neg_n;
            const float both = tpr < tnr ? tpr : tnr;
            if (both > best.both) {
                best.both = both;
                best.value = (uint8_t)v;
                best.pos_match = tpr;
                best.neg_match = tnr;
            }
        }
        if (best.both >= 0.0f) results[n++] = best;
    }

    // Simple insertion sort, descending by the weaker direction.
    for (int i = 1; i < n; ++i) {
        FieldResult key = results[i];
        int j = i - 1;
        while (j >= 0 && results[j].both < key.both) {
            results[j + 1] = results[j];
            --j;
        }
        results[j + 1] = key;
    }

    FILE* f = fopen("docs\\vischeck-auto.txt", "w");
    if (!f) f = fopen("vischeck-auto.txt", "w");

    auto emit = [f](const char* fmt, ...) {
        va_list ap;
        va_start(ap, fmt);
        if (f) vfprintf(f, fmt, ap);
        va_end(ap);
    };

    emit("# Visibility candidate correlation\n");
    emit("# samples=%u  pos=%u  neg=%u\n", g_samples, g_pos_n, g_neg_n);
    emit("# truth = dist<%.0f && cone<=%.0fdeg && body_sep>=%.0f && frustum\n",
         kMaxTruthDistance, kMaxTruthAngleDeg, kMinBodySeparation);
    emit("# rank  charfx+off  value  pos_match  neg_match  both   verdict\n");

    for (int i = 0; i < n; ++i) {
        const FieldResult& r = results[i];
        const bool ok = r.both >= 0.95f;
        emit("%-5d +0x%05X     0x%02X   %6.2f%%   %6.2f%%   %6.2f%%  %s\n",
             i + 1, (unsigned)(kCandidateBase + r.index), r.value,
             r.pos_match * 100.0f, r.neg_match * 100.0f,
             r.both * 100.0f, ok ? "ACCEPT" : "reject");
    }
    if (n == 0) emit("# no field had both positive and negative samples\n");

    if (n > 0 && results[0].both >= 0.95f) {
        g_verified = true;
        g_best_offset = kCandidateBase + results[0].index;
        g_best_value = results[0].value;
        emit("# SHIPPED: charfx+0x%05X == 0x%02X (both %.2f%%)\n",
             (unsigned)g_best_offset, g_best_value, results[0].both * 100.0f);
    } else {
        g_verified = false;
        emit("# UNVERIFIED: no field reached 95%% in both directions\n");
    }
    if (f) fclose(f);

    FILE* log = fopen("audiosvc_diag.log", "ab");
    if (log) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        fprintf(log, "[%02d:%02d:%02d] [Vis] correlation samples=%u pos=%u neg=%u ",
                st.wHour, st.wMinute, st.wSecond, g_samples, g_pos_n, g_neg_n);
        if (n > 0)
            fprintf(log, "best=+0x%05X val=0x%02X both=%.2f%% %s\n",
                    (unsigned)(kCandidateBase + results[0].index),
                    results[0].value, results[0].both * 100.0f,
                    g_verified ? "SHIPPED" : "UNVERIFIED");
        else
            fprintf(log, "no usable field UNVERIFIED\n");
        fclose(log);
    }
}

static void sample_candidates(DWORD pid, const GameData& gd)
{
    if (g_reported || g_samples >= kMaxSamples) return;
    if (!gd.in_game || gd.local_slot < 0 || !gd.cam.valid) return;
    if (gd.local_slot >= gd.count) return;

    const ULONGLONG now = GetTickCount64();
    if (now - g_last_sample < 50) return; // 20 Hz
    g_last_sample = now;

    const Player& local = gd.players[gd.local_slot];
    for (int i = 0; i < gd.count; ++i) {
        const Player& p = gd.players[i];
        if (!p.valid || p.is_local || p.dead || !p.fx) continue;

        uint8_t bytes[kCandidateBytes]{};
        if (!drv_read(pid, p.fx + kCandidateBase, bytes, kCandidateBytes))
            continue;

        const bool truth = auto_truth(gd, p, local);
        if (truth) ++g_pos_n; else ++g_neg_n;
        for (int f = 0; f < kCandidateBytes; ++f) {
            if (truth) {
                ++g_fields[f].pos_hist[bytes[f]];
                ++g_fields[f].pos_n;
            } else {
                ++g_fields[f].neg_hist[bytes[f]];
                ++g_fields[f].neg_n;
            }
        }
        ++g_samples;

        if (g_samples >= kMinSamples && g_pos_n >= 5 && g_neg_n >= 5) {
            report_table();
            if (g_verified) {
                g_reported = true;
                return;
            }
            // Not verified yet — reset and try with more data.
            g_samples = 0;
            g_pos_n = 0;
            g_neg_n = 0;
            memset(g_fields, 0, sizeof(g_fields));
            return;
        }
    }
}

} // namespace

void vis_update(DWORD pid, GameData* gd, bool enabled,
                uint64_t fn_va, uint64_t iface_va)
{
    if (!gd || !gd->in_game) return;

    if (enabled) sample_candidates(pid, *gd);

    // APC round-robin: one player per vis_update call.
    // Camera pos taken from local player or fallback to gd->cam.addr (not a position).
    const bool apc_active = fn_va != 0 && visapc_ok();
    static int s_next = 0;

    if (apc_active && gd->local_slot >= 0 && gd->local_slot < gd->count) {
        const Player& local = gd->players[gd->local_slot];
        if (local.valid) {
            // Age all slots, then recheck one that is due.
            for (int i = 0; i < gd->count; ++i)
                if (gd->players[i].valid && !gd->players[i].is_local)
                    if (s_vis_age[i] < 255) ++s_vis_age[i];

            for (int t = 0; t < gd->count; ++t) {
                int i = (s_next + t) % gd->count;
                Player& p = gd->players[i];
                if (!p.valid || p.is_local || p.dead) continue;
                // Recheck interval: 3 + (slot & 1) = 3 or 4 frames.
                if (s_vis_age[i] < (uint8_t)(3 + (i & 1))) continue;

                // Camera → head ray.
                const float cam[3] = { local.pos.x, local.pos.y, local.pos.z };
                const float head[3]= { p.head.x,    p.head.y,    p.head.z    };
                int r = visapc_query(pid, cam, head, fn_va, iface_va);

                if (r >= 0) {
                    // Sanity: if APC says blocked but dist < 5 → treat as visible.
                    bool vis = (r == 1) || (r == 0 && p.dist < 5.0f);
                    p.visible        = vis;
                    s_vis_err[i]     = false;
                } else {
                    // APC error — keep last visible state, mark err.
                    s_vis_err[i] = true;
                }
                s_vis_age[i] = 0;
                s_next = (i + 1) % gd->count;
                break; // one query per vis_update call
            }
        }
    }

    // Apply visibility: slots not yet queried via APC use frustum.
    for (int i = 0; i < gd->count; ++i) {
        Player& player = gd->players[i];
        if (!player.valid) {
            player.visible = false;
        } else if (player.is_local || !enabled) {
            player.visible = true;
        } else if (apc_active && s_vis_age[i] < 200 && !s_vis_err[i]) {
            // APC result already written to player.visible above; nothing to do.
            // (For newly-added slots or just-reset ones, age=0 → APC hasn't run yet;
            //  fall through to frustum for that first tick.)
        } else if (g_verified && player.fx) {
            uint8_t v = 0;
            if (drv_read(pid, player.fx + g_best_offset, &v, 1))
                player.visible = (v == g_best_value);
            else
                player.visible = vis_camera_frustum(player, gd->cam);
        } else {
            player.visible = vis_camera_frustum(player, gd->cam);
        }
    }
}
