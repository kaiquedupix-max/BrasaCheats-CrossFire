#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include "drv.h"
#include "game.h"
#include "reader.h"

int main()
{
    if (!drv_open()) {
        puts("ERROR: no compatible already-loaded Kdrv4 device.");
        return 1;
    }
    printf("driver_build=%lu\n", drv_build_id());

    const DWORD pid = drv_find_pid();
    if (!pid) {
        puts("ERROR: CrossFire process not found.");
        drv_close();
        return 2;
    }
    printf("pid=%lu\n", pid);

    GameData gd{};
    if (!game_connect(pid, &gd)) {
        puts("ERROR: driver registration or image-base query failed.");
        drv_close();
        return 3;
    }

    printf("base=0x%llX profile=%d modules=%d shell=0x%llX drawprim=0x%llX\n",
           (unsigned long long)gd.base, gd.profile, gd.modules,
           (unsigned long long)gd.shell, (unsigned long long)gd.drawprim);

    const uint64_t image_base = gd.base;
    uint64_t client_instance = 0;
    uint64_t active_camera = 0;
    uint64_t legacy_client = 0;
    drv_read_u64(pid, image_base + 0x0118FB10, &client_instance);
    drv_read_u64(pid, image_base + 0x0118E038, &active_camera);
    drv_read_u64(pid, image_base + 0x000726B18, &legacy_client);
    printf("sdk_probe client_global=0x%llX active_camera=0x%llX legacy_ILTClient=0x%llX\n",
           (unsigned long long)client_instance,
           (unsigned long long)active_camera,
           (unsigned long long)legacy_client);

    float matrix[16]{};
    float projection[16]{};
    if (drv_read(pid, image_base + 0x011C9F5C, matrix, sizeof(matrix))) {
        printf("camera_to_world:");
        for (int i = 0; i < 16; ++i) printf(" %.4f", matrix[i]);
        putchar('\n');
    } else {
        puts("camera_to_world: read failed");
    }
    if (drv_read(pid, image_base + 0x011CA01C, projection, sizeof(projection))) {
        printf("projection m0=%.4f m5=%.4f m11=%.4f m14=%.4f\n",
               projection[0], projection[5], projection[11], projection[14]);
    } else {
        puts("projection: read failed");
    }

    if (active_camera > 0x10000ULL && active_camera < 0x00007FFFFFFFFFFFULL) {
        uint8_t camera[0xD0]{};
        if (drv_read(pid, active_camera, camera, sizeof(camera))) {
            float fov_x = 0.0f, fov_y = 0.0f, px = 0.0f, py = 0.0f, pz = 0.0f;
            memcpy(&fov_x, camera + 0xB4, 4);
            memcpy(&fov_y, camera + 0xB8, 4);
            memcpy(&px, camera + 0xBC, 4);
            memcpy(&py, camera + 0xC0, 4);
            memcpy(&pz, camera + 0xC4, 4);
            printf("camera_object fov=(%.4f,%.4f) pos=(%.2f,%.2f,%.2f)\n",
                   fov_x, fov_y, px, py, pz);
        } else {
            puts("camera_object: read failed");
        }
    }

    KDRV_MODULE modules[KDRV_MAX_MODULES]{};
    const int module_count = drv_modules(pid, modules, KDRV_MAX_MODULES);
    puts("=== relevant modules ===");
    for (int i = 0; i < module_count && i < KDRV_MAX_MODULES; ++i) {
        if (strstr(modules[i].name, "hell") || strstr(modules[i].name, "HELL") ||
            strstr(modules[i].name, "crossfire") || strstr(modules[i].name, "CrossFire")) {
            printf("%s base=0x%llX size=0x%X\n", modules[i].name,
                   (unsigned long long)modules[i].base, modules[i].size);
        }
    }

    uint8_t pe[0x1000]{};
    if (drv_read(pid, image_base, pe, sizeof(pe)) &&
        pe[0] == 'M' && pe[1] == 'Z') {
        int32_t peoff = 0;
        memcpy(&peoff, pe + 0x3C, sizeof(peoff));
        if (peoff >= 0x40 && peoff <= 0xF00 &&
            pe[peoff] == 'P' && pe[peoff + 1] == 'E') {
            uint16_t section_count = 0, optional_size = 0;
            memcpy(&section_count, pe + peoff + 6, sizeof(section_count));
            memcpy(&optional_size, pe + peoff + 20, sizeof(optional_size));
            printf("=== PE sections (%u) ===\n", section_count);
            const size_t table = (size_t)peoff + 24 + optional_size;
            for (uint16_t i = 0; i < section_count; ++i) {
                const size_t at = table + (size_t)i * 40;
                if (at + 40 > sizeof(pe)) break;
                char name[9]{};
                memcpy(name, pe + at, 8);
                uint32_t virtual_size = 0, rva = 0, raw_size = 0, flags = 0;
                memcpy(&virtual_size, pe + at + 8, 4);
                memcpy(&rva, pe + at + 12, 4);
                memcpy(&raw_size, pe + at + 16, 4);
                memcpy(&flags, pe + at + 36, 4);
                printf("section[%u] '%s' rva=0x%X vsize=0x%X raw=0x%X flags=0x%08X\n",
                       i, name, rva, virtual_size, raw_size, flags);
            }
        }
    }

    reader_request_scan();
    reader_run_scan(pid, &gd);
    char report[16384]{};
    reader_scan_copy(report, sizeof(report));
    puts("=== resolution report ===");
    puts(report[0] ? report : "(empty)");

    uint64_t shell_candidate = 0;
    const char* shell_line = strstr(report, "legacy candidates: shell=0x");
    if (shell_line) {
        unsigned long long parsed = 0;
        if (sscanf(shell_line, "legacy candidates: shell=0x%llX", &parsed) == 1)
            shell_candidate = (uint64_t)parsed;
    }
    if (shell_candidate > 0x10000ULL &&
        shell_candidate < 0x00007FFFFFFFFFFFULL) {
        uint64_t indirect_shell = 0;
        uint64_t indirect_vtable = 0;
        if (drv_read_u64(pid, shell_candidate, &indirect_shell) &&
            indirect_shell > 0x10000ULL &&
            indirect_shell < 0x00007FFFFFFFFFFFULL &&
            drv_read_u64(pid, indirect_shell, &indirect_vtable) &&
            indirect_vtable >= 0x04442EC0ULL) {
            const uint64_t shell_base = indirect_vtable - 0x04442EC0ULL;
            uint8_t shell_pe[0x1000]{};
            uint32_t shell_image_size = 0;
            if (drv_read(pid, shell_base, shell_pe, sizeof(shell_pe)) &&
                shell_pe[0] == 'M' && shell_pe[1] == 'Z') {
                int32_t shell_peoff = 0;
                memcpy(&shell_peoff, shell_pe + 0x3C, 4);
                if (shell_peoff >= 0x40 && shell_peoff <= 0xF00 &&
                    shell_pe[shell_peoff] == 'P' && shell_pe[shell_peoff + 1] == 'E')
                    memcpy(&shell_image_size, shell_pe + shell_peoff + 0x50, 4);
            }
            uint64_t shell_global = 0, shell_static = 0, static_vtable = 0;
            drv_read_u64(pid, shell_base + 0x05450040, &shell_global);
            drv_read_u64(pid, shell_base + 0x05B1EF20, &static_vtable);
            drv_read_u64(pid, shell_base + 0x05B1EF20, &shell_static);
            printf("indirect_shell global=0x%llX instance=0x%llX vt=0x%llX "
                   "derived_base=0x%llX image_size=0x%X g_pShell=0x%llX "
                   "static_vt=0x%llX\n",
                   (unsigned long long)shell_candidate,
                   (unsigned long long)indirect_shell,
                   (unsigned long long)indirect_vtable,
                   (unsigned long long)shell_base, shell_image_size,
                   (unsigned long long)shell_global,
                   (unsigned long long)static_vtable);
            (void)shell_static;
            uint8_t sdk_shell[0x700]{};
            if (drv_read(pid, indirect_shell, sdk_shell, sizeof(sdk_shell))) {
                char map[32]{};
                memcpy(map, sdk_shell + 0x108, sizeof(map) - 1);
                for (char& ch : map)
                    if ((unsigned char)ch < 0x20 || (unsigned char)ch > 0x7E) ch = 0;
                printf("  sdk_shell map='%s' local_byte=%u local_fallback=%d\n",
                       map, (unsigned)sdk_shell[0x6FE],
                       *(int32_t*)(sdk_shell + 0x6E8));
                for (int slot = 0, shown = 0; slot < 31 && shown < 8; ++slot) {
                    uint64_t player = 0, vt = 0;
                    memcpy(&player, sdk_shell + 0x10 + slot * 8, 8);
                    if (player <= 0x10000ULL ||
                        player >= 0x00007FFFFFFFFFFFULL) continue;
                    drv_read_u64(pid, player, &vt);
                    printf("  sdk_slot=%d player=0x%llX vt=0x%llX\n",
                           slot, (unsigned long long)player,
                           (unsigned long long)vt);
                    ++shown;
                }
            }
        }

        uint8_t sh[0x700]{};
        if (drv_read(pid, shell_candidate, sh, sizeof(sh))) {
            uint64_t shell_vtable = 0;
            int32_t old_local = 0, old_health = 0, old_ingame = 0;
            int32_t sdk_fallback = 0;
            uint8_t sdk_local = 0;
            memcpy(&shell_vtable, sh, 8);
            memcpy(&old_health, sh + 0x2DC, 4);
            memcpy(&old_local, sh + 0x4DC, 4);
            memcpy(&old_ingame, sh + 0x4F4, 4);
            memcpy(&sdk_fallback, sh + 0x6E8, 4);
            sdk_local = sh[0x6FE];
            char map[32]{};
            memcpy(map, sh + 0x108, sizeof(map) - 1);
            for (char& ch : map)
                if ((unsigned char)ch < 0x20 || (unsigned char)ch > 0x7E) ch = 0;
            printf("shell_probe addr=0x%llX vt=0x%llX old(local=%d hp=%d ingame=%d) "
                   "sdk(map='%s' local_byte=%u local_fallback=%d)\n",
                   (unsigned long long)shell_candidate,
                   (unsigned long long)shell_vtable, old_local, old_health,
                   old_ingame, map, (unsigned)sdk_local, sdk_fallback);
            for (int slot = 0, shown = 0; slot < 31 && shown < 8; ++slot) {
                uint64_t player = 0;
                memcpy(&player, sh + 0x10 + slot * 8, 8);
                if (player <= 0x10000ULL || player >= 0x00007FFFFFFFFFFFULL)
                    continue;
                uint64_t vt = 0, old_object = 0, object_vt = 0;
                drv_read_u64(pid, player, &vt);
                drv_read_u64(pid, player + 8, &old_object);
                if (old_object > 0x10000ULL &&
                    old_object < 0x00007FFFFFFFFFFFULL)
                    drv_read_u64(pid, old_object, &object_vt);
                printf("  slot=%d player=0x%llX vt=0x%llX old_obj=0x%llX obj_vt=0x%llX\n",
                       slot, (unsigned long long)player, (unsigned long long)vt,
                       (unsigned long long)old_object, (unsigned long long)object_vt);
                ++shown;
            }
        }
    }

    game_read(pid, &gd, 72.0f);
    printf("=== frame ===\n"
           "in_game=%d camera_ok=%d entities_ok=%d count=%d local=%d "
           "team=%d hp=%d viewport=%dx%d fov=%.1fx%.1f read_fail=%u\n",
           gd.in_game ? 1 : 0, gd.camera_ok ? 1 : 0,
           gd.entities_ok ? 1 : 0, gd.count, gd.local_slot,
           gd.local_team, gd.local_health, gd.cam.vp_w, gd.cam.vp_h,
           gd.cam.fov_x_deg, gd.cam.fov_y_deg, gd.read_fail);
    for (int i = 0; i < gd.count; ++i) {
        const Player& p = gd.players[i];
        printf("player[%d] slot=%d id=%d team=%d hp=%d name=%s "
               "feet=(%.2f,%.2f,%.2f) head=(%.2f,%.2f,%.2f)\n",
               i, p.slot, p.client_id, p.team, p.health, p.name,
               p.feet.x, p.feet.y, p.feet.z,
               p.head.x, p.head.y, p.head.z);
    }

    drv_close();
    return 0;
}
