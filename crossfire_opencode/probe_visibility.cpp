// Read-only, operator-labeled visibility probe.
//
// The probe records camera-frustum state and two unvalidated CharFX byte
// candidates next to a human-supplied visual label. It never interprets either
// candidate as truth and does not write target memory.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "drv.h"
#include "game.h"
#include "reader.h"
#include "vischeck.h"

static constexpr uint64_t kCandidateAOffset = 0x1D0CC;
static constexpr uint64_t kCandidateBOffset = 0x1D0D0;

static bool read_candidate(DWORD pid, const Player& player, uint64_t offset,
                           int* value)
{
    uint8_t byte = 0;
    if (!player.fx || !drv_read(pid, player.fx + offset, &byte, sizeof(byte)))
        return false;
    *value = byte;
    return true;
}

static void csv_text(FILE* file, const char* text)
{
    fputc('"', file);
    for (const char* p = text ? text : ""; *p; ++p) {
        if (*p == '"') fputc('"', file);
        fputc(*p, file);
    }
    fputc('"', file);
}

static const Player* find_player(const GameData& gd, int slot, int client_id)
{
    for (int i = 0; i < gd.count; ++i) {
        const Player& player = gd.players[i];
        if (player.valid && !player.is_local &&
            player.slot == slot && player.client_id == client_id)
            return &player;
    }
    return nullptr;
}

static void print_players(const GameData& gd)
{
    printf("seq=%u map='%s' players=%d camera=%s\n",
           gd.seq, gd.map_name, gd.count, gd.cam.valid ? "valid" : "invalid");
    for (int i = 0; i < gd.count; ++i) {
        const Player& p = gd.players[i];
        if (!p.valid || p.is_local || p.dead) continue;
        printf("  slot=%2d client=%2d team=%d frustum=%d dist=%.0f name='%s'\n",
               p.slot, p.client_id, p.team,
               vis_camera_frustum(p, gd.cam) ? 1 : 0, p.dist, p.name);
    }
}

int main(int argc, char** argv)
{
    const char* csv_path = argc > 1 ? argv[1] : "visibility_labels.csv";
    DWORD pid = argc > 2 ? (DWORD)strtoul(argv[2], nullptr, 0) : 0;
    FILE* csv = nullptr;

    if (!drv_open()) {
        fprintf(stderr, "driver open failed\n");
        return 1;
    }
    if (!pid) pid = drv_find_pid();
    if (!pid || !drv_register_pid(pid)) {
        fprintf(stderr, "CrossFire PID not found or driver registration failed\n");
        drv_close();
        return 1;
    }

    GameData gd{};
    if (!game_connect(pid, &gd)) {
        fprintf(stderr, "game_connect failed\n");
        drv_close();
        return 1;
    }

    csv = fopen(csv_path, "a+");
    if (!csv) {
        fprintf(stderr, "cannot open CSV: %s\n", csv_path);
        drv_close();
        return 1;
    }
    fseek(csv, 0, SEEK_END);
    if (ftell(csv) == 0) {
        fprintf(csv, "local_time,seq,map,slot,client_id,team,distance,"
                     "camera_frustum,label,candidate_a_read,candidate_a,"
                     "candidate_b_read,candidate_b\n");
        fflush(csv);
    }

    printf("Labels: <slot> v=visually clear, o=on-screen but world-occluded, "
           "f=outside frustum, u=uncertain, s=skip; q=quit.\n");
    printf("Candidate bytes are diagnostic only. Discard samples if the target "
           "or visual state changed while entering the label.\n");

    char line[128]{};
    while (true) {
        if (!game_read(pid, &gd, 72.0f) || !gd.in_game || !gd.cam.valid) {
            printf("waiting for an in-game camera...\n");
            Sleep(500);
            continue;
        }

        print_players(gd);
        printf("label> ");
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin)) break;
        if (line[0] == 'q' || line[0] == 'Q') break;

        int slot = -1;
        char label_code = 0;
        if (sscanf_s(line, "%d %c", &slot, &label_code, (unsigned)sizeof(label_code)) != 2) {
            printf("enter: <slot> v|o|f|u|s, or q\n");
            continue;
        }
        if (label_code == 's' || label_code == 'S') continue;
        if (label_code >= 'A' && label_code <= 'Z')
            label_code = (char)(label_code - 'A' + 'a');
        if (label_code != 'v' && label_code != 'o' &&
            label_code != 'f' && label_code != 'u') {
            printf("unknown label code\n");
            continue;
        }

        const Player* displayed = nullptr;
        for (int i = 0; i < gd.count; ++i) {
            if (gd.players[i].valid && !gd.players[i].is_local &&
                gd.players[i].slot == slot && !gd.players[i].dead) {
                displayed = &gd.players[i];
                break;
            }
        }
        if (!displayed) {
            printf("slot not present in displayed sample\n");
            continue;
        }
        const int client_id = displayed->client_id;

        // Re-read after the operator submits the label and require the same
        // slot/client identity before recording the nearest available sample.
        if (!game_read(pid, &gd, 72.0f) || !gd.in_game || !gd.cam.valid) {
            printf("fresh sample unavailable; label discarded\n");
            continue;
        }
        const Player* player = find_player(gd, slot, client_id);
        if (!player) {
            printf("target identity changed; label discarded\n");
            continue;
        }

        const bool frustum = vis_camera_frustum(*player, gd.cam);
        if ((label_code == 'v' || label_code == 'o') && !frustum) {
            printf("label conflicts with the fresh frustum result; use f or u, "
                   "or re-sample\n");
            continue;
        }
        if (label_code == 'f' && frustum) {
            printf("fresh sample is inside the frustum; use v, o, or u\n");
            continue;
        }

        int candidate_a = -1;
        int candidate_b = -1;
        const bool read_a = read_candidate(pid, *player, kCandidateAOffset, &candidate_a);
        const bool read_b = read_candidate(pid, *player, kCandidateBOffset, &candidate_b);
        const char* label = label_code == 'v' ? "visible" :
                            label_code == 'o' ? "occluded" :
                            label_code == 'f' ? "out_of_frustum" : "uncertain";
        SYSTEMTIME now{};
        GetLocalTime(&now);

        fprintf(csv, "%04u-%02u-%02uT%02u:%02u:%02u.%03u,%u,",
                (unsigned)now.wYear, (unsigned)now.wMonth, (unsigned)now.wDay,
                (unsigned)now.wHour, (unsigned)now.wMinute, (unsigned)now.wSecond,
                (unsigned)now.wMilliseconds, (unsigned)gd.seq);
        csv_text(csv, gd.map_name);
        fprintf(csv, ",%d,%d,%d,%.2f,%d,%s,%d,%d,%d,%d\n",
                player->slot, player->client_id, player->team, player->dist,
                frustum ? 1 : 0, label,
                read_a ? 1 : 0, candidate_a,
                read_b ? 1 : 0, candidate_b);
        fflush(csv);
        printf("recorded slot=%d client=%d label=%s frustum=%d; %s / %s\n",
               slot, client_id, label, frustum ? 1 : 0,
               read_a ? "candidate A read" : "candidate A unreadable",
               read_b ? "candidate B read" : "candidate B unreadable");
    }

    fclose(csv);
    drv_close();
    return 0;
}
