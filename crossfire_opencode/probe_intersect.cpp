// Runtime probe: find IntersectSegment RVA and ILTPhysics* in live crossfire.exe.
//
// Build:  crossfire_opencode\build_probes.bat   (or compile manually)
// Run:    crossfire_opencode\build\probe_intersect.exe
//
// Requires: Kdrv4 driver loaded, crossfire.exe running.
// Output:   is_fn_rva and is_iface_rva values for features.json.

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "src/drv.h"

static DWORD g_pid = 0;
static uint64_t g_base = 0;

// Known RVAs from the SDK dump
static constexpr uint32_t CAPIHOLDER_ILTPHYSICS_VTABLE_RVA = 0x520918;
static constexpr uint32_t CLTPHYSICSCLIENT_VTABLE_RVA      = 0x523cc8;
static constexpr int      CLTPHYSICSCLIENT_SLOTS            = 44;

// PE section info
struct Section {
    uint32_t va;
    uint32_t vsize;
    uint32_t raw_size;
    char name[9];
};

static int read_sections(Section* out, int max) {
    uint8_t dos[0x40];
    if (!drv_read(g_pid, g_base, dos, sizeof(dos))) {
        printf("  [!] failed to read DOS header\n");
        return 0;
    }
    if (dos[0] != 'M' || dos[1] != 'Z') {
        printf("  [!] bad DOS signature: 0x%02X 0x%02X\n", dos[0], dos[1]);
        return 0;
    }
    uint32_t pe_off = *(uint32_t*)(dos + 0x3C);
    printf("  PE header at offset 0x%X\n", pe_off);

    uint8_t pe[0x200];
    uint32_t pe_read = pe_off + 0x200 > 0x1000 ? 0x108 : 0x200;
    if (!drv_read(g_pid, g_base + pe_off, pe, pe_read)) {
        printf("  [!] failed to read PE header at 0x%llX\n",
               (unsigned long long)(g_base + pe_off));
        return 0;
    }
    if (pe[0] != 'P' || pe[1] != 'E') {
        printf("  [!] bad PE signature: 0x%02X 0x%02X\n", pe[0], pe[1]);
        return 0;
    }
    uint16_t num_sections = *(uint16_t*)(pe + 6);
    uint16_t opt_hdr_size = *(uint16_t*)(pe + 20);
    printf("  sections=%d  opt_hdr_size=0x%X\n", num_sections, opt_hdr_size);

    uint64_t sec_start = g_base + pe_off + 24 + opt_hdr_size;
    int count = 0;
    for (int i = 0; i < num_sections && i < max; i++) {
        uint8_t sec[40];
        if (!drv_read(g_pid, sec_start + i * 40, sec, 40)) {
            printf("  [!] failed to read section %d at 0x%llX\n",
                   i, (unsigned long long)(sec_start + i * 40));
            break;
        }
        memcpy(out[count].name, sec, 8);
        out[count].name[8] = 0;
        out[count].vsize    = *(uint32_t*)(sec + 8);
        out[count].va       = *(uint32_t*)(sec + 12);
        out[count].raw_size = *(uint32_t*)(sec + 16);
        count++;
    }
    return count;
}

// Scan a section for a 64-bit value
static uint64_t scan_qword(uint64_t sec_base, uint32_t sec_size, uint64_t target) {
    const uint32_t CHUNK = 0x10000;
    uint8_t buf[CHUNK];
    for (uint32_t off = 0; off < sec_size; off += CHUNK - 8) {
        uint32_t to_read = sec_size - off;
        if (to_read > CHUNK) to_read = CHUNK;
        if (!drv_read(g_pid, sec_base + off, buf, to_read)) continue;
        for (uint32_t j = 0; j + 8 <= to_read; j += 8) {
            uint64_t val = *(uint64_t*)(buf + j);
            if (val == target) return sec_base + off + j;
        }
    }
    return 0;
}

// Scan a section for a 32-bit value (for RTTI RVA references)
static uint64_t scan_dword(uint64_t sec_base, uint32_t sec_size, uint32_t target) {
    const uint32_t CHUNK = 0x10000;
    uint8_t buf[CHUNK];
    for (uint32_t off = 0; off < sec_size; off += CHUNK - 4) {
        uint32_t to_read = sec_size - off;
        if (to_read > CHUNK) to_read = CHUNK;
        if (!drv_read(g_pid, sec_base + off, buf, to_read)) continue;
        for (uint32_t j = 0; j + 4 <= to_read; j += 4) {
            uint32_t val = *(uint32_t*)(buf + j);
            if (val == target) return sec_base + off + j;
        }
    }
    return 0;
}

// Scan for ALL occurrences of a 64-bit value (returns count, fills array)
static int scan_qword_all(uint64_t sec_base, uint32_t sec_size,
                          uint64_t target, uint64_t* results, int max_results) {
    const uint32_t CHUNK = 0x10000;
    uint8_t buf[CHUNK];
    int count = 0;
    for (uint32_t off = 0; off < sec_size && count < max_results; off += CHUNK - 8) {
        uint32_t to_read = sec_size - off;
        if (to_read > CHUNK) to_read = CHUNK;
        if (!drv_read(g_pid, sec_base + off, buf, to_read)) continue;
        for (uint32_t j = 0; j + 8 <= to_read && count < max_results; j += 8) {
            uint64_t val = *(uint64_t*)(buf + j);
            if (val == target) results[count++] = sec_base + off + j;
        }
    }
    return count;
}

// Scan ALL occurrences of a dword in all sections
static int scan_dword_all(uint64_t sec_base, uint32_t sec_size, uint32_t target,
                          uint64_t* results, int max_results) {
    const uint32_t CHUNK = 0x10000;
    uint8_t buf[CHUNK];
    int count = 0;
    for (uint32_t off = 0; off < sec_size && count < max_results; off += CHUNK - 4) {
        uint32_t to_read = sec_size - off;
        if (to_read > CHUNK) to_read = CHUNK;
        if (!drv_read(g_pid, sec_base + off, buf, to_read)) continue;
        for (uint32_t j = 0; j + 4 <= to_read && count < max_results; j += 4) {
            uint32_t val = *(uint32_t*)(buf + j);
            if (val == target) results[count++] = sec_base + off + j;
        }
    }
    return count;
}

// Resolve RTTI type_descriptor → CompleteObjectLocator → vtable
// Returns vtable VA (first slot), or 0 on failure.
static uint64_t rtti_resolve_vtable(uint32_t type_desc_rva, Section* secs, int nsec) {
    // x64 MSVC RTTI COL layout (signature=1, image-relative):
    //   +0x00  uint32 signature  (0 or 1)
    //   +0x04  uint32 offset
    //   +0x08  uint32 cdOffset
    //   +0x0C  uint32 pTypeDescriptor  (RVA)
    //   +0x10  uint32 pClassHierarchy  (RVA)
    //   +0x14  uint32 pSelf            (RVA of this COL — only when signature=1)

    // First: find ALL dword references to type_desc_rva across all sections
    uint64_t refs[32];
    int total_refs = 0;
    for (int i = 0; i < nsec && total_refs < 32; i++) {
        int n = scan_dword_all(g_base + secs[i].va, secs[i].vsize,
                               type_desc_rva, refs + total_refs, 32 - total_refs);
        total_refs += n;
    }
    printf("    found %d dword refs to type_desc RVA 0x%08X\n",
           total_refs, type_desc_rva);

    // For each ref, assume it's COL+0x0C, dump the COL candidate
    for (int r = 0; r < total_refs; r++) {
        uint64_t candidate_col = refs[r] - 0x0C;
        uint32_t col_data[6];
        if (!drv_read(g_pid, candidate_col, col_data, 24)) continue;
        uint32_t col_rva = (uint32_t)(candidate_col - g_base);
        printf("    COL candidate at RVA 0x%08X: sig=%u off=%u cd=%u td=0x%X ch=0x%X self=0x%X\n",
               col_rva, col_data[0], col_data[1], col_data[2],
               col_data[3], col_data[4], col_data[5]);

        // Accept if signature is 0 or 1
        if (col_data[0] > 1) continue;

        // For sig=1, verify pSelf
        bool valid = true;
        if (col_data[0] == 1 && col_data[5] != col_rva) {
            printf("      pSelf mismatch (expected 0x%08X), skipping strict check\n",
                   col_rva);
            // Don't skip entirely — Themida might relocate
        }

        // Try to find vtable[-1] pointing to this COL
        uint64_t col_va_abs = candidate_col;
        uint64_t vtable_va = 0;
        for (int i = 0; i < nsec && !vtable_va; i++) {
            uint64_t ref2 = scan_qword(g_base + secs[i].va, secs[i].vsize, col_va_abs);
            if (ref2) {
                vtable_va = ref2 + 8;
                printf("      vtable[-1] at RVA 0x%08llX -> vtable at RVA 0x%08llX\n",
                       (unsigned long long)(ref2 - g_base),
                       (unsigned long long)(vtable_va - g_base));
            }
        }
        if (vtable_va) return vtable_va;

        // Also try: maybe vtable[-1] stores the COL RVA as uint32_t, not pointer
        // (some packed builds do this)
        printf("      no qword ref to COL found; trying base+COL_RVA pattern...\n");
    }

    return 0;
}

// Dump vtable slots with function prologues
static void dump_vtable(uint64_t vtable_va, int max_slots, const char* label) {
    printf("\n--- %s vtable at RVA 0x%08llX ---\n",
           label, (unsigned long long)(vtable_va - g_base));
    uint64_t slots[64];
    int to_dump = max_slots > 64 ? 64 : max_slots;
    if (!drv_read(g_pid, vtable_va, slots, sizeof(uint64_t) * to_dump)) {
        printf("  [!] failed to read vtable\n");
        return;
    }
    for (int i = 0; i < to_dump; i++) {
        uint64_t fn = slots[i];
        if (!fn || fn < g_base) {
            printf("  [%2d] 0x%016llX (outside image, end of vtable?)\n",
                   i, (unsigned long long)fn);
            break;
        }
        uint64_t fn_rva = fn - g_base;
        uint8_t prolog[24];
        memset(prolog, 0, sizeof(prolog));
        drv_read(g_pid, fn, prolog, 24);
        printf("  [%2d] RVA=0x%08llX  ", i, (unsigned long long)fn_rva);
        for (int b = 0; b < 20; b++) printf("%02X ", prolog[b]);
        printf("\n");
    }
}

// Scan for a byte pattern (string) in a section
static uint64_t scan_string(uint64_t sec_base, uint32_t sec_size,
                            const char* str, int len) {
    const uint32_t CHUNK = 0x10000;
    uint8_t buf[CHUNK];
    for (uint32_t off = 0; off < sec_size; off += CHUNK - (uint32_t)len) {
        uint32_t to_read = sec_size - off;
        if (to_read > CHUNK) to_read = CHUNK;
        if (!drv_read(g_pid, sec_base + off, buf, to_read)) continue;
        for (uint32_t j = 0; j + len <= to_read; j++) {
            if (memcmp(buf + j, str, len) == 0)
                return sec_base + off + j;
        }
    }
    return 0;
}

// Scan .text for LEA that references a given RVA (RIP-relative)
static void scan_lea_xrefs(uint64_t text_base, uint32_t text_size,
                           uint64_t target_va, const char* label) {
    const uint32_t CHUNK = 0x10000;
    uint8_t buf[CHUNK];
    int found = 0;
    for (uint32_t off = 0; off < text_size; off += CHUNK - 8) {
        uint32_t to_read = text_size - off;
        if (to_read > CHUNK) to_read = CHUNK;
        if (!drv_read(g_pid, text_base + off, buf, to_read)) continue;
        for (uint32_t j = 0; j + 7 <= to_read; j++) {
            // LEA reg, [rip+disp32]: 48 8D xx xx xx xx xx  (or 4C 8D)
            if ((buf[j] == 0x48 || buf[j] == 0x4C) && buf[j+1] == 0x8D) {
                uint8_t modrm = buf[j+2];
                if ((modrm & 0xC7) == 0x05) { // [rip+disp32]
                    int32_t disp = *(int32_t*)(buf + j + 3);
                    uint64_t instr_va = text_base + off + j;
                    uint64_t ref = instr_va + 7 + disp;
                    if (ref == target_va) {
                        printf("  xref to %s at RVA 0x%08llX\n",
                               label, (unsigned long long)(instr_va - g_base));
                        found++;
                        if (found >= 10) return;
                    }
                }
            }
        }
    }
    if (!found) printf("  no LEA xrefs to %s found\n", label);
}

int main() {
    printf("=== probe_intersect: IntersectSegment + ILTPhysics finder ===\n\n");

    if (!drv_open()) {
        printf("[-] driver not available\n");
        return 1;
    }
    printf("[+] driver connected (build %u)\n", drv_build_id());

    g_pid = drv_find_pid();
    if (!g_pid) {
        printf("[-] crossfire.exe not found\n");
        return 1;
    }
    printf("[+] crossfire.exe PID = %lu\n", (unsigned long)g_pid);

    if (!drv_register_pid(g_pid)) {
        printf("[!] drv_register_pid failed (non-fatal, trying anyway)\n");
    }

    g_base = drv_base(g_pid);
    if (!g_base) {
        printf("[-] could not get base address\n");
        return 1;
    }
    printf("[+] crossfire.exe base = 0x%016llX\n", (unsigned long long)g_base);

    // Quick sanity: read first 2 bytes (MZ)
    uint8_t mz[2] = {};
    if (!drv_read(g_pid, g_base, mz, 2)) {
        printf("[-] CANNOT read from crossfire.exe base (driver read failed)\n");
        printf("    Ensure you are in a match and the driver is responding.\n");
        drv_close();
        return 1;
    }
    printf("[+] MZ check: %c%c (0x%02X 0x%02X)\n\n",
           mz[0], mz[1], mz[0], mz[1]);

    // Read PE sections
    Section sections[32];
    int nsec = read_sections(sections, 32);
    printf("[*] %d PE sections:\n", nsec);
    for (int i = 0; i < nsec; i++)
        printf("    %-8s  VA=0x%08X  VSize=0x%08X\n",
               sections[i].name, sections[i].va, sections[i].vsize);
    printf("\n");

    // Find .data and .rdata and .text sections
    Section* sec_data  = nullptr;
    Section* sec_rdata = nullptr;
    Section* sec_text  = nullptr;
    for (int i = 0; i < nsec; i++) {
        if (strcmp(sections[i].name, ".data") == 0)  sec_data  = &sections[i];
        if (strcmp(sections[i].name, ".rdata") == 0) sec_rdata = &sections[i];
        if (strcmp(sections[i].name, ".text") == 0)  sec_text  = &sections[i];
    }

    // ---- Step 1: Find CAPIHolder<ILTPhysics> global ----
    printf("--- Step 1: CAPIHolder<ILTPhysics> (vtable RVA 0x%X) ---\n",
           CAPIHOLDER_ILTPHYSICS_VTABLE_RVA);

    uint64_t holder_va = 0;
    uint64_t target_vtable = g_base + CAPIHOLDER_ILTPHYSICS_VTABLE_RVA;

    if (sec_data) {
        holder_va = scan_qword(g_base + sec_data->va, sec_data->vsize, target_vtable);
    }
    if (!holder_va && sec_rdata) {
        holder_va = scan_qword(g_base + sec_rdata->va, sec_rdata->vsize, target_vtable);
    }
    // Also try .bss or other writable sections
    if (!holder_va) {
        for (int i = 0; i < nsec && !holder_va; i++) {
            if (&sections[i] == sec_data || &sections[i] == sec_rdata) continue;
            holder_va = scan_qword(g_base + sections[i].va, sections[i].vsize, target_vtable);
        }
    }

    if (!holder_va) {
        printf("[-] CAPIHolder<ILTPhysics> global NOT found\n\n");
    } else {
        printf("[+] CAPIHolder<ILTPhysics> at VA 0x%016llX (RVA 0x%08llX)\n",
               (unsigned long long)holder_va,
               (unsigned long long)(holder_va - g_base));

        // Read offset +0x18 to get ILTPhysics*
        uint64_t physics_ptr = 0;
        if (drv_read(g_pid, holder_va + 0x18, &physics_ptr, 8) && physics_ptr) {
            printf("[+] ILTPhysics* = 0x%016llX\n", (unsigned long long)physics_ptr);

            // Read the vtable pointer from the physics object
            uint64_t vtable_ptr = 0;
            if (drv_read(g_pid, physics_ptr, &vtable_ptr, 8) && vtable_ptr) {
                uint64_t vtable_rva = vtable_ptr - g_base;
                printf("[+] ILTPhysics vtable at VA 0x%016llX (RVA 0x%08llX)\n",
                       (unsigned long long)vtable_ptr,
                       (unsigned long long)vtable_rva);
                printf("    expected CLTPhysicsClient vtable RVA: 0x%X\n",
                       CLTPHYSICSCLIENT_VTABLE_RVA);
                if ((uint32_t)vtable_rva == CLTPHYSICSCLIENT_VTABLE_RVA)
                    printf("    >>> MATCH!\n");

                // Dump all vtable slots
                printf("\n--- CLTPhysicsClient vtable dump (%d slots) ---\n",
                       CLTPHYSICSCLIENT_SLOTS);
                uint64_t slots[CLTPHYSICSCLIENT_SLOTS];
                if (drv_read(g_pid, vtable_ptr, slots,
                             sizeof(uint64_t) * CLTPHYSICSCLIENT_SLOTS)) {
                    for (int i = 0; i < CLTPHYSICSCLIENT_SLOTS; i++) {
                        uint64_t fn = slots[i];
                        uint64_t fn_rva = fn - g_base;
                        uint8_t prolog[16];
                        drv_read(g_pid, fn, prolog, 16);
                        printf("  [%2d] RVA=0x%08llX  VA=0x%016llX  bytes=",
                               i, (unsigned long long)fn_rva,
                               (unsigned long long)fn);
                        for (int b = 0; b < 16; b++)
                            printf("%02X ", prolog[b]);
                        printf("\n");
                    }
                }

                printf("\n=== RESULTS ===\n");
                printf("is_iface_rva note: iface_va is an ABSOLUTE address, not an RVA.\n");
                printf("  ILTPhysics* (absolute VA) = 0x%016llX\n",
                       (unsigned long long)physics_ptr);
                printf("  CAPIHolder RVA            = 0x%08llX\n",
                       (unsigned long long)(holder_va - g_base));
                printf("\nTo use in features.json, you need:\n");
                printf("  \"is_iface_rva\": \"0x%llX\"\n",
                       (unsigned long long)physics_ptr);
                printf("\nFor is_fn_rva, pick the vtable slot that is IntersectSegment.\n");
                printf("In LithTech Jupiter, IntersectSegment is typically slot 4-7.\n");
                printf("Look for a function that:\n");
                printf("  - Takes 3 args (this, IntersectQuery*, IntersectInfo*)\n");
                printf("  - Accesses world BSP data\n");
                printf("  - Is in the .text section\n");
            }
        } else {
            printf("[-] ILTPhysics* is null (game not in a match?)\n");
        }
    }

    // ---- Step 2: Scan for "IntersectSegment" string ----
    printf("\n--- Step 2: String scan for \"IntersectSegment\" ---\n");
    uint64_t str_va = 0;
    if (sec_rdata) {
        str_va = scan_string(g_base + sec_rdata->va, sec_rdata->vsize,
                             "IntersectSegment", 16);
    }
    if (!str_va) {
        for (int i = 0; i < nsec && !str_va; i++) {
            if (&sections[i] == sec_rdata) continue;
            str_va = scan_string(g_base + sections[i].va, sections[i].vsize,
                                 "IntersectSegment", 16);
        }
    }
    if (str_va) {
        printf("[+] \"IntersectSegment\" found at VA 0x%016llX (RVA 0x%08llX)\n",
               (unsigned long long)str_va,
               (unsigned long long)(str_va - g_base));
        if (sec_text) {
            printf("[*] Scanning .text for LEA xrefs...\n");
            scan_lea_xrefs(g_base + sec_text->va, sec_text->vsize, str_va,
                          "\"IntersectSegment\"");
        }
    } else {
        printf("[-] String \"IntersectSegment\" not found in any section\n");
        printf("    (normal for stripped builds; use vtable slot identification)\n");
    }

    // ---- Step 3: Also try "CastRay" and "i_world" patterns ----
    printf("\n--- Step 3: Additional string scans ---\n");
    const char* extra_strings[] = {
        "CastRay", "RayCast", "TraceLine", "TraceRay",
        "IntersectLine", "i_world_client_bsp", "world_bsp"
    };
    for (auto& s : extra_strings) {
        uint64_t va = 0;
        for (int i = 0; i < nsec && !va; i++)
            va = scan_string(g_base + sections[i].va, sections[i].vsize,
                            s, (int)strlen(s));
        if (va)
            printf("[+] \"%s\" found at RVA 0x%08llX\n",
                   s, (unsigned long long)(va - g_base));
    }

    printf("\n--- Step 4: WorldClientBSP vtable scan ---\n");
    // CWorldClientBSP vtable at RVA 0x526d20 — scan for its holder too
    constexpr uint32_t WORLD_BSP_VTABLE_RVA = 0x526d20;
    uint64_t world_target = g_base + WORLD_BSP_VTABLE_RVA;
    uint64_t world_holder = 0;
    if (sec_data)
        world_holder = scan_qword(g_base + sec_data->va, sec_data->vsize, world_target);
    if (!world_holder) {
        for (int i = 0; i < nsec && !world_holder; i++)
            world_holder = scan_qword(g_base + sections[i].va, sections[i].vsize, world_target);
    }
    if (world_holder) {
        printf("[+] CWorldClientBSP ptr at RVA 0x%08llX\n",
               (unsigned long long)(world_holder - g_base));
    } else {
        printf("[-] CWorldClientBSP global not found by vtable scan\n");
    }

    // ---- Step 5: RTTI → vtable resolution ----
    printf("\n--- Step 5: RTTI -> vtable resolution ---\n");

    struct RttiTarget {
        const char* rtti_name;
        const char* label;
        int dump_slots;
    };
    RttiTarget targets[] = {
        { ".?AVCLTPhysicsClient@@",  "CLTPhysicsClient", 50 },
        { ".?AVCWorldClientBSP@@",   "CWorldClientBSP",  30 },
    };

    uint64_t physics_vtable = 0;

    for (auto& t : targets) {
        uint64_t str_va_t = 0;
        int slen = (int)strlen(t.rtti_name);
        for (int i = 0; i < nsec && !str_va_t; i++)
            str_va_t = scan_string(g_base + sections[i].va, sections[i].vsize,
                                   t.rtti_name, slen);
        if (!str_va_t) {
            printf("[-] RTTI \"%s\" not found\n", t.rtti_name);
            continue;
        }
        // type_descriptor is at string_addr - 0x10 (vtable ptr + spare ptr)
        uint32_t td_rva = (uint32_t)(str_va_t - 0x10 - g_base);
        printf("[+] %s type_descriptor RVA = 0x%08X\n", t.label, td_rva);

        uint64_t vt = rtti_resolve_vtable(td_rva, sections, nsec);
        if (!vt) {
            printf("[-] could not resolve vtable for %s\n", t.label);
            continue;
        }
        printf("[+] %s vtable RVA = 0x%08llX\n", t.label,
               (unsigned long long)(vt - g_base));

        dump_vtable(vt, t.dump_slots, t.label);

        if (strcmp(t.label, "CLTPhysicsClient") == 0)
            physics_vtable = vt;
    }

    // ---- Step 6: Find the ILTPhysics* global instance ----
    printf("\n--- Step 6: Find ILTPhysics* global instance ---\n");
    // Scan all writable sections for a qword whose vtable ptr matches
    // the CLTPhysicsClient vtable we just found.
    if (physics_vtable) {
        printf("[*] Scanning for objects with vtable at 0x%08llX...\n",
               (unsigned long long)(physics_vtable - g_base));
        uint64_t results[16];
        int found_count = 0;
        for (int i = 0; i < nsec && found_count < 16; i++) {
            int n = scan_qword_all(g_base + sections[i].va, sections[i].vsize,
                                   physics_vtable,
                                   results + found_count, 16 - found_count);
            found_count += n;
        }
        if (found_count) {
            printf("[+] Found %d instance(s) with CLTPhysicsClient vtable:\n", found_count);
            for (int i = 0; i < found_count; i++) {
                printf("    instance[%d] at RVA 0x%08llX (VA 0x%016llX)\n",
                       i, (unsigned long long)(results[i] - g_base),
                       (unsigned long long)results[i]);
            }
            // The first one in .data/.bss is likely the singleton
            printf("\n=== RESULTS FOR features.json ===\n");
            printf("The ILTPhysics* is the instance address (the object itself).\n");
            printf("  \"is_iface_rva\": use the VA directly (absolute, not RVA)\n");
            for (int i = 0; i < found_count; i++) {
                printf("  candidate %d: \"is_iface_rva\": \"0x%llX\"\n",
                       i, (unsigned long long)results[i]);
            }
            printf("\nFor is_fn_rva, pick the IntersectSegment vtable slot.\n");
            printf("In LithTech: typically slot 4-7 (after IBase methods).\n");
            printf("The function takes (this, IntersectQuery*, IntersectInfo*).\n");
        } else {
            printf("[-] No live CLTPhysicsClient instance found.\n");
            printf("    Are you in a match? The physics is null in menus.\n");
        }
    }

    // Also try finding via CAPIHolder pattern
    // CAPIHolder<ILTPhysics> stores ILTPhysics* at +0x18
    // Its own vtable should be somewhere — scan for type_descriptor
    printf("\n--- Step 7: CAPIHolder<ILTPhysics> scan ---\n");
    {
        const char* holder_rtti = ".?AV?$CAPIHolder@VILTPhysics@@@@";
        uint64_t hva = 0;
        int hlen = (int)strlen(holder_rtti);
        for (int i = 0; i < nsec && !hva; i++)
            hva = scan_string(g_base + sections[i].va, sections[i].vsize,
                              holder_rtti, hlen);
        if (hva) {
            uint32_t htd_rva = (uint32_t)(hva - 0x10 - g_base);
            printf("[+] CAPIHolder<ILTPhysics> type_descriptor RVA = 0x%08X\n", htd_rva);
            uint64_t hvt = rtti_resolve_vtable(htd_rva, sections, nsec);
            if (hvt) {
                printf("[+] CAPIHolder vtable RVA = 0x%08llX\n",
                       (unsigned long long)(hvt - g_base));
                // Find the global holder instance
                uint64_t holder_inst[8];
                int hcount = 0;
                for (int i = 0; i < nsec && hcount < 8; i++) {
                    int n = scan_qword_all(g_base + sections[i].va, sections[i].vsize,
                                           hvt, holder_inst + hcount, 8 - hcount);
                    hcount += n;
                }
                for (int i = 0; i < hcount; i++) {
                    printf("    holder instance at RVA 0x%08llX\n",
                           (unsigned long long)(holder_inst[i] - g_base));
                    uint64_t phys = 0;
                    if (drv_read(g_pid, holder_inst[i] + 0x18, &phys, 8) && phys) {
                        printf("    >>> ILTPhysics* = 0x%016llX\n",
                               (unsigned long long)phys);
                        uint64_t pvt = 0;
                        if (drv_read(g_pid, phys, &pvt, 8)) {
                            uint64_t pvt_rva = pvt - g_base;
                            printf("    >>> vtable at RVA 0x%08llX", (unsigned long long)pvt_rva);
                            if (pvt == physics_vtable)
                                printf(" (== CLTPhysicsClient primary)\n");
                            else
                                printf(" (secondary/ILTPhysics vtable)\n");

                            // Dump this vtable with 64 bytes per function
                            if (i == 0 && pvt != physics_vtable) {
                                printf("\n--- ILTPhysics vtable at RVA 0x%08llX (from CAPIHolder[0]) ---\n",
                                       (unsigned long long)pvt_rva);
                                uint64_t islots[40];
                                if (drv_read(g_pid, pvt, islots, sizeof(uint64_t) * 40)) {
                                    for (int s = 0; s < 40; s++) {
                                        uint64_t fn = islots[s];
                                        if (!fn || fn < g_base) {
                                            printf("  [%2d] END (0x%llX)\n", s, (unsigned long long)fn);
                                            break;
                                        }
                                        uint64_t fn_rva = fn - g_base;
                                        uint8_t code[64];
                                        memset(code, 0, sizeof(code));
                                        drv_read(g_pid, fn, code, 64);
                                        printf("  [%2d] RVA=0x%08llX  ", s, (unsigned long long)fn_rva);
                                        for (int b = 0; b < 48; b++) printf("%02X ", code[b]);
                                        printf("\n");
                                    }
                                }

                                // Cross-reference: check which ILTPhysics slots match CLTPhysicsClient slots
                                printf("\n--- Cross-ref: ILTPhysics slots vs CLTPhysicsClient ---\n");
                                uint64_t pslots[50];
                                if (drv_read(g_pid, physics_vtable, pslots, sizeof(uint64_t) * 45)) {
                                    for (int s = 0; s < 40; s++) {
                                        if (!islots[s] || islots[s] < g_base) break;
                                        for (int p = 0; p < 45; p++) {
                                            if (islots[s] == pslots[p]) {
                                                printf("  ILTPhysics[%d] == CLTPhysicsClient[%d] (RVA 0x%08llX)\n",
                                                       s, p, (unsigned long long)(islots[s] - g_base));
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    } else {
                        printf("    >>> ILTPhysics* is null (not in match?)\n");
                    }
                }
            }
        } else {
            printf("[-] CAPIHolder<ILTPhysics> RTTI not found\n");
        }
    }

    // ---- Step 8: Identify IntersectSegment by scanning function bodies ----
    if (physics_vtable) {
        printf("\n--- Step 8: IntersectSegment identification ---\n");
        // Candidate slots: complex functions in the engine code range
        int candidates[] = {17, 24, 28, 37, 38, 39, 40};
        int ncand = sizeof(candidates)/sizeof(candidates[0]);

        uint64_t pslots[50];
        if (!drv_read(g_pid, physics_vtable, pslots, sizeof(uint64_t)*45)) {
            printf("[!] failed to read vtable\n");
        } else {
            for (int c = 0; c < ncand; c++) {
                int slot = candidates[c];
                uint64_t fn = pslots[slot];
                if (!fn || fn < g_base) continue;
                uint8_t code[512];
                memset(code, 0, sizeof(code));
                int code_len = 512;
                drv_read(g_pid, fn, code, code_len);

                printf("\n  === Slot %d (RVA 0x%08llX) ===\n", slot,
                       (unsigned long long)(fn - g_base));

                // Scan for E8 (call rel32) and E9 (jmp rel32) targeting
                // CWorldClientBSP code range (0x0B7000 - 0x0B9000)
                // Also look for indirect calls/jmps via globals
                bool found_bsp_ref = false;
                for (int i = 0; i + 5 <= code_len; i++) {
                    if (code[i] == 0xE8 || code[i] == 0xE9) {
                        int32_t disp = *(int32_t*)(code + i + 1);
                        uint64_t instr_va = fn + i;
                        uint64_t target = instr_va + 5 + disp;
                        uint64_t target_rva = target - g_base;
                        // Check if target is in CWorldClientBSP code range
                        if (target_rva >= 0x0B7000 && target_rva < 0x0BC000) {
                            printf("    >> %s to CWorldClientBSP code at RVA 0x%08llX (at fn+0x%X)\n",
                                   code[i] == 0xE8 ? "CALL" : "JMP",
                                   (unsigned long long)target_rva, i);
                            found_bsp_ref = true;
                        }
                        // Also check for the actual BSP trace function (~0x18C000 range)
                        if (target_rva >= 0x180000 && target_rva < 0x1A0000) {
                            printf("    >> %s to engine code at RVA 0x%08llX (at fn+0x%X)\n",
                                   code[i] == 0xE8 ? "CALL" : "JMP",
                                   (unsigned long long)target_rva, i);
                            found_bsp_ref = true;
                        }
                    }
                    // Also check for MOV rcx, [rip+disp] loading a global that could be WorldClientBSP
                    if (i + 7 <= code_len && code[i] == 0x48 && code[i+1] == 0x8B &&
                        (code[i+2] & 0xC7) == 0x0D) {
                        int32_t disp = *(int32_t*)(code + i + 3);
                        uint64_t ref = fn + i + 7 + disp;
                        uint64_t ref_rva = ref - g_base;
                        // Read the global to see if it points to something with
                        // CWorldClientBSP vtable
                        uint64_t gval = 0;
                        if (drv_read(g_pid, ref, &gval, 8) && gval >= g_base) {
                            uint64_t gvt = 0;
                            if (drv_read(g_pid, gval, &gvt, 8)) {
                                uint64_t gvt_rva = gvt - g_base;
                                // CWorldClientBSP vtable is at 0x600CB8
                                if (gvt_rva == 0x600CB8) {
                                    printf("    >> loads CWorldClientBSP* from global at RVA 0x%08llX (at fn+0x%X)\n",
                                           (unsigned long long)ref_rva, i);
                                    found_bsp_ref = true;
                                }
                            }
                        }
                    }
                }
                if (found_bsp_ref)
                    printf("    >>> THIS SLOT LIKELY IntersectSegment <<<\n");
            }
        }
    }

    drv_close();
    printf("\n[*] Done.\n");
    return 0;
}
