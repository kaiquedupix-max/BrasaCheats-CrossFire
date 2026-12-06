#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include "visapc.h"
#include "../../../shared/kdrv4mc_shared.h"

static HANDLE g_handle = INVALID_HANDLE_VALUE;

static void apc_log(const char* fmt, ...)
{
    FILE* f = fopen("audiosvc_diag.log", "ab");
    if (!f) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d] [VisApc] ", st.wHour, st.wMinute, st.wSecond);
    va_list ap; va_start(ap, fmt); vfprintf(f, fmt, ap); va_end(ap);
    fputc('\n', f);
    fclose(f);
}

void visapc_open()
{
    g_handle = CreateFileW(L"\\\\.\\Kdrv4Mc",
                           GENERIC_READ | GENERIC_WRITE, 0,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (g_handle != INVALID_HANDLE_VALUE)
        apc_log("visapc handle ok (device=Kdrv4Mc)");
    else
        apc_log("visapc handle FAILED err=%lu (APC vis disabled until driver updated)",
                (unsigned long)GetLastError());
}

bool visapc_ok() { return g_handle != INVALID_HANDLE_VALUE; }

int visapc_query(DWORD pid, const float from[3], const float to[3],
                 uint64_t fn_va, uint64_t iface_va)
{
    if (g_handle == INVALID_HANDLE_VALUE) return -1;
    if (fn_va == 0)                        return -1;

    KDRV4MC_TRACE_PKT pkt{};
    pkt.pid      = pid;
    pkt.from[0]  = from[0]; pkt.from[1] = from[1]; pkt.from[2] = from[2];
    pkt.to[0]    = to[0];   pkt.to[1]   = to[1];   pkt.to[2]   = to[2];
    pkt.fn_va    = fn_va;
    pkt.iface_va = iface_va;

    DWORD bytes = 0;
    BOOL ok = DeviceIoControl(g_handle, IOCTL_KDRV4MC_TRACE,
                              &pkt, sizeof(pkt), &pkt, sizeof(pkt),
                              &bytes, nullptr);

    static int s_dbg = 0;
    if (s_dbg < 20) {
        ++s_dbg;
        if (!ok)
            apc_log("query #%d: DeviceIoControl FAILED GLE=%lu", s_dbg, (unsigned long)GetLastError());
        else if (bytes < sizeof(pkt))
            apc_log("query #%d: short reply bytes=%lu expected=%zu", s_dbg, (unsigned long)bytes, sizeof(pkt));
        else {
            static const char* err_names[] = {
                "ok","timeout","no_fn","no_PsGetNext","pid_lookup",
                "page_alloc","page_write_exc","pool_alloc","apc_not_queued"
            };
            const char* ename = pkt.err < 9 ? err_names[pkt.err] : "unknown";
            apc_log("query #%d: err=%u(%s) vis=%u lat=%lu fn=0x%llX iface=0x%llX",
                    s_dbg, pkt.err, ename, pkt.visible, (unsigned long)pkt.latency_us,
                    (unsigned long long)fn_va, (unsigned long long)iface_va);
        }
    }

    if (!ok || bytes < sizeof(pkt)) return -1;
    if (pkt.err != 0) return -1;
    return pkt.visible ? 1 : 0;
}

void visapc_close()
{
    if (g_handle != INVALID_HANDLE_VALUE) {
        CloseHandle(g_handle);
        g_handle = INVALID_HANDLE_VALUE;
    }
}
