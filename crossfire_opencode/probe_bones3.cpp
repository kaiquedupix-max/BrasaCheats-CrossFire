// Read-only probe: confirm the node/joint layout found from the live
// ILTModel::GetNumNodes / GetNode code at crossfire+0x15C000:
//
//     mov rax,[rdx+0x17A0]   ; obj -> model
//     mov rax,[rax+0x18]     ; model -> node pointer array
//     mov rdx,[rax+rcx*8]    ; nodes[i]
//     movups xmm0,[rdx+0x2C] ; node position
//
// and the inline candidate obj+0x29E8 (stride 0x40). Both are printed as
// 64-bit values with the raw floats around every candidate position so the
// right one can be wired into the reader without guessing.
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

static bool rd(DWORD pid, uint64_t a, void* dst, uint32_t n)
{
    return drv_read(pid, a, dst, n);
}

static bool read_chunked(DWORD pid, uint64_t base, uint8_t* dst, uint32_t n)
{
    for (uint32_t done = 0; done < n; ) {
        const uint32_t part = (n - done > CHUNK) ? CHUNK : (n - done);
        if (!drv_read(pid, base + done, dst + done, part)) return false;
        done += part;
    }
    return true;
}

static bool plausible(uint64_t p)
{
    return p >= 0x10000 && p <= 0x7FFFFFFFFFFFULL && (p & 3) == 0;
}

static bool on_body(float x, float y, float z, const Player& p)
{
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    if (fabsf(x - p.pos.x) > 220.0f) return false;
    if (fabsf(z - p.pos.z) > 220.0f) return false;
    if (y < p.feet.y - 160.0f || y > p.head.y + 160.0f) return false;
    return true;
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
    printf("in_game=%d count=%d local=%d\n", gd.in_game, gd.count, gd.local_slot);

    int shown = 0;
    for (int i = 0; i < gd.count && shown < 2; ++i) {
        const Player& p = gd.players[i];
        if (!p.valid || p.is_local) continue;
        if (p.obj < 0x100000000ULL) { printf("skip slot %d obj=0x%llX (not a pointer)\n",
                                            p.slot, (unsigned long long)p.obj); continue; }
        ++shown;
        printf("\n===== slot %d obj=0x%llX pos=(%.1f,%.1f,%.1f) feet=%.1f head=%.1f =====\n",
               p.slot, (unsigned long long)p.obj, p.pos.x, p.pos.y, p.pos.z,
               p.feet.y, p.head.y);

        static uint8_t obj[0x3000];
        if (!read_chunked(pid, p.obj, obj, sizeof(obj))) { printf("  obj read fail\n"); continue; }

        // ---- A. model -> node pointer array -> node+0x2C
        const uint64_t model = rd64(obj + 0x17A0);
        printf("  model = 0x%llX\n", (unsigned long long)model);
        if (plausible(model)) {
            uint8_t mh[0x40]{};
            if (rd(pid, model, mh, sizeof(mh))) {
                printf("  model head: ");
                for (int k = 0; k < 8; ++k)
                    printf("[%02X]=%llX ", k * 8, (unsigned long long)rd64(mh + k * 8));
                printf("\n");
                const uint64_t arr = rd64(mh + 0x18);
                printf("  model+0x18 (node array) = 0x%llX\n", (unsigned long long)arr);
                if (plausible(arr)) {
                    int valid = 0;
                    for (int j = 0; j < 64; ++j) {
                        uint64_t node = 0;
                        if (!rd(pid, arr + (uint64_t)j * 8, &node, 8)) break;
                        if (!plausible(node)) { printf("    [%2d] end (0x%llX)\n", j, (unsigned long long)node); break; }
                        ++valid;
                        uint8_t nb[0x60]{};
                        if (!rd(pid, node, nb, sizeof(nb))) continue;
                        const float x = rdf32(nb + 0x2C), y = rdf32(nb + 0x30), z = rdf32(nb + 0x34);
                        printf("    [%2d] node=0x%llX  +2C=(%8.1f,%8.1f,%8.1f)%s\n",
                               j, (unsigned long long)node, x, y, z,
                               on_body(x, y, z, p) ? "  <-- BODY" : "");
                    }
                    printf("  node array valid entries: %d\n", valid);
                }
            }
        }

        // ---- B. inline candidate obj+0x29E8
        const uint64_t inl = rd64(obj + 0x29E8);
        printf("  obj+0x29E8 = 0x%llX\n", (unsigned long long)inl);
        if (plausible(inl)) {
            static uint8_t blk[0x1000];
            if (read_chunked(pid, inl, blk, sizeof(blk))) {
                for (int j = 0; j < 40; ++j) {
                    const uint32_t o = (uint32_t)j * 0x40;
                    const float x = rdf32(blk + o + 0x2C);
                    const float y = rdf32(blk + o + 0x30);
                    const float z = rdf32(blk + o + 0x34);
                    printf("    [%2d] +%03X  +2C=(%9.1f,%9.1f,%9.1f)%s\n",
                           j, o, x, y, z, on_body(x, y, z, p) ? "  <-- BODY" : "");
                }
            }
        }
    }

    drv_close();
    return 0;
}
