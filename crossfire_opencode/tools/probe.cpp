// probe.exe - read-only recon through the mapped Kdrv4 driver.
//
// Answers three questions that decide the whole cheat design:
//   1. Which modules are actually loaded in the game process?
//   2. Is the "IClientShell.Default" / "ILTDrawPrim.Default" string there?
//   3. Which global does the engine store the LTClientShell in?
//
// Build: tools\build_probe.bat    Run: build\probe.exe (as Administrator)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <vector>
#include <string>
#include "../src/drv.h"

static DWORD g_pid = 0;

// ---------------------------------------------------------------- PE sections
struct Sec {
    char     name[9];
    uint64_t va;
    uint64_t size;
};

static bool read_sections(uint64_t base, std::vector<Sec>& out)
{
    uint8_t hdr[0x1000]{};
    if (!drv_read(g_pid, base, hdr, sizeof(hdr))) return false;
    if (hdr[0] != 'M' || hdr[1] != 'Z') return false;

    int32_t lfanew = *(int32_t*)(hdr + 0x3C);
    if (lfanew <= 0 || lfanew > 0xF00) return false;
    uint8_t* pe = hdr + lfanew;
    if (pe[0] != 'P' || pe[1] != 'E') return false;

    uint16_t nsec     = *(uint16_t*)(pe + 6);
    uint16_t optsize  = *(uint16_t*)(pe + 20);
    uint8_t* sec      = pe + 24 + optsize;
    if (nsec == 0 || nsec > 96) return false;

    for (int i = 0; i < nsec; ++i) {
        uint8_t* s = sec + i * 40;
        Sec e{};
        memcpy(e.name, s, 8);
        uint32_t vsize = *(uint32_t*)(s + 8);
        uint32_t rva   = *(uint32_t*)(s + 12);
        uint32_t rawsz = *(uint32_t*)(s + 16);
        if (!rva) continue;
        e.va   = base + rva;
        e.size = vsize > rawsz ? vsize : rawsz;
        if (e.size > 0xC000000ull) continue;
        out.push_back(e);
    }
    return !out.empty();
}

// ------------------------------------------------------------------- scanning
static const uint32_t CHUNK = 0x100000;   // 1 MB
static const uint32_t OVER  = 64;

struct Hit { uint64_t va; };

static void scan_section(const Sec& s, const char* needle, std::vector<Hit>& hits)
{
    const size_t nlen = strlen(needle);
    std::vector<uint8_t> buf(CHUNK + OVER);
    uint64_t off = 0;
    while (off < s.size) {
        uint32_t want = (uint32_t)((s.size - off) < CHUNK ? (s.size - off) : CHUNK);
        uint32_t grab = want + (uint32_t)OVER;
        if (off + grab > s.size) grab = (uint32_t)(s.size - off);
        if (!drv_read(g_pid, s.va + off, buf.data(), grab)) break;

        for (uint32_t i = 0; i + nlen <= grab; ++i) {
            if (buf[i] == (uint8_t)needle[0] && memcmp(&buf[i], needle, nlen) == 0) {
                uint64_t va = s.va + off + i;
                bool dup = false;
                for (auto& h : hits) if (h.va == va) { dup = true; break; }
                if (!dup) hits.push_back({ va });
            }
        }
        if (grab < want + OVER) break;
        off += want;
    }
}

static void find_string(const char* needle, std::vector<Sec>& mods,
                        std::vector<Hit>& hits, std::vector<int>& mod_idx)
{
    for (size_t m = 0; m < mods.size(); ++m) {
        std::vector<Sec> secs;
        if (!read_sections(mods[m].va, secs)) continue;
        for (auto& s : secs) {
            size_t before = hits.size();
            scan_section(s, needle, hits);
            for (size_t k = before; k < hits.size(); ++k) mod_idx.push_back((int)m);
        }
    }
}

// x64 `lea r64, [rip+disp32]` scan for references to a given VA.
static void find_refs(uint64_t text_va, uint64_t text_size, uint64_t target,
                      std::vector<uint64_t>& out)
{
    std::vector<uint8_t> buf(CHUNK + OVER);
    uint64_t off = 0;
    while (off < text_size) {
        uint32_t want = (uint32_t)((text_size - off) < CHUNK ? (text_size - off) : CHUNK);
        uint32_t grab = want + (uint32_t)OVER;
        if (off + grab > text_size) grab = (uint32_t)(text_size - off);
        if (!drv_read(g_pid, text_va + off, buf.data(), grab)) break;

        for (uint32_t i = 0; i + 7 <= grab; ++i) {
            uint8_t b0 = buf[i];
            if (b0 != 0x48 && b0 != 0x4C) continue;
            if (buf[i + 1] != 0x8D) continue;
            uint8_t modrm = buf[i + 2];
            if ((modrm & 0xC7) != 0x05) continue;          // mod=00, rm=101 -> rip
            int32_t disp = *(int32_t*)&buf[i + 3];
            uint64_t insn = text_va + off + i;
            if (insn + 7 + (int64_t)disp == target) out.push_back(insn);
        }
        if (grab < want + OVER) break;
        off += want;
    }
}

// A `lea rdx, [rip+disp32]` right after the string reference is the global.
static uint64_t lea_target_at(uint64_t va)
{
    uint8_t b[7]{};
    if (!drv_read(g_pid, va, b, 7)) return 0;
    if (b[0] != 0x48 || b[1] != 0x8D) return 0;
    if ((b[2] & 0xC7) != 0x05) return 0;
    return va + 7 + (int64_t)*(int32_t*)&b[3];
}

// -------------------------------------------------------------- state check
struct ShellState {
    uint64_t entity[8];
    int32_t  local_id;
    int32_t  ingame;
    int32_t  health;
    uint64_t clnt_base;
    int      ok_players;
};

static bool dump_shell(uint64_t shell, ShellState* st)
{
    uint8_t buf[0x500]{};
    if (!drv_read(g_pid, shell, buf, sizeof(buf))) return false;
    memcpy(st->entity, buf + 0x10, sizeof(st->entity));
    st->clnt_base = *(uint64_t*)(buf + 0x460);
    st->local_id  = *(int32_t*)(buf + 0x4DC);
    st->ingame    = *(int32_t*)(buf + 0x4F4);
    st->health    = *(int32_t*)(buf + 0x2DC);
    st->ok_players = 0;

    for (int i = 0; i < 24; ++i) {
        uint64_t p = 0;
        if (!drv_read(g_pid, shell + 0x10 + i * 8, &p, 8)) break;
        if (!p || p < 0x10000 || p > 0x00007FFFFFFFFFFFull) continue;
        uint8_t pl[0x58]{};
        if (!drv_read(g_pid, p, pl, sizeof(pl))) continue;
        uint64_t obj = *(uint64_t*)(pl + 0x08);
        int32_t  id  = (int8_t)pl[0x10];
        int32_t  tm  = (int8_t)pl[0x11];
        int32_t  hp  = *(int32_t*)(pl + 0x4C);
        char name[15]{};
        memcpy(name, pl + 0x12, 14);
        printf("      [%2d] ent=0x%llX obj=0x%llX id=%d team=%d hp=%d name=%s\n",
               i, (unsigned long long)p, (unsigned long long)obj, id, tm, hp, name);
        if (obj && id >= 0 && id < 24) st->ok_players++;
    }
    return true;
}

int main()
{
    printf("=== CrossFire probe (driver-only, read-only) ===\n");

    if (!drv_open()) {
        printf("[-] cannot open \\\\.\\Kdrv4 - is the driver mapped? (run load.bat)\n");
        return 1;
    }
    printf("[+] driver device open\n");

    g_pid = drv_find_pid();
    if (!g_pid) { printf("[-] crossfire.exe not running\n"); return 1; }
    printf("[+] pid=%lu\n", g_pid);

    if (!drv_register_pid(g_pid)) { printf("[-] REGISTER_PID failed\n"); return 1; }

    uint64_t base = drv_base(g_pid);
    printf("[+] image base=0x%llX\n", (unsigned long long)base);

    KDRV_MODULE mods[KDRV_MAX_MODULES]{};
    int n = drv_modules(g_pid, mods, KDRV_MAX_MODULES);
    printf("[+] %d modules\n", n);
    for (int i = 0; i < n; ++i)
        printf("    %-32s base=0x%012llX size=0x%08X\n",
               mods[i].name, (unsigned long long)mods[i].base, mods[i].size);

    // Module table for string scans: prefer CShell-ish module, fall back to all.
    std::vector<Sec> scan_mods;
    for (int i = 0; i < n; ++i) {
        uint32_t sz = mods[i].size;
        if (sz < 0x10000 || sz > 0x8000000) continue;   // skip small/system images
        std::string nm = mods[i].name;
        for (auto& c : nm) c = (char)tolower(c);
        bool interesting = (nm.find("cshell") != std::string::npos) ||
                           (nm.rfind("crossfire", 0) == 0);
        if (interesting) scan_mods.push_back({ "", mods[i].base, sz });
    }

    printf("\n=== shell string hunt ===\n");
    for (auto& m : mods) (void)m;

    struct { const char* needle; const char* label; } probes[] = {
        { "IClientShell.Default", "IClientShell" },
        { "ILTDrawPrim.Default",  "ILTDrawPrim"  },
    };

    for (auto& pr : probes) {
        std::vector<Hit> hits;
        std::vector<int> midx;
        find_string(pr.needle, scan_mods, hits, midx);
        printf("[*] %-14s -> %zu hit(s)\n", pr.label, hits.size());

        for (size_t h = 0; h < hits.size() && h < 6; ++h) {
            uint64_t sva = hits[h].va;
            // which module
            const char* mname = "?";
            for (int i = 0; i < n; ++i)
                if (sva >= mods[i].base && sva < mods[i].base + mods[i].size) mname = mods[i].name;
            printf("    str@0x%llX in %s\n", (unsigned long long)sva, mname);

            uint64_t modbase = 0; uint32_t modsize = 0;
            for (int i = 0; i < n; ++i)
                if (sva >= mods[i].base && sva < mods[i].base + mods[i].size) {
                    modbase = mods[i].base; modsize = mods[i].size;
                }
            if (!modbase) continue;

            std::vector<Sec> secs;
            if (!read_sections(modbase, secs)) continue;

            for (auto& sec : secs) {
                if (sec.name[0] != '.' || (strcmp(sec.name, ".text") != 0)) continue;
                std::vector<uint64_t> refs;
                find_refs(sec.va, sec.size, sva, refs);
                printf("      %zu code ref(s) in %s\n", refs.size(), sec.name);
                for (size_t r = 0; r < refs.size() && r < 8; ++r) {
                    uint64_t insn = refs[r];
                    printf("        ref @0x%llX :", (unsigned long long)insn);
                    for (int d = 0; d < 40; d += 8) {
                        uint8_t raw[8]{};
                        drv_read(g_pid, insn + d, raw, 8);
                        printf(" %02X%02X%02X%02X", raw[0], raw[1], raw[2], raw[3]);
                    }
                    printf("\n");
                    // walk forward: find the next lea into a global
                    for (int d = 3; d < 32; ++d) {
                        uint64_t t = lea_target_at(insn + d);
                        if (!t || t < modbase || t >= modbase + modsize) continue;
                        if (d != 3 && !(t > 0 && t < 0x00007FFFFFFFFFFFull)) continue;
                        printf("          cand global @0x%llX (lea+%d)\n",
                               (unsigned long long)t, d);
                        ShellState st{};
                        if (dump_shell(t, &st)) {
                            printf("          local_id=%d ingame=%d hp=%d clnt=0x%llX players=%d\n",
                                   st.local_id, st.ingame, st.health,
                                   (unsigned long long)st.clnt_base, st.ok_players);
                        }
                        break;
                    }
                }
            }
        }
    }

    printf("\n[*] done\n");
    return 0;
}
