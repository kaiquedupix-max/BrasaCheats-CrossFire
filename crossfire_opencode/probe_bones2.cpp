// Read-only probe: locate the real per-player joint/transform storage.
//
// Part A — read the live ILTModel::GetNumNodes / GetNode call sites. The
//          disassembly tells us which LTObject offset holds the model and how
//          the node array is indexed, instead of trusting the dump comments.
// Part B — walk obj+0x17A0 (documented model pointer) and dump it as ints,
//          floats and pointers so the node count / node array offsets show up.
// Part C — follow every pointer inside the LTObject and scan the target block
//          for float triples that sit on the player's body (that is where the
//          joint transforms must live).
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <cmath>
#include "drv.h"
#include "game.h"
#include "reader.h"

static uint32_t rd32(const void* p) { uint32_t v; memcpy(&v, p, 4); return v; }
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

static void hexdump(const char* tag, const uint8_t* b, uint32_t n)
{
    for (uint32_t i = 0; i < n; i += 16) {
        printf("  %s+%03X:", tag, i);
        for (uint32_t j = 0; j < 16 && i + j < n; ++j) printf(" %02X", b[i + j]);
        printf("\n");
    }
}

static bool on_body(float x, float y, float z, const Player& p)
{
    if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return false;
    if (fabsf(x) < 0.01f && fabsf(y) < 0.01f && fabsf(z) < 0.01f) return false;
    if (fabsf(x - p.pos.x) > 150.0f) return false;
    if (fabsf(z - p.pos.z) > 150.0f) return false;
    if (y < p.feet.y - 120.0f || y > p.head.y + 120.0f) return false;
    return true;
}

static int scan_triples(const uint8_t* buf, uint32_t n, const Player& p,
                        const char* tag, uint32_t base_off, int limit)
{
    int hits = 0;
    for (uint32_t off = 0; off + 12 <= n; off += 4) {
        if (!on_body(rdf32(buf + off), rdf32(buf + off + 4), rdf32(buf + off + 8), p))
            continue;
        printf("    %s+0x%04X  (%8.1f,%8.1f,%8.1f)\n", tag, base_off + off,
               rdf32(buf + off), rdf32(buf + off + 4), rdf32(buf + off + 8));
        if (++hits >= limit) { printf("    ...\n"); break; }
    }
    return hits;
}

static void dump_words(const char* tag, const uint8_t* b, uint32_t n)
{
    for (uint32_t i = 0; i + 4 <= n; i += 16) {
        printf("  %s+%03X  i: %11d %11d %11d %11d   f: %10.2f %10.2f %10.2f %10.2f\n",
               tag, i,
               rdi32(b + i), rdi32(b + i + 4), rdi32(b + i + 8), rdi32(b + i + 12),
               rdf32(b + i), rdf32(b + i + 4), rdf32(b + i + 8), rdf32(b + i + 12));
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
        if ((t % 5) == 0)
            printf("wait %4ds in_game=%d count=%d cam=%d\n", t, gd.in_game, gd.count, gd.camera_ok);
        if (t >= wait_s) { printf("no match after %ds\n", t); return 1; }
        Sleep(1000);
    }
    printf("in_game=%d count=%d local=%d base=0x%llX shell=0x%llX\n",
           gd.in_game, gd.count, gd.local_slot,
           (unsigned long long)gd.base, (unsigned long long)gd.shell_base);

    // ------------------------------------------------- A. live getter code
    static const uint32_t code_rvas[] = { 0x15BFE0, 0x15C000, 0x15C700, 0x15C710 };
    for (uint32_t rva : code_rvas) {
        uint8_t code[64]{};
        if (!rd(pid, gd.base + rva, code, sizeof(code))) { printf("code 0x%X read fail\n", rva); continue; }
        printf("\n=== code @ crossfire+0x%X ===\n", rva);
        hexdump("c", code, sizeof(code));
    }

    // --------------------------------------------------- B. model pointer
    int shown = 0;
    for (int i = 0; i < gd.count && shown < 3; ++i) {
        const Player& p = gd.players[i];
        if (!p.valid || p.is_local) continue;
        ++shown;
        printf("\n===== slot %d obj=0x%llX pos=(%.0f,%.0f,%.0f) feet.y=%.0f head.y=%.0f =====\n",
               p.slot, (unsigned long long)p.obj, p.pos.x, p.pos.y, p.pos.z, p.feet.y, p.head.y);
        if (!p.obj) continue;

        static uint8_t obj[0x3000];
        memset(obj, 0, sizeof(obj));
        if (!read_chunked(pid, p.obj, obj, sizeof(obj))) { printf("  obj read fail\n"); continue; }

        const uint64_t model = rd64(obj + 0x17A0);
        printf("  obj+0x17A0 = 0x%llX\n", (unsigned long long)model);

        static uint8_t mbuf[0x200];
        if (model > 0x10000 && model < 0x7FFFFFFFFFFFULL && rd(pid, model, mbuf, sizeof(mbuf))) {
            dump_words("model", mbuf, 0x80);
            const int32_t count18 = rdi32(mbuf + 0x18);
            printf("  model+0x18 as int = %d\n", count18);
            for (uint32_t o = 0; o + 8 <= 0x80; o += 8) {
                const uint64_t ptr = rd64(mbuf + o);
                if (ptr < 0x10000 || ptr > 0x7FFFFFFFFFFFULL || (ptr & 7)) continue;
                static uint8_t blk[0x600];
                if (!rd(pid, ptr, blk, sizeof(blk))) continue;
                const int hits = scan_triples(blk, sizeof(blk), p, "    modelptr", 0, 6);
                if (hits) printf("    ^ via model+0x%02X -> 0x%llX\n", o, (unsigned long long)ptr);
            }
        } else {
            printf("  model unreadable\n");
        }

        // --------------------------------------------- C. pointer follow
        printf("  --- obj pointer follow ---\n");
        for (uint32_t off = 0; off + 8 <= 0x3000; off += 8) {
            const uint64_t ptr = rd64(obj + off);
            if (ptr < 0x10000 || ptr > 0x7FFFFFFFFFFFULL || (ptr & 7)) continue;
            static uint8_t blk[0x800];
            if (!rd(pid, ptr, blk, sizeof(blk))) continue;
            int hits = 0;
            for (uint32_t o = 0; o + 12 <= sizeof(blk); o += 4) {
                if (!on_body(rdf32(blk + o), rdf32(blk + o + 4), rdf32(blk + o + 8), p)) continue;
                printf("    obj+0x%04X -> 0x%llX  body triple @+0x%03X (%8.1f,%8.1f,%8.1f)\n",
                       off, (unsigned long long)ptr, o,
                       rdf32(blk + o), rdf32(blk + o + 4), rdf32(blk + o + 8));
                if (++hits >= 4) { printf("    ...\n"); break; }
            }
        }
    }

    // ---------------------------------------- D. global ModelNode array
    const uint64_t node_arr = gd.shell_base + 0x0544F2B0;
    printf("\n=== global ModelNode* array @0x%llX ===\n", (unsigned long long)node_arr);
    static uint64_t nodes[64];
    if (rd(pid, node_arr, nodes, sizeof(nodes))) {
        for (int i = 0; i < 16; ++i) {
            const uint64_t n = nodes[i];
            if (n < 0x10000 || n > 0x7FFFFFFFFFFFULL) continue;
            uint8_t nb[0xA4]{};
            if (!rd(pid, n, nb, sizeof(nb))) continue;
            char name[0x21]{};
            memcpy(name, nb + 4, 0x20);
            for (char& c : name) if (c && (c < 32 || c > 126)) c = '.';
            printf("  [%2d] 0x%llX type=%d name='%s'\n", i, (unsigned long long)n, rdi32(nb), name);
        }
    } else {
        printf("  read fail\n");
    }

    drv_close();
    return 0;
}
