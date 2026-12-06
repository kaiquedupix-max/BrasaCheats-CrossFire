// Read-only probe: exact float layout of the two joint candidates.
//   A. PE header machine check (x86 vs x64) so pointer width is never guessed.
//   B. LTObject position fields (0x210, 0x240, 0x280) for reference.
//   C. obj+0x29E8 inline array, entries 0/1/4 fully expanded.
//   D. model+0x18 pointer array, nodes 0/7/8 fully expanded.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <cmath>
#include "drv.h"
#include "game.h"
#include "reader.h"

static int32_t  rdi32(const void* p) { int32_t v; memcpy(&v, p, 4); return v; }
static float    rdf32(const void* p) { float v; memcpy(&v, p, 4); return v; }
static uint64_t rd64(const void* p) { uint64_t v; memcpy(&v, p, 8); return v; }

static const uint32_t CHUNK = 0x0FC0;
static bool rd(DWORD pid, uint64_t a, void* dst, uint32_t n) { return drv_read(pid, a, dst, n); }

static bool read_chunked(DWORD pid, uint64_t base, uint8_t* dst, uint32_t n)
{
    for (uint32_t done = 0; done < n; ) {
        const uint32_t part = (n - done > CHUNK) ? CHUNK : (n - done);
        if (!drv_read(pid, base + done, dst + done, part)) return false;
        done += part;
    }
    return true;
}

static bool plausible(uint64_t p) { return p >= 0x10000 && p <= 0x7FFFFFFFFFFFULL; }

static void rows(const char* tag, const uint8_t* b, uint32_t n, uint32_t start)
{
    for (uint32_t o = start; o + 4 <= n; o += 4) {
        const float f = rdf32(b + o);
        printf("    %s+%03X  f=%14.4f  i=%11d\n", tag, o, f, rdi32(b + o));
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
    const int wait_s = (argc > 3) ? atoi(argv[3]) : 0;
    for (int t = 0; ; ++t) {
        game_read(pid, &gd, 72.0f);
        if (gd.in_game && gd.count > 0) break;
        if (t >= wait_s) { printf("no match after %ds\n", t); return 1; }
        Sleep(1000);
    }

    uint8_t dos[0x40]{};
    if (rd(pid, gd.base, dos, sizeof(dos))) {
        const int32_t lfanew = rdi32(dos + 0x3C);
        uint8_t nt[8]{};
        if (lfanew > 0 && rd(pid, gd.base + (uint32_t)lfanew, nt, sizeof(nt)))
            printf("PE machine=0x%04X (%s)\n", (unsigned)(nt[4] | (nt[5] << 8)),
                   (nt[4] == 0x64 && nt[5] == 0x86) ? "x64" : "x86");
    }

    int shown = 0;
    for (int i = 0; i < gd.count && shown < 1; ++i) {
        const Player& p = gd.players[i];
        if (!p.valid || p.is_local || p.obj < 0x100000000ULL) continue;
        ++shown;
        printf("\n===== slot %d obj=0x%llX =====\n", p.slot, (unsigned long long)p.obj);

        static uint8_t obj[0x3000];
        if (!read_chunked(pid, p.obj, obj, sizeof(obj))) { printf("obj read fail\n"); continue; }
        static const uint32_t pos_offs[3] = { 0x210u, 0x240u, 0x280u };
        for (int k = 0; k < 3; ++k)
            printf("  obj+0x%03X = (%.2f, %.2f, %.2f)\n", pos_offs[k],
                   rdf32(obj + pos_offs[k]), rdf32(obj + pos_offs[k] + 4), rdf32(obj + pos_offs[k] + 8));

        // ---- inline array at 0x29E8
        const uint64_t inl = rd64(obj + 0x29E8);
        printf("\n  inline obj+0x29E8 = 0x%llX\n", (unsigned long long)inl);
        if (plausible(inl)) {
            static const int es[3] = { 0, 1, 4 };
            static uint8_t blk[0x200];
            if (rd(pid, inl, blk, sizeof(blk))) {
                for (int k = 0; k < 3; ++k) {
                    const int e = es[k];
                    printf("  --- entry %d (base +0x%03X) ---\n", e, e * 0x40);
                    rows("e", blk, (uint32_t)e * 0x40 + 0x60, (uint32_t)e * 0x40);
                }
            }
        }

        // ---- model node array
        const uint64_t model = rd64(obj + 0x17A0);
        printf("\n  model = 0x%llX\n", (unsigned long long)model);
        if (plausible(model)) {
            uint8_t mh[0x20]{};
            if (rd(pid, model, mh, sizeof(mh))) {
                const uint64_t arr = rd64(mh + 0x18);
                printf("  model+0x18 = 0x%llX\n", (unsigned long long)arr);
                if (plausible(arr)) {
                    static const int js[3] = { 0, 7, 8 };
                    for (int k = 0; k < 3; ++k) {
                        const int j = js[k];
                        uint64_t node = 0;
                        if (!rd(pid, arr + (uint64_t)j * 8, &node, 8) || !plausible(node)) continue;
                        uint8_t nb[0x80]{};
                        if (!rd(pid, node, nb, sizeof(nb))) continue;
                        printf("  --- node %d = 0x%llX ---\n", j, (unsigned long long)node);
                        rows("n", nb, sizeof(nb), 0x20);
                    }
                }
            }
        }
    }

    drv_close();
    return 0;
}
