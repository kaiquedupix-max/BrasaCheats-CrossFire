// Read-only live probe. Uses the already-mapped Kdrv4 driver through drv.cpp
// and the project reader. Nothing is written to the game.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <math.h>
#include "drv.h"
#include "game.h"
#include "reader.h"

static uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static int32_t  rdi32(const uint8_t* p) { int32_t v; memcpy(&v, p, 4); return v; }
static float    rdf32(const uint8_t* p) { float v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }

static void dump_bytes(const char* tag, DWORD pid, uint64_t addr, uint32_t n)
{
    uint8_t buf[512]{};
    if (n > sizeof(buf)) n = sizeof(buf);
    if (!drv_read(pid, addr, buf, n)) { printf("%s read fail @0x%llX\n", tag, (unsigned long long)addr); return; }
    printf("%s @0x%llX:\n", tag, (unsigned long long)addr);
    for (uint32_t i = 0; i < n; i += 16) {
        printf("  +%04X:", i);
        for (uint32_t j = 0; j < 16 && i + j < n; ++j) printf(" %02X", buf[i + j]);
        printf("   ");
        for (uint32_t j = 0; j < 16 && i + j < n; ++j) {
            unsigned char c = buf[i + j];
            printf("%c", (c >= 32 && c < 127) ? c : '.');
        }
        printf("\n");
    }
}

static void dump_floats(const char* tag, DWORD pid, uint64_t addr, uint32_t n)
{
    float buf[256]{};
    if (n > sizeof(buf)) n = sizeof(buf);
    if (!drv_read(pid, addr, buf, n)) { printf("%s read fail\n", tag); return; }
    const uint32_t count = n / 4;
    printf("%s @0x%llX (%u floats):\n", tag, (unsigned long long)addr, count);
    for (uint32_t i = 0; i < count; ++i) {
        if (i % 6 == 0) printf("  +%04X:", i * 4);
        printf(" %10.3f", buf[i]);
        if (i % 6 == 5 || i + 1 == count) printf("\n");
    }
}

static void dump_health_getter(DWORD pid, uint64_t player)
{
    uint64_t vt = 0;
    if (!drv_read(pid, player, &vt, 8)) return;
    printf("  player vtable=0x%llX\n", (unsigned long long)vt);
    for (int slot = 22; slot <= 24; ++slot) {
        uint64_t fn = 0;
        if (!drv_read(pid, vt + (uint64_t)slot * 8, &fn, 8)) continue;
        uint8_t code[32]{};
        if (!drv_read(pid, fn, code, sizeof(code))) continue;
        printf("  slot %d fn=0x%llX bytes:", slot, (unsigned long long)fn);
        for (int i = 0; i < 16; ++i) printf(" %02X", code[i]);
        printf("\n");
    }
}

int main(int argc, char** argv)
{
    if (argc > 2 && argv[2] && argv[2][0])
        (void)freopen(argv[2], "w", stdout);
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (!drv_open()) { printf("driver open failed\n"); return 1; }
    printf("driver build=%lu\n", (unsigned long)drv_build_id());

    DWORD pid = (argc > 1) ? (DWORD)strtoul(argv[1], nullptr, 0) : drv_find_pid();
    if (!pid) { printf("crossfire not found\n"); return 1; }
    printf("crossfire pid=%lu\n", (unsigned long)pid);
    printf("base=0x%llX\n", (unsigned long long)drv_base(pid));
    printf("register=%d\n", (int)drv_register_pid(pid));
    {
        uint8_t mz[2]{};
        bool ok = drv_read(pid, 0x140000000ULL, mz, 2);
        printf("read@0x140000000 ok=%d bytes=%02X %02X\n", (int)ok, mz[0], mz[1]);
        uint64_t vt = 0;
        ok = drv_read(pid, 0x7FFB6C47EF20ULL, &vt, 8);
        printf("read@old_shell ok=%d vt=0x%llX\n", (int)ok, (unsigned long long)vt);
    }
    {
        KDRV_MODULE mods[53]{};
        int n = drv_modules(pid, mods, 53);
        printf("modules=%d\n", n);
        for (int i = 0; i < n && i < 8; ++i)
            printf("  mod[%d] base=0x%llX size=0x%X name='%s'\n", i,
                   (unsigned long long)mods[i].base, mods[i].size, mods[i].name);
    }
    static GameData gd;
    if (!game_connect(pid, &gd)) { printf("game_connect failed\n"); return 1; }
    printf("connected profile=%d base=0x%llX shell_base=0x%llX\n",
           gd.profile, (unsigned long long)gd.base, (unsigned long long)gd.shell_base);

    for (int tick = 0; tick < 5; ++tick) {
        game_read(pid, &gd, 72.0f);
        printf("\n=== tick %d in_game=%d count=%d local_slot=%d local_health=%d cam=%d ===\n",
               tick, gd.in_game, gd.count, gd.local_slot, gd.local_health, gd.cam.valid);
        if (!gd.in_game) { Sleep(400); continue; }

        for (int i = 0; i < gd.count; ++i) {
            const Player& p = gd.players[i];
            if (!p.valid) continue;
            printf("  slot=%2d local=%d id=%2d team=%d hp=%3d hp_ok=%d dead=%d bones=%d "
                   "addr=0x%llX obj=0x%llX fx=0x%llX name='%s'\n",
                   p.slot, p.is_local, p.client_id, p.team, p.health, p.health_ok,
                   p.dead, p.bones_ok, (unsigned long long)p.addr,
                   (unsigned long long)p.obj, (unsigned long long)p.fx, p.name);
            printf("     feet=(%.1f,%.1f,%.1f) head=(%.1f,%.1f,%.1f) dist=%.1f\n",
                   p.feet.x, p.feet.y, p.feet.z, p.head.x, p.head.y, p.head.z, p.dist);
            if (p.bones_ok) {
                for (int b = 0; b < 25; ++b)
                    printf("       bone[%2d]=(%8.2f,%8.2f,%8.2f)\n", b,
                           p.bones[b].x, p.bones[b].y, p.bones[b].z);
            }
        }

        if (tick == 0) {
            // Raw player struct for the local player and one enemy.
            for (int i = 0; i < gd.count; ++i) {
                const Player& p = gd.players[i];
                if (!p.valid) continue;
                printf("\n--- player slot %d raw struct ---\n", p.slot);
                dump_bytes("player", pid, p.addr, 0x120);
                dump_health_getter(pid, p.addr);
                if (p.fx) {
                    dump_floats("charfx+0xB0 (bone floats)", pid, p.fx + 0x00B0, 23 * 0x2C);
                    dump_bytes("charfx+0x17D80", pid, p.fx + 0x17D80, 0x80);
                }
                if (!p.is_local) break; // one enemy is enough
            }

            // WallMgr array: the only wall data the SDK dump exposes.
            // Base = shell_base + 0x0544F308, stride 0x594, shot flags at
            // +0x568 / +0x56C. Printed raw so the live session shows whether an
            // entry carries world-space bounds we could raycast against.
            if (gd.shell_base) {
                const uint64_t wm = gd.shell_base + 0x0544F308ULL;
                printf("\n--- WallMgr @0x%llX (shell base 0x%llX + 0x0544F308) ---\n",
                       (unsigned long long)wm, (unsigned long long)gd.shell_base);
                for (int e = 0; e < 4; ++e)
                    dump_floats("wall entry head", pid, wm + (uint64_t)e * 0x594, 0x60);
                for (int e = 0; e < 64; ++e) {
                    uint32_t a = 0, b = 0;
                    const uint64_t base = wm + (uint64_t)e * 0x594;
                    if (!drv_read(pid, base + 0x568, &a, 4) ||
                        !drv_read(pid, base + 0x56C, &b, 4))
                        break;
                    printf("  wall[%2d] +0x568=%u +0x56C=%u\n", e, a, b);
                }
            }
        }
        Sleep(400);
    }

    drv_close();
    return 0;
}
