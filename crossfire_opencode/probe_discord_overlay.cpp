// Enumerates Chrome_WidgetWin_1 windows (Discord overlay candidates) and
// checks whether any of them cover the CrossFire game window.
// Run as administrator with CrossFire in focus / in lobby.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <stdio.h>
#pragma comment(lib, "psapi.lib")

static bool rects_intersect(const RECT& a, const RECT& b)
{
    return a.left < b.right && a.right > b.left &&
           a.top  < b.bottom && a.bottom > b.top;
}

static void proc_name(DWORD pid, char* out, int sz)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) { snprintf(out, sz, "<err %lu>", GetLastError()); return; }
    char path[MAX_PATH]{};
    DWORD n = MAX_PATH;
    QueryFullProcessImageNameA(h, 0, path, &n);
    CloseHandle(h);
    const char* slash = strrchr(path, '\\');
    snprintf(out, sz, "%s", slash ? slash + 1 : path);
}

struct EnumCtx {
    HWND  game_hwnd;
    RECT  game_rect;
    int   found;
};

static BOOL CALLBACK enum_cb(HWND hwnd, LPARAM lp)
{
    EnumCtx* ctx = reinterpret_cast<EnumCtx*>(lp);

    char cls[128]{};
    GetClassNameA(hwnd, cls, sizeof(cls));
    if (strcmp(cls, "Chrome_WidgetWin_1") != 0) return TRUE;

    char title[256]{};
    GetWindowTextA(hwnd, title, sizeof(title));

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);

    char pname[MAX_PATH]{};
    proc_name(pid, pname, sizeof(pname));

    RECT r{};
    GetWindowRect(hwnd, &r);

    bool intersects = ctx->game_hwnd &&
                      rects_intersect(r, ctx->game_rect);

    printf("HWND=0x%08llX  cls=Chrome_WidgetWin_1\n",
           (unsigned long long)(ULONG_PTR)hwnd);
    printf("  title   : \"%s\"\n", title);
    printf("  pid     : %lu  (%s)\n", pid, pname);
    printf("  rect    : %ld,%ld -> %ld,%ld  (%ldx%ld)\n",
           r.left, r.top, r.right, r.bottom,
           r.right - r.left, r.bottom - r.top);
    printf("  covers game: %s\n\n", intersects ? "YES <---" : "no");

    ctx->found++;
    return TRUE;
}

static HWND find_cf()
{
    // Try known CrossFire window titles / exe names
    static const char* titles[] = {
        "CrossFire", "CrossFire W", "CrossFire ", nullptr
    };
    for (int i = 0; titles[i]; ++i) {
        HWND h = FindWindowA(nullptr, titles[i]);
        if (h) return h;
    }
    // Fallback: scan processes for CrossFire.exe
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return nullptr;
    PROCESSENTRY32 pe{ sizeof(pe) };
    DWORD cf_pid = 0;
    if (Process32First(snap, &pe)) {
        do {
            if (_stricmp(pe.szExeFile, "CrossFire.exe") == 0) {
                cf_pid = pe.th32ProcessID; break;
            }
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    if (!cf_pid) return nullptr;
    // Find main window of that pid
    struct { DWORD pid; HWND hwnd; } ctx2{ cf_pid, nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<decltype(ctx2)*>(lp);
        DWORD p = 0; GetWindowThreadProcessId(h, &p);
        if (p == c->pid && IsWindowVisible(h)) { c->hwnd = h; return FALSE; }
        return TRUE;
    }, (LPARAM)&ctx2);
    return ctx2.hwnd;
}

int main()
{
    EnumCtx ctx{};
    ctx.game_hwnd = find_cf();

    printf("=== Discord Overlay Probe ===\n");
    if (ctx.game_hwnd) {
        GetWindowRect(ctx.game_hwnd, &ctx.game_rect);
        char t[256]{};
        GetWindowTextA(ctx.game_hwnd, t, sizeof(t));
        printf("Game window : HWND=0x%08llX  title=\"%s\"\n",
               (unsigned long long)(ULONG_PTR)ctx.game_hwnd, t);
        printf("             rect: %ld,%ld -> %ld,%ld\n\n",
               ctx.game_rect.left, ctx.game_rect.top,
               ctx.game_rect.right, ctx.game_rect.bottom);
    } else {
        printf("Game window : NOT FOUND (CrossFire not running?)\n\n");
    }

    printf("--- Chrome_WidgetWin_1 windows ---\n\n");
    EnumWindows(enum_cb, (LPARAM)&ctx);

    if (ctx.found == 0)
        printf("RESULT: zero Chrome_WidgetWin_1 windows found.\n"
               "        Discord overlay is NOT active for CrossFire.\n");
    else
        printf("RESULT: %d window(s) found.\n", ctx.found);

    printf("\nPress Enter to exit...\n");
    getchar();
    return 0;
}
