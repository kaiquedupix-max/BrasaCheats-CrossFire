// Read-only skeleton / field probe for the live CrossFire process.
//
// Part 1: walks every getter slot of a live CPlayerInfo3rd vtable, decodes the
//         tiny getter bodies (`mov eax,[rcx+disp]`, `mov rax,[rcx+disp]`,
//         `movzx`, `lea`, `cmp dword ...`), and prints the value of that field
//         for every player. A current-HP field must read 0 for dead players and
//         1..100 for live ones, so the table finds it without guessing.
//
// Part 2: dumps the LTObject model-node table (obj+0x17A0 and around it) and
//         the old obj+0x2978 guess, looking for a node array whose transforms
//         carry world positions near the player - that is the real skeleton.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "drv.h"
#include "game.h"
#include "reader.h"

static uint32_t rd32(const void* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static int32_t  rdi32(const void* p) { int32_t v; memcpy(&v, p, 4); return v; }
static float    rdf32(const void* p) { float v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const void* p) { uint64_t v; memcpy(&v, p, 8); return v; }

static bool rd(DWORD pid, uint64_t a, void* dst, uint32_t n)
{
    return drv_read(pid, a, dst, n);
}

static void hexline(const uint8_t* b, int n)
{
    for (int i = 0; i < n; ++i) printf("%02X ", b[i]);
}

// Decode one getter into (kind, disp). Kinds: 'q' qword, 'd' dword, 'b' byte,
// 'w' word, 'l' lea, 'c' cmp-dword-bool, 0 = unknown.
static char decode_getter(const uint8_t* c, int n, int32_t* disp)
{
    if (n < 7) return 0;
    // 48 8B 81 d32        mov rax,[rcx+d32]
    if (c[0] == 0x48 && c[1] == 0x8B && c[2] == 0x81) { *disp = rdi32(c + 3); return 'q'; }
    // 8B 81 d32           mov eax,[rcx+d32]
    if (c[0] == 0x8B && c[1] == 0x81) { *disp = rdi32(c + 2); return 'd'; }
    // 8B 41 d8            mov eax,[rcx+d8]
    if (c[0] == 0x8B && c[1] == 0x41) { *disp = (int8_t)c[2]; return 'd'; }
    // 48 8B 41 d8         mov rax,[rcx+d8]
    if (c[0] == 0x48 && c[1] == 0x8B && c[2] == 0x41) { *disp = (int8_t)c[3]; return 'q'; }
    // 0F B6 81 d32        movzx eax,byte [rcx+d32]
    if (c[0] == 0x0F && c[1] == 0xB6 && c[2] == 0x81) { *disp = rdi32(c + 3); return 'b'; }
    // 0F B6 41 d8         movzx eax,byte [rcx+d8]
    if (c[0] == 0x0F && c[1] == 0xB6 && c[2] == 0x41) { *disp = (int8_t)c[3]; return 'b'; }
    // 0F B7 81 d32        movzx eax,word [rcx+d32]
    if (c[0] == 0x0F && c[1] == 0xB7 && c[2] == 0x81) { *disp = rdi32(c + 3); return 'w'; }
    // 48 8D 81 d32        lea rax,[rcx+d32]
    if (c[0] == 0x48 && c[1] == 0x8D && c[2] == 0x81) { *disp = rdi32(c + 3); return 'l'; }
    // 48 8D 41 d8         lea rax,[rcx+d8]
    if (c[0] == 0x48 && c[1] == 0x8D && c[2] == 0x41) { *disp = (int8_t)c[3]; return 'l'; }
    // 83 B9 d32 00 ...    cmp dword [rcx+d32],0 (setne after)
    if (n >= 8 && c[0] == 0x83 && c[1] == 0xB9 && c[6] == 0x00) { *disp = rdi32(c + 2); return 'c'; }
    // 80 B9 d32 00 ...    cmp byte [rcx+d32],0
    if (n >= 8 && c[0] == 0x80 && c[1] == 0xB9 && c[6] == 0x00) { *disp = rdi32(c + 2); return 'c'; }
    return 0;
}

static void dump_window(const char* tag, DWORD pid, uint64_t base, uint32_t n)
{
    uint8_t b[512]{};
    if (n > sizeof(b)) n = sizeof(b);
    if (!rd(pid, base, b, n)) { printf("%s: read fail @0x%llX\n", tag, (unsigned long long)base); return; }
    printf("%s @0x%llX\n", tag, (unsigned long long)base);
    for (uint32_t i = 0; i < n; i += 16) {
        printf("  +%04X:", i);
        for (uint32_t j = 0; j < 16 && i + j < n; ++j) printf(" %02X", b[i + j]);
        printf("  |");
        for (uint32_t j = 0; j < 16 && i + j < n; j += 4) printf(" %8.1f", rdf32(b + i + j));
        printf("\n");
    }
}

int main(int argc, char** argv)
{
    if (argc > 2 && argv[2] && argv[2][0]) (void)freopen(argv[2], "w", stdout);
    setvbuf(stdout, nullptr, _IONBF, 0);

    if (!drv_open()) { printf("driver open failed\n"); return 1; }
    DWORD pid = (argc > 1) ? (DWORD)strtoul(argv[1], nullptr, 0) : drv_find_pid();
    if (!pid) { printf("crossfire not found\n"); return 1; }
    if (!drv_register_pid(pid)) { printf("register failed\n"); return 1; }

    static GameData gd;
    if (!game_connect(pid, &gd)) { printf("game_connect failed\n"); return 1; }
    game_read(pid, &gd, 72.0f);
    printf("in_game=%d count=%d local_slot=%d profile=%d\n",
           gd.in_game, gd.count, gd.local_slot, gd.profile);
    if (!gd.in_game) return 1;

    // ---------------------------------------------------------------- players
    for (int i = 0; i < gd.count; ++i) {
        const Player& p = gd.players[i];
        if (!p.valid) continue;
        printf("player slot=%2d local=%d id=%2d team=%d hp=%3d dead=%d pos=(%.0f,%.0f,%.0f)\n",
               p.slot, p.is_local, p.client_id, p.team, p.health, p.dead,
               p.pos.x, p.pos.y, p.pos.z);
    }

    // ------------------------------------------------------- getter inventory
    const Player& probe_p = gd.players[0];
    uint64_t vt = 0;
    if (!rd(pid, probe_p.addr, &vt, 8)) { printf("vtable read failed\n"); return 1; }
    printf("\nvtable=0x%llX\n", (unsigned long long)vt);

    for (int slot = 0; slot < 130; ++slot) {
        uint64_t fn = 0;
        if (!rd(pid, vt + (uint64_t)slot * 8, &fn, 8)) break;
        if (fn < 0x10000) continue;
        uint8_t code[16]{};
        if (!rd(pid, fn, code, sizeof(code))) continue;
        int32_t disp = 0;
        const char kind = decode_getter(code, sizeof(code), &disp);
        if (!kind) continue;
        if (kind == 'c') {
            printf("slot %3d  cmp32 0x%05X  code:", slot, (unsigned)disp);
            hexline(code, 10);
            printf("\n");
            continue;
        }
        if (kind == 'd' || kind == 'b' || kind == 'w') {
            printf("slot %3d  %c 0x%05X  vals:", slot,
                   kind == 'd' ? 'i' : (kind == 'b' ? 'B' : 'W'), (unsigned)disp);
            for (int i = 0; i < gd.count; ++i) {
                const Player& p = gd.players[i];
                if (!p.valid) continue;
                int32_t v = -12345;
                if (kind == 'd') {
                    if (!rd(pid, p.addr + disp, &v, 4)) v = -12345;
                } else if (kind == 'b') {
                    uint8_t b = 0xEE;
                    if (!rd(pid, p.addr + disp, &b, 1)) b = 0xEE;
                    v = b;
                } else {
                    uint16_t w = 0xEEEE;
                    if (!rd(pid, p.addr + disp, &w, 2)) w = 0xEEEE;
                    v = w;
                }
                printf(" %d%s", v, p.dead ? "d" : "");
            }
            printf("\n");
        } else if (kind == 'q' || kind == 'l') {
            printf("slot %3d  %c 0x%05X  vals:", slot, kind, (unsigned)disp);
            for (int i = 0; i < gd.count; ++i) {
                const Player& p = gd.players[i];
                if (!p.valid) continue;
                uint64_t v = 0;
                if (!rd(pid, p.addr + disp, &v, 8)) v = 0;
                printf(" %llX", (unsigned long long)v);
            }
            printf("\n");
        }
    }

    // ------------------------------------------------------------ model nodes
    // obj+0x17A0 is the only model pointer the SDK dump names.
    int shown = 0;
    for (int i = 0; i < gd.count && shown < 2; ++i) {
        const Player& p = gd.players[i];
        if (!p.valid || p.is_local) continue;
        ++shown;
        printf("\n=== model probe slot %d obj=0x%llX pos=(%.1f,%.1f,%.1f) ===\n",
               p.slot, (unsigned long long)p.obj, p.pos.x, p.pos.y, p.pos.z);

        dump_window("obj+0x1780", pid, p.obj + 0x1780, 0x80);
        dump_window("obj+0x2960 (old BoneArray guess)", pid, p.obj + 0x2960, 0x80);

        uint64_t model = 0;
        if (!rd(pid, p.obj + 0x17A0, &model, 8) || model < 0x10000) {
            printf("model ptr invalid\n");
            continue;
        }
        printf("model=0x%llX\n", (unsigned long long)model);
        dump_window("model head", pid, model, 0x100);

        int32_t count = 0;
        rd(pid, model + 0x18, &count, 4);
        printf("model+0x18 count=%d\n", count);

        // Any qword in the model header that points to readable memory is a
        // candidate node-array pointer. Dump the first 0x180 bytes as floats.
        for (uint32_t off = 0; off < 0x80; off += 8) {
            uint64_t cand = 0;
            if (!rd(pid, model + off, &cand, 8)) continue;
            if (cand < 0x10000 || (cand & 7)) continue;
            uint8_t probe[16]{};
            if (!rd(pid, cand, probe, sizeof(probe))) continue;
            printf("  model+0x%02X -> 0x%llX (first floats %.1f %.1f %.1f %.1f)\n",
                   off, (unsigned long long)cand,
                   rdf32(probe), rdf32(probe + 4), rdf32(probe + 8), rdf32(probe + 12));
            dump_window("   node candidate", pid, cand, 0x120);
        }
    }

    drv_close();
    return 0;
}
