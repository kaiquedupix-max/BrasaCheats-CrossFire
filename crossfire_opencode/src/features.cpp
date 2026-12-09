#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "features.h"

static const char* FEATURES_FILE = "features.json";

static void set_defaults(Features* f)
{
    f->esp_enabled        = true;
    f->skeleton_enabled   = true;
    f->aimbot_enabled     = true;
    f->triggerbot_enabled = false;
    f->overlay_visible    = false;
    f->esp_hz             = 180;
    f->handle_mode        = HandleMode::None;
    snprintf(f->test_cell, sizeof(f->test_cell), "%s", "A");
    f->menu_auto_open     = false;
    f->esp_visible_only   = false;
    f->aim_visible_only   = false;
    f->visibility_enabled = true;
    f->debug_hud          = true;
    f->capture_exclude    = true;
    f->is_fn_rva          = 0;
    f->is_iface_rva       = 0;
}

// Minimal JSON scanner: find `"key": value` pairs, booleans only.
static bool json_bool(const char* buf, const char* key, bool* out)
{
    char needle[128];
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    const char* p = strstr(buf, needle);
    if (!p) return false;
    p += strlen(needle);
    while (*p == ' ' || *p == '\t' || *p == ':' || *p == ' ') ++p;
    if (strncmp(p, "true", 4) == 0)  { *out = true;  return true; }
    if (strncmp(p, "false", 5) == 0) { *out = false; return true; }
    return false;
}

static bool json_int(const char* buf, const char* key, int* out)
{
    if (!buf || !out) return false;
    char needle[128];
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    const char* p = strstr(buf, needle);
    if (!p) return false;
    p += strlen(needle);
    while (*p == ' ' || *p == '\t' || *p == ':' || *p == '\r' || *p == '\n')
        ++p;
    char* end = nullptr;
    const long value = strtol(p, &end, 10);
    if (end == p || value < 1 || value > 240) return false;
    *out = (int)value;
    return true;
}

static bool json_uint64_hex(const char* buf, const char* key, uint64_t* out)
{
    if (!buf || !out) return false;
    char needle[128];
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    const char* p = strstr(buf, needle);
    if (!p) return false;
    p += strlen(needle);
    while (*p == ' ' || *p == '\t' || *p == ':' || *p == '\r' || *p == '\n') ++p;
    if (*p == '"') ++p;
    char* end = nullptr;
    unsigned long long v = strtoull(p, &end, 0);
    if (end == p) return false;
    *out = (uint64_t)v;
    return true;
}

static bool json_string(const char* buf, const char* key, char* out, size_t cap)
{
    if (!buf || !out || cap < 2) return false;
    char needle[128];
    snprintf(needle, sizeof(needle), "\"%s\"", key);
    const char* p = strstr(buf, needle);
    if (!p) return false;
    p += strlen(needle);
    while (*p == ' ' || *p == '\t' || *p == ':' || *p == '\r' || *p == '\n')
        ++p;
    if (*p++ != '"') return false;
    size_t n = 0;
    while (*p && *p != '"' && n + 1 < cap) {
        if (*p == '\\' && p[1]) ++p;
        out[n++] = *p++;
    }
    if (*p != '"') return false;
    out[n] = 0;
    return true;
}

Features features_load()
{
    Features f;
    set_defaults(&f);

    FILE* fp = fopen(FEATURES_FILE, "r");
    if (!fp) return f;

    char buf[2048] = {};
    fread(buf, 1, sizeof(buf) - 1, fp);
    fclose(fp);

    json_bool(buf, "vis_on",             &f.visibility_enabled);
    if (!json_bool(buf, "esp_on", &f.esp_enabled))
        json_bool(buf, "esp_enabled", &f.esp_enabled);
    json_bool(buf, "skel_on",            &f.skeleton_enabled);
    json_bool(buf, "aim_on",             &f.aimbot_enabled);
    json_bool(buf, "trig_on",            &f.triggerbot_enabled);
    json_bool(buf, "ov_v",               &f.esp_visible_only);
    json_int(buf, "esp_hz",              &f.esp_hz);
    {
        char mode[16]{};
        if (json_string(buf, "handle_mode", mode, sizeof(mode))) {
            if (_stricmp(mode, "vm_read") == 0) f.handle_mode = HandleMode::VmRead;
            else if (_stricmp(mode, "query") == 0) f.handle_mode = HandleMode::Query;
            else if (_stricmp(mode, "none") == 0) f.handle_mode = HandleMode::None;
        }
        char cell[sizeof(f.test_cell)]{};
        if (json_string(buf, "test_cell", cell, sizeof(cell)))
            snprintf(f.test_cell, sizeof(f.test_cell), "%s", cell);
    }
    json_bool(buf, "menu_auto_open",     &f.menu_auto_open);
    {
        bool legacy_visible_only = false;
        if (json_bool(buf, "vis_vo", &legacy_visible_only))
            f.esp_visible_only = f.esp_visible_only || legacy_visible_only;
    }
    json_bool(buf, "aim_vo",             &f.aim_visible_only);
    json_bool(buf, "debug_hud",          &f.debug_hud);
    json_bool(buf, "capture_exclude",    &f.capture_exclude);
    json_uint64_hex(buf, "is_fn_rva",    &f.is_fn_rva);
    json_uint64_hex(buf, "is_iface_rva", &f.is_iface_rva);
    return f;
}

bool features_save_esp_hz(int hz)
{
    if (hz < 1 || hz > 240) return false;

    char input[2048] = {};
    FILE* fp = fopen(FEATURES_FILE, "rb");
    char output[2048] = {};
    int output_length = 0;

    if (!fp) {
        output_length = snprintf(output, sizeof(output),
            "{\n  \"esp_hz\": %d\n}\n", hz);
        if (output_length < 0 ||
            (size_t)output_length >= sizeof(output))
            return false;
    } else {
        const size_t length = fread(input, 1, sizeof(input) - 1, fp);
        const bool read_ok = !ferror(fp);
        fclose(fp);
        if (!read_ok || !length) return false;

        char* key = strstr(input, "\"esp_hz\"");
        if (key) {
            char* value = strchr(key, ':');
            if (!value) return false;
            ++value;
            while (*value == ' ' || *value == '\t' ||
                   *value == '\r' || *value == '\n')
                ++value;
            char* end = value;
            while (*end >= '0' && *end <= '9') ++end;
            if (end == value) return false;

            const size_t prefix = (size_t)(value - input);
            const int number_length = snprintf(
                output, sizeof(output), "%.*s%d%s",
                (int)prefix, input, hz, end);
            if (number_length < 0 ||
                (size_t)number_length >= sizeof(output))
                return false;
            output_length = number_length;
        } else {
            char* close = strrchr(input, '}');
            char* open = strchr(input, '{');
            if (!close || !open || close < open) return false;

            char* last = close;
            while (last > open + 1 &&
                   (last[-1] == ' ' || last[-1] == '\t' ||
                    last[-1] == '\r' || last[-1] == '\n'))
                --last;
            const bool has_members = last > open + 1;
            const size_t prefix = (size_t)(last - input);
            const size_t suffix = strlen(close);
            const int written = snprintf(output, sizeof(output),
                "%.*s%s\n  \"esp_hz\": %d\n%s",
                (int)prefix, input, has_members ? "," : "", hz, close);
            if (written < 0 || (size_t)written >= sizeof(output) ||
                (size_t)written < prefix + suffix)
                return false;
            output_length = written;
        }
    }

    const char* temp_path = "features.json.tmp";
    HANDLE file = CreateFileA(temp_path, GENERIC_WRITE, 0, nullptr,
        CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const DWORD output_bytes = (DWORD)output_length;
    const BOOL ok = WriteFile(file, output, output_bytes, &written, nullptr) &&
                    written == output_bytes && FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok || !MoveFileExA(temp_path, FEATURES_FILE,
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileA(temp_path);
        return false;
    }
    return true;
}

const char* features_handle_mode_name(HandleMode mode)
{
    switch (mode) {
    case HandleMode::Query:  return "query";
    case HandleMode::VmRead: return "vm_read";
    default:                 return "none";
    }
}

DWORD features_handle_mode_rights(HandleMode mode)
{
    switch (mode) {
    case HandleMode::Query:  return PROCESS_QUERY_LIMITED_INFORMATION;
    case HandleMode::VmRead:
        return PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_VM_READ;
    default:                 return 0;
    }
}

void features_poll(Features* out)
{
    static ULONGLONG g_last = 0;
    const ULONGLONG now = GetTickCount64();
    if (now - g_last < 500) return;
    g_last = now;
    *out = features_load();
}
