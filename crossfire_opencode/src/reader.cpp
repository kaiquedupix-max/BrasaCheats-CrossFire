// ---------------------------------------------------------------------------
// CrossFire x64 reader.
//
// Everything is read through the mapped kernel driver; the process is never
// opened. The path is the one the engine itself uses:
//
//   LTClientShell (global)  +0x10  -> pPlayer*[24]
//   pPlayer                 +0x08  -> obj  (foot / head / absolute position)
//                           +0x4C  -> health
//   ILTDrawPrim (global)    +0x2C70 view, +0x2CB0 projection, +0x2CF0 viewport
//
// Both globals are located at runtime, three ways, in this order:
//   1. cached module+RVA (cf_shell.ini) - validated on every start;
//   2. string xref: the shell registers "IClientShell.Default" /
//      "ILTDrawPrim.Default" and the `lea reg,[rip+x]` right next to that
//      reference is the global (this is how the engine finds them too);
//   3. swept out of the module's data sections by shape.
// Any candidate that fails validation is discarded; diagnostics show which
// route won and why a candidate was rejected.
// ---------------------------------------------------------------------------
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <math.h>
#include "drv.h"
#include "game.h"
#include "reader.h"
#include "skeleton.h"

// ---------------------------------------------------------------- small tools
static inline bool plausible_ptr(uint64_t p)
{
    return p > 0x10000ULL && p < 0x00007FFFFFFFFFFFULL && (p & 3) == 0;
}

static inline int32_t rd_i32(const void* p)
{
    int32_t v = 0;
    memcpy(&v, p, 4);
    return v;
}

static inline uint32_t rd_u32(const void* p)
{
    uint32_t v = 0;
    memcpy(&v, p, 4);
    return v;
}

static inline float rd_f32(const void* p)
{
    float v = 0.0f;
    memcpy(&v, p, 4);
    return v;
}

static inline uint64_t rd_u64(const void* p)
{
    uint64_t v = 0;
    memcpy(&v, p, 8);
    return v;
}

// A world position is only believed when it is finite and inside the map.
static bool pos_ok(const Vector3& p)
{
    if (!cf_finite3(p)) return false;
    return fabsf(p.x) < 200000.0f && fabsf(p.y) < 200000.0f &&
           fabsf(p.z) < 200000.0f;
}

// ------------------------------------------------------------------ diagnostics
#define NOTE_MAX 16384
static char    g_note[NOTE_MAX];
static size_t  g_note_len = 0;
static SRWLOCK g_note_lock = SRWLOCK_INIT;
static volatile LONG g_busy = 0;
static volatile LONG g_req = 0;

static void note(const char* fmt, ...)
{
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);

    AcquireSRWLockExclusive(&g_note_lock);
    if (g_note_len + strlen(line) + 2 < NOTE_MAX) {
        const size_t n = strlen(line);
        memcpy(g_note + g_note_len, line, n);
        g_note_len += n;
        g_note[g_note_len++] = '\n';
        g_note[g_note_len] = 0;
    }
    ReleaseSRWLockExclusive(&g_note_lock);
}

static void note_reset()
{
    AcquireSRWLockExclusive(&g_note_lock);
    g_note_len = 0;
    g_note[0] = 0;
    ReleaseSRWLockExclusive(&g_note_lock);
}

// --------------------------------------------------------------------- modules
struct ModInfo {
    uint64_t base;
    uint32_t size;
    char     name[64];
};

static ModInfo g_mods[KDRV_MAX_MODULES];
static int     g_nmods = 0;

static void refresh_modules(DWORD pid)
{
    KDRV_MODULE raw[KDRV_MAX_MODULES]{};
    const int n = drv_modules(pid, raw, KDRV_MAX_MODULES);
    for (int i = 0; i < n && i < KDRV_MAX_MODULES; ++i) {
        g_mods[i].base = raw[i].base;
        g_mods[i].size = raw[i].size;
        memcpy(g_mods[i].name, raw[i].name, sizeof(g_mods[i].name) - 1);
        g_mods[i].name[sizeof(g_mods[i].name) - 1] = 0;
    }
    g_nmods = n;
}

static int mod_by_name(const char* needle)
{
    if (!needle || !needle[0]) return -1;
    for (int i = 0; i < g_nmods; ++i) {
        char lower[64];
        size_t k = 0;
        for (; g_mods[i].name[k] && k < sizeof(lower) - 1; ++k)
            lower[k] = (char)tolower((unsigned char)g_mods[i].name[k]);
        lower[k] = 0;
        if (strstr(lower, needle)) return i;
    }
    return -1;
}

static int mod_containing(uint64_t addr)
{
    for (int i = 0; i < g_nmods; ++i)
        if (addr >= g_mods[i].base && addr < g_mods[i].base + g_mods[i].size)
            return i;
    return -1;
}

static bool name_has_cshell(const char* name)
{
    if (!name) return false;
    for (const char* p = name; *p; ++p)
        if (_strnicmp(p, "cshell", 6) == 0) return true;
    return false;
}

// ------------------------------------------------------------------- PE layout
struct Sec {
    char     name[9];
    uint64_t va;
    uint64_t size;
    uint32_t chars;
};

#define MAX_SECS 24
#define CF_IMAGE_SCN_CNT_CODE              0x00000020u
#define CF_IMAGE_SCN_CNT_INITIALIZED_DATA  0x00000040u
#define CF_IMAGE_SCN_MEM_EXECUTE           0x20000000u
#define CF_IMAGE_SCN_MEM_READ              0x40000000u
#define CF_IMAGE_SCN_MEM_WRITE             0x80000000u

static int read_sections(DWORD pid, uint64_t base, Sec* out, int max)
{
    uint8_t hdr[0x1000]{};
    if (!drv_read(pid, base, hdr, sizeof(hdr))) return 0;
    if (hdr[0] != 'M' || hdr[1] != 'Z') return 0;

    const int32_t lfanew = rd_i32(hdr + 0x3C);
    if (lfanew < 0x40 || lfanew > 0xF00) return 0;
    const uint8_t* pe = hdr + lfanew;
    if (pe[0] != 'P' || pe[1] != 'E') return 0;

    uint16_t nsec = 0, optsize = 0;
    memcpy(&nsec, pe + 4 + 2, 2);
    memcpy(&optsize, pe + 4 + 16, 2);
    if (nsec == 0 || nsec > MAX_SECS * 2) return 0;

    const uint8_t* s = pe + 4 + 20 + optsize;
    const uint8_t* end = hdr + sizeof(hdr);
    int n = 0;
    for (int i = 0; i < nsec && n < max; ++i, s += 40) {
        if (s + 40 > end) break;
        Sec e{};
        memcpy(e.name, s, 8);
        uint32_t vsize = 0, rva = 0, rawsz = 0;
        memcpy(&vsize, s + 8, 4);
        memcpy(&rva, s + 12, 4);
        memcpy(&rawsz, s + 16, 4);
        memcpy(&e.chars, s + 36, 4);
        if (!rva) continue;
        e.va = base + rva;
        e.size = vsize > rawsz ? vsize : rawsz;
        if (e.size == 0 || e.size > 0x10000000ull) continue;
        out[n++] = e;
    }
    return n;
}

static uint32_t pe_size_of_image(DWORD pid, uint64_t base)
{
    uint8_t hdr[0x1000]{};
    if (!drv_read(pid, base, hdr, sizeof(hdr)) || hdr[0] != 'M' || hdr[1] != 'Z')
        return 0;
    const int32_t lfanew = rd_i32(hdr + 0x3C);
    if (lfanew < 0x40 || lfanew > 0xF00) return 0;
    if (hdr[lfanew] != 'P' || hdr[lfanew + 1] != 'E') return 0;
    const uint32_t size = (uint32_t)rd_i32(hdr + lfanew + 0x50);
    return size < 0x10000 || size > 0x20000000 ? 0 : size;
}

static bool sec_name_is(const Sec& sec, const char* name)
{
    return strncmp(sec.name, name, 8) == 0;
}

static bool sec_is_code(const Sec& sec)
{
    return sec_name_is(sec, ".text") ||
           ((sec.chars & CF_IMAGE_SCN_CNT_CODE) &&
            (sec.chars & CF_IMAGE_SCN_MEM_EXECUTE));
}

static bool sec_is_readonly_data(const Sec& sec)
{
    return sec_name_is(sec, ".rdata") ||
           ((sec.chars & CF_IMAGE_SCN_CNT_INITIALIZED_DATA) &&
            (sec.chars & CF_IMAGE_SCN_MEM_READ) &&
            !(sec.chars & (CF_IMAGE_SCN_MEM_WRITE | CF_IMAGE_SCN_MEM_EXECUTE)));
}

static bool sec_is_writable_data(const Sec& sec)
{
    return (sec.chars & CF_IMAGE_SCN_CNT_INITIALIZED_DATA) &&
           (sec.chars & CF_IMAGE_SCN_MEM_WRITE) &&
           !(sec.chars & CF_IMAGE_SCN_MEM_EXECUTE);
}

// Broader: any writable non-execute section (.bss, custom-flagged data, etc.)
static bool sec_is_any_writable(const Sec& sec)
{
    return (sec.chars & CF_IMAGE_SCN_MEM_WRITE) &&
           !(sec.chars & CF_IMAGE_SCN_MEM_EXECUTE);
}

static const Sec* find_sec(const Sec* secs, int n, const char* name)
{
    for (int i = 0; i < n; ++i)
        if (sec_name_is(secs[i], name)) return &secs[i];

    // Some protected CrossFire builds blank the PE section names. Fall back to
    // PE characteristics instead of silently skipping their code/data ranges.
    if (strncmp(name, ".text", 8) == 0) {
        for (int i = 0; i < n; ++i)
            if (sec_is_code(secs[i])) return &secs[i];
    } else if (strncmp(name, ".rdata", 8) == 0) {
        const Sec* best = nullptr;
        for (int i = 0; i < n; ++i)
            if (sec_is_readonly_data(secs[i]) &&
                (!best || secs[i].size > best->size))
                best = &secs[i];
        return best;
    }
    return nullptr;
}

// ---------------------------------------------------------------- chunked scan
#define IO_CHUNK 0x100000u
#define IO_SLACK 0x3000u
static uint8_t* g_chunk = nullptr;      // lazily allocated, worker thread only
static uint32_t g_reads = 0;

#define RESOLVE_READ_BUDGET 300000u

static bool chunk_ok()
{
    if (!g_chunk) g_chunk = (uint8_t*)malloc(IO_CHUNK + IO_SLACK);
    return g_chunk != nullptr;
}

static bool budgeted_read(DWORD pid, uint64_t addr, void* out, uint32_t size)
{
    if (g_reads >= RESOLVE_READ_BUDGET) return false;
    ++g_reads;
    return drv_read(pid, addr, out, size);
}

// Finds `needle` inside a section. Returns the first VA (0 = not found).
static uint64_t scan_string(DWORD pid, const Sec& s, const char* needle)
{
    const size_t nlen = strlen(needle);
    if (!chunk_ok() || nlen == 0 || s.size < nlen) return 0;

    for (uint64_t off = 0; off + nlen <= s.size; off += IO_CHUNK) {
        uint32_t want = (uint32_t)((s.size - off) < IO_CHUNK ? (s.size - off) : IO_CHUNK);
        uint32_t grab = want + (uint32_t)nlen;
        if (off + grab > s.size) grab = (uint32_t)(s.size - off);
        if (!budgeted_read(pid, s.va + off, g_chunk, grab)) return 0;

        for (uint32_t i = 0; i + nlen <= grab; ++i) {
            if (g_chunk[i] == (uint8_t)needle[0] &&
                memcmp(g_chunk + i, needle, nlen) == 0)
                return s.va + off + i;
        }
    }
    return 0;
}

// Collects `lea r64, [rip+disp32]` instruction addresses whose target is one of
// `targets`. One pass over the section, no per-byte reads afterwards.
#define MAX_LEAS 64
static int scan_leas(DWORD pid, const Sec& text, const uint64_t* targets,
                     int ntargets, uint64_t* out, int max)
{
    if (!chunk_ok() || ntargets <= 0) return 0;

    int found = 0;
    for (uint64_t off = 0; off + 7 <= text.size && found < max; off += IO_CHUNK) {
        uint32_t want = (uint32_t)((text.size - off) < IO_CHUNK ? (text.size - off) : IO_CHUNK);
        uint32_t grab = want + 8;
        if (off + grab > text.size) grab = (uint32_t)(text.size - off);
        if (!budgeted_read(pid, text.va + off, g_chunk, grab)) break;

        for (uint32_t i = 0; i + 7 <= grab; ++i) {
            const uint8_t b0 = g_chunk[i];
            if (b0 != 0x48 && b0 != 0x4C) continue;
            if (g_chunk[i + 1] != 0x8D) continue;
            if ((g_chunk[i + 2] & 0xC7) != 0x05) continue;   // mod=00 rm=101
            const int32_t disp = rd_i32(g_chunk + i + 3);
            const uint64_t insn = text.va + off + i;
            const uint64_t target = insn + 7 + (int64_t)disp;
            for (int t = 0; t < ntargets; ++t) {
                if (target != targets[t]) continue;
                out[found++] = insn;
                break;
            }
            if (found >= max) break;
        }
    }
    return found;
}

// Reads the `lea` at `va` and returns its target, 0 when it is not one.
static uint64_t lea_target(DWORD pid, uint64_t va)
{
    uint8_t b[7]{};
    if (!drv_read(pid, va, b, 7)) return 0;
    if (b[0] != 0x48 && b[0] != 0x4C) return 0;
    if (b[1] != 0x8D) return 0;
    if ((b[2] & 0xC7) != 0x05) return 0;
    return va + 7 + (int64_t)rd_i32(b + 3);
}

// ------------------------------------------------------------ shell validation
struct ShellProbe {
    bool ok = false;
    int  score = 0;
    int  local_id = -1;
    int  in_game = 0;
    int  health = 0;
    int  entries = 0;        // slots holding a plausible pointer
    int  valid_players = 0;  // slots holding a fully valid pPlayer
};

// pPlayer + its obj: id / team / health must make sense and the object must
// carry a believable foot->head segment. This is what separates the real slot
// array from a heap pool of look-alike objects.
static bool player_ok(DWORD pid, uint64_t ent, Player* out)
{
    if (!plausible_ptr(ent)) return false;

    uint8_t pb[offsets::player::Size]{};
    if (!drv_read(pid, ent, pb, sizeof(pb))) return false;

    const uint64_t obj = rd_u64(pb + offsets::player::Object);
    const int id = (int8_t)pb[offsets::player::ClientID];
    const int team = (int8_t)pb[offsets::player::Team];
    const int hp = rd_i32(pb + offsets::player::Health);
    if (!plausible_ptr(obj)) return false;
    if (id < 0 || id >= offsets::MAX_PLAYERS) return false;
    if (team < 0 || team > 3) return false;
    if (hp < 0 || hp > 100) return false;

    uint8_t ob[offsets::object::Span]{};
    if (!drv_read(pid, obj, ob, sizeof(ob))) return false;

    Vector3 foot{ rd_f32(ob + offsets::object::Foot),
                  rd_f32(ob + offsets::object::Foot + 4),
                  rd_f32(ob + offsets::object::Foot + 8) };
    Vector3 head{ rd_f32(ob + offsets::object::Head),
                  rd_f32(ob + offsets::object::Head + 4),
                  rd_f32(ob + offsets::object::Head + 8) };
    Vector3 abs{ rd_f32(ob + offsets::object::AbsolutePosition),
                 rd_f32(ob + offsets::object::AbsolutePosition + 4),
                 rd_f32(ob + offsets::object::AbsolutePosition + 8) };
    if (!pos_ok(foot) || !pos_ok(head) || !pos_ok(abs)) return false;

    const float body = cf_len(head - foot);
    if (body < 10.0f || body > 300.0f) return false;

    if (out) {
        Player& p = *out;
        p = Player{};
        p.valid = true;
        p.addr = ent;
        p.obj = obj;
        p.client_id = id;
        p.team = team;
        p.health = hp;
        p.health_ok = true;
        p.dead = hp <= 0;
        p.pos = abs;
        p.feet = foot;
        p.head = head;
        p.layout = 1;
        const size_t namecopy = offsets::player::NameMax;
        memcpy(p.name, pb + offsets::player::Name, namecopy);
        p.name[namecopy] = 0;
        for (size_t k = 0; k < namecopy; ++k)
            if (p.name[k] && (unsigned char)p.name[k] < 0x20) p.name[k] = ' ';
    }
    return true;
}

// Strong: at least one real pPlayer behind the slot array (used when sweeping).
// Weak: shape-only (used for the string-xref / cached candidate, which is
// already precise - the lobby has an empty slot array but the globals exist).
static bool probe_shell(DWORD pid, uint64_t addr, ShellProbe* out, bool strong)
{
    if (!plausible_ptr(addr)) return false;

    static uint8_t buf[offsets::shell::Size];
    if (!drv_read(pid, addr, buf, sizeof(buf))) return false;

    ShellProbe pr{};
    pr.local_id = rd_i32(buf + offsets::shell::LocalID);
    pr.in_game = rd_i32(buf + offsets::shell::InGame);
    pr.health = rd_i32(buf + offsets::shell::Health);
    const uint64_t clnt = rd_u64(buf + offsets::shell::CPlayerClntBase);

    if (pr.local_id < -1 || pr.local_id >= offsets::MAX_PLAYERS) return false;
    if (pr.in_game != 0 && pr.in_game != 1) return false;
    if (pr.health < 0 || pr.health > 100) return false;
    if (clnt && !plausible_ptr(clnt)) return false;

    for (int i = 0; i < offsets::MAX_PLAYERS; ++i) {
        const uint64_t p = rd_u64(buf + offsets::shell::EntitySlots + i * 8);
        if (!plausible_ptr(p)) continue;
        ++pr.entries;
        if (pr.valid_players < 3 && player_ok(pid, p, nullptr)) ++pr.valid_players;
    }

    // A zero-filled .data block can mimic local_id=0 / in_game=0 / hp=0.
    // Require at least one live player slot or a plausible engine pointer
    // signature before accepting a shell in the lobby.
    const uint64_t camera = rd_u64(buf + offsets::shell::CCamera);
    const uint64_t client = rd_u64(buf + offsets::shell::CLTClient);
    const uint64_t caminst = rd_u64(buf + offsets::shell::CameraInstance);
    const uint64_t gameui = rd_u64(buf + offsets::shell::CGameUI);
    const int core_ptrs = (plausible_ptr(clnt) ? 1 : 0) +
                          (plausible_ptr(camera) ? 1 : 0) +
                          (plausible_ptr(client) ? 1 : 0) +
                          (plausible_ptr(caminst) ? 1 : 0) +
                          (plausible_ptr(gameui) ? 1 : 0);
    pr.ok = pr.entries > 0 || core_ptrs >= 2 ||
            (pr.in_game == 0 && pr.local_id >= 0 && plausible_ptr(clnt));
    if (strong && pr.valid_players < 1) pr.ok = false;
    if (!pr.ok) return false;

    pr.score = pr.valid_players * 10 + pr.entries * 3 +
               (pr.in_game ? 4 : 0) + 1;
    if (out) *out = pr;
    return true;
}

// ---------------------------------------------------------- drawprim validation
static bool probe_drawprim(DWORD pid, uint64_t addr, CameraState* cam)
{
    if (!plausible_ptr(addr)) return false;

    static uint8_t buf[offsets::drawprim::Size];
    if (!drv_read(pid, addr, buf, sizeof(buf))) return false;

    const uint8_t* v = buf + offsets::drawprim::View;
    const uint8_t* p = buf + offsets::drawprim::Projection;
    const uint8_t* w = buf + offsets::drawprim::Viewport;

    float view[16], proj[16];
    for (int i = 0; i < 16; ++i) {
        view[i] = rd_f32(v + i * 4);
        proj[i] = rd_f32(p + i * 4);
    }
    int vp[6]{};
    for (int i = 0; i < 6; ++i) vp[i] = rd_i32(w + i * 4);

    for (int i = 0; i < 16; ++i)
        if (!std::isfinite(view[i]) || !std::isfinite(proj[i])) return false;

    // DirectX builds normally store row-vector matrices, but some LithTech
    // branches expose the same data transposed. The perspective marker tells
    // us which convention is present: row-major uses m[2][3] (+/-1), while
    // column-major puts that term at index 14.
    if (!(proj[0] > 0.30f && proj[0] < 4.0f)) return false;
    if (!(proj[5] > 0.30f && proj[5] < 6.0f)) return false;
    if (fabsf(proj[15]) > 0.05f) return false;
    if (fabsf(view[15] - 1.0f) > 0.01f) return false;
    const bool row_major = fabsf(fabsf(proj[11]) - 1.0f) <= 0.05f &&
                           fabsf(view[3]) <= 0.01f &&
                           fabsf(view[7]) <= 0.01f &&
                           fabsf(view[11]) <= 0.01f;
    const bool col_major = fabsf(fabsf(proj[14]) - 1.0f) <= 0.05f &&
                           fabsf(view[12]) <= 0.01f &&
                           fabsf(view[13]) <= 0.01f &&
                           fabsf(view[14]) <= 0.01f;
    if (!row_major && !col_major) return false;

    // Viewport: a real render target, not a leftover zeroed block.
    if (vp[2] < 320 || vp[2] > 7680) return false;
    if (vp[3] < 200 || vp[3] > 4320) return false;
    if (vp[0] < 0 || vp[0] > vp[2]) return false;
    if (vp[1] < 0 || vp[1] > vp[3]) return false;

    if (cam) {
        *cam = CameraState{};
        memcpy(cam->view, view, sizeof(view));
        memcpy(cam->proj, proj, sizeof(proj));
        cam->vp_x = vp[0];
        cam->vp_y = vp[1];
        cam->vp_w = vp[2];
        cam->vp_h = vp[3];
        const float tx = (proj[0] > 0.0f) ? 1.0f / proj[0] : 0.0f;
        const float ty = (proj[5] > 0.0f) ? 1.0f / proj[5] : 0.0f;
        if (tx > 0.0f) cam->fov_x_deg = 2.0f * atanf(tx) * 57.29578f;
        if (ty > 0.0f) cam->fov_y_deg = 2.0f * atanf(ty) * 57.29578f;
        cam->transposed = !row_major && col_major;
        cam->valid = true;
        cam->addr = addr;
    }
    return true;
}

// ---------------------------------------------------------------- global cache
struct Globals {
    int      profile = 0;       // 0 = generic offsets, 1 = exact-size BR SDK
    uint64_t image_base = 0;
    uint64_t shell_base = 0;

    uint64_t shell = 0;
    uint64_t shell_rva = 0;
    char     shell_mod[64]{};
    int      shell_how = 0;

    uint64_t drawprim = 0;
    uint64_t drawprim_rva = 0;
    char     drawprim_mod[64]{};
    int      drawprim_how = 0;
};

static Globals g_gl;

enum BrField {
    BR_OBJECT = 0,
    BR_CHARFX,
    BR_NAME,
    BR_HEALTH,
    BR_CURRENT_HEALTH,
    BR_TEAM,
    BR_DEAD,
    BR_CLIENTID,
    BR_FIELD_COUNT
};

enum BrDispKind { BR_DK_QWORD, BR_DK_LEA, BR_DK_DWORD, BR_DK_BYTE };

struct BrVtableLayout {
    uint64_t vt = 0;
    int32_t  disp[BR_FIELD_COUNT]{};
    ULONGLONG retry[BR_FIELD_COUNT]{};
    uint64_t retry_player[BR_FIELD_COUNT]{};
};

struct BrSlotCache {
    uint64_t player = 0;
    uint64_t vtable = 0;
    uint64_t object = 0;
    ULONGLONG vtable_stamp = 0;
    ULONGLONG object_stamp = 0;
    uint64_t bone_object = 0;
    Vector3 last_bones[CF_MAX_BONES]{};
    ULONGLONG bone_stamp[CF_MAX_BONES]{};
    bool have_bone[CF_MAX_BONES]{};
    Player last_valid{};
    ULONGLONG last_valid_stamp = 0;
    bool have_last_valid = false;
};

struct BrMeta {
    uint64_t player = 0;
    uint64_t vtable = 0;
    ULONGLONG stamp = 0;
    char name[16]{};
    int health = 0;
    int current_health = 0;
    int current_health_candidate = -1;
    int current_health_streak = 0;
    ULONGLONG current_health_candidate_stamp = 0;
    int team = -1;
    int client_id = -1;
    bool dead = false;
    bool have_name = false;
    bool have_health = false;
    bool have_current_health = false;
    bool have_team = false;
};

struct BrBoneRigCache {
    uint64_t model = 0;
    uint64_t nodes = 0;
    uint32_t count = 0;
    int node_for_bone[cf_skeleton::kNodeCount]{};
    bool valid = false;
};

struct BrBonePoseCache {
    uint64_t object = 0;
    ULONGLONG stamp = 0;
    bool pose_ok = false;
    Vector3 bones[CF_MAX_BONES]{};
    bool valid[CF_MAX_BONES]{};
};

static constexpr int BR_BONE_RIG_CACHE_COUNT = 32;
static BrBoneRigCache g_br_bone_rigs[BR_BONE_RIG_CACHE_COUNT]{};
static BrBonePoseCache g_br_bone_poses[offsets::sdk_br::PlayerSlotCount]{};
static DWORD g_br_bone_rig_pid = 0;
static unsigned g_br_bone_rig_next = 0;

static void clear_br_bone_rigs()
{
    for (auto& rig : g_br_bone_rigs) rig = BrBoneRigCache{};
    for (auto& pose : g_br_bone_poses) pose = BrBonePoseCache{};
    g_br_bone_rig_next = 0;
}

static BrVtableLayout g_br_layouts[64]{};
static int g_br_layout_count = 0;
static BrSlotCache g_br_slots[offsets::sdk_br::PlayerSlotCount]{};
static BrMeta g_br_meta[offsets::sdk_br::PlayerSlotCount]{};
static uint64_t g_br_shell = 0;
static volatile LONG g_current_hp_verified = 0;

struct BrMatchContext {
    char map[32]{};
    bool map_loaded = false;
    int local_slot = -1;
    uint64_t local_player = 0;
    DWORD pid = 0;

    int stable_local_slot = -1;
    uint64_t stable_local_player = 0;
    int candidate_local_slot = -1;
    uint64_t candidate_local_player = 0;
    unsigned candidate_local_frames = 0;

    ULONGLONG last_live_local_stamp = 0;
    bool gap_reset_done = false;
};

static BrMatchContext g_br_match{};

static void clear_br_match_caches()
{
    memset(g_br_slots, 0, sizeof(g_br_slots));
    memset(g_br_meta, 0, sizeof(g_br_meta));
    clear_br_bone_rigs();
    memset(g_br_layouts, 0, sizeof(g_br_layouts));
    g_br_layout_count = 0;
    InterlockedExchange(&g_current_hp_verified, 0);
}

static bool promote_br_shell_from_xref(DWORD pid);

static BrVtableLayout* br_layout_for(uint64_t vt)
{
    for (int i = 0; i < g_br_layout_count; ++i)
        if (g_br_layouts[i].vt == vt) return &g_br_layouts[i];
    if (g_br_layout_count >=
        (int)(sizeof(g_br_layouts) / sizeof(g_br_layouts[0]))) {
        const int capacity =
            (int)(sizeof(g_br_layouts) / sizeof(g_br_layouts[0]));
        memset(g_br_layouts, 0, sizeof(g_br_layouts));
        g_br_layout_count = 0;
        note("BR vtable layout cache full (%d); reset before adding "
             "vtable 0x%llX",
             capacity, (unsigned long long)vt);
        FILE* f = fopen("audiosvc_diag.log", "ab");
        if (f) {
            SYSTEMTIME st{};
            GetLocalTime(&st);
            fprintf(f, "[%02d:%02d:%02d] [BR] vtable layout cache full "
                       "capacity=%d; reset before adding vt=0x%llX\n",
                    st.wHour, st.wMinute, st.wSecond, capacity,
                    (unsigned long long)vt);
            fclose(f);
        }
    }

    BrVtableLayout* l = &g_br_layouts[g_br_layout_count++];
    *l = BrVtableLayout{};
    l->vt = vt;
    for (int i = 0; i < BR_FIELD_COUNT; ++i) l->disp[i] = -1;
    return l;
}

static bool br_shell_valid(DWORD pid, uint64_t shell)
{
    if (!plausible_ptr(shell)) return false;
    uint64_t vt = 0;
    if (!drv_read_u64(pid, shell, &vt)) return false;
    return vt == g_gl.shell_base + offsets::sdk_br::ShellVtableRva;
}

static void resolve_br_globals(DWORD pid)
{
    g_gl.shell = 0;
    g_gl.drawprim = 0;
    g_br_shell = 0;
    if (!g_gl.image_base || !g_gl.shell_base) return;

    uint64_t candidate = 0;
    if (drv_read_u64(pid, g_gl.shell_base + offsets::sdk_br::ShellPointerRva,
                     &candidate) &&
        br_shell_valid(pid, candidate)) {
        g_gl.shell = candidate;
        g_gl.shell_how = 4;
    } else {
        candidate = g_gl.shell_base + offsets::sdk_br::ShellObjectRva;
        if (br_shell_valid(pid, candidate)) {
            g_gl.shell = candidate;
            g_gl.shell_how = 4;
        }
    }

    if (g_gl.shell) {
        g_br_shell = g_gl.shell;
        g_gl.shell_rva = (g_gl.shell >= g_gl.shell_base &&
                          g_gl.shell < g_gl.shell_base + offsets::sdk_br::ShellImageSize)
                             ? g_gl.shell - g_gl.shell_base : 0;
        snprintf(g_gl.shell_mod, sizeof(g_gl.shell_mod), "%s", "CShell_x64.dll");
        note("BR SDK profile: shell=0x%llX (%s+0x%llX)",
             (unsigned long long)g_gl.shell, g_gl.shell_mod,
             (unsigned long long)g_gl.shell_rva);
    } else {
        note("BR SDK profile: shell pointer and static instance both failed vtable validation");
    }
    g_gl.drawprim_how = 4;
}

static bool promote_br_shell_profile(DWORD pid)
{
    if (!g_gl.image_base ||
        pe_size_of_image(pid, g_gl.image_base) != offsets::sdk_br::CrossfireImageSize)
        return false;

    refresh_modules(pid);
    const int cm = mod_by_name(offsets::CSHELL_MODULE_HINT);
    if (cm < 0) return promote_br_shell_from_xref(pid);

    uint32_t shell_size = g_mods[cm].size;
    if (shell_size != offsets::sdk_br::ShellImageSize)
        shell_size = pe_size_of_image(pid, g_mods[cm].base);
    if (shell_size != offsets::sdk_br::ShellImageSize) return false;

    g_gl.profile = 1;
    g_gl.shell_base = g_mods[cm].base;
    snprintf(g_gl.shell_mod, sizeof(g_gl.shell_mod), "%s", g_mods[cm].name);
    memset(g_br_layouts, 0, sizeof(g_br_layouts));
    memset(g_br_slots, 0, sizeof(g_br_slots));
    memset(g_br_meta, 0, sizeof(g_br_meta));
    clear_br_bone_rigs();
    g_br_layout_count = 0;
    g_br_shell = 0;
    g_br_match = BrMatchContext{};
    InterlockedExchange(&g_current_hp_verified, 0);
    resolve_br_globals(pid);
    note("promoted camera-only SDK profile: loaded %s size=0x%X",
         g_mods[cm].name, shell_size);
    return true;
}

static BrDispKind br_field_kind(int field)
{
    switch (field) {
        case BR_OBJECT: return BR_DK_QWORD;
        case BR_CHARFX: return BR_DK_QWORD;
        case BR_NAME: return BR_DK_LEA;
        case BR_HEALTH:
        case BR_CURRENT_HEALTH:
        case BR_DEAD: return BR_DK_DWORD;
        case BR_TEAM:
        case BR_CLIENTID: return BR_DK_BYTE;
        default: return BR_DK_DWORD;
    }
}

static int br_scan_disp(const uint8_t* code, int n, BrDispKind want,
                        int32_t* out, int cap)
{
    int count = 0;
    auto add = [&](int32_t d, BrDispKind kind) {
        if (kind != want || d <= 0 || d >= 0x4000) return;
        for (int j = 0; j < count; ++j)
            if (out[j] == d) return;
        if (count < cap) out[count++] = d;
    };

    for (int i = 0; i < n;) {
        if (i + 4 <= n && code[i] == 0x48 && code[i + 1] == 0x8B &&
            code[i + 2] == 0x41) {
            add(code[i + 3], BR_DK_QWORD); i += 4; continue;
        }
        if (i + 7 <= n && code[i] == 0x48 && code[i + 1] == 0x8B &&
            code[i + 2] == 0x81) {
            add(rd_i32(code + i + 3), BR_DK_QWORD); i += 7; continue;
        }
        if (i + 4 <= n && code[i] == 0x48 && code[i + 1] == 0x8D &&
            code[i + 2] == 0x41) {
            add(code[i + 3], BR_DK_LEA); i += 4; continue;
        }
        if (i + 7 <= n && code[i] == 0x48 && code[i + 1] == 0x8D &&
            code[i + 2] == 0x81) {
            add(rd_i32(code + i + 3), BR_DK_LEA); i += 7; continue;
        }
        if (i + 4 <= n && code[i] == 0x48 && code[i + 1] == 0x83 &&
            code[i + 2] == 0xC1) {
            add(code[i + 3], BR_DK_LEA); i += 4; continue;
        }
        if (i + 7 <= n && code[i] == 0x48 && code[i + 1] == 0x81 &&
            code[i + 2] == 0xC1) {
            add(rd_i32(code + i + 3), BR_DK_LEA); i += 7; continue;
        }
        if (i + 4 <= n && code[i] == 0x0F &&
            (code[i + 1] == 0xB6 || code[i + 1] == 0xBE) &&
            code[i + 2] == 0x41) {
            add(code[i + 3], BR_DK_BYTE); i += 4; continue;
        }
        if (i + 7 <= n && code[i] == 0x0F &&
            (code[i + 1] == 0xB6 || code[i + 1] == 0xBE) &&
            code[i + 2] == 0x81) {
            add(rd_i32(code + i + 3), BR_DK_BYTE); i += 7; continue;
        }
        if (i + 3 <= n && code[i] == 0x8A && code[i + 1] == 0x41) {
            add(code[i + 2], BR_DK_BYTE); i += 3; continue;
        }
        if (i + 6 <= n && code[i] == 0x8A && code[i + 1] == 0x81) {
            add(rd_i32(code + i + 2), BR_DK_BYTE); i += 6; continue;
        }
        if (i + 3 <= n && code[i] == 0x8B && code[i + 1] == 0x41) {
            add(code[i + 2], BR_DK_DWORD); i += 3; continue;
        }
        if (i + 6 <= n && code[i] == 0x8B && code[i + 1] == 0x81) {
            add(rd_i32(code + i + 2), BR_DK_DWORD); i += 6; continue;
        }
        if (i + 4 <= n && code[i] == 0x83 && code[i + 1] == 0x79) {
            add(code[i + 2], BR_DK_DWORD); i += 4; continue;
        }
        if (i + 7 <= n && code[i] == 0x83 && code[i + 1] == 0xB9) {
            add(rd_i32(code + i + 2), BR_DK_DWORD); i += 7; continue;
        }
        ++i;
    }
    return count;
}

static bool br_validate_disp(DWORD pid, int field, uint64_t player, int32_t disp)
{
    switch (field) {
        case BR_OBJECT: {
            uint64_t obj = 0, vt = 0;
            if (!drv_read_u64(pid, player + disp, &obj) || !plausible_ptr(obj) ||
                !drv_read_u64(pid, obj, &vt))
                return false;
            return vt == g_gl.image_base + offsets::sdk_br::ObjectVtableRva ||
                   vt == g_gl.image_base + offsets::sdk_br::LocalObjectVtableRva;
        }
        case BR_CHARFX: {
            uint64_t fx = 0, vt = 0;
            if (!drv_read_u64(pid, player + disp, &fx) || !plausible_ptr(fx) ||
                !drv_read_u64(pid, fx, &vt))
                return false;
            return vt == g_gl.shell_base + offsets::sdk_br::CharFxVtableRva;
        }
        case BR_NAME: {
            char text[14]{};
            if (!drv_read(pid, player + disp, text, sizeof(text))) return false;
            int printable = 0;
            for (char c : text) {
                const unsigned char ch = (unsigned char)c;
                if (ch == 0) break;
                if (ch < 0x20 || ch == 0x7F) return false;
                ++printable;
            }
            return printable > 0;
        }
        case BR_HEALTH: {
            int32_t hp = -1;
            if (!drv_read(pid, player + disp, &hp, sizeof(hp))) return false;
            return hp >= 0 && hp <= 100;
        }
        case BR_CURRENT_HEALTH: {
            int32_t hp = -1;
            if (!drv_read(pid, player + disp, &hp, sizeof(hp))) return false;
            return hp >= 0 && hp <= 100;
        }
        case BR_TEAM: {
            uint8_t team = 0xFF;
            return drv_read(pid, player + disp, &team, sizeof(team)) && team <= 1;
        }
        case BR_DEAD: {
            uint32_t dead = 2;
            return drv_read(pid, player + disp, &dead, sizeof(dead)) && dead <= 1;
        }
        case BR_CLIENTID: {
            uint8_t id = 0xFF;
            return drv_read(pid, player + disp, &id, sizeof(id)) &&
                   id <= offsets::sdk_br::MaxClientID;
        }
        default: return false;
    }
}

static bool br_disp_in_use(const BrVtableLayout& l, int field, int32_t disp)
{
    for (int i = 0; i < BR_FIELD_COUNT; ++i)
        if (i != field && l.disp[i] == disp) return true;
    return false;
}

static bool br_resolve_field(DWORD pid, BrVtableLayout& l, int field, uint64_t player)
{
    if (l.disp[field] >= 0) return true;
    const ULONGLONG now = GetTickCount64();
    if (l.retry[field] && l.retry_player[field] == player &&
        now - l.retry[field] < 3000)
        return false;
    l.retry[field] = now;
    l.retry_player[field] = player;

    uint64_t diag_fn = 0;
    uint8_t diag_code[40]{};
    int32_t diag_qword[8]{};
    int32_t diag_lea[8]{};
    int diag_qword_count = 0;
    int diag_lea_count = 0;
    bool diag_have_code = false;
    int32_t diag_probe_disp[8]{};
    uint64_t diag_probe_object[8]{};
    uint64_t diag_probe_vtable[8]{};
    int diag_probe_count = 0;

    int slots[3] = { -1, -1, -1 };
    switch (field) {
        case BR_OBJECT: slots[0] = offsets::sdk_br::SlotObject; break;
        case BR_CHARFX: slots[0] = offsets::sdk_br::SlotCharacterFX; break;
        case BR_NAME:
            slots[0] = offsets::sdk_br::SlotNameLea;
            slots[1] = offsets::sdk_br::SlotName;
            break;
        case BR_HEALTH: slots[0] = offsets::sdk_br::SlotHealth; break;
        case BR_CURRENT_HEALTH:
            slots[0] = offsets::sdk_br::SlotCurrentHealth;
            break;
        case BR_TEAM: slots[0] = offsets::sdk_br::SlotTeam; break;
        case BR_DEAD: slots[0] = offsets::sdk_br::SlotIsDead; break;
        case BR_CLIENTID: slots[0] = offsets::sdk_br::SlotClientID; break;
        default: return false;
    }

    for (int si = 0; si < 3 && slots[si] >= 0; ++si) {
        uint64_t fn = 0;
        if (!drv_read_u64(pid, l.vt + (uint64_t)slots[si] * 8, &fn) ||
            !plausible_ptr(fn))
            continue;

        uint8_t code[40]{};
        bool have_code = false;
        for (int hop = 0; hop < 3; ++hop) {
            if (!drv_read(pid, fn, code, sizeof(code))) break;
            have_code = true;
            const int off = (code[0] == 0x48 && code[1] == 0x83 && code[2] == 0xE9) ? 4 : 0;
            if (off + 5 <= (int)sizeof(code) && code[off] == 0xE9) {
                fn = fn + off + 5 + (int64_t)rd_i32(code + off + 1);
                have_code = false;
                continue;
            }
            if (off + 6 <= (int)sizeof(code) && code[off] == 0xFF &&
                code[off + 1] == 0x25) {
                const uint64_t iat = fn + off + 6 + (int64_t)rd_i32(code + off + 2);
                uint64_t target = 0;
                if (!drv_read_u64(pid, iat, &target) || !plausible_ptr(target)) break;
                fn = target;
                have_code = false;
                continue;
            }
            break;
        }
        if (!have_code) continue;

        if (!diag_have_code) {
            diag_fn = fn;
            memcpy(diag_code, code, sizeof(diag_code));
            diag_qword_count = br_scan_disp(
                code, sizeof(code), BR_DK_QWORD, diag_qword, 8);
            diag_lea_count = br_scan_disp(
                code, sizeof(code), BR_DK_LEA, diag_lea, 8);
            diag_have_code = true;
        }

        int32_t candidates[8]{};
        const int n = br_scan_disp(code, sizeof(code), br_field_kind(field),
                                   candidates, 8);
        for (int i = 0; i < n; ++i) {
            const int32_t d = candidates[i];
            if (br_disp_in_use(l, field, d)) continue;
            if (field == BR_OBJECT && diag_probe_count < 8) {
                const int probe = diag_probe_count++;
                diag_probe_disp[probe] = d;
                if (drv_read_u64(pid, player + d, &diag_probe_object[probe]) &&
                    plausible_ptr(diag_probe_object[probe]))
                    drv_read_u64(pid, diag_probe_object[probe],
                                 &diag_probe_vtable[probe]);
            }
            if (!br_validate_disp(pid, field, player, d)) continue;
            l.disp[field] = d;
            note("BR vtable 0x%llX field %d -> +0x%X",
                 (unsigned long long)l.vt, field, (unsigned)d);
            return true;
        }
    }

    if (field == BR_OBJECT) {
        static uint64_t s_logged_vtables[64]{};
        bool already_logged = false;
        int free_index = -1;
        for (int i = 0; i < (int)(sizeof(s_logged_vtables) /
                                  sizeof(s_logged_vtables[0])); ++i) {
            if (s_logged_vtables[i] == l.vt) {
                already_logged = true;
                break;
            }
            if (!s_logged_vtables[i] && free_index < 0) free_index = i;
        }
        if (!already_logged && free_index >= 0) {
            s_logged_vtables[free_index] = l.vt;
            FILE* f = fopen("audiosvc_diag.log", "ab");
            if (f) {
                SYSTEMTIME st{};
                GetLocalTime(&st);
                fprintf(f, "[%02d:%02d:%02d] [BR] object getter unresolved "
                           "vt=0x%llX player=0x%llX slot=%d fn=0x%llX code=",
                        st.wHour, st.wMinute, st.wSecond,
                        (unsigned long long)l.vt,
                        (unsigned long long)player, offsets::sdk_br::SlotObject,
                        (unsigned long long)diag_fn);
                if (diag_have_code) {
                    for (int i = 0; i < 20; ++i)
                        fprintf(f, "%02X", diag_code[i]);
                    fprintf(f, " qword={");
                    for (int i = 0; i < diag_qword_count; ++i)
                        fprintf(f, "%s+0x%X", i ? "," : "",
                                (unsigned)diag_qword[i]);
                    fprintf(f, "} lea={");
                    for (int i = 0; i < diag_lea_count; ++i)
                        fprintf(f, "%s+0x%X", i ? "," : "",
                                (unsigned)diag_lea[i]);
                    fprintf(f, "}");
                    fprintf(f, " probe={");
                    for (int i = 0; i < diag_probe_count; ++i)
                        fprintf(f, "%s+0x%X:0x%llX/0x%llX",
                                i ? "," : "",
                                (unsigned)diag_probe_disp[i],
                                (unsigned long long)diag_probe_object[i],
                                (unsigned long long)diag_probe_vtable[i]);
                    fprintf(f, "} expected_obj_vt=0x%llX/0x%llX",
                            (unsigned long long)(g_gl.image_base +
                                offsets::sdk_br::ObjectVtableRva),
                            (unsigned long long)(g_gl.image_base +
                                offsets::sdk_br::LocalObjectVtableRva));
                } else {
                    fprintf(f, "<unreadable>");
                }
                fputc('\n', f);
                fclose(f);
            }
        }
    }
    return false;
}

static void diagnostic_br_slot_scan(DWORD pid, uint64_t shell)
{
    if (!plausible_ptr(shell)) return;
    uint8_t sh[offsets::sdk_br::ShellReadSize]{};
    if (!drv_read(pid, shell, sh, sizeof(sh))) {
        note("SDK slot probe: shell read failed at 0x%llX",
             (unsigned long long)shell);
        return;
    }

    int pointer_slots = 0;
    int object_matches = 0;
    int function_samples = 0;
    int32_t local_fallback = rd_i32(sh + offsets::sdk_br::LocalSlotFallback);
    const int local_byte = sh[offsets::sdk_br::LocalSlotByte];
    for (int i = 0; i < offsets::sdk_br::PlayerSlotCount; ++i) {
        const uint64_t player = rd_u64(sh + offsets::sdk_br::PlayerSlots + i * 8);
        if (!plausible_ptr(player)) continue;
        ++pointer_slots;

        uint64_t vt = 0;
        if (!drv_read_u64(pid, player, &vt) || !plausible_ptr(vt)) continue;
        if (function_samples < 8) {
            uint64_t fn = 0;
            uint8_t code[40]{};
            if (drv_read_u64(pid, vt + offsets::sdk_br::SlotObject * 8, &fn) &&
                plausible_ptr(fn) && drv_read(pid, fn, code, sizeof(code))) {
                int32_t disps[8]{};
                const int ndisps = br_scan_disp(code, sizeof(code),
                                                 BR_DK_QWORD, disps, 8);
                char bytes[3 * 16 + 1]{};
                for (int b = 0; b < 16; ++b)
                    snprintf(bytes + b * 3, sizeof(bytes) - b * 3,
                             "%02X ", code[b]);
                char candidates[96]{};
                size_t used = 0;
                for (int d = 0; d < ndisps && used + 12 < sizeof(candidates); ++d)
                    used += (size_t)snprintf(candidates + used,
                                             sizeof(candidates) - used,
                                             "%s+0x%X", d ? "," : "",
                                             (unsigned)disps[d]);
                uint64_t object = 0;
                uint64_t object_vtable = 0;
                if (ndisps > 0 &&
                    drv_read_u64(pid, player + disps[0], &object) &&
                    plausible_ptr(object))
                    drv_read_u64(pid, object, &object_vtable);
                note("SDK getter sample slot=%d player=0x%llX vt=0x%llX "
                     "fn=0x%llX bytes=%s disp={%s} first_obj=0x%llX "
                     "obj_vt=0x%llX",
                     i, (unsigned long long)player, (unsigned long long)vt,
                     (unsigned long long)fn, bytes, candidates,
                     (unsigned long long)object,
                     (unsigned long long)object_vtable);
            } else {
                note("SDK getter sample slot=%d vt=0x%llX object getter unreadable",
                     i, (unsigned long long)vt);
            }
            ++function_samples;
        }
        BrVtableLayout* layout = br_layout_for(vt);
        if (!layout || !br_resolve_field(pid, *layout, BR_OBJECT, player))
            continue;

        uint64_t object = 0;
        if (!drv_read_u64(pid, player + layout->disp[BR_OBJECT], &object) ||
            !plausible_ptr(object))
            continue;
        uint8_t ob[offsets::sdk_br::ObjectReadSize]{};
        if (!drv_read(pid, object, ob, sizeof(ob))) continue;
        const uint64_t object_vt = rd_u64(ob);
        if (object_vt != g_gl.image_base + offsets::sdk_br::ObjectVtableRva &&
            object_vt != g_gl.image_base + offsets::sdk_br::LocalObjectVtableRva)
            continue;
        ++object_matches;

        const Vector3 pos{
            rd_f32(ob + offsets::sdk_br::ObjectPosition),
            rd_f32(ob + offsets::sdk_br::ObjectPosition + 4),
            rd_f32(ob + offsets::sdk_br::ObjectPosition + 8)
        };
        int hp = -1;
        int team = -1;
        if (br_resolve_field(pid, *layout, BR_HEALTH, player))
            drv_read(pid, player + layout->disp[BR_HEALTH], &hp, sizeof(hp));
        if (br_resolve_field(pid, *layout, BR_TEAM, player)) {
            uint8_t value = 0xFF;
            if (drv_read(pid, player + layout->disp[BR_TEAM], &value, sizeof(value)))
                team = value;
        }
        note("SDK slot hit: slot=%d player=0x%llX vt=0x%llX object=0x%llX "
             "pos=(%.1f,%.1f,%.1f) hp=%d team=%d%s",
             i, (unsigned long long)player, (unsigned long long)vt,
             (unsigned long long)object, pos.x, pos.y, pos.z, hp, team,
             pos_ok(pos) ? "" : " (position invalid)");
    }
    note("SDK slot probe: pointers=%d validated-object-vtables=%d local-byte=%d fallback=%d",
         pointer_slots, object_matches, local_byte, local_fallback);
}

static bool br_read_camera(DWORD pid, CameraState* cam)
{
    if (!cam || !g_gl.image_base) return false;
    *cam = CameraState{};

    float c2w[16]{}, projection[16]{};
    if (!drv_read(pid, g_gl.image_base + offsets::sdk_br::CameraToWorldRva,
                  c2w, sizeof(c2w)) ||
        !drv_read(pid, g_gl.image_base + offsets::sdk_br::ProjectionRva,
                  projection, sizeof(projection)))
        return false;

    for (int i = 0; i < 16; ++i)
        if (!std::isfinite(c2w[i]) || !std::isfinite(projection[i])) return false;

    const Vector3 right{ c2w[0], c2w[4], c2w[8] };
    const Vector3 up{ c2w[1], c2w[5], c2w[9] };
    const Vector3 forward{ c2w[2], c2w[6], c2w[10] };
    const Vector3 pos{ c2w[3], c2w[7], c2w[11] };
    const float rlen = cf_len(right), ulen = cf_len(up), flen = cf_len(forward);
    if (rlen < 0.90f || rlen > 1.10f || ulen < 0.90f || ulen > 1.10f ||
        flen < 0.90f || flen > 1.10f || !pos_ok(pos))
        return false;
    if (fabsf(cf_dot(right, up)) > 0.05f ||
        fabsf(cf_dot(right, forward)) > 0.05f ||
        fabsf(cf_dot(up, forward)) > 0.05f)
        return false;

    const float m0 = projection[0];
    const float m5 = projection[5];
    if (!(m0 > 0.1f && m0 < 20.0f && m5 > 0.1f && m5 < 20.0f))
        return false;

    // Build the row-vector view transform from the SDK's documented
    // camera-to-world basis. The projection only needs its focal terms and
    // positive camera depth for 2D screen-space projection.
    cam->view[0] = right.x; cam->view[4] = right.y; cam->view[8] = right.z;
    cam->view[1] = up.x;    cam->view[5] = up.y;    cam->view[9] = up.z;
    cam->view[2] = forward.x; cam->view[6] = forward.y; cam->view[10] = forward.z;
    cam->view[12] = -cf_dot(pos, right);
    cam->view[13] = -cf_dot(pos, up);
    cam->view[14] = -cf_dot(pos, forward);
    cam->view[15] = 1.0f;
    cam->proj[0] = m0;
    cam->proj[5] = m5;
    cam->proj[11] = 1.0f;
    cam->vp_w = 1280;
    cam->vp_h = 720;
    cam->fov_x_deg = 2.0f * atanf(1.0f / m0) * 57.29578f;
    cam->fov_y_deg = 2.0f * atanf(1.0f / m5) * 57.29578f;
    cam->valid = true;
    cam->addr = g_gl.image_base + offsets::sdk_br::CameraToWorldRva;
    return true;
}

static void cache_path(char* out, size_t cap)
{
    char exe[MAX_PATH]{};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    char* dot = strrchr(exe, '.');
    if (dot) *dot = 0;
    snprintf(out, cap, "%s_shell.ini", exe);
}

static void save_cache()
{
    char path[MAX_PATH]{};
    cache_path(path, sizeof(path));
    FILE* f = fopen(path, "w");
    if (!f) return;
    if (g_gl.shell)
        fprintf(f, "shell=%s:0x%llX\n", g_gl.shell_mod,
                (unsigned long long)g_gl.shell_rva);
    if (g_gl.drawprim)
        fprintf(f, "drawprim=%s:0x%llX\n", g_gl.drawprim_mod,
                (unsigned long long)g_gl.drawprim_rva);
    fclose(f);
}

static void load_cache()
{
    char path[MAX_PATH]{};
    cache_path(path, sizeof(path));
    FILE* f = fopen(path, "r");
    if (!f) return;

    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char key[64]{}, mod[64]{};
        unsigned long long rva = 0;
        if (sscanf(line, "%63[^=]=%63[^:]:0x%llX", key, mod, &rva) != 3) continue;
        if (_stricmp(key, "shell") == 0) {
            snprintf(g_gl.shell_mod, sizeof(g_gl.shell_mod), "%s", mod);
            g_gl.shell_rva = rva;
            g_gl.shell_how = 3;
        } else if (_stricmp(key, "drawprim") == 0) {
            snprintf(g_gl.drawprim_mod, sizeof(g_gl.drawprim_mod), "%s", mod);
            g_gl.drawprim_rva = rva;
            g_gl.drawprim_how = 3;
        }
    }
    fclose(f);
}

static uint64_t mod_base_by_name(const char* name)
{
    for (int i = 0; i < g_nmods; ++i)
        if (_stricmp(g_mods[i].name, name) == 0) return g_mods[i].base;
    return 0;
}

// Re-checks the cached globals against the live process.
static void validate_cache(DWORD pid, uint64_t* shell, uint64_t* dp)
{
    *shell = 0;
    *dp = 0;

    if (g_gl.shell_rva) {
        const uint64_t b = mod_base_by_name(g_gl.shell_mod);
        if (b && probe_shell(pid, b + g_gl.shell_rva, nullptr, false))
            *shell = b + g_gl.shell_rva;
        else
            note("cache: shell %s+0x%llX rejected", g_gl.shell_mod,
                 (unsigned long long)g_gl.shell_rva);
    }
    if (g_gl.drawprim_rva) {
        const uint64_t b = mod_base_by_name(g_gl.drawprim_mod);
        if (b && probe_drawprim(pid, b + g_gl.drawprim_rva, nullptr))
            *dp = b + g_gl.drawprim_rva;
        else
            note("cache: drawprim %s+0x%llX rejected", g_gl.drawprim_mod,
                 (unsigned long long)g_gl.drawprim_rva);
    }
}

// ------------------------------------------------------- data sweep (fallback)
// Walks a module's data sections in 1 MB blocks and applies the shape filter in
// memory, so a 40 MB section costs ~40 IOCTLs instead of millions.
static uint64_t sweep_shell(DWORD pid, int mi, uint64_t* out_rva)
{
    Sec secs[MAX_SECS]{};
    const int ns = read_sections(pid, g_mods[mi].base, secs, MAX_SECS);
    if (!ns || !chunk_ok()) return 0;

    const size_t need = offsets::shell::Size;
    uint64_t best = 0;
    int best_score = 0;

    for (int s = 0; s < ns; ++s) {
        if (!sec_is_writable_data(secs[s])) continue;

        const Sec& sec = secs[s];
        for (uint64_t off = 0; off + need <= sec.size; off += IO_CHUNK) {
            uint32_t want = (uint32_t)((sec.size - off) < IO_CHUNK ? (sec.size - off) : IO_CHUNK);
            uint32_t grab = (uint32_t)((want + need > IO_CHUNK + IO_SLACK)
                                           ? IO_CHUNK + IO_SLACK : want + need);
            if (off + grab > sec.size) grab = (uint32_t)(sec.size - off);
            if (grab < need) break;
            if (!budgeted_read(pid, sec.va + off, g_chunk, grab)) return best;

            for (uint32_t i = 0; i + need <= grab; i += 8) {
                const int32_t lid = rd_i32(g_chunk + i + offsets::shell::LocalID);
                if (lid < -1 || lid >= offsets::MAX_PLAYERS) continue;
                const int32_t ing = rd_i32(g_chunk + i + offsets::shell::InGame);
                if (ing != 0 && ing != 1) continue;
                const int32_t hp = rd_i32(g_chunk + i + offsets::shell::Health);
                if (hp < 0 || hp > 100) continue;
                const uint64_t cb = rd_u64(g_chunk + i + offsets::shell::CPlayerClntBase);
                if (cb && !plausible_ptr(cb)) continue;

                bool has_slot = false;
                for (int slot = 0; slot < offsets::MAX_PLAYERS; ++slot) {
                    if (plausible_ptr(rd_u64(g_chunk + i +
                            offsets::shell::EntitySlots + slot * 8))) {
                        has_slot = true;
                        break;
                    }
                }
                const int core_ptrs =
                    (plausible_ptr(rd_u64(g_chunk + i + offsets::shell::CCamera)) ? 1 : 0) +
                    (plausible_ptr(rd_u64(g_chunk + i + offsets::shell::CLTClient)) ? 1 : 0) +
                    (plausible_ptr(rd_u64(g_chunk + i + offsets::shell::CameraInstance)) ? 1 : 0) +
                    (plausible_ptr(rd_u64(g_chunk + i + offsets::shell::CGameUI)) ? 1 : 0) +
                    (plausible_ptr(cb) ? 1 : 0);
                if (!has_slot && core_ptrs < 2) continue;

                const uint64_t cand = sec.va + off + i;
                ShellProbe pr{};
                if (!probe_shell(pid, cand, &pr, true)) continue;

                note("sweep: shell candidate 0x%llX (%s+0x%llX) players=%d id=%d ingame=%d",
                     (unsigned long long)cand, g_mods[mi].name,
                     (unsigned long long)(cand - g_mods[mi].base),
                     pr.valid_players, pr.local_id, pr.in_game);

                if (pr.score > best_score) {
                    best_score = pr.score;
                    best = cand;
                    if (out_rva) *out_rva = cand - g_mods[mi].base;
                }
            }
        }
        if (best) return best;   // first section that yields a hit wins
    }
    return best;
}

static uint64_t sweep_drawprim(DWORD pid, int mi, uint64_t* out_rva)
{
    Sec secs[MAX_SECS]{};
    const int ns = read_sections(pid, g_mods[mi].base, secs, MAX_SECS);
    if (!ns || !chunk_ok()) return 0;

    const size_t need = offsets::drawprim::Size;

    // Pass 0: standard initialized-data sections (.data)
    // Pass 1: any writable non-execute section (.bss, custom-flagged, etc.)
    for (int pass = 0; pass < 2; ++pass) {
        for (int s = 0; s < ns; ++s) {
            const bool ok0 = sec_is_writable_data(secs[s]);
            if (pass == 0 && !ok0) continue;
            if (pass == 1 && ok0) continue;        // already tried on pass 0
            if (pass == 1 && !sec_is_any_writable(secs[s])) continue;

            const Sec& sec = secs[s];
            for (uint64_t off = 0; off + need <= sec.size; off += IO_CHUNK) {
                uint32_t want = (uint32_t)((sec.size - off) < IO_CHUNK ? (sec.size - off) : IO_CHUNK);
                uint32_t grab = (uint32_t)((want + need > IO_CHUNK + IO_SLACK)
                                               ? IO_CHUNK + IO_SLACK : want + need);
                if (off + grab > sec.size) grab = (uint32_t)(sec.size - off);
                if (grab < need) break;
                if (!budgeted_read(pid, sec.va + off, g_chunk, grab)) return 0;

                for (uint32_t i = 0; i + need <= grab; i += 4) {
                    const uint8_t* vp = g_chunk + i + offsets::drawprim::Viewport;
                    const int32_t vw = rd_i32(vp + 8);
                    const int32_t vh = rd_i32(vp + 12);
                    if (vw < 320 || vw > 7680 || vh < 200 || vh > 4320) continue;

                    const uint64_t cand = sec.va + off + i;
                    if (!probe_drawprim(pid, cand, nullptr)) continue;

                    note("sweep: drawprim 0x%llX (%s+0x%llX) viewport %dx%d (pass%d)",
                         (unsigned long long)cand, g_mods[mi].name,
                         (unsigned long long)(cand - g_mods[mi].base), vw, vh, pass);
                    if (out_rva) *out_rva = cand - g_mods[mi].base;
                    return cand;
                }
            }
        }
    }
    return 0;
}

// --------------------------------------------------- string-xref global search
// Returns the best validated global reachable from a `lea` that mentions the
// interface name. The global's `lea` sits within a few bytes of it.
static uint64_t xref_global(DWORD pid, uint64_t string_va, bool want_drawprim,
                            uint64_t* out_rva, int* out_mod, int* out_how)
{
    const int mi = mod_containing(string_va);
    if (mi < 0) return 0;

    Sec secs[MAX_SECS]{};
    const int ns = read_sections(pid, g_mods[mi].base, secs, MAX_SECS);
    if (!ns) return 0;

    const Sec* text = find_sec(secs, ns, ".text");
    if (!text) return 0;

    uint64_t targets[1] = { string_va };
    uint64_t insns[MAX_LEAS]{};
    const int nrefs = scan_leas(pid, *text, targets, 1, insns, MAX_LEAS);
    note("xref: %s -> %d code reference(s) in %s", want_drawprim ? "ILTDrawPrim" : "IClientShell",
         nrefs, g_mods[mi].name);
    if (!nrefs) return 0;

    uint64_t best = 0;
    int best_score = 0;

    for (int r = 0; r < nrefs; ++r) {
        // The interface pointer is loaded around the string reference: probe the
        // instruction itself and the next 40 bytes for a lea into module data.
        for (int d = 0; d <= 40; d += 1) {
            const uint64_t at = insns[r] + d;
            const uint64_t t = lea_target(pid, at);
            if (!t) continue;
            const int tm = mod_containing(t);
            if (tm < 0) continue;
            if (t == string_va) continue;

            if (want_drawprim) {
                if (!probe_drawprim(pid, t, nullptr)) continue;
                note("xref: drawprim 0x%llX (%s+0x%llX) via ref 0x%llX+%d",
                     (unsigned long long)t, g_mods[tm].name,
                     (unsigned long long)(t - g_mods[tm].base),
                     (unsigned long long)insns[r], d);
                if (out_rva) *out_rva = t - g_mods[tm].base;
                if (out_mod) *out_mod = tm;
                if (out_how) *out_how = 1;
                return t;
            }

            ShellProbe pr{};
            if (!probe_shell(pid, t, &pr, false)) continue;
            note("xref: shell 0x%llX (%s+0x%llX) via ref 0x%llX+%d "
                 "id=%d ingame=%d players=%d",
                 (unsigned long long)t, g_mods[tm].name,
                 (unsigned long long)(t - g_mods[tm].base),
                 (unsigned long long)insns[r], d,
                 pr.local_id, pr.in_game, pr.valid_players);
            if (pr.score > best_score) {
                best_score = pr.score;
                best = t;
                if (out_rva) *out_rva = t - g_mods[tm].base;
                if (out_mod) *out_mod = tm;
                if (out_how) *out_how = 1;
            }
        }
    }
    return best;
}

// The BR shell can be manually mapped and omitted from the driver's module list.
// Find the engine's IClientShell global, follow it to the live shell instance,
// then recover the image base from the shell's verified vtable RVA.
static bool promote_br_shell_from_xref(DWORD pid)
{
    if (!g_gl.image_base ||
        pe_size_of_image(pid, g_gl.image_base) != offsets::sdk_br::CrossfireImageSize)
        return false;

    int image_mod = mod_by_name("crossfire");
    if (image_mod < 0) image_mod = mod_containing(g_gl.image_base);
    if (image_mod < 0) return false;

    Sec secs[MAX_SECS]{};
    const int ns = read_sections(pid, g_mods[image_mod].base, secs, MAX_SECS);
    if (!ns) return false;
    const Sec* rdata = find_sec(secs, ns, ".rdata");
    if (!rdata) return false;

    const uint64_t shell_string =
        scan_string(pid, *rdata, offsets::STR_CLIENT_SHELL);
    if (!shell_string) {
        note("manual BR shell: no \"%s\" string in %s",
             offsets::STR_CLIENT_SHELL, g_mods[image_mod].name);
        return false;
    }

    uint64_t global_rva = 0;
    int global_mod = image_mod;
    int route = 0;
    const uint64_t global = xref_global(pid, shell_string, false,
                                        &global_rva, &global_mod, &route);
    if (!global) {
        note("manual BR shell: IClientShell xref produced no validated global");
        return false;
    }

    uint64_t instance = 0;
    uint64_t vtable = 0;
    if (!drv_read_u64(pid, global, &instance) || !plausible_ptr(instance) ||
        !drv_read_u64(pid, instance, &vtable) ||
        vtable < offsets::sdk_br::ShellVtableRva) {
        note("manual BR shell: xref global 0x%llX did not lead to a live object",
             (unsigned long long)global);
        return false;
    }

    const uint64_t shell_base = vtable - offsets::sdk_br::ShellVtableRva;
    if ((shell_base & 0xFFFFu) != 0 ||
        pe_size_of_image(pid, shell_base) != offsets::sdk_br::ShellImageSize ||
        vtable != shell_base + offsets::sdk_br::ShellVtableRva) {
        note("manual BR shell: vtable-derived base 0x%llX failed PE validation",
             (unsigned long long)shell_base);
        return false;
    }

    uint64_t registered_instance = 0;
    if (!drv_read_u64(pid, shell_base + offsets::sdk_br::ShellPointerRva,
                      &registered_instance) ||
        registered_instance != instance) {
        note("manual BR shell: derived image did not confirm its live shell pointer");
        return false;
    }

    g_gl.profile = 1;
    g_gl.shell_base = shell_base;
    g_gl.shell = 0;
    g_gl.shell_rva = 0;
    g_gl.shell_how = 0;
    g_gl.drawprim = 0;
    g_gl.drawprim_how = 4;
    snprintf(g_gl.shell_mod, sizeof(g_gl.shell_mod), "%s", "CShell_x64.dll");
    memset(g_br_layouts, 0, sizeof(g_br_layouts));
    memset(g_br_slots, 0, sizeof(g_br_slots));
    memset(g_br_meta, 0, sizeof(g_br_meta));
    clear_br_bone_rigs();
    g_br_layout_count = 0;
    g_br_shell = 0;
    InterlockedExchange(&g_current_hp_verified, 0);
    resolve_br_globals(pid);
    if (!g_gl.shell) {
        g_gl.profile = 2;
        g_gl.shell_base = 0;
        note("manual BR shell: vtable and PE matched, but SDK shell pointer did not revalidate");
        return false;
    }

    note("promoted camera-only SDK profile from manual map: %s+0x%llX "
         "global=0x%llX instance=0x%llX shell=0x%llX",
         g_mods[image_mod].name, (unsigned long long)global_rva,
         (unsigned long long)global, (unsigned long long)instance,
         (unsigned long long)g_gl.shell);
    diagnostic_br_slot_scan(pid, g_gl.shell);
    return true;
}

// Finds both globals, cheapest route first. Result is left in g_gl.
static void resolve_globals(DWORD pid)
{
    uint64_t shell = 0, dp = 0;

    // 1. cache
    if (g_gl.shell_rva || g_gl.drawprim_rva) {
        validate_cache(pid, &shell, &dp);
        if (shell) g_gl.shell = shell;
        if (dp) g_gl.drawprim = dp;
    }

    // 2. string xref, shell module first, then the image itself.
    if (!shell || !dp) {
        int order[KDRV_MAX_MODULES];
        int norder = 0;
        const int cm = mod_by_name(offsets::CSHELL_MODULE_HINT);
        if (cm >= 0) order[norder++] = cm;
        const int im = mod_by_name("crossfire");
        if (im >= 0 && im != cm) order[norder++] = im;
        for (int i = 0; i < g_nmods; ++i) {
            if (i == cm || i == im) continue;
            if (g_mods[i].size < 0x200000) continue;
            order[norder++] = i;
        }

        for (int k = 0; k < norder && (!shell || !dp); ++k) {
            const int mi = order[k];
            Sec secs[MAX_SECS]{};
            const int ns = read_sections(pid, g_mods[mi].base, secs, MAX_SECS);
            if (!ns) continue;
            const Sec* rdata = find_sec(secs, ns, ".rdata");
            if (!rdata) continue;

            if (!shell) {
                const uint64_t s = scan_string(pid, *rdata, offsets::STR_CLIENT_SHELL);
                if (s) {
                    uint64_t rva = 0;
                    int m2 = mi, how = 0;
                    const uint64_t g = xref_global(pid, s, false, &rva, &m2, &how);
                    if (g) {
                        shell = g;
                        g_gl.shell_rva = rva;
                        snprintf(g_gl.shell_mod, sizeof(g_gl.shell_mod), "%s", g_mods[m2].name);
                        g_gl.shell_how = how;
                    }
                } else {
                    note("xref: no \"%s\" string in %s", offsets::STR_CLIENT_SHELL,
                         g_mods[mi].name);
                }
            }
            if (!dp) {
                // Try .rdata first; some builds embed interface names in .text
                uint64_t dp_str = scan_string(pid, *rdata, offsets::STR_DRAW_PRIM);
                if (!dp_str) {
                    const Sec* text = find_sec(secs, ns, ".text");
                    if (text) dp_str = scan_string(pid, *text, offsets::STR_DRAW_PRIM);
                }
                if (dp_str) {
                    uint64_t rva = 0;
                    int m2 = mi, how = 0;
                    const uint64_t g = xref_global(pid, dp_str, true, &rva, &m2, &how);
                    if (g) {
                        dp = g;
                        g_gl.drawprim_rva = rva;
                        snprintf(g_gl.drawprim_mod, sizeof(g_gl.drawprim_mod), "%s",
                                 g_mods[m2].name);
                        g_gl.drawprim_how = how;
                    }
                } else {
                    note("xref: no \"%s\" string in %s", offsets::STR_DRAW_PRIM,
                         g_mods[mi].name);
                }
            }
        }
    }

    // 3. data sweep on the shell module / image.
    if (!shell || !dp) {
        int order[3];
        int norder = 0;
        const int cm = mod_by_name(offsets::CSHELL_MODULE_HINT);
        if (cm >= 0) order[norder++] = cm;
        const int im = mod_by_name("crossfire");
        if (im >= 0 && im != cm) order[norder++] = im;

        for (int k = 0; k < norder && (!shell || !dp); ++k) {
            if (!shell) {
                uint64_t rva = 0;
                const uint64_t g = sweep_shell(pid, order[k], &rva);
                if (g) {
                    shell = g;
                    g_gl.shell_rva = rva;
                    snprintf(g_gl.shell_mod, sizeof(g_gl.shell_mod), "%s",
                             g_mods[order[k]].name);
                    g_gl.shell_how = 2;
                }
            }
            if (!dp) {
                uint64_t rva = 0;
                const uint64_t g = sweep_drawprim(pid, order[k], &rva);
                if (g) {
                    dp = g;
                    g_gl.drawprim_rva = rva;
                    snprintf(g_gl.drawprim_mod, sizeof(g_gl.drawprim_mod), "%s",
                             g_mods[order[k]].name);
                    g_gl.drawprim_how = 2;
                }
            }
        }
    }

    g_gl.shell = shell;
    g_gl.drawprim = dp;
    if (shell || dp) save_cache();
}

// --------------------------------------------------------------------- connect
// User-mode fallback for the image base. Some protected CrossFire builds zero
// PsGetProcessSectionBaseAddress even though the driver's read path still works.
static uint64_t image_base_from_toolhelp(DWORD pid)
{
    if (!pid) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    MODULEENTRY32W me{};
    me.dwSize = sizeof(me);
    uint64_t base = 0;
    if (Module32FirstW(snap, &me))
        base = (uint64_t)(uintptr_t)me.modBaseAddr;
    CloseHandle(snap);
    return base;
}

// Last-resort base for the fixed-image-base CrossFire executable. Validated by
// reading the PE header through the driver, so a wrong guess cannot be used.
static uint64_t image_base_from_pe(DWORD pid)
{
    static const uint64_t kDefaultBase = 0x140000000ULL;
    uint8_t mz[2]{};
    if (!drv_read(pid, kDefaultBase, mz, sizeof(mz))) return 0;
    if (mz[0] != 'M' || mz[1] != 'Z') return 0;
    int32_t e_lfanew = 0;
    if (!drv_read(pid, kDefaultBase + 0x3C, &e_lfanew, sizeof(e_lfanew)) ||
        e_lfanew < 0 || e_lfanew > 0x1000)
        return 0;
    uint32_t sig = 0;
    if (!drv_read(pid, kDefaultBase + (uint32_t)e_lfanew, &sig, sizeof(sig)))
        return 0;
    if (sig != 0x00004550u) return 0; // "PE\0\0"
    return kDefaultBase;
}

bool game_connect(DWORD pid, GameData* gd)
{
    if (!gd) return false;
    *gd = GameData{};
    if (!pid || !drv_register_pid(pid)) return false;

    // The game may be restarted at the same PID/RVA. Never carry globals from
    // the previous process instance into the new one.
    g_gl = Globals{};
    memset(g_mods, 0, sizeof(g_mods));
    g_nmods = 0;
    g_reads = 0;
    note_reset();

    uint64_t base = drv_base(pid);
    if (!base) base = image_base_from_toolhelp(pid);
    if (!base) base = image_base_from_pe(pid);
    if (!base) return false;
    gd->pid = pid;
    gd->connected = true;
    gd->base = base;

    refresh_modules(pid);
    // When the driver returns no modules (e.g. PEB LDR walk blocked by XignCode),
    // synthesise the main exe entry so resolve_globals can scan it for strings/xrefs.
    if (g_nmods == 0 && base) {
        g_mods[0].base = base;
        g_mods[0].size = pe_size_of_image(pid, base);
        if (!g_mods[0].size) g_mods[0].size = 0x8000000; // 128MB cover
        snprintf(g_mods[0].name, sizeof(g_mods[0].name) - 1, "crossfire.exe");
        g_nmods = 1;
        note("drv_modules=0: synthesised crossfire.exe at 0x%llX size=0x%X",
             (unsigned long long)base, g_mods[0].size);
    }
    gd->modules = g_nmods;

    int image_mod = mod_by_name("crossfire");
    if (image_mod < 0) image_mod = mod_containing(base);
    const int cm = mod_by_name(offsets::CSHELL_MODULE_HINT);
    uint32_t image_size = image_mod >= 0 ? g_mods[image_mod].size : 0;
    uint32_t shell_size = cm >= 0 ? g_mods[cm].size : 0;
    if (image_size != offsets::sdk_br::CrossfireImageSize)
        image_size = pe_size_of_image(pid, base);
    if (cm >= 0 && shell_size != offsets::sdk_br::ShellImageSize)
        shell_size = pe_size_of_image(pid, g_mods[cm].base);
    const bool br_profile =
        cm >= 0 && image_size == offsets::sdk_br::CrossfireImageSize &&
        shell_size == offsets::sdk_br::ShellImageSize;
    const bool br_camera_profile =
        image_size == offsets::sdk_br::CrossfireImageSize;

    memset(g_br_layouts, 0, sizeof(g_br_layouts));
    memset(g_br_slots, 0, sizeof(g_br_slots));
    memset(g_br_meta, 0, sizeof(g_br_meta));
    clear_br_bone_rigs();
    g_br_layout_count = 0;
    g_br_shell = 0;
    g_br_match = BrMatchContext{};
    InterlockedExchange(&g_current_hp_verified, 0);

    g_gl.profile = br_profile ? 1 : 0;
    g_gl.image_base = base;
    g_gl.shell_base = (cm >= 0) ? g_mods[cm].base : base;
    if (br_profile) {
        g_gl.shell_base = g_mods[cm].base;
        snprintf(g_gl.shell_mod, sizeof(g_gl.shell_mod), "%s", g_mods[cm].name);
        snprintf(gd->shell_mod, sizeof(gd->shell_mod), "%s", g_mods[cm].name);
        resolve_br_globals(pid);
        gd->profile = 1;
        gd->shell_base = g_gl.shell_base;
        gd->shell = g_gl.shell;
        gd->shell_rva = g_gl.shell_rva;
        gd->shell_how = g_gl.shell_how;
        gd->drawprim_how = 4;
        note("selected exact-size BR SDK profile: image=0x%X shell=0x%X",
             image_size, shell_size);
        return true;
    }

    if (br_camera_profile) {
        // Select BR SDK profile regardless of camera validity — camera fails in lobby
        // but succeeds once in-game; per-frame read handles it.
        CameraState camera{};
        const bool cam_ok = br_read_camera(pid, &camera);
        g_gl.profile = 2;
        g_gl.image_base = base;
        g_gl.shell_base = 0;
        snprintf(g_gl.shell_mod, sizeof(g_gl.shell_mod), "%s",
                 cam_ok ? "not loaded (camera-only SDK)" : "not loaded (waiting for in-game)");
        gd->profile = 2;
        gd->camera_ok = cam_ok;
        if (cam_ok) gd->cam = camera;
        gd->shell_base = 0;
        snprintf(gd->shell_mod, sizeof(gd->shell_mod), "%s", g_gl.shell_mod);
        if (cam_ok)
            note("selected BR camera-only SDK profile: image=0x%X; camera validated", image_size);
        else
            note("selected BR camera-only SDK profile: image=0x%X; camera not yet valid (lobby)", image_size);
        if (promote_br_shell_profile(pid)) {
            gd->profile = 1;
            gd->shell = g_gl.shell;
            gd->shell_rva = g_gl.shell_rva;
            gd->shell_how = g_gl.shell_how;
            gd->shell_base = g_gl.shell_base;
            gd->modules = g_nmods;
            snprintf(gd->shell_mod, sizeof(gd->shell_mod), "%s", g_gl.shell_mod);
        }
        return true;
    }

    gd->shell_base = 0;
    snprintf(gd->shell_mod, sizeof(gd->shell_mod), "%s",
             (cm >= 0) ? g_mods[cm].name : offsets::TARGET_PROCESS_NAME);

    note("connected pid=%lu image=0x%llX modules=%d shell module=%s 0x%llX",
         pid, (unsigned long long)base, g_nmods, gd->shell_mod,
         (unsigned long long)gd->shell_base);

    load_cache();
    g_reads = 0;
    resolve_globals(pid);

    gd->shell = g_gl.shell;
    gd->shell_rva = g_gl.shell_rva;
    gd->shell_how = g_gl.shell_how;
    gd->drawprim = g_gl.drawprim;
    gd->drawprim_rva = g_gl.drawprim_rva;
    gd->drawprim_how = g_gl.drawprim_how;
    const int resolved_shell_mod = mod_containing(g_gl.shell);
    if (resolved_shell_mod >= 0 && name_has_cshell(g_mods[resolved_shell_mod].name)) {
        gd->shell_base = g_mods[resolved_shell_mod].base;
        snprintf(gd->shell_mod, sizeof(gd->shell_mod), "%s",
                 g_mods[resolved_shell_mod].name);
    }

    if (!g_gl.shell)
        note("resolve: LTClientShell NOT found (routes: cache/xref/sweep)");
    if (!g_gl.drawprim)
        note("resolve: ILTDrawPrim NOT found - no ESP until it is");
    return true;
}

// ------------------------------------------------------------------ world read
// One cheap read: view + projection + viewport are contiguous in the struct.
static bool read_camera(DWORD pid, uint64_t drawprim, CameraState* cam)
{
    if (cam) *cam = CameraState{};
    if (!cam || !plausible_ptr(drawprim)) return false;

    struct Blk {
        uint8_t view[16 * 4];
        uint8_t proj[16 * 4];
        uint8_t vp[6 * 4];
    } blk{};
    if (!drv_read(pid, drawprim + offsets::drawprim::View, &blk, sizeof(blk)))
        return false;

    for (int i = 0; i < 16; ++i) {
        cam->view[i] = rd_f32(blk.view + i * 4);
        cam->proj[i] = rd_f32(blk.proj + i * 4);
        if (!std::isfinite(cam->view[i]) || !std::isfinite(cam->proj[i]))
            return false;
    }
    cam->vp_x = rd_i32(blk.vp);
    cam->vp_y = rd_i32(blk.vp + 4);
    cam->vp_w = rd_i32(blk.vp + 8);
    cam->vp_h = rd_i32(blk.vp + 12);

    if (!(cam->proj[0] > 0.30f && cam->proj[0] < 4.0f)) return false;
    if (!(cam->proj[5] > 0.30f && cam->proj[5] < 6.0f)) return false;
    if (fabsf(cam->proj[15]) > 0.05f || fabsf(cam->view[15] - 1.0f) > 0.01f)
        return false;

    const bool row_major = fabsf(fabsf(cam->proj[11]) - 1.0f) <= 0.05f &&
                           fabsf(cam->view[3]) <= 0.01f &&
                           fabsf(cam->view[7]) <= 0.01f &&
                           fabsf(cam->view[11]) <= 0.01f;
    const bool col_major = fabsf(fabsf(cam->proj[14]) - 1.0f) <= 0.05f &&
                           fabsf(cam->view[12]) <= 0.01f &&
                           fabsf(cam->view[13]) <= 0.01f &&
                           fabsf(cam->view[14]) <= 0.01f;
    if (!row_major && !col_major) return false;

    if (cam->vp_w < 320 || cam->vp_w > 7680 ||
        cam->vp_h < 200 || cam->vp_h > 4320 ||
        cam->vp_x < 0 || cam->vp_x > cam->vp_w ||
        cam->vp_y < 0 || cam->vp_y > cam->vp_h)
        return false;

    cam->transposed = !row_major && col_major;
    cam->fov_x_deg = 2.0f * atanf(1.0f / cam->proj[0]) * 57.29578f;
    cam->fov_y_deg = 2.0f * atanf(1.0f / cam->proj[5]) * 57.29578f;
    cam->valid = true;
    cam->addr = drawprim;
    return true;
}

static void read_player_extras(DWORD pid, Player* p)
{
    if (!p || !plausible_ptr(p->addr)) return;

    // Only the generic pPlayer layout has CharacFX at +0x20. On the BR
    // CPlayerInfo3rd layout the pointer comes from vtable slot 22, so never
    // replace an already-resolved CharFX here (doing so used to point the bone
    // and death-state reader at the wrong object).
    if (!p->fx) {
        uint64_t fx = 0;
        if (drv_read_u64(pid, p->addr + offsets::player::CharacFX, &fx) &&
            plausible_ptr(fx))
            p->fx = fx;
    }

    if (p->fx) {
        uint32_t dead = 0;
        if (drv_read(pid, p->fx + offsets::charfx::IsDead, &dead, sizeof(dead)) &&
            dead != 0)
            p->dead = true;

    }
    uint8_t tail[2]{};
    if (drv_read(pid, p->addr + offsets::player::Kills, tail, 2)) {
        p->kills = (int8_t)tail[0];
        p->deaths = (int8_t)tail[1];
    }
}

// ---------------------------------------------------------------------- bones
// Build 5473 uses a model-owned named-node list and object-owned matrix/state
// buffers. Resolve names once per model, then only read the animated buffers
// per player sample.
static unsigned g_bone_validation_failures = 0;

static bool bone_validation_fail(const Player& p, const char* check)
{
    if (g_bone_validation_failures < 5) {
        FILE* f = fopen("audiosvc_diag.log", "ab");
        if (f) {
            SYSTEMTIME st{};
            GetLocalTime(&st);
            fprintf(f, "[%02d:%02d:%02d] [Bones] validation failed slot=%d check=%s\n",
                    st.wHour, st.wMinute, st.wSecond, p.slot, check);
            fclose(f);
        }
        note("bones validation failed slot=%d check=%s", p.slot, check);
    }
    ++g_bone_validation_failures;
    return false;
}

static bool br_read_bone_name(DWORD pid, uint64_t address, char out[96],
                              size_t* out_length)
{
    if (address < 0x10000ULL || address >= 0x00007FFFFFFFFF00ULL) return false;
    size_t length = 0;
    bool terminated = false;
    for (size_t offset = 0; offset < 96; offset += 16) {
        uint8_t chunk[16]{};
        if (!drv_read(pid, address + offset, chunk, sizeof(chunk))) break;
        for (size_t i = 0; i < sizeof(chunk); ++i) {
            const unsigned char ch = chunk[i];
            if (!ch) {
                terminated = true;
                break;
            }
            if (ch < 0x20 || ch > 0x7E) return false;
            out[length++] = (char)tolower(ch);
        }
        if (terminated) break;
    }
    if (!terminated) return false;
    out[length] = 0;
    if (out_length) *out_length = length;
    return true;
}

static BrBoneRigCache* br_bone_rig_for(DWORD pid, uint64_t model,
                                       uint64_t nodes, uint32_t count)
{
    if (!plausible_ptr(model) || !plausible_ptr(nodes) ||
        count < (uint32_t)cf_skeleton::kNodeCount ||
        count > (uint32_t)cf_skeleton::kMaxModelNodes)
        return nullptr;

    for (auto& rig : g_br_bone_rigs) {
        if (rig.valid && rig.model == model && rig.nodes == nodes &&
            rig.count == count)
            return &rig;
    }

    uint64_t pointers[cf_skeleton::kMaxModelNodes]{};
    if (!drv_read(pid, nodes, pointers, count * sizeof(pointers[0])))
        return nullptr;

    int node_for_bone[cf_skeleton::kNodeCount];
    for (int& index : node_for_bone) index = -1;

    for (uint32_t i = 0; i < count; ++i) {
        if (!plausible_ptr(pointers[i])) return nullptr;

        uint8_t data[0x100]{};
        if (!drv_read(pid, pointers[i], data, sizeof(data))) return nullptr;

        uint16_t index = 0;
        uint32_t parent = 0;
        uint64_t owner = 0, name_pointer = 0;
        memcpy(&index, data + offsets::sdk_br::ModelNodeIndex, sizeof(index));
        memcpy(&parent, data + offsets::sdk_br::ModelNodeParent, sizeof(parent));
        memcpy(&owner, data + offsets::sdk_br::ModelNodeOwner, sizeof(owner));
        memcpy(&name_pointer, data + offsets::sdk_br::ModelNodeName,
               sizeof(name_pointer));
        if (index != i || owner != model ||
            (parent != UINT32_MAX && parent >= i))
            return nullptr;
        if (!name_pointer) continue;

        char name[96]{};
        size_t length = 0;
        if (!br_read_bone_name(pid, name_pointer, name, &length)) continue;
        for (int bone = 0; bone < cf_skeleton::kNodeCount; ++bone) {
            const size_t suffix_length = strlen(cf_skeleton::kNames[bone]);
            if (length < suffix_length ||
                strcmp(name + length - suffix_length,
                       cf_skeleton::kNames[bone]) != 0)
                continue;
            if (node_for_bone[bone] >= 0) return nullptr;
            node_for_bone[bone] = (int)i;
        }
    }

    if (node_for_bone[cf_skeleton::kHead] < 0 ||
        node_for_bone[cf_skeleton::kNeck] < 0 ||
        node_for_bone[cf_skeleton::kLeftFoot] < 0 ||
        node_for_bone[cf_skeleton::kRightFoot] < 0)
        return nullptr;

    int destination = -1;
    for (int i = 0; i < BR_BONE_RIG_CACHE_COUNT; ++i) {
        if (!g_br_bone_rigs[i].valid) {
            destination = i;
            break;
        }
    }
    if (destination < 0) {
        destination = (int)(g_br_bone_rig_next++ % BR_BONE_RIG_CACHE_COUNT);
    }

    BrBoneRigCache resolved{};
    resolved.model = model;
    resolved.nodes = nodes;
    resolved.count = count;
    memcpy(resolved.node_for_bone, node_for_bone, sizeof(node_for_bone));
    resolved.valid = true;
    g_br_bone_rigs[destination] = resolved;
    return &g_br_bone_rigs[destination];
}

static bool bone_read_pose(DWORD pid, const Player& p,
                           Vector3 out[CF_MAX_BONES], bool ok[CF_MAX_BONES])
{
    memset(out, 0, sizeof(Vector3) * CF_MAX_BONES);
    memset(ok, 0, sizeof(bool) * CF_MAX_BONES);
    if (!plausible_ptr(p.obj))
        return bone_validation_fail(p, "object-pointer");

    if (g_br_bone_rig_pid != pid) {
        clear_br_bone_rigs();
        g_br_bone_rig_pid = pid;
    }

    BrBonePoseCache* pose_cache =
        p.slot >= 0 && p.slot < offsets::sdk_br::PlayerSlotCount
            ? &g_br_bone_poses[p.slot] : nullptr;
    const ULONGLONG now = GetTickCount64();
    if (pose_cache && pose_cache->pose_ok &&
        pose_cache->object == p.obj && now - pose_cache->stamp < 16) {
        memcpy(out, pose_cache->bones, sizeof(pose_cache->bones));
        memcpy(ok, pose_cache->valid, sizeof(pose_cache->valid));
        return true;
    }
    if (pose_cache &&
        (pose_cache->object != p.obj || now - pose_cache->stamp >= 16))
        *pose_cache = BrBonePoseCache{};

    uint64_t model = 0;
    Vector3 position{};
    uint8_t pose_meta[0x34]{};
    if (!drv_read_u64(pid, p.obj + offsets::sdk_br::ObjectModel, &model) ||
        !drv_read(pid, p.obj + offsets::sdk_br::ObjectPosition,
                  &position, sizeof(position)) ||
        !drv_read(pid, p.obj + offsets::sdk_br::ObjectPoseCache,
                  pose_meta, sizeof(pose_meta)))
        return bone_validation_fail(p, "pose-header-read");

    const uint64_t cache = rd_u64(pose_meta);
    const uint64_t flags = rd_u64(
        pose_meta + offsets::sdk_br::ObjectPoseFlags -
                    offsets::sdk_br::ObjectPoseCache);
    const uint32_t count = rd_u32(
        pose_meta + offsets::sdk_br::ObjectPoseNodeCount -
                    offsets::sdk_br::ObjectPoseCache);
    if (!plausible_ptr(model) || !plausible_ptr(cache) ||
        !plausible_ptr(flags) || !cf_finite3(position) ||
        count < (uint32_t)cf_skeleton::kNodeCount ||
        count > (uint32_t)cf_skeleton::kMaxModelNodes)
        return bone_validation_fail(p, "pose-header-values");

    uint8_t model_meta[12]{};
    if (!drv_read(pid, model + offsets::sdk_br::ModelNodes,
                  model_meta, sizeof(model_meta)))
        return bone_validation_fail(p, "model-header-read");
    const uint64_t nodes = rd_u64(model_meta);
    const uint32_t model_count = rd_u32(model_meta + 8);
    if (model_count != count)
        return bone_validation_fail(p, "object-model-node-count");

    BrBoneRigCache* rig = br_bone_rig_for(pid, model, nodes, count);
    if (!rig) return bone_validation_fail(p, "named-model-rig");

    uint8_t matrices[cf_skeleton::kMaxModelNodes *
                     offsets::sdk_br::ModelNodeMatrixStride]{};
    uint8_t states[cf_skeleton::kMaxModelNodes *
                   offsets::sdk_br::ModelNodeStateStride]{};
    if (!drv_read(pid, cache, matrices,
                  count * offsets::sdk_br::ModelNodeMatrixStride) ||
        !drv_read(pid, flags, states,
                  count * offsets::sdk_br::ModelNodeStateStride))
        return bone_validation_fail(p, "pose-buffer-read");

    const Vector3 root{
        rd_f32(matrices + 0x0C), rd_f32(matrices + 0x1C),
        rd_f32(matrices + 0x2C)
    };
    const Vector3 root_delta = root - position;
    if (!cf_finite3(root) || cf_dot(root_delta, root_delta) > 128.0f * 128.0f)
        return bone_validation_fail(p, "pose-root-position");

    Vector3 parsed[cf_skeleton::kNodeCount]{};
    bool parsed_ok[cf_skeleton::kNodeCount]{};
    for (int bone = 0; bone < cf_skeleton::kNodeCount; ++bone) {
        const int node = rig->node_for_bone[bone];
        if (node < 0 || (uint32_t)node >= count) continue;

        const uint8_t* matrix =
            matrices + (size_t)node * offsets::sdk_br::ModelNodeMatrixStride;
        const Vector3 point{
            rd_f32(matrix + 0x0C), rd_f32(matrix + 0x1C),
            rd_f32(matrix + 0x2C)
        };
        const float homogeneous = rd_f32(matrix + 0x3C);
        const Vector3 delta = point - position;
        const uint8_t active =
            states[(size_t)node * offsets::sdk_br::ModelNodeStateStride + 1];
        if (!active || !cf_finite3(point) || !std::isfinite(homogeneous) ||
            fabsf(homogeneous - 1.0f) > 0.01f ||
            cf_dot(delta, delta) > 1000.0f * 1000.0f)
            continue;
        parsed[bone] = point;
        parsed_ok[bone] = true;
    }

    if (!parsed_ok[cf_skeleton::kHead] || !parsed_ok[cf_skeleton::kNeck] ||
        !parsed_ok[cf_skeleton::kLeftFoot] ||
        !parsed_ok[cf_skeleton::kRightFoot])
        return bone_validation_fail(p, "required-named-bones");

    // Reject a torn sample if the engine replaced any pose buffer while it
    // was being read.
    uint64_t model_after = 0;
    uint8_t pose_meta_after[0x34]{};
    uint8_t model_meta_after[12]{};
    if (!drv_read_u64(pid, p.obj + offsets::sdk_br::ObjectModel, &model_after) ||
        !drv_read(pid, p.obj + offsets::sdk_br::ObjectPoseCache,
                  pose_meta_after, sizeof(pose_meta_after)) ||
        !drv_read(pid, model + offsets::sdk_br::ModelNodes,
                  model_meta_after, sizeof(model_meta_after)) ||
        model_after != model ||
        rd_u64(pose_meta_after) != cache ||
        rd_u64(pose_meta_after + offsets::sdk_br::ObjectPoseFlags -
                                offsets::sdk_br::ObjectPoseCache) != flags ||
        rd_u32(pose_meta_after + offsets::sdk_br::ObjectPoseNodeCount -
                                offsets::sdk_br::ObjectPoseCache) != count ||
        rd_u64(model_meta_after) != nodes ||
        rd_u32(model_meta_after + 8) != model_count) {
        return bone_validation_fail(p, "pose-buffer-changed");
    }

    memcpy(out, parsed, sizeof(parsed));
    memcpy(ok, parsed_ok, sizeof(parsed_ok));
    if (pose_cache) {
        pose_cache->object = p.obj;
        pose_cache->stamp = GetTickCount64();
        pose_cache->pose_ok = true;
        memcpy(pose_cache->bones, out, sizeof(pose_cache->bones));
        memcpy(pose_cache->valid, ok, sizeof(pose_cache->valid));
    }
    return true;
}

// The shell module can be unloaded and reloaded when the game switches matches
// (and on anti-cheat re-inits). That moves every vtable, which invalidates the
// cached shell base and every resolved displacement at once - the reader then
// stops validating the shell and reports "lobby" forever. Re-read the module
// list and, if the base moved, drop all BR caches so the next pass resolves
// from scratch.
static void revalidate_br_shell_base(DWORD pid)
{
    refresh_modules(pid);
    const int cm = mod_by_name(offsets::CSHELL_MODULE_HINT);
    if (cm < 0) return;

    const uint64_t base = g_mods[cm].base;
    if (!base || base == g_gl.shell_base) return;

    note("shell module moved 0x%llX -> 0x%llX: BR caches cleared",
         (unsigned long long)g_gl.shell_base, (unsigned long long)base);
    g_gl.shell_base = base;
    snprintf(g_gl.shell_mod, sizeof(g_gl.shell_mod), "%s", g_mods[cm].name);
    memset(g_br_layouts, 0, sizeof(g_br_layouts));
    memset(g_br_slots, 0, sizeof(g_br_slots));
    memset(g_br_meta, 0, sizeof(g_br_meta));
    clear_br_bone_rigs();
    g_br_layout_count = 0;
    g_br_shell = 0;
    InterlockedExchange(&g_current_hp_verified, 0);
}

static void br_dump_basic_player_info_once(DWORD pid, const GameData& gd)
{
    static uint64_t s_dumped_shell = 0;
    if (!gd.map_len || gd.scan_object_getter_ok || !g_gl.shell_base ||
        s_dumped_shell == g_gl.shell_base)
        return;

    const uint64_t count_addr = g_gl.shell_base + 0x0544D3CCULL;
    const uint64_t entries_addr = g_gl.shell_base + 0x0544D3D8ULL;
    int32_t count = 0;
    if (!drv_read(pid, count_addr, &count, sizeof(count)) ||
        count <= 0 || count > 32)
        return;

    s_dumped_shell = g_gl.shell_base;
    FILE* f = fopen("audiosvc_diag.log", "ab");
    if (!f) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d] [BR] basic_player_info count=%d "
               "base=0x%llX stride=0xA8\n",
            st.wHour, st.wMinute, st.wSecond, count,
            (unsigned long long)entries_addr);
    const int dump_count = count < 16 ? count : 16;
    for (int i = 0; i < dump_count; ++i) {
        uint8_t entry[0xA8]{};
        if (!drv_read(pid, entries_addr + (uint64_t)i * sizeof(entry),
                      entry, sizeof(entry))) {
            fprintf(f, "  bpi[%02d] <read-failed>\n", i);
            continue;
        }
        fprintf(f, "  bpi[%02d] ", i);
        for (size_t b = 0; b < sizeof(entry); ++b)
            fprintf(f, "%02X", entry[b]);
        fputc('\n', f);
    }

    if (plausible_ptr(gd.raw_local_player)) {
        constexpr size_t kPlayerProbeSize = 0x4000;
        uint8_t player_bytes[kPlayerProbeSize]{};
        uint64_t player_vt = 0;
        const uint64_t object_vt =
            g_gl.image_base + offsets::sdk_br::ObjectVtableRva;
        const uint64_t local_object_vt =
            g_gl.image_base + offsets::sdk_br::LocalObjectVtableRva;
        const uint64_t charfx_vt =
            g_gl.shell_base + offsets::sdk_br::CharFxVtableRva;

        fprintf(f, "[BR] local pointer scan slot=%d player=0x%llX "
                   "size=0x%llX obj_vt=0x%llX local_obj_vt=0x%llX "
                   "charfx_vt=0x%llX\n",
                gd.local_slot,
                (unsigned long long)gd.raw_local_player,
                (unsigned long long)kPlayerProbeSize,
                (unsigned long long)object_vt,
                (unsigned long long)local_object_vt,
                (unsigned long long)charfx_vt);

        if (!drv_read_u64(pid, gd.raw_local_player, &player_vt) ||
            !drv_read(pid, gd.raw_local_player, player_bytes,
                      (uint32_t)sizeof(player_bytes))) {
            fprintf(f, "  player scan read failed vt=0x%llX\n",
                    (unsigned long long)player_vt);
        } else {
            int pointer_fields = 0;
            int matches = 0;
            for (size_t off = 0; off + sizeof(uint64_t) <= sizeof(player_bytes);
                 off += sizeof(uint64_t)) {
                const uint64_t value = rd_u64(player_bytes + off);
                if (value == object_vt || value == local_object_vt ||
                    value == charfx_vt) {
                    fprintf(f, "  inline vtable +0x%llX -> 0x%llX\n",
                            (unsigned long long)off,
                            (unsigned long long)value);
                    ++matches;
                }
                if (!plausible_ptr(value)) continue;
                ++pointer_fields;
                uint64_t target_vt = 0;
                if (!drv_read_u64(pid, value, &target_vt)) continue;
                if (target_vt != object_vt && target_vt != local_object_vt &&
                    target_vt != charfx_vt)
                    continue;
                fprintf(f, "  object reference +0x%llX -> 0x%llX "
                           "target_vt=0x%llX\n",
                        (unsigned long long)off,
                        (unsigned long long)value,
                        (unsigned long long)target_vt);
                ++matches;
            }
            fprintf(f, "  scan done player_vt=0x%llX pointer_fields=%d "
                       "matches=%d\n",
                    (unsigned long long)player_vt, pointer_fields, matches);
        }
    }
    fclose(f);
}

static bool read_br_frame(DWORD pid, GameData* gd, float head_height)
{
    (void)head_height;
    if (!gd || !g_gl.image_base || !g_gl.shell_base) return false;

    if (!br_shell_valid(pid, g_gl.shell)) {
        static ULONGLONG last_br_resolve = 0;
        const ULONGLONG now = GetTickCount64();
        if (now - last_br_resolve >= 1000) {
            last_br_resolve = now;
            const uint64_t old_shell = g_gl.shell;
            revalidate_br_shell_base(pid);
            resolve_br_globals(pid);
            if (g_gl.shell != old_shell) {
                memset(g_br_slots, 0, sizeof(g_br_slots));
                memset(g_br_meta,  0, sizeof(g_br_meta));
                clear_br_bone_rigs();
                note("BR shell changed 0x%llX -> 0x%llX: slot/meta cache cleared",
                     (unsigned long long)old_shell,
                     (unsigned long long)g_gl.shell);
            }
        }
        gd->shell = g_gl.shell;
        gd->shell_rva = g_gl.shell_rva;
        gd->shell_how = g_gl.shell_how;
    }

    gd->camera_ok = br_read_camera(pid, &gd->cam);
    gd->entities_ok = false;
    gd->in_game = false;
    gd->count = 0;
    gd->local_slot = -1;
    gd->local_addr = 0;
    gd->local_team = 0;
    gd->local_health = 0;
    gd->map_len = 0;
    gd->raw_player_slots = 0;
    gd->raw_local_slot = -1;
    gd->raw_local_fallback = -1;
    gd->local_found = false;
    gd->local_health_ok = false;
    gd->raw_local_player = 0;
    gd->scan_player_count = 0;
    gd->scan_vtable_ok = 0;
    gd->scan_layout_ok = 0;
    gd->scan_object_getter_ok = 0;
    gd->scan_object_ok = 0;
    gd->scan_position_ok = 0;
    gd->scan_body_ok = 0;
    gd->scan_local_object_count = 0;
    gd->scan_stale_player_count = 0;
    gd->list_addr = g_gl.shell + offsets::sdk_br::PlayerSlots;
    gd->profile = 1;
    gd->shell_base = g_gl.shell_base;
    gd->shell = g_gl.shell;
    gd->drawprim = 0;
    gd->modules = g_nmods;
    memset(gd->map_name, 0, sizeof(gd->map_name));
    for (int i = 0; i < CF_MAX_PLAYERS; ++i) gd->players[i] = Player{};

    if (!g_gl.shell) {
        ++gd->read_fail;
        return gd->camera_ok;
    }

    uint8_t sh[offsets::sdk_br::ShellReadSize]{};
    if (!drv_read(pid, g_gl.shell, sh, sizeof(sh))) {
        ++gd->read_fail;
        return gd->camera_ok;
    }

    int map_len = 0;
    const uint8_t* map = sh + offsets::sdk_br::MapName;
    for (; map_len < (int)sizeof(gd->map_name) - 1; ++map_len) {
        const unsigned char ch = map[map_len];
        if (!ch) break;
        if (ch < 0x20 || ch == 0x7F) break;
        gd->map_name[map_len] = (char)ch;
    }
    gd->map_name[map_len] = 0;

    const bool map_loaded = map_len >= 3;
    int local_slot = sh[offsets::sdk_br::LocalSlotByte];
    const int raw_local_slot = local_slot;
    const int32_t fallback_value =
        rd_i32(sh + offsets::sdk_br::LocalSlotFallback);
    const int fallback_slot =
        fallback_value >= 0 && fallback_value < offsets::sdk_br::PlayerSlotCount
            ? fallback_value : -1;
    if (local_slot < 0 || local_slot >= offsets::sdk_br::PlayerSlotCount) {
        local_slot = fallback_slot;
    }
    const uint64_t raw_local_player =
        local_slot >= 0
            ? rd_u64(sh + offsets::sdk_br::PlayerSlots + local_slot * 8)
            : 0;

    // A match can reuse its map name, slot indices, and heap addresses. Reset
    // on map/process changes, a debounced local-player rebind, or when a live
    // local entry returns after a sustained gap (the lobby may retain the map
    // string). A one-frame local-slot glitch must not flush the roster.
    const bool process_changed = g_br_match.pid != pid;
    const bool map_changed =
        strncmp(g_br_match.map, gd->map_name, sizeof(g_br_match.map)) != 0;
    const bool map_entered = map_loaded && !g_br_match.map_loaded;
    const bool local_identity_changed =
        local_slot != g_br_match.local_slot ||
        raw_local_player != g_br_match.local_player;
    const bool have_local_identity =
        local_slot >= 0 && plausible_ptr(raw_local_player);

    bool stable_local_changed = false;
    if (!process_changed && !map_changed && !map_entered &&
        have_local_identity) {
        if (g_br_match.candidate_local_slot == local_slot &&
            g_br_match.candidate_local_player == raw_local_player) {
            ++g_br_match.candidate_local_frames;
        } else {
            g_br_match.candidate_local_slot = local_slot;
            g_br_match.candidate_local_player = raw_local_player;
            g_br_match.candidate_local_frames = 1;
        }

        // At the normal sampling rate this filters out short-lived local-slot
        // changes while recognizing a real rebind within a fraction of a
        // second.
        if (g_br_match.candidate_local_frames >= 10) {
            const bool have_stable_identity =
                g_br_match.stable_local_slot >= 0 &&
                plausible_ptr(g_br_match.stable_local_player);
            stable_local_changed = have_stable_identity &&
                (g_br_match.stable_local_slot != local_slot ||
                 g_br_match.stable_local_player != raw_local_player);
            g_br_match.stable_local_slot = local_slot;
            g_br_match.stable_local_player = raw_local_player;
            g_br_match.candidate_local_frames = 0;
        }
    } else if (!have_local_identity) {
        g_br_match.candidate_local_frames = 0;
    }

    const ULONGLONG now = GetTickCount64();
    const bool live_gap_expired =
        !process_changed && !map_changed && !map_entered &&
        !g_br_match.gap_reset_done &&
        g_br_match.last_live_local_stamp != 0 &&
        now - g_br_match.last_live_local_stamp >= 1200 &&
        have_local_identity;

    if (process_changed || map_changed || map_entered ||
        stable_local_changed || live_gap_expired) {
        clear_br_match_caches();
        if (process_changed || map_changed || map_entered ||
            stable_local_changed) {
            g_br_match.last_live_local_stamp = 0;
            g_br_match.gap_reset_done = false;
            if (process_changed || map_changed || map_entered) {
                g_br_match.stable_local_slot =
                    have_local_identity ? local_slot : -1;
                g_br_match.stable_local_player =
                    have_local_identity ? raw_local_player : 0;
                g_br_match.candidate_local_slot =
                    have_local_identity ? local_slot : -1;
                g_br_match.candidate_local_player =
                    have_local_identity ? raw_local_player : 0;
                g_br_match.candidate_local_frames = 0;
            }
        } else {
            // Latch the gap reset until the scanner validates a live local
            // entry again; otherwise this would clear caches every frame.
            g_br_match.gap_reset_done = true;
        }
        note("BR match cache reset map=\"%s\" local_slot=%d local=0x%llX "
             "(pid=%d map=%d entered=%d stable_local=%d live_gap=%d)",
             gd->map_name, local_slot, (unsigned long long)raw_local_player,
             (int)process_changed, (int)map_changed, (int)map_entered,
             (int)stable_local_changed, (int)live_gap_expired);
    } else if (local_identity_changed) {
        // Keep valid per-slot snapshots, but retry unresolved getters
        // immediately when the local player is rebound on a same-map match
        // transition instead of waiting out the normal 3-second backoff.
        for (int i = 0; i < g_br_layout_count; ++i) {
            for (int field = 0; field < BR_FIELD_COUNT; ++field) {
                if (g_br_layouts[i].disp[field] < 0) {
                    g_br_layouts[i].retry[field] = 0;
                    g_br_layouts[i].retry_player[field] = 0;
                }
            }
        }
        note("BR local identity changed on map=\"%s\" slot=%d local=0x%llX: "
             "unresolved field retries cleared; player snapshots retained",
             gd->map_name, local_slot, (unsigned long long)raw_local_player);
    }
    gd->local_slot = local_slot;
    gd->map_len = map_len;
    gd->raw_local_slot = raw_local_slot;
    gd->raw_local_fallback = fallback_slot;
    gd->raw_local_player = raw_local_player;
    g_br_match.map_loaded = map_loaded;
    g_br_match.local_slot = local_slot;
    g_br_match.local_player = raw_local_player;
    g_br_match.pid = pid;
    memcpy(g_br_match.map, gd->map_name, sizeof(g_br_match.map));

    int meta_budget = 8;  // resolve up to 8 new slots per frame (~2 frames for a full room)
    int preferred_local_used = -1;
    int fallback_local_used = -1;
    int local_object_used = -1;

    for (int i = 0; i < offsets::sdk_br::PlayerSlotCount &&
                    gd->count < CF_MAX_PLAYERS; ++i) {
        const uint64_t player = rd_u64(sh + offsets::sdk_br::PlayerSlots + i * 8);
        if (!plausible_ptr(player)) continue;
        ++gd->raw_player_slots;

        BrSlotCache& slot = g_br_slots[i];
        BrMeta& meta = g_br_meta[i];
        if (slot.player != player) {
            slot = BrSlotCache{};
            slot.player = player;
            meta = BrMeta{};
        }

        if (!slot.vtable || now - slot.vtable_stamp > 1000) {
            uint64_t vt = 0;
            if (!drv_read_u64(pid, player, &vt) || !plausible_ptr(vt) ||
                vt < g_gl.shell_base ||
                vt >= g_gl.shell_base + offsets::sdk_br::ShellImageSize)
                continue;
            if (slot.vtable && slot.vtable != vt) {
                slot.object = 0;
                slot.object_stamp = 0;
                meta = BrMeta{};
            }
            slot.vtable = vt;
            slot.vtable_stamp = now;
            if (meta.vtable && meta.vtable != vt) meta = BrMeta{};
            meta.vtable = vt;
        }
        ++gd->scan_vtable_ok;

        BrVtableLayout* layout = br_layout_for(slot.vtable);
        if (!layout) continue;
        ++gd->scan_layout_ok;
        if (meta.player != player || meta.vtable != slot.vtable) {
            meta = BrMeta{};
            meta.player = player;
            meta.vtable = slot.vtable;
        }

        if (!br_resolve_field(pid, *layout, BR_OBJECT, player)) continue;
        ++gd->scan_object_getter_ok;

        // A match transition can keep the same pPlayer pointer while the
        // engine binds a different CObject to it.  Re-read the object pointer
        // every frame so a cached object from the previous match is never used
        // (the old 750 ms TTL alone let stale positions survive the switch).
        bool cached_object_verified = false;
        if (slot.object) {
            uint64_t bound = 0;
            const bool binding_read = drv_read_u64(
                pid, player + layout->disp[BR_OBJECT], &bound);
            if (binding_read) {
                cached_object_verified = bound == slot.object;
                if (!cached_object_verified) {
                    slot.object = 0;
                    slot.object_stamp = 0;
                    slot.have_last_valid = false;
                    slot.last_valid_stamp = 0;
                    meta = BrMeta{};
                }
            } else {
                // A failed first read is transient, not proof that this slot
                // changed identity. Do not trust the old object this sample,
                // but preserve its bounded last-valid snapshot.
                slot.object_stamp = 0;
            }
        }

        uint8_t ob[offsets::sdk_br::ObjectReadSize]{};
        bool have_object = false;
        if (slot.object && cached_object_verified &&
            now - slot.object_stamp <= 750 &&
            drv_read(pid, slot.object, ob, sizeof(ob))) {
            const uint64_t ovt = rd_u64(ob);
            have_object = ovt == g_gl.image_base + offsets::sdk_br::ObjectVtableRva ||
                          ovt == g_gl.image_base + offsets::sdk_br::LocalObjectVtableRva;
            if (!have_object) slot.object = 0;
        }
        if (!have_object) {
            uint64_t obj = 0;
            if (!drv_read_u64(pid, player + layout->disp[BR_OBJECT], &obj) ||
                !plausible_ptr(obj) || !drv_read(pid, obj, ob, sizeof(ob)))
                continue;
            const uint64_t ovt = rd_u64(ob);
            if (ovt != g_gl.image_base + offsets::sdk_br::ObjectVtableRva &&
                ovt != g_gl.image_base + offsets::sdk_br::LocalObjectVtableRva)
                continue;
            if (slot.object && slot.object != obj) {
                slot.have_last_valid = false;
                slot.last_valid_stamp = 0;
                meta = BrMeta{};
            }
            slot.object = obj;
            slot.object_stamp = now;
            have_object = true;
        }
        if (!have_object) continue;
        ++gd->scan_object_ok;

        const bool is_local_object =
            rd_u64(ob) == g_gl.image_base +
                              offsets::sdk_br::LocalObjectVtableRva;
        const bool is_local_candidate =
            i == local_slot || i == fallback_slot || is_local_object;
        const bool refresh_meta = !meta.stamp || now - meta.stamp > 250;
        if ((refresh_meta && meta_budget > 0) || is_local_candidate) {
            if (br_resolve_field(pid, *layout, BR_HEALTH, player)) {
                int32_t hp = -1;
                if (drv_read(pid, player + layout->disp[BR_HEALTH], &hp, sizeof(hp)) &&
                    hp >= 0 && hp <= 100) {
                    meta.health = hp;
                    meta.have_health = true;
                }
            }
            if (br_resolve_field(pid, *layout, BR_TEAM, player)) {
                uint8_t t = 0xFF;
                if (drv_read(pid, player + layout->disp[BR_TEAM], &t, sizeof(t)) && t <= 1) {
                    meta.team = t;
                    meta.have_team = true;
                }
            }
            if (br_resolve_field(pid, *layout, BR_NAME, player)) {
                char raw[14]{};
                if (drv_read(pid, player + layout->disp[BR_NAME], raw, sizeof(raw))) {
                    size_t n = 0;
                    for (; n < sizeof(raw) && n + 1 < sizeof(meta.name); ++n) {
                        const unsigned char ch = (unsigned char)raw[n];
                        if (!ch) break;
                        if (ch < 0x20 || ch == 0x7F) break;
                        meta.name[n] = (char)ch;
                    }
                    meta.name[n] = 0;
                    meta.have_name = n > 0;
                }
            }
            if (br_resolve_field(pid, *layout, BR_CLIENTID, player)) {
                uint8_t id = 0xFF;
                if (drv_read(pid, player + layout->disp[BR_CLIENTID], &id, sizeof(id)) &&
                    id <= offsets::sdk_br::MaxClientID)
                    meta.client_id = id;
            }
            if (br_resolve_field(pid, *layout, BR_DEAD, player)) {
                uint32_t dead = 0;
                if (drv_read(pid, player + layout->disp[BR_DEAD], &dead, sizeof(dead)))
                    meta.dead = dead != 0;
            }
            if (br_resolve_field(pid, *layout, BR_CURRENT_HEALTH, player)) {
                int32_t hp = -1;
                if (drv_read(pid, player + layout->disp[BR_CURRENT_HEALTH],
                             &hp, sizeof(hp)) && hp >= 0 && hp <= 100) {
                    if (hp != meta.current_health_candidate) {
                        meta.current_health_candidate = hp;
                        meta.current_health_streak = 1;
                        meta.current_health_candidate_stamp = now;
                    } else if (now - meta.current_health_candidate_stamp >= 100) {
                        meta.current_health_streak =
                            (meta.current_health_streak < 8)
                                ? meta.current_health_streak + 1 : 8;
                        meta.current_health_candidate_stamp = now;
                    }

                    // Slot 57 was verified live as current HP (0 for dead,
                    // 1..100 for alive). Do not wait for this process to observe
                    // both a death and a damaged player before showing the bar.
                    if (meta.current_health_streak >= 2) {
                        meta.current_health = hp;
                        meta.have_current_health = true;
                        InterlockedExchange(&g_current_hp_verified, 1);
                    }
                } else {
                    meta.current_health_candidate = -1;
                    meta.current_health_streak = 0;
                    meta.current_health_candidate_stamp = 0;
                    meta.have_current_health = false;
                }
            }
            meta.stamp = now;
            if (!is_local_candidate) --meta_budget;
        }

        Player p{};
        p.valid = true;
        p.is_local = is_local_object;
        p.addr = player;
        p.obj = slot.object;
        p.layout = 3; // live BR SDK, per-vtable getter displacements
        p.slot = i;
        p.client_id = meta.client_id;
        p.health_ok = meta.have_health;
        p.health = meta.have_health ? meta.health : 0;
        p.dead = meta.dead || (meta.have_health && meta.health <= 0) ||
                 (meta.have_current_health && meta.current_health == 0);
        p.health_real = meta.have_current_health;
        if (meta.have_current_health) p.health = meta.current_health;
        p.team = meta.have_team ? (meta.team == 0 ? 2 : 1) : 0;
        if (meta.have_name) memcpy(p.name, meta.name, sizeof(p.name));

        if (br_resolve_field(pid, *layout, BR_CHARFX, player)) {
            uint64_t fx = 0;
            if (drv_read_u64(pid, player + layout->disp[BR_CHARFX], &fx) &&
                plausible_ptr(fx)) {
                p.fx = fx;
                // SDK verified: IsDead at charfx+0x00C8, uint32, 0=alive
                uint32_t dead_flag = 0;
                if (drv_read(pid, fx + offsets::charfx::IsDead, &dead_flag, sizeof(dead_flag)))
                    p.dead = p.dead || dead_flag != 0;
            }
        }

        const uint8_t* obp = ob;
        p.pos = { rd_f32(obp + offsets::sdk_br::ObjectPosition),
                  rd_f32(obp + offsets::sdk_br::ObjectPosition + 4),
                  rd_f32(obp + offsets::sdk_br::ObjectPosition + 8) };
        if (!pos_ok(p.pos)) continue;
        ++gd->scan_position_ok;

        const Vector3 bmin{ rd_f32(obp + offsets::sdk_br::ObjectBoxMin),
                            rd_f32(obp + offsets::sdk_br::ObjectBoxMin + 4),
                            rd_f32(obp + offsets::sdk_br::ObjectBoxMin + 8) };
        const Vector3 bmax{ rd_f32(obp + offsets::sdk_br::ObjectBoxMax),
                            rd_f32(obp + offsets::sdk_br::ObjectBoxMax + 4),
                            rd_f32(obp + offsets::sdk_br::ObjectBoxMax + 8) };
        const Vector3 ext = bmax - bmin;
        const bool world_box = pos_ok(bmin) && pos_ok(bmax) &&
                               ext.x > 10.0f && ext.x < 800.0f &&
                               ext.y > 10.0f && ext.y < 800.0f &&
                               ext.z > 10.0f && ext.z < 800.0f &&
                               p.pos.x >= bmin.x - 8.0f && p.pos.x <= bmax.x + 8.0f &&
                               p.pos.y >= bmin.y - 8.0f && p.pos.y <= bmax.y + 8.0f &&
                               p.pos.z >= bmin.z - 8.0f && p.pos.z <= bmax.z + 8.0f;
        if (world_box) {
            p.feet = { p.pos.x, bmin.y, p.pos.z };
            p.head = { p.pos.x, bmax.y, p.pos.z };
        } else {
            const Vector3 dims{ rd_f32(obp + offsets::sdk_br::ObjectDims),
                                rd_f32(obp + offsets::sdk_br::ObjectDims + 4),
                                rd_f32(obp + offsets::sdk_br::ObjectDims + 8) };
            const float half_height = cf_finite3(dims) && fabsf(dims.y) > 5.0f &&
                                      fabsf(dims.y) < 300.0f ? fabsf(dims.y) : 120.0f;
            p.feet = p.pos - Vector3{ 0.0f, half_height, 0.0f };
            p.head = p.pos + Vector3{ 0.0f, half_height * 0.72f, 0.0f };
        }
        if (cf_len(p.head - p.feet) < 10.0f) continue;
        ++gd->scan_body_ok;

        // CharFX is used here only for its verified dead-state flag.
        read_player_extras(pid, &p);

        // The named rig maps semantic bone indices from the cached model
        // metadata; only a stable pose with required anchor bones is exposed.
        p.bones_ok = bone_read_pose(pid, p, p.bones, p.bone_ok);
        if (p.bones_ok) {
            p.head = p.bones[cf_skeleton::kHead];
            p.layout = 3;
        }

        // Pose reads can fail independently of the player/object read. Keep
        // each named joint for a short grace window, keyed to the same object,
        // so a single torn sample does not make the skeleton blink.
        if (slot.bone_object != p.obj) {
            memset(slot.last_bones, 0, sizeof(slot.last_bones));
            memset(slot.bone_stamp, 0, sizeof(slot.bone_stamp));
            memset(slot.have_bone, 0, sizeof(slot.have_bone));
            slot.bone_object = p.obj;
        }
        if (p.bones_ok) {
            for (int bone = 0; bone < cf_skeleton::kNodeCount; ++bone) {
                if (!p.bone_ok[bone]) continue;
                slot.last_bones[bone] = p.bones[bone];
                slot.bone_stamp[bone] = now;
                slot.have_bone[bone] = true;
            }
        }
        for (int bone = 0; bone < cf_skeleton::kNodeCount; ++bone) {
            if (p.bone_ok[bone] || !slot.have_bone[bone] ||
                now - slot.bone_stamp[bone] > 120)
                continue;
            p.bones[bone] = slot.last_bones[bone];
            p.bone_ok[bone] = true;
        }
        p.bones_ok = p.bone_ok[cf_skeleton::kHead] &&
                     p.bone_ok[cf_skeleton::kNeck] &&
                     p.bone_ok[cf_skeleton::kLeftFoot] &&
                     p.bone_ok[cf_skeleton::kRightFoot];
        if (p.bone_ok[cf_skeleton::kHead])
            p.head = p.bones[cf_skeleton::kHead];

        const int output_index = gd->count;
        if (i == local_slot) preferred_local_used = output_index;
        if (fallback_slot >= 0 && i == fallback_slot)
            fallback_local_used = output_index;
        if (is_local_object) {
            local_object_used = output_index;
            ++gd->scan_local_object_count;
        }
        slot.last_valid = p;
        slot.last_valid_stamp = now;
        slot.have_last_valid = true;
        gd->players[gd->count++] = p;
    }

    // Only count a locally indexed/typed player from the current memory scan;
    // stale snapshots below must not keep the match timer alive.
    const bool live_local_present =
        preferred_local_used >= 0 || fallback_local_used >= 0 ||
        local_object_used >= 0;
    if (live_local_present) {
        g_br_match.last_live_local_stamp = now;
        g_br_match.gap_reset_done = false;
    }

    // A few asynchronous pointer reads can fail for one sample while the slot
    // still names the same player. Reuse that slot's last complete snapshot for
    // at most 750 ms; confirmed object changes and empty slots never inherit
    // old data, while a transient failed read does not drop a roster entry.
    for (int i = 0; i < offsets::sdk_br::PlayerSlotCount &&
                    gd->count < CF_MAX_PLAYERS; ++i) {
        const uint64_t player =
            rd_u64(sh + offsets::sdk_br::PlayerSlots + i * 8);
        BrSlotCache& slot = g_br_slots[i];
        if (!plausible_ptr(player) || slot.player != player ||
            !slot.have_last_valid || now - slot.last_valid_stamp > 750)
            continue;

        bool already_added = false;
        for (int j = 0; j < gd->count; ++j) {
            if (gd->players[j].slot == i) {
                already_added = true;
                break;
            }
        }
        if (already_added) continue;

        Player stale = slot.last_valid;
        for (int bone = 0; bone < cf_skeleton::kNodeCount; ++bone) {
            if (!slot.have_bone[bone] ||
                now - slot.bone_stamp[bone] > 120)
                stale.bone_ok[bone] = false;
        }
        stale.bones_ok = stale.bone_ok[cf_skeleton::kHead] &&
                         stale.bone_ok[cf_skeleton::kNeck] &&
                         stale.bone_ok[cf_skeleton::kLeftFoot] &&
                         stale.bone_ok[cf_skeleton::kRightFoot];
        gd->players[gd->count++] = stale;
        ++gd->scan_stale_player_count;
    }

    // The shell's one-byte local-slot index can briefly lag a match transition.
    // Prefer the uniquely typed local CObject when present, then fall back to
    // the shell index and its redundant 32-bit slot field.
    int local_used = -1;
    int local_object_count = 0;
    preferred_local_used = -1;
    fallback_local_used = -1;
    local_object_used = -1;
    for (int i = 0; i < gd->count; ++i) {
        const Player& p = gd->players[i];
        if (p.slot == local_slot) preferred_local_used = i;
        if (fallback_slot >= 0 && p.slot == fallback_slot)
            fallback_local_used = i;
        if (p.is_local) {
            local_object_used = i;
            ++local_object_count;
        }
    }
    if (local_object_count == 1)
        local_used = local_object_used;
    else if (preferred_local_used >= 0)
        local_used = preferred_local_used;
    else if (fallback_local_used >= 0)
        local_used = fallback_local_used;
    for (int i = 0; i < gd->count; ++i)
        gd->players[i].is_local = i == local_used;
    if (local_used >= 0) {
        const Player& local = gd->players[local_used];
        gd->local_addr = local.addr;
        gd->local_health = local.health;
        gd->local_team = local.team;
    }

    // Health and the map-name buffer can both lag a match transition. A
    // validated local object plus the live 3D camera is independent evidence
    // that the match is active; the map name remains useful metadata.
    const bool local_valid = local_used >= 0;
    gd->map_len = map_len;
    gd->local_found = local_valid;
    gd->local_health_ok = local_valid && gd->players[local_used].health_ok;
    // The local slot can fail to resolve for a few samples right after a match
    // transition (table rebuilt, object being rebound).  Keep publishing the
    // players that did resolve instead of blanking the whole frame until the
    // local slot comes back.
    const bool local_missing_but_live =
        !local_valid && gd->camera_ok && gd->count > 0;
    gd->in_game = (local_valid && (map_loaded || gd->camera_ok)) ||
                  local_missing_but_live;
    gd->scan_player_count = gd->count;
    br_dump_basic_player_info_once(pid, *gd);

    if (!gd->in_game) {
        gd->count = 0;
        gd->local_slot = -1;
        gd->local_addr = 0;
        gd->local_team = 0;
        gd->local_health = 0;
        for (int i = 0; i < CF_MAX_PLAYERS; ++i) gd->players[i] = Player{};
        ++gd->seq;
        return gd->camera_ok;
    }

    gd->entities_ok = gd->count > 0;
    if (local_used >= 0) {
        const Vector3 local_pos = gd->players[local_used].pos;
        gd->players[local_used].is_local = true;
        gd->local_slot = local_used;
        for (int i = 0; i < gd->count; ++i) {
            gd->players[i].dist = cf_len(gd->players[i].pos - local_pos);
            if (i == local_used) gd->players[i].dist = 0.0f;
        }
    }
    ++gd->seq;
    return true;
}

// ----------------------------------------------------- health/bone debug dump
// Writes docs/health_dump.log every 2s when in-game.
// Logs:
//   - vtable disp[BR_HEALTH] value and 48 bytes around it per player
//   - basic_player_info at CShell+0x0544D3D8 (stride 0xA8, count at +0x0544D3CC)
static void dump_health_debug(DWORD pid, const GameData* gd)
{
    static ULONGLONG g_last_dump = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - g_last_dump < 2000) return;
    g_last_dump = now;

    FILE* f = fopen("docs\\\\perf_data.log", "a");
    if (!f) return;

    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(f, "\n=== %02d:%02d:%02d  players=%d ===\n",
            st.wHour, st.wMinute, st.wSecond, gd->count);

    // --- Per-player vtable disp dump ---
    int dumped = 0;
    for (int si = 0; si < g_br_layout_count && dumped < 4; ++si) {
        const BrVtableLayout& l = g_br_layouts[si];
        if (l.disp[BR_HEALTH] < 0) continue;
        const int32_t disp = l.disp[BR_HEALTH];
        // Find a player using this layout
        for (int pi = 0; pi < gd->count && dumped < 4; ++pi) {
            const Player& p = gd->players[pi];
            if (!p.valid || !p.addr) continue;

            // Find the layout for this player's vtable
            uint64_t vt = 0;
            if (!drv_read_u64(pid, p.addr, &vt) || vt != l.vt) continue;

            // Dump 48 bytes starting 8 bytes before disp
            const int32_t dump_start = disp - 8;
            if (dump_start < 0) continue;
            uint8_t buf[48]{};
            if (!drv_read(pid, p.addr + dump_start, buf, sizeof(buf))) continue;

            fprintf(f, "slot=%d disp[MAX_HP]=+0x%03X max_hp=%d  bytes(disp-8..+40): ",
                    p.slot, (unsigned)disp, p.health);
            for (int b = 0; b < 48; ++b) {
                // Mark the 4 bytes at disp with brackets
                if (b == 8) fprintf(f, "[");
                fprintf(f, "%02X", buf[b]);
                if (b == 11) fprintf(f, "]");
                fprintf(f, " ");
            }
            fprintf(f, "\n");
            ++dumped;
            break;
        }
    }

    // --- basic_player_info struct at CShell+0x0544D3D8 ---
    if (g_gl.shell_base && g_gl.shell) {
        const uint64_t bpi_base = g_gl.shell_base + 0x0544D3D8ULL;
        const uint64_t bpi_cnt_addr = g_gl.shell_base + 0x0544D3CCULL;
        int32_t bpi_count = 0;
        if (drv_read(pid, bpi_cnt_addr, &bpi_count, sizeof(bpi_count)) &&
            bpi_count > 0 && bpi_count <= 32) {
            fprintf(f, "basic_player_info count=%d at 0x%llX:\n",
                    bpi_count, (unsigned long long)bpi_base);
            for (int i = 0; i < bpi_count && i < 4; ++i) {
                uint8_t entry[0x40]{};
                const uint64_t addr = bpi_base + (uint64_t)i * 0xA8;
                if (!drv_read(pid, addr, entry, sizeof(entry))) continue;
                fprintf(f, "  [%d] @ +0x%llX: ", i, (unsigned long long)(addr - g_gl.shell_base));
                for (int b = 0; b < 0x40; ++b) fprintf(f, "%02X ", entry[b]);
                fprintf(f, "\n");
            }
        }
    }

    fclose(f);
}

// --------------------------------------------------------------- frame reading
bool game_read(DWORD pid, GameData* gd, float head_height)
{
    (void)head_height;

    if (!gd || !gd->connected) return false;
    gd->map_len = 0;
    gd->raw_player_slots = 0;
    gd->raw_local_slot = -1;
    gd->local_found = false;
    gd->local_health_ok = false;
    gd->raw_local_player = 0;
    gd->scan_player_count = 0;

    // Globals can disappear on a map change or after a game update: re-resolve
    // when they stop validating, at most every few seconds.
    static ULONGLONG last_resolve = 0;
    static ULONGLONG last_br_module_probe = 0;
    static int fail_streak = 0;
    static int camera_fail_streak = 0;
    static DWORD reader_pid = 0;
    const ULONGLONG now = GetTickCount64();
    if (reader_pid != pid) {
        reader_pid = pid;
        last_resolve = 0;
        last_br_module_probe = 0;
        fail_streak = 0;
        camera_fail_streak = 0;
        if (g_gl.profile == 1) {
            memset(g_br_layouts, 0, sizeof(g_br_layouts));
            memset(g_br_slots, 0, sizeof(g_br_slots));
            memset(g_br_meta, 0, sizeof(g_br_meta));
            clear_br_bone_rigs();
            g_br_layout_count = 0;
            g_br_shell = 0;
            InterlockedExchange(&g_current_hp_verified, 0);
        }
    }

    if (g_gl.profile == 2) {
        if (now - last_br_module_probe >= 2000) {
            last_br_module_probe = now;
            promote_br_shell_profile(pid);
            gd->modules = g_nmods;
        }
        if (g_gl.profile == 2) {
            gd->profile = 2;
            gd->shell = 0;
            gd->shell_base = 0;
            gd->shell_rva = 0;
            gd->shell_how = 0;
            gd->drawprim = 0;
            gd->drawprim_how = 0;
            gd->entities_ok = false;
            gd->in_game = false;
            gd->count = 0;
            gd->local_slot = -1;
            gd->local_addr = 0;
            gd->local_team = 0;
            gd->local_health = 0;
            gd->list_addr = 0;
            gd->map_name[0] = 0;
            gd->shell_score = 0;
            for (int i = 0; i < CF_MAX_PLAYERS; ++i)
                gd->players[i] = Player{};
            gd->camera_ok = br_read_camera(pid, &gd->cam);
            if (!gd->camera_ok) ++gd->read_fail;
            return gd->camera_ok;
        }
    }

    if (g_gl.profile == 1) {
        gd->profile = 1;
        gd->shell_base = g_gl.shell_base;
        gd->shell = g_gl.shell;
        gd->shell_rva = g_gl.shell_rva;
        gd->shell_how = g_gl.shell_how;
        gd->drawprim_how = 4;
        return read_br_frame(pid, gd, head_height);
    }

    if (!g_gl.shell || !g_gl.drawprim) {
        if (now - last_resolve > 4000) {
            last_resolve = now;
            g_reads = 0;
            resolve_globals(pid);
            gd->shell = g_gl.shell;
            gd->shell_rva = g_gl.shell_rva;
            gd->shell_how = g_gl.shell_how;
            gd->drawprim = g_gl.drawprim;
            gd->drawprim_rva = g_gl.drawprim_rva;
            gd->drawprim_how = g_gl.drawprim_how;
        }
    }

    gd->shell = g_gl.shell;
    gd->shell_rva = g_gl.shell_rva;
    gd->shell_how = g_gl.shell_how;
    gd->drawprim = g_gl.drawprim;
    gd->drawprim_rva = g_gl.drawprim_rva;
    gd->drawprim_how = g_gl.drawprim_how;
    gd->shell_base = 0;
    const int shell_module_index = mod_containing(g_gl.shell);
    if (shell_module_index >= 0 &&
        name_has_cshell(g_mods[shell_module_index].name)) {
        gd->shell_base = g_mods[shell_module_index].base;
        snprintf(gd->shell_mod, sizeof(gd->shell_mod), "%s",
                 g_mods[shell_module_index].name);
    }

    gd->camera_ok = read_camera(pid, g_gl.drawprim, &gd->cam);
    if (gd->camera_ok) camera_fail_streak = 0;
    else ++camera_fail_streak;
    gd->entities_ok = false;
    gd->count = 0;
    gd->local_slot = -1;
    gd->local_addr = 0;
    gd->local_team = 0;
    gd->local_health = 0;
    gd->shell_score = 0;
    gd->in_game = false;
    for (int i = 0; i < CF_MAX_PLAYERS; ++i) gd->players[i] = Player{};

    if (!g_gl.shell) {
        ++gd->read_fail;
        ++fail_streak;
        if (fail_streak > 30 && now - last_resolve > 5000) {
            last_resolve = now;
            fail_streak = 0;
            g_reads = 0;
            resolve_globals(pid);
            gd->shell = g_gl.shell;
        }
        return gd->camera_ok;
    }

    static uint8_t shellbuf[offsets::shell::Size];
    if (!drv_read(pid, g_gl.shell, shellbuf, sizeof(shellbuf))) {
        ++gd->read_fail;
        ++fail_streak;
        if (fail_streak >= 30 && now - last_resolve > 5000) {
            last_resolve = now;
            fail_streak = 0;
            refresh_modules(pid);
            if (g_nmods == 0 && g_gl.image_base) {
                g_mods[0].base = g_gl.image_base;
                if (!g_mods[0].size) g_mods[0].size = 0x8000000;
                if (!g_mods[0].name[0]) snprintf(g_mods[0].name, sizeof(g_mods[0].name) - 1, "crossfire.exe");
                g_nmods = 1;
            }
            gd->modules = g_nmods;
            g_reads = 0;
            resolve_globals(pid);
            gd->shell = g_gl.shell;
            gd->shell_rva = g_gl.shell_rva;
            gd->shell_how = g_gl.shell_how;
            gd->drawprim = g_gl.drawprim;
            gd->drawprim_rva = g_gl.drawprim_rva;
            gd->drawprim_how = g_gl.drawprim_how;
        }
        return gd->camera_ok;
    }

    const int local_id = rd_i32(shellbuf + offsets::shell::LocalID);
    const int in_game = rd_i32(shellbuf + offsets::shell::InGame);
    const int shell_health = rd_i32(shellbuf + offsets::shell::Health);
    if (local_id < -1 || local_id >= offsets::MAX_PLAYERS ||
        (in_game != 0 && in_game != 1) ||
        shell_health < 0 || shell_health > 100) {
        ++gd->read_fail;
        ++fail_streak;
        if (fail_streak > 30 && now - last_resolve > 5000) {
            last_resolve = now;
            fail_streak = 0;
            g_reads = 0;
            resolve_globals(pid);
            gd->shell = g_gl.shell;
            gd->drawprim = g_gl.drawprim;
            gd->shell_rva = g_gl.shell_rva;
            gd->drawprim_rva = g_gl.drawprim_rva;
            gd->shell_how = g_gl.shell_how;
            gd->drawprim_how = g_gl.drawprim_how;
        }
        return gd->camera_ok;
    }
    // shell::InGame may be stale on some CF builds; use camera_ok as the real signal.
    gd->local_health = rd_i32(shellbuf + offsets::shell::Health);
    gd->list_addr = g_gl.shell + offsets::shell::EntitySlots;

    // If both the shell flag AND the camera are unavailable, skip player reading
    // (genuine pre-game lobby with no 3D world).
    if (in_game != 1 && !gd->camera_ok) {
        fail_streak = 0;
        ++gd->seq;
        return true;
    }

    if (camera_fail_streak >= 120 && now - last_resolve > 5000) {
        last_resolve = now;
        camera_fail_streak = 0;
        refresh_modules(pid);
        gd->modules = g_nmods;
        g_reads = 0;
        resolve_globals(pid);
        gd->shell = g_gl.shell;
        gd->shell_rva = g_gl.shell_rva;
        gd->shell_how = g_gl.shell_how;
        gd->drawprim = g_gl.drawprim;
        gd->drawprim_rva = g_gl.drawprim_rva;
        gd->drawprim_how = g_gl.drawprim_how;
    }

    int used = 0;
    int local_used = -1;

    for (int i = 0; i < offsets::MAX_PLAYERS && used < CF_MAX_PLAYERS; ++i) {
        const uint64_t ent = rd_u64(shellbuf + offsets::shell::EntitySlots + i * 8);
        if (!plausible_ptr(ent)) continue;

        Player p{};
        if (!player_ok(pid, ent, &p)) continue;

        read_player_extras(pid, &p);
        p.slot = i;

        // The all-29 pose layout is confirmed only for the exact BR SDK
        // profile. Do not apply those offsets to the generic profile.
        if (cf_len(p.head - p.feet) < 10.0f) {
            p.head = p.feet + Vector3{ 0.0f, 72.0f, 0.0f };
        }

        p.dist = 0.0f;
        if (local_id >= 0 && p.client_id == local_id) {
            local_used = used;
            p.is_local = true;
        }
        gd->players[used++] = p;
    }

    gd->count = used;
    gd->entities_ok = used > 0;
    if (used > 0) {
        fail_streak = 0;
    } else {
        ++gd->read_fail;
        ++fail_streak;
    }

    if (local_used >= 0) {
        gd->local_slot = local_used;
        gd->local_addr = gd->players[local_used].addr;
        gd->local_team = gd->players[local_used].team;
        const Vector3 eye = gd->players[local_used].pos;
        for (int i = 0; i < used; ++i)
            if (i != local_used) gd->players[i].dist = cf_len(gd->players[i].pos - eye);

    }
    gd->shell_score = used;
    gd->in_game = gd->camera_ok && local_used >= 0;
    if (!gd->in_game) {
        gd->count = 0;
        gd->local_slot = -1;
        gd->local_addr = 0;
        gd->local_team = 0;
        gd->local_health = 0;
        for (int i = 0; i < CF_MAX_PLAYERS; ++i) gd->players[i] = Player{};
    }

    ++gd->seq;
    if (gd->in_game) dump_health_debug(pid, gd);
    return true;
}

// --------------------------------------------------------- on-demand diagnostic
// Re-runs the whole resolution with the cache ignored and dumps everything the
// Diagnostics need: modules, string hits, candidates and what won. Runs inline on
// the worker thread, so the globals cannot be swapped under a frame read.
static void scan_now(DWORD pid)
{
    if (g_gl.profile == 2)
        promote_br_shell_profile(pid);

    if (g_gl.profile == 2) {
        note_reset();
        note("=== CrossFire BR camera-only SDK report ===");
        refresh_modules(pid);
        note("pid=%lu modules=%d image=0x%llX shell module not loaded",
             pid, g_nmods, (unsigned long long)g_gl.image_base);
        for (int i = 0; i < g_nmods; ++i)
            note("  %-28s 0x%012llX size=0x%08X", g_mods[i].name,
                 (unsigned long long)g_mods[i].base, g_mods[i].size);
        note("probing legacy LTClientShell/ILTDrawPrim layouts using PE section flags");
        g_reads = 0;
        resolve_globals(pid);
        note("legacy candidates: shell=0x%llX route=%d drawprim=0x%llX route=%d reads=%u",
             (unsigned long long)g_gl.shell, g_gl.shell_how,
             (unsigned long long)g_gl.drawprim, g_gl.drawprim_how, g_reads);
        if (g_gl.shell) {
            ShellProbe pr{};
            if (probe_shell(pid, g_gl.shell, &pr, false))
                note("legacy shell validated: local_id=%d ingame=%d hp=%d slots=%d players=%d",
                     pr.local_id, pr.in_game, pr.health, pr.entries, pr.valid_players);
            else
                note("legacy shell candidate failed revalidation");
            note("legacy candidate is not the SDK shell instance; manual-map promotion is pending");
        }
        CameraState cam{};
        if (br_read_camera(pid, &cam))
            note("camera matrix read validated; viewport=%dx%d fov=%.1fx%.1f m00=%.3f m11=%.3f",
                 cam.vp_w, cam.vp_h, cam.fov_x_deg, cam.fov_y_deg,
                 cam.proj[0], cam.proj[5]);
        else
            note("camera validation failed at the SDK matrix RVAs");
        note("camera-only frame path does not render ESP until an entity shell validates");
        InterlockedExchange(&g_busy, 0);
        return;
    }

    if (g_gl.profile == 1) {
        note_reset();
        note("=== CrossFire BR SDK profile report ===");
        refresh_modules(pid);
        note("pid=%lu modules=%d image=0x%llX shell-module=0x%llX",
             pid, g_nmods, (unsigned long long)g_gl.image_base,
             (unsigned long long)g_gl.shell_base);
        for (int i = 0; i < g_nmods; ++i)
            note("  %-28s 0x%012llX size=0x%08X", g_mods[i].name,
                 (unsigned long long)g_mods[i].base, g_mods[i].size);
        resolve_br_globals(pid);
        note("shell=0x%llX route=%d camera=0x%llX",
             (unsigned long long)g_gl.shell, g_gl.shell_how,
             (unsigned long long)(g_gl.image_base + offsets::sdk_br::CameraToWorldRva));
        if (g_gl.shell) {
            uint8_t sh[offsets::sdk_br::ShellReadSize]{};
            if (drv_read(pid, g_gl.shell, sh, sizeof(sh))) {
                char map[32]{};
                for (int i = 0; i < (int)sizeof(map) - 1; ++i) {
                    const unsigned char ch = sh[offsets::sdk_br::MapName + i];
                    if (!ch || ch < 0x20 || ch == 0x7F) break;
                    map[i] = (char)ch;
                }
                const int local = sh[offsets::sdk_br::LocalSlotByte];
                note("map=%s local-slot=%d", map[0] ? map : "(empty)", local);
                diagnostic_br_slot_scan(pid, g_gl.shell);
            }
        }
        CameraState cam{};
        if (br_read_camera(pid, &cam))
            note("camera viewport=%dx%d fov=%.1fx%.1f m00=%.3f m11=%.3f",
                 cam.vp_w, cam.vp_h, cam.fov_x_deg, cam.fov_y_deg,
                 cam.proj[0], cam.proj[5]);
        else
            note("camera validation failed at the SDK matrix RVAs");
        note("vtable layouts resolved=%d", g_br_layout_count);
        InterlockedExchange(&g_busy, 0);
        return;
    }

    const Globals previous = g_gl;
    note_reset();
    note("=== resolution report ===");

    refresh_modules(pid);
    note("pid=%lu modules=%d", pid, g_nmods);
    for (int i = 0; i < g_nmods; ++i)
        note("  %-28s 0x%012llX size=0x%08X%s", g_mods[i].name,
             (unsigned long long)g_mods[i].base, g_mods[i].size,
             (mod_by_name(offsets::CSHELL_MODULE_HINT) == i) ? "  <- shell hint" : "");

    // Forget everything and walk the slow path on purpose.
    g_gl = Globals{};
    g_reads = 0;
    resolve_globals(pid);

    // A diagnostic rescan is allowed to fail without taking a previously
    // validated live global away from the frame reader.
    if (!g_gl.shell && previous.shell &&
        probe_shell(pid, previous.shell, nullptr, false)) {
        g_gl.shell = previous.shell;
        g_gl.shell_rva = previous.shell_rva;
        g_gl.shell_how = previous.shell_how;
        memcpy(g_gl.shell_mod, previous.shell_mod, sizeof(g_gl.shell_mod));
        note("report: retained prior validated shell global");
    }
    if (!g_gl.drawprim && previous.drawprim &&
        probe_drawprim(pid, previous.drawprim, nullptr)) {
        g_gl.drawprim = previous.drawprim;
        g_gl.drawprim_rva = previous.drawprim_rva;
        g_gl.drawprim_how = previous.drawprim_how;
        memcpy(g_gl.drawprim_mod, previous.drawprim_mod, sizeof(g_gl.drawprim_mod));
        note("report: retained prior validated drawprim global");
    }

    note("shell   = 0x%llX (%s+0x%llX, route %d)", (unsigned long long)g_gl.shell,
         g_gl.shell_mod, (unsigned long long)g_gl.shell_rva, g_gl.shell_how);
    note("drawprim= 0x%llX (%s+0x%llX, route %d)", (unsigned long long)g_gl.drawprim,
         g_gl.drawprim_mod, (unsigned long long)g_gl.drawprim_rva, g_gl.drawprim_how);

    if (g_gl.shell) {
        ShellProbe pr{};
        probe_shell(pid, g_gl.shell, &pr, false);
        note("shell state: local_id=%d ingame=%d hp=%d slots=%d players=%d",
             pr.local_id, pr.in_game, pr.health, pr.entries, pr.valid_players);
        for (int i = 0; i < offsets::MAX_PLAYERS; ++i) {
            uint64_t ent = 0;
            if (!drv_read_u64(pid, g_gl.shell + offsets::shell::EntitySlots + i * 8, &ent))
                break;
            if (!plausible_ptr(ent)) continue;
            Player p{};
            if (!player_ok(pid, ent, &p)) {
                note("  slot %2d 0x%012llX  (rejected)", i, (unsigned long long)ent);
                continue;
            }
            note("  slot %2d 0x%012llX id=%2d team=%d hp=%3d obj=0x%llX "
                 "foot=(%.0f %.0f %.0f) head=(%.0f %.0f %.0f) %s",
                 i, (unsigned long long)ent, p.client_id, p.team, p.health,
                 (unsigned long long)p.obj, p.feet.x, p.feet.y, p.feet.z,
                 p.head.x, p.head.y, p.head.z, p.name);
        }
    }
    if (g_gl.drawprim) {
        CameraState cam{};
        if (probe_drawprim(pid, g_gl.drawprim, &cam))
            note("camera: viewport %dx%d at %d,%d  fov %.1f x %.1f  m00=%.3f m11=%.3f",
                 cam.vp_w, cam.vp_h, cam.vp_x, cam.vp_y, cam.fov_x_deg, cam.fov_y_deg,
                 cam.proj[0], cam.proj[5]);
    }
    note("reads used: %u", g_reads);
    InterlockedExchange(&g_busy, 0);
}

void reader_request_scan()
{
    InterlockedExchange(&g_req, 1);
}

bool reader_scan_busy()
{
    return InterlockedCompareExchange(&g_busy, 0, 0) != 0;
}

bool reader_current_hp_verified()
{
    return InterlockedCompareExchange(&g_current_hp_verified, 0, 0) != 0;
}

void reader_scan_copy(char* dst, size_t cap)
{
    if (!dst || !cap) return;
    AcquireSRWLockShared(&g_note_lock);
    const size_t n = g_note_len < cap - 1 ? g_note_len : cap - 1;
    memcpy(dst, g_note, n);
    dst[n] = 0;
    ReleaseSRWLockShared(&g_note_lock);
}

void reader_run_scan(DWORD pid, GameData* gd)
{
    (void)gd;
    if (InterlockedCompareExchange(&g_req, 0, 1) != 1) return;
    if (InterlockedCompareExchange(&g_busy, 1, 0) != 0) return;
    scan_now(pid);
}
