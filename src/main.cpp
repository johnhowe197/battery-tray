/* BatteryTray — standalone, dependency-free tray icon showing wireless peripheral battery.
 * Protocols implemented directly:
 *   - Logitech HID++ 2.0 (Unifying / Lightspeed receivers)
 *   - Rapoo MT-series 0xBB notification
 *   - Windows Bluetooth DEVPKEY battery (headsets only while connected)
 * Build: clang -O2 -municode -o BatteryTray.exe main.c ...
 * License: none (private use). Protocol facts are public.
 */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <setupapi.h>
#include <initguid.h>
#include <devguid.h>
#include <devpropdef.h>
#include <bluetoothapis.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <math.h>
#include <objidl.h>
#include <gdiplus.h>
using namespace Gdiplus;
#pragma comment(lib, "gdiplus.lib")
#include <wchar.h>

#pragma comment(lib, "hid.lib")
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "bthprops.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")

#define WM_TRAY (WM_APP + 1)
#define TRAY_ID 1
static volatile LONG g_poll_min = 15;      /* scan interval in minutes (settings) */
#define POLL_MS ((ULONGLONG)g_poll_min * 60000ULL)

typedef struct {
    WCHAR name[64];
    int pct;          /* -1 unknown */
    int charging;
    int kind;         /* 0 other, 1 mouse, 2 keyboard, 3 headset, 4 gamepad */
} dev_info;

static dev_info g_devs[8];
static int g_dev_count = 0;
static HWND g_hwnd = NULL;
static HICON g_icon = NULL;
static int g_dark = 0;
static int g_verbose = 0;
static ULONG_PTR g_gdiplus_token = 0;
static int g_style = 0;
static int g_show_pct = 0;                 /* 0 = battery, 1 = number, 2 = ring */
static WCHAR g_ini[MAX_PATH] = {0};
static WCHAR g_log[MAX_PATH] = {0};
static HWND g_popup = NULL;
static HWND g_overlay = NULL;
static HWND g_settings = NULL;
static int g_use_overlay = 0;
static int g_ovx = -1;
static dev_info g_scan[8];
static int g_scan_count = 0;
static CRITICAL_SECTION g_lock;
static HANDLE g_wake = NULL;
#define WM_SCAN_DONE (WM_APP + 3)
static int g_ovy = -1;
static void popup_toggle(void);
static void overlay_auto_pos(int *x, int *y, int *w, int *h);
static void settings_open(void);
static void overlay_render(void);
static HFONT g_font = NULL;
static WCHAR g_hidden[16][64];
static int g_hidden_count = 0;
static WCHAR g_deleted[16][64];
static int g_deleted_count = 0;
static int is_deleted(const WCHAR *name) {
    for (int i = 0; i < g_deleted_count; ++i)
        if (_wcsicmp(g_deleted[i], name) == 0) return 1;
    return 0;
}
static void deleted_add(const WCHAR *name) {
    if (!name || !name[0]) return;
    for (int i = 0; i < g_deleted_count; ++i)
        if (_wcsicmp(g_deleted[i], name) == 0) return;
    if (g_deleted_count < 16) {
        wcsncpy(g_deleted[g_deleted_count], name, 63);
        g_deleted[g_deleted_count][63] = 0;
        g_deleted_count++;
    }
}
static int is_hidden(const WCHAR *name) {
    for (int i = 0; i < g_hidden_count; ++i)
        if (_wcsicmp(g_hidden[i], name) == 0) return 1;
    return 0;
}
static void hidden_toggle(const WCHAR *name) {
    for (int i = 0; i < g_hidden_count; ++i) {
        if (_wcsicmp(g_hidden[i], name) == 0) {
            for (int j = i; j + 1 < g_hidden_count; ++j) wcscpy(g_hidden[j], g_hidden[j + 1]);
            g_hidden_count--;
            return;
        }
    }
    if (g_hidden_count < 16) {
        wcsncpy(g_hidden[g_hidden_count], name, 63);
        g_hidden[g_hidden_count][63] = 0;
        g_hidden_count++;
    }
}

/* ------------------------------------------------------------------ utils */
static void add_dev(const WCHAR *name, int pct, int charging, int kind) {
    if (g_scan_count >= 8 || !name || !name[0]) return;
    if (is_deleted(name)) return;
    for (int i = 0; i < g_scan_count; ++i) {
        if (_wcsicmp(g_scan[i].name, name) == 0) {
            g_scan[i].pct = pct;
            g_scan[i].charging = charging;
            if (kind) g_scan[i].kind = kind;
            return;
        }
    }
    wcsncpy(g_scan[g_scan_count].name, name, 63);
    g_scan[g_scan_count].name[63] = 0;
    g_scan[g_scan_count].pct = pct;
    g_scan[g_scan_count].charging = charging;
    g_scan[g_scan_count].kind = kind;
    g_scan_count++;
}

static int kind_from_name(const WCHAR *n) {
    if (!n) return 0;
    if (wcsstr(n, L"鼠标") || wcsstr(n, L"Mouse") || wcsstr(n, L"mouse")) return 1;
    if (wcsstr(n, L"Trackball") || wcsstr(n, L"TrackMan") || wcsstr(n, L"轨迹球")) return 1;
    if (wcsstr(n, L"键盘") || wcsstr(n, L"Keyboard") || wcsstr(n, L"keyboard")) return 2;
    if (wcsstr(n, L"麦克风") || wcsstr(n, L"话筒") || wcsstr(n, L"Microphone") || wcsstr(n, L"microphone") ||
        wcsstr(n, L" Mic") || wcsstr(n, L"MIC")) return 5;
    if (wcsstr(n, L"耳机") || wcsstr(n, L"Headset") || wcsstr(n, L"Headphone")) return 3;
    if (wcsstr(n, L"手柄") || wcsstr(n, L"Gamepad") || wcsstr(n, L"Controller")) return 4;
    return 0;
}

/* --------------------------------------------------------------- settings */
static void init_paths(void) {
    WCHAR exe[MAX_PATH] = {0};
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    WCHAR *slash = wcsrchr(exe, L'\\');
    if (slash) slash[1] = 0;
    _snwprintf(g_ini, MAX_PATH - 1, L"%lsBatteryTray.ini", exe);
    g_ini[MAX_PATH - 1] = 0;
    _snwprintf(g_log, MAX_PATH - 1, L"%lsBatteryTray.log", exe);
    g_log[MAX_PATH - 1] = 0;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExW(g_log, GetFileExInfoStandard, &fad) &&
        (fad.nFileSizeHigh != 0 || fad.nFileSizeLow > 256u * 1024u)) {
        DeleteFileW(g_log);
    }
}

static void bt_log(const WCHAR *fmt, ...) {
    WCHAR buf[512];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(buf, 511, fmt, ap);
    va_end(ap);
    buf[511] = 0;
    FILE *f = _wfopen(g_log, L"a, ccs=UTF-8");
    if (f) {
        fwprintf(f, L"[%ls] %ls\n", L"batterytray", buf);
        fclose(f);
    }
}

static void save_settings(void);

static void load_settings(void) {
    g_style = (int)GetPrivateProfileIntW(L"ui", L"style", 0, g_ini);
    g_show_pct = (int)GetPrivateProfileIntW(L"ui", L"pct", 0, g_ini);
    g_ovx = (int)GetPrivateProfileIntW(L"ui", L"x", -1, g_ini);
    g_ovy = (int)GetPrivateProfileIntW(L"ui", L"y", -1, g_ini);
    if (g_style < 0 || g_style > 2) g_style = 0;
    {
        int pm = (int)GetPrivateProfileIntW(L"ui", L"poll_min", 15, g_ini);
        if (pm < 1 || pm > 240) pm = 15;
        g_poll_min = pm;
    }
    g_deleted_count = 0;
    {
        WCHAR dbuf[1024] = {0};
        GetPrivateProfileStringW(L"dev", L"deleted", L"", dbuf, 1024, g_ini);
        WCHAR *dp = dbuf;
        while (*dp && g_deleted_count < 16) {
            WCHAR *sep = wcschr(dp, L'|');
            if (sep) *sep = 0;
            if (*dp) {
                wcsncpy(g_deleted[g_deleted_count], dp, 63);
                g_deleted[g_deleted_count][63] = 0;
                g_deleted_count++;
            }
            if (!sep) break;
            dp = sep + 1;
        }
    }
    g_hidden_count = 0;
    WCHAR buf[1024] = {0};
    GetPrivateProfileStringW(L"dev", L"hidden", L"", buf, 1024, g_ini);
    WCHAR *p = buf;
    while (*p && g_hidden_count < 16) {
        WCHAR *sep = wcschr(p, L'|');
        if (sep) *sep = 0;
        if (*p) {
            wcsncpy(g_hidden[g_hidden_count], p, 63);
            g_hidden[g_hidden_count][63] = 0;
            g_hidden_count++;
        }
        if (!sep) break;
        p = sep + 1;
    }
    if (GetPrivateProfileIntW(L"dev", L"defaulted", 0, g_ini) == 0) {
        int has = 0;
        for (int i = 0; i < g_hidden_count; ++i)
            if (_wcsicmp(g_hidden[i], L"LYWSD03MMC") == 0) has = 1;
        if (!has && g_hidden_count < 16) {
            wcscpy(g_hidden[g_hidden_count], L"LYWSD03MMC");
            g_hidden_count++;
        }
        WritePrivateProfileStringW(L"dev", L"defaulted", L"1", g_ini);
        save_settings();
    }
}

static void save_settings(void) {
    WCHAR b[8];
    _snwprintf(b, 7, L"%d", g_style);
    b[7] = 0;
    WritePrivateProfileStringW(L"ui", L"style", b, g_ini);
    WCHAR pb[8];
    _snwprintf(pb, 7, L"%d", g_show_pct);
    pb[7] = 0;
    WritePrivateProfileStringW(L"ui", L"pct", pb, g_ini);
    WCHAR qb[8];
    _snwprintf(qb, 7, L"%d", (int)g_poll_min);
    qb[7] = 0;
    WritePrivateProfileStringW(L"ui", L"poll_min", qb, g_ini);

    WCHAR joined[1024] = {0};
    for (int i = 0; i < g_hidden_count; ++i) {
        if (i) wcscat(joined, L"|");
        wcscat(joined, g_hidden[i]);
    }
    WritePrivateProfileStringW(L"dev", L"hidden", joined, g_ini);

    WCHAR djoined[1024] = {0};
    for (int i = 0; i < g_deleted_count; ++i) {
        if (i) wcscat(djoined, L"|");
        wcscat(djoined, g_deleted[i]);
    }
    WritePrivateProfileStringW(L"dev", L"deleted", djoined, g_ini);

    WCHAR pos[32];
    _snwprintf(pos, 31, L"%d", g_ovx);
    pos[31] = 0;
    WritePrivateProfileStringW(L"ui", L"x", pos, g_ini);
    _snwprintf(pos, 31, L"%d", g_ovy);
    pos[31] = 0;
    WritePrivateProfileStringW(L"ui", L"y", pos, g_ini);
}

/* ------------------------------------------------------------- Logitech HID++ */
static HANDLE open_hid(const WCHAR *path, DWORD access) {
    return CreateFileW(path, access, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                       OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
}

static int ovl_io(HANDLE h, int is_write, BYTE *buf, DWORD len, DWORD timeout_ms) {
    OVERLAPPED ov;
    memset(&ov, 0, sizeof(ov));
    ov.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!ov.hEvent) return 0;
    BOOL r = is_write ? WriteFile(h, buf, len, NULL, &ov) : ReadFile(h, buf, len, NULL, &ov);
    if (!r && GetLastError() != ERROR_IO_PENDING) {
        CloseHandle(ov.hEvent);
        return 0;
    }
    int done = 0;
    if (WaitForSingleObject(ov.hEvent, timeout_ms) == WAIT_OBJECT_0) {
        DWORD got = 0;
        if (GetOverlappedResult(h, &ov, &got, FALSE)) done = (int)got;
    } else {
        CancelIoEx(h, &ov);
    }
    CloseHandle(ov.hEvent);
    return done;
}

static int hid_write_read(HANDLE h, BYTE *buf, DWORD len, BYTE *out, DWORD out_len, DWORD timeout_ms) {
    if (ovl_io(h, 1, buf, len, 400) != (int)len) return 0;
    ULONGLONG deadline = GetTickCount64() + timeout_ms;
    while (GetTickCount64() < deadline) {
        int got = ovl_io(h, 0, out, out_len, 300);
        if (got >= 7) return got;
    }
    return 0;
}

static DWORD g_lg_timeout = 900;

static int lg_request(HANDLE h, BYTE dev, BYTE feat, BYTE func, const BYTE *params, int nparams,
                      BYTE *reply) {
    BYTE msg[20] = {0};
    msg[0] = 0x11;
    msg[1] = dev;
    msg[2] = feat;
    msg[3] = (BYTE)((func << 4) | 0x0A);
    for (int i = 0; i < nparams && i < 16; ++i) msg[4 + i] = params[i];
    if (ovl_io(h, 1, msg, 20, 400) != 20) return 0;
    BYTE want_func = (BYTE)((func << 4) | 0x0A);
    ULONGLONG deadline = GetTickCount64() + g_lg_timeout;
    while (GetTickCount64() < deadline) {
        BYTE r[20];
        int got = ovl_io(h, 0, r, 20, 300);
        if (got < 7) continue;
        if (r[0] != 0x11 || r[1] != dev) continue;      /* not ours */
        if (r[2] == 0xFF) return 0;                      /* HID++ error reply */
        if (r[2] == feat && r[3] == want_func) {
            memcpy(reply, r, 20);
            return 1;
        }
    }
    return 0;
}

static int lg_feature(HANDLE h, BYTE dev, WORD id) {
    BYTE p[2] = {(BYTE)(id >> 8), (BYTE)(id & 0xFF)};
    BYTE r[20];
    if (!lg_request(h, dev, 0x00, 0, p, 2, r)) return 0;
    return r[4];
}

static int lg_battery(HANDLE h, BYTE dev, int *pct, int *charging) {
    BYTE r[20];
    int fi = lg_feature(h, dev, 0x1000);
    if (fi) {
        if (lg_request(h, dev, (BYTE)fi, 0, NULL, 0, r)) {
            *pct = r[4] > 100 ? 100 : r[4];
            *charging = (r[6] == 1 || r[6] == 2);
            return 1;
        }
    }
    fi = lg_feature(h, dev, 0x1004);
    if (fi) {
        if (lg_request(h, dev, (BYTE)fi, 1, NULL, 0, r)) {
            int level = r[4];
            if (level == 0 && r[5] == 0) {
                /* device answered but reports no usable level: fall through to voltage */
            } else {
                if (level == 0) level = (r[5] & 8) ? 100 : (r[5] & 4) ? 60 : (r[5] & 2) ? 20 : 5;
                *pct = level;
                *charging = (r[6] == 1 || r[6] == 2);
                return 1;
            }
        }
    }
    fi = lg_feature(h, dev, 0x1001);
    if (fi) {
        if (lg_request(h, dev, (BYTE)fi, 0, NULL, 0, r)) {
            int mv = (r[4] << 8) | r[5];
            if (mv > 3000) {
                *pct = mv >= 4200 ? 100 : (mv - 3400) * 100 / 800;
                if (*pct < 0) *pct = 0;
                *charging = (r[6] & 0x80) != 0;
                return 1;
            }
        }
    }
    return 0;
}

static int lg_name(HANDLE h, BYTE dev, WCHAR *out, int cap) {
    BYTE r[20];
    int fi = lg_feature(h, dev, 0x0005);
    if (!fi) return 0;
    if (!lg_request(h, dev, (BYTE)fi, 0, NULL, 0, r)) return 0;
    int len = r[4];
    if (len <= 0 || len > 60) return 0;
    char name[64] = {0};
    int got = 0;
    while (got < len) {
        BYTE p[1] = {(BYTE)got};
        BYTE rr[20];
        if (!lg_request(h, dev, (BYTE)fi, 1, p, 1, rr)) break;
        int take = len - got;
        if (take > 16) take = 16;
        memcpy(name + got, rr + 4, take);
        got += take;
    }
    MultiByteToWideChar(CP_UTF8, 0, name, -1, out, cap);
    out[cap - 1] = 0;
    int printable = 0;
    for (int i = 0; out[i]; ++i) {
        if (out[i] > 32) { printable = 1; break; }
    }
    if (!printable) { out[0] = 0; return 0; }
    return 1;
}

static int usage_matches(HANDLE h, USHORT want_page, USHORT want_usage, USHORT want_in) {
    PHIDP_PREPARSED_DATA pd = NULL;
    HIDP_CAPS caps;
    if (!HidD_GetPreparsedData(h, &pd)) return 0;
    int ok = 0;
    if (HidP_GetCaps(pd, &caps) == HIDP_STATUS_SUCCESS &&
        caps.UsagePage == want_page && caps.Usage == want_usage &&
        (want_in == 0 || caps.InputReportByteLength == want_in)) {
        ok = 1;
    }
    HidD_FreePreparsedData(pd);
    return ok;
}

static void scan_logitech(void) {
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO set = SetupDiGetClassDevsW(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return;
    for (DWORD i = 0;; ++i) {
        SP_DEVICE_INTERFACE_DATA ifd;
        memset(&ifd, 0, sizeof(ifd));
        ifd.cbSize = sizeof(ifd);
        if (!SetupDiEnumDeviceInterfaces(set, NULL, &guid, i, &ifd)) break;
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifd, NULL, 0, &need, NULL);
        if (need < 8) continue;
        SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)malloc(need);
        if (!detail) continue;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (SetupDiGetDeviceInterfaceDetailW(set, &ifd, detail, need, NULL, NULL)) {
            const WCHAR *path = detail->DevicePath;
            HANDLE h = open_hid(path, GENERIC_READ | GENERIC_WRITE);
            if (h != INVALID_HANDLE_VALUE) {
                HIDD_ATTRIBUTES attr;
                attr.Size = sizeof(attr);
                if (g_verbose) wprintf(L"[lg] %04X:%04X caps=%d path=%.60ls\n", attr.VendorID, attr.ProductID,
                                        usage_matches(h, 0xFF00, 0x0002, 20), path);
                if (HidD_GetAttributes(h, &attr) && attr.VendorID == 0x046D &&
                    usage_matches(h, 0xFF00, 0x0002, 20)) {
                    int devs[7] = {1, 2, 3, 4, 5, 6, 0xFF};
                    static unsigned known_mask = 0;
                    static unsigned pass = 0;
                    int full = ((pass++ % 20u) == 0u);
                    for (int d = 0; d < 7; ++d) {
                        BYTE ping[20];
                        BYTE pp[3] = {0, 0, 0x5A};
                        g_lg_timeout = (full || (known_mask & (1u << d))) ? 600u : 200u;
                        int ok_ping = lg_request(h, (BYTE)devs[d], 0x00, 1, pp, 3, ping);
                        if (!ok_ping) {
                            Sleep(300);
                            ok_ping = lg_request(h, (BYTE)devs[d], 0x00, 1, pp, 3, ping);
                        }
                        if (g_verbose) wprintf(L"  [lg] slot %d ping=%d\n", devs[d], ok_ping);
                        if (!ok_ping) continue;
                        known_mask |= (1u << d);
                        g_lg_timeout = 350u;
                        int pct = -1, chg = 0;
                        if (!lg_battery(h, (BYTE)devs[d], &pct, &chg)) continue;
                        WCHAR name[64] = L"Logitech";
                        if (!lg_name(h, (BYTE)devs[d], name, 64)) wcscpy(name, L"Logitech");
                        add_dev(name, pct, chg, kind_from_name(name));
                    }
                }
                CloseHandle(h);
            }
        }
        free(detail);
    }
    SetupDiDestroyDeviceInfoList(set);
}

/* ---------------------------------------------------------------- Rapoo MT */
/* Rapoo MT-series: a dedicated reader keeps the 0xBB notification channel open, so the
 * value is always current instead of depending on a short polling window. */
static HANDLE g_rap_handle = INVALID_HANDLE_VALUE;
static volatile LONG g_rap_pct = -1;
static volatile LONG g_rap_chg = 0;
static volatile ULONGLONG g_rap_ts = 0;

static HANDLE rap_find_open(void) {
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO set = SetupDiGetClassDevsW(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return INVALID_HANDLE_VALUE;
    HANDLE found = INVALID_HANDLE_VALUE;
    for (DWORD i = 0; found == INVALID_HANDLE_VALUE; ++i) {
        SP_DEVICE_INTERFACE_DATA ifd;
        memset(&ifd, 0, sizeof(ifd));
        ifd.cbSize = sizeof(ifd);
        if (!SetupDiEnumDeviceInterfaces(set, NULL, &guid, i, &ifd)) break;
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(set, &ifd, NULL, 0, &need, NULL);
        if (need < 8) continue;
        SP_DEVICE_INTERFACE_DETAIL_DATA_W *detail = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)malloc(need);
        if (!detail) continue;
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (SetupDiGetDeviceInterfaceDetailW(set, &ifd, detail, need, NULL, NULL)) {
            HANDLE h = open_hid(detail->DevicePath, GENERIC_READ | GENERIC_WRITE);
            if (h != INVALID_HANDLE_VALUE) {
                HIDD_ATTRIBUTES attr;
                attr.Size = sizeof(attr);
                if (HidD_GetAttributes(h, &attr) && attr.VendorID == 0x24AE &&
                    usage_matches(h, 0xFF00, 0x0002, 7)) {
                    found = h;
                } else {
                    CloseHandle(h);
                }
            }
        }
        free(detail);
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

static void rap_load_cache(void) {
    /* restore last known value so the mouse shows right after a restart */
    int last = (int)GetPrivateProfileIntW(L"rapoo", L"last", -1, g_ini);
    if (last >= 0 && last <= 100) {
        InterlockedExchange(&g_rap_pct, last);
        g_rap_ts = GetTickCount64();
    }
}

static DWORD WINAPI rap_listener(LPVOID param) {
    (void)param;
    for (;;) {
        if (g_rap_handle == INVALID_HANDLE_VALUE) {
            g_rap_handle = rap_find_open();
            bt_log(L"rapoo open=%d", (int)(g_rap_handle != INVALID_HANDLE_VALUE));
            if (g_rap_handle == INVALID_HANDLE_VALUE) {
                Sleep(3000);
                continue;
            }
        }
        BYTE in[16] = {0};
        int got = ovl_io(g_rap_handle, 0, in, 7, 400);
        if (got >= 7 && in[0] == 0xBB && in[6] <= 100) {
            static LONG last_logged = -1;
            if (in[6] != last_logged) {
                last_logged = in[6];
                bt_log(L"rapoo %d%%", (int)in[6]);
                WCHAR nb[8];
                _snwprintf(nb, 7, L"%d", (int)in[6]);
                nb[7] = 0;
                WritePrivateProfileStringW(L"rapoo", L"last", nb, g_ini);
            }
            int was_missing = (g_rap_pct < 0);
            InterlockedExchange(&g_rap_pct, in[6]);
            InterlockedExchange(&g_rap_chg, (in[5] == 2));
            g_rap_ts = GetTickCount64();
            if (was_missing && g_wake) SetEvent(g_wake);
        } else if (g_rap_ts && GetTickCount64() - g_rap_ts > 3600000ULL) {
            CloseHandle(g_rap_handle);
            g_rap_handle = INVALID_HANDLE_VALUE;
        }
    }
    return 0;
}

static void scan_rapoo(void) {
    if (g_rap_pct >= 0 && GetTickCount64() - g_rap_ts < 3600000ULL) {
        add_dev(L"Rapoo MT760", (int)g_rap_pct, (int)g_rap_chg, 1);
    }
}

/* ----------------------------------------------------- DJI Mic Mini USB RX */
/* Reads transmitter battery from DJI Wireless Mic Rx (VID_2CA3 PID_4011 MI_06)
 * via WinUSB when Zadig/WinUSB is bound to Interface 6. Loads winusb.dll dynamically
 * so there is no extra link/runtime dependency. */
typedef BOOL (WINAPI *pfn_WinUsb_Initialize)(HANDLE, PVOID *);
typedef BOOL (WINAPI *pfn_WinUsb_Free)(PVOID);
typedef BOOL (WINAPI *pfn_WinUsb_SetPipePolicy)(PVOID, UCHAR, ULONG, ULONG, PVOID);
typedef BOOL (WINAPI *pfn_WinUsb_ReadPipe)(PVOID, UCHAR, PUCHAR, ULONG, PULONG, LPOVERLAPPED);

static int dji_find_winusb_path(WCHAR *out_path, DWORD out_chars) {
    out_path[0] = 0;
    HDEVINFO set = SetupDiGetClassDevsW(NULL, L"USB", NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) return 0;
    GUID iface_guid;
    memset(&iface_guid, 0, sizeof(iface_guid));
    int have_guid = 0;
    for (DWORD i = 0; ; ++i) {
        SP_DEVINFO_DATA info;
        memset(&info, 0, sizeof(info));
        info.cbSize = sizeof(info);
        if (!SetupDiEnumDeviceInfo(set, i, &info)) break;
        WCHAR id[256] = {0};
        if (!SetupDiGetDeviceInstanceIdW(set, &info, id, 255, NULL)) continue;
        if (!wcsstr(id, L"VID_2CA3&PID_4011&MI_06")) continue;
        HKEY rk = SetupDiOpenDevRegKey(set, &info, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (rk != INVALID_HANDLE_VALUE) {
            WCHAR gbuf[256] = {0};
            DWORD gsz = sizeof(gbuf), gtype = 0;
            if (RegQueryValueExW(rk, L"DeviceInterfaceGUIDs", NULL, &gtype, (BYTE *)gbuf, &gsz) == ERROR_SUCCESS &&
                gbuf[0]) {
                if (CLSIDFromString(gbuf, &iface_guid) == S_OK) have_guid = 1;
            }
            RegCloseKey(rk);
        }
        break;
    }
    SetupDiDestroyDeviceInfoList(set);
    if (!have_guid) return 0;

    HDEVINFO iset = SetupDiGetClassDevsW(&iface_guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (iset == INVALID_HANDLE_VALUE) return 0;
    int ok = 0;
    for (DWORD i = 0; ; ++i) {
        SP_DEVICE_INTERFACE_DATA ifd;
        memset(&ifd, 0, sizeof(ifd));
        ifd.cbSize = sizeof(ifd);
        if (!SetupDiEnumDeviceInterfaces(iset, NULL, &iface_guid, i, &ifd)) break;
        DWORD need = 0;
        SetupDiGetDeviceInterfaceDetailW(iset, &ifd, NULL, 0, &need, NULL);
        if (need < 8) continue;
        SP_DEVICE_INTERFACE_DETAIL_DATA_W *det = (SP_DEVICE_INTERFACE_DETAIL_DATA_W *)malloc(need);
        if (!det) continue;
        det->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (SetupDiGetDeviceInterfaceDetailW(iset, &ifd, det, need, NULL, NULL)) {
            wcsncpy(out_path, det->DevicePath, out_chars - 1);
            out_path[out_chars - 1] = 0;
            ok = 1;
            free(det);
            break;
        }
        free(det);
    }
    SetupDiDestroyDeviceInfoList(iset);
    return ok;
}

static void scan_dji_rx(void) {
    static const int gauge_pct[8] = {-1, 100, 85, 70, 55, 40, 20, 5};
    static HMODULE mod = NULL;
    static int mod_tried = 0;
    static pfn_WinUsb_Initialize fn_init = NULL;
    static pfn_WinUsb_Free fn_free = NULL;
    static pfn_WinUsb_SetPipePolicy fn_pol = NULL;
    static pfn_WinUsb_ReadPipe fn_read = NULL;
    if (!mod_tried) {
        mod_tried = 1;
        mod = LoadLibraryW(L"winusb.dll");
        if (mod) {
            fn_init = (pfn_WinUsb_Initialize)GetProcAddress(mod, "WinUsb_Initialize");
            fn_free = (pfn_WinUsb_Free)GetProcAddress(mod, "WinUsb_Free");
            fn_pol  = (pfn_WinUsb_SetPipePolicy)GetProcAddress(mod, "WinUsb_SetPipePolicy");
            fn_read = (pfn_WinUsb_ReadPipe)GetProcAddress(mod, "WinUsb_ReadPipe");
        }
    }
    if (!fn_init || !fn_free || !fn_pol || !fn_read) return;

    WCHAR path[512] = {0};
    if (!dji_find_winusb_path(path, 512)) return;

    HANDLE h = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (h == INVALID_HANDLE_VALUE) return;

    PVOID wu = NULL;
    if (!fn_init(h, &wu)) { CloseHandle(h); return; }

    ULONG timeout_ms = 400;
    fn_pol(wu, 0x86, 3 /* PIPE_TRANSFER_TIMEOUT */, sizeof(timeout_ms), &timeout_ms);

    BYTE acc[2048];
    int acc_len = 0;
    int got_tx = 0;
    ULONGLONG deadline = GetTickCount64() + 1800ULL;
    while (GetTickCount64() < deadline && !got_tx) {
        BYTE chunk[512];
        ULONG nread = 0;
        if (!fn_read(wu, 0x86, chunk, sizeof(chunk), &nread, NULL) || nread == 0) continue;
        if (acc_len + (int)nread > (int)sizeof(acc)) acc_len = 0;
        memcpy(acc + acc_len, chunk, nread);
        acc_len += (int)nread;

        int pos = 0;
        while (pos + 12 <= acc_len) {
            if (acc[pos] != 0x55) { pos++; continue; }
            int ln = acc[pos + 1];
            if (ln < 12 || ln > 256) { pos++; continue; }
            if (pos + ln > acc_len) break;
            if ((ln == 54 || ln == 86 || ln == 118) &&
                acc[pos + 2] == 0x04 &&
                acc[pos + 9] == 0x5B && acc[pos + 10] == 0x03 && acc[pos + 11] == 0x03) {
                int ntx = (ln >= 86) ? (ln - 54) / 32 : 0;
                for (int k = 0; k < ntx && k < 2; ++k) {
                    const BYTE *s = acc + pos + 52 + k * 32;
                    if (s[0] != 0x02 || (s[1] != 1 && s[1] != 2) || s[5] != 0x1A) continue;
                    int code = (s[7] >> 2) & 0x07;
                    int pct = gauge_pct[code];
                    int chg = (s[7] & 0x02) ? 1 : 0;
                    if (pct >= 0) {
                        WCHAR name[64];
                        if (ntx > 1) _snwprintf(name, 63, L"DJI Mic Mini 2 TX%d", (int)s[1]);
                        else wcscpy(name, L"DJI Mic Mini 2");
                        name[63] = 0;
                        static int last_pct[2] = {-1, -1};
                        static int last_chg[2] = {-1, -1};
                        int idx = s[1] - 1;
                        if (pct != last_pct[idx] || chg != last_chg[idx]) {
                            last_pct[idx] = pct;
                            last_chg[idx] = chg;
                            bt_log(L"dji_rx %ls code=%d pct=%d%% chg=%d", name, code, pct, chg);
                        }
                        add_dev(name, pct, chg, 5);
                        got_tx++;
                    }
                }
            }
            pos += ln;
        }
        if (pos > 0 && pos < acc_len) {
            memmove(acc, acc + pos, acc_len - pos);
            acc_len -= pos;
        } else if (pos >= acc_len) {
            acc_len = 0;
        }
    }
    fn_free(wu);
    CloseHandle(h);
}

/* ---------------------------------------------------------------- Bluetooth */
static const DEVPROPKEY BT_BATTERY_KEY = {
    {0x104EA319u, 0x6EE2u, 0x4701u, {0xBD, 0x47, 0x8D, 0xDB, 0xF4, 0x25, 0xBB, 0xE5}}, 2
};

static int hex12_at(const WCHAR *p, char out[16]) {
    int ok = 1;
    for (int k = 0; k < 12; ++k) {
        if (!iswxdigit(p[k])) { ok = 0; break; }
    }
    if (!ok) return 0;
    if (iswxdigit(p[12])) return 0;
    for (int k = 0; k < 12; ++k) out[k] = (char)towlower(p[k]);
    out[12] = 0;
    return 1;
}

static int extract_mac(const WCHAR *id, char out[16]) {
    for (const WCHAR *p = id; *p; ++p) {
        if (_wcsnicmp(p, L"DEV_", 4) == 0 && hex12_at(p + 4, out)) return 1;
    }
    for (const WCHAR *p = id; *p; ++p) {
        if (*p == L'_' && hex12_at(p + 1, out)) return 1;
    }
    for (const WCHAR *p = id; *p; ++p) {
        if (*p == L'&' && hex12_at(p + 1, out)) return 1;
    }
    return 0;
}

static int bt_connected(const char *mac) {
    unsigned b[6];
    if (sscanf(mac, "%2x%2x%2x%2x%2x%2x", &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6) return 0;
    BLUETOOTH_ADDRESS addr;
    memset(&addr, 0, sizeof(addr));
    addr.ullLong = ((ULONGLONG)b[0] << 40) | ((ULONGLONG)b[1] << 32) | ((ULONGLONG)b[2] << 24) |
                   ((ULONGLONG)b[3] << 16) | ((ULONGLONG)b[4] << 8) | (ULONGLONG)b[5];
    BLUETOOTH_FIND_RADIO_PARAMS prm;
    prm.dwSize = sizeof(prm);
    HANDLE radio = NULL;
    HBLUETOOTH_RADIO_FIND find = BluetoothFindFirstRadio(&prm, &radio);
    if (!find) return 0;
    int connected = 0;
    do {
        BLUETOOTH_DEVICE_INFO di;
        memset(&di, 0, sizeof(di));
        di.dwSize = sizeof(di);
        di.Address = addr;
        if (BluetoothGetDeviceInfo(radio, &di) == ERROR_SUCCESS && di.fConnected) connected = 1;
        CloseHandle(radio);
    } while (BluetoothFindNextRadio(find, &radio));
    BluetoothFindRadioClose(find);
    return connected;
}

static void clean_name(WCHAR *s) {
    static const WCHAR *suffixes[] = {
        L" Hands-Free AG Audio", L" Hands-Free AG", L" Hands-Free", L" 免提音频", L" 免提", L" Stereo"
    };
    for (int i = 0; i < 6; ++i) {
        size_t sl = wcslen(s), tl = wcslen(suffixes[i]);
        if (sl >= tl && _wcsicmp(s + sl - tl, suffixes[i]) == 0) s[sl - tl] = 0;
    }
    size_t n = wcslen(s);
    while (n && iswspace(s[n - 1])) s[--n] = 0;
}

static void scan_bluetooth(void) {
    HDEVINFO set = SetupDiGetClassDevsW(NULL, NULL, NULL, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) return;
    for (DWORD i = 0;; ++i) {
        SP_DEVINFO_DATA info;
        memset(&info, 0, sizeof(info));
        info.cbSize = sizeof(info);
        if (!SetupDiEnumDeviceInfo(set, i, &info)) break;
        WCHAR id[256] = {0};
        if (!SetupDiGetDeviceInstanceIdW(set, &info, id, 256, NULL)) continue;
        if (!wcsstr(id, L"BTH")) continue;

        DEVPROPTYPE type = 0;
        BYTE val = 0;
        DWORD need = 0;
        if (!SetupDiGetDevicePropertyW(set, &info, &BT_BATTERY_KEY, &type, &val, 1, &need, 0) ||
            type != DEVPROP_TYPE_BYTE || val == 0 || val > 100) {
            continue;
        }
        WCHAR raw[128] = {0};
        if (!SetupDiGetDeviceRegistryPropertyW(set, &info, SPDRP_FRIENDLYNAME, NULL,
                                               (PBYTE)raw, sizeof(raw), NULL) || !raw[0]) {
            continue;
        }
        int is_headset = (wcsstr(raw, L"Hands-Free") || wcsstr(raw, L"免提") ||
                          wcsstr(raw, L"Headset") || wcsstr(raw, L"耳机"));
        char mac[16] = {0};
        if (is_headset) {
            int have_mac = extract_mac(id, mac);
            int conn = have_mac ? bt_connected(mac) : 0;
            if (g_verbose) wprintf(L"[bt] %ls batt=%d headset=1 mac=%hs conn=%d\n", raw, val,
                                    have_mac ? mac : "", conn);
            if (!have_mac || !conn) continue;   /* hide stale value while disconnected */
        } else if (g_verbose) {
            wprintf(L"[bt] %ls batt=%d headset=0\n", raw, val);
        }
        clean_name(raw);
        if (!raw[0]) continue;
        {
            int k = kind_from_name(raw);
            if (k != 5) k = is_headset ? 3 : k;
            add_dev(raw, val, 0, k);
        }
    }
    SetupDiDestroyDeviceInfoList(set);
}

/* ------------------------------------------------------------------- drawing */
static HICON make_icon(int pct, int charging) {
    int size = GetSystemMetrics(SM_CXSMICON);
    if (size < 16) size = 16;
    HDC screen = GetDC(NULL);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = size;
    bi.bmiHeader.biHeight = -size;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void *bits = NULL;
    HBITMAP color = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, NULL, 0);
    HBITMAP mask = CreateBitmap(size, size, 1, 1, NULL);
    HGDIOBJ old = SelectObject(mem, color);
    memset(bits, 0, (size_t)size * size * 4);

    COLORREF fill = RGB(46, 204, 113);
    if (pct >= 0 && pct <= 15) fill = RGB(231, 76, 60);
    else if (pct >= 0 && pct <= 30) fill = RGB(243, 156, 18);

    if (pct < 0) {
        HBRUSH b = CreateSolidBrush(RGB(47, 75, 208));
        HBRUSH ob = (HBRUSH)SelectObject(mem, b);
        Ellipse(mem, size / 5, size / 5, size - size / 5, size - size / 5);
        SelectObject(mem, ob);
        DeleteObject(b);
    } else if (g_style == 1) {
        WCHAR txt[8];
        _snwprintf(txt, 7, L"%d", pct);
        txt[7] = 0;
        HFONT f = CreateFontW(-(int)(size * 0.86f), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
                              OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH, L"Segoe UI");
        HGDIOBJ of = SelectObject(mem, f);
        SetBkMode(mem, TRANSPARENT);
        SetTextColor(mem, g_dark ? RGB(255, 255, 255) : RGB(24, 24, 24));
        RECT tr = {0, 0, size, size};
        DrawTextW(mem, txt, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(mem, of);
        DeleteObject(f);
    } else if (g_style == 2) {
        int r = size / 2 - 2;
        int cx = size / 2, cy = size / 2;
        HBRUSH track = CreateSolidBrush(g_dark ? RGB(80, 80, 80) : RGB(200, 200, 200));
        HBRUSH ob = (HBRUSH)SelectObject(mem, track);
        Ellipse(mem, cx - r, cy - r, cx + r, cy + r);
        SelectObject(mem, ob);
        DeleteObject(track);
        double ang = 3.14159265 * (-0.5 + 2.0 * pct / 100.0);
        POINT endp = {cx + (int)(r * cos(ang)), cy + (int)(r * sin(ang))};
        POINT startp = {cx, cy - r};
        HBRUSH fb2 = CreateSolidBrush(fill);
        HBRUSH ob2 = (HBRUSH)SelectObject(mem, fb2);
        int inner = (int)(r * 0.55);
        int icx = cx, icy = cy;
        POINT istart = {icx, icy - inner};
        POINT iend = {icx + (int)(inner * cos(ang)), icy + (int)(inner * sin(ang))};
        Pie(mem, cx - r, cy - r, cx + r, cy + r, endp.x, endp.y, startp.x, startp.y);
        HBRUSH bg2 = CreateSolidBrush(g_dark ? RGB(32, 32, 32) : RGB(245, 245, 245));
        SelectObject(mem, bg2);
        Ellipse(mem, icx - inner, icy - inner, icx + inner, icy + inner);
        (void)istart; (void)iend;
        SelectObject(mem, ob2);
        DeleteObject(fb2);
        DeleteObject(bg2);
    } else {
        RECT body = {size / 6, size / 4, size - size / 3, size - size / 4};
        HBRUSH frame = CreateSolidBrush(g_dark ? RGB(240, 240, 240) : RGB(40, 40, 40));
        FrameRect(mem, &body, frame);
        DeleteObject(frame);
        int inner = body.right - body.left - 2;
        int w = inner * pct / 100;
        RECT fr = {body.left + 1, body.top + 1, body.left + 1 + w, body.bottom - 1};
        HBRUSH fb = CreateSolidBrush(fill);
        FillRect(mem, &fr, fb);
        DeleteObject(fb);
        RECT nub = {body.right, size / 2 - size / 10, body.right + size / 10, size / 2 + size / 10};
        HBRUSH nb = CreateSolidBrush(g_dark ? RGB(240, 240, 240) : RGB(40, 40, 40));
        FillRect(mem, &nub, nb);
        DeleteObject(nb);
    }
    SelectObject(mem, old);

    /* transparency mask: 0 = draw pixel, 1 = transparent */
    int stride = ((size + 31) / 32) * 4;
    BYTE *mask_bits = (BYTE *)calloc((size_t)stride * size, 1);
    DWORD *px = (DWORD *)bits;
    for (int y = 0; y < size; ++y) {
        for (int x = 0; x < size; ++x) {
            if ((px[y * size + x] & 0x00FFFFFF) == 0) mask_bits[y * stride + x / 8] |= (BYTE)(0x80 >> (x % 8));
        }
    }
    SetBitmapBits(mask, (DWORD)(stride * size), mask_bits);
    free(mask_bits);

    ICONINFO ii;
    memset(&ii, 0, sizeof(ii));
    ii.fIcon = TRUE;
    ii.hbmColor = color;
    ii.hbmMask = mask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    DeleteDC(mem);
    ReleaseDC(NULL, screen);
    return icon;
}

/* ---------------------------------------------------------------- scanning */
typedef struct {
    WCHAR name[64];
    int pct, chg, kind;
    int miss;
} grace_entry;

static void rescan(void) {
    static grace_entry cache[8];
    static int cache_n = 0;
    g_scan_count = 0;
    scan_rapoo();
    scan_dji_rx();
    scan_logitech();
    scan_bluetooth();

    ULONGLONG now = GetTickCount64();
    for (int i = 0; i < g_scan_count; ++i) {
        int found = -1;
        for (int j = 0; j < cache_n; ++j)
            if (_wcsicmp(cache[j].name, g_scan[i].name) == 0) { found = j; break; }
        if (found < 0 && cache_n < 8) found = cache_n++;
        if (found >= 0) {
            wcsncpy(cache[found].name, g_scan[i].name, 63);
            cache[found].name[63] = 0;
            cache[found].pct = g_scan[i].pct;
            cache[found].chg = g_scan[i].charging;
            cache[found].kind = g_scan[i].kind;
            cache[found].miss = 0;
        }
    }
    for (int j = 0; j < cache_n && g_scan_count < 8; ++j) {
        int present = 0;
        for (int i = 0; i < g_scan_count; ++i)
            if (_wcsicmp(g_scan[i].name, cache[j].name) == 0) { present = 1; break; }
        if (present) continue;
        if (cache[j].miss < 1) {          /* keep one missed 10-min cycle, then drop */
            add_dev(cache[j].name, cache[j].pct, cache[j].chg, cache[j].kind);
            cache[j].miss++;
        }
    }
    for (int a = 0; a < g_scan_count; ++a) {
        for (int b = a + 1; b < g_scan_count; ++b) {
            if (_wcsicmp(g_scan[a].name, g_scan[b].name) > 0) {
                dev_info tmp = g_scan[a];
                g_scan[a] = g_scan[b];
                g_scan[b] = tmp;
            }
        }
    }
    EnterCriticalSection(&g_lock);
    memcpy(g_devs, g_scan, sizeof(g_scan));
    g_dev_count = g_scan_count;
    LeaveCriticalSection(&g_lock);
}

/* Background scanner: keeps the UI thread free (a sleeping receiver can take seconds). */
static DWORD WINAPI scan_worker(LPVOID param) {
    (void)param;
    for (;;) {
        ULONGLONG t0 = GetTickCount64();
        rescan();
        if (g_hwnd) PostMessageW(g_hwnd, WM_SCAN_DONE, 0, 0);
        ULONGLONG spent = GetTickCount64() - t0;
        ULONGLONG poll = POLL_MS;
        DWORD wait = (spent >= poll) ? 1000u : (DWORD)(poll - spent);
        DWORD w = WaitForSingleObject(g_wake, wait);
        if (w == WAIT_OBJECT_0) ResetEvent(g_wake);
    }
    return 0;
}

static void update_tray(void) {
    int lowest = 101, charging = 0;
    WCHAR tip[124] = {0};
    int visible = 0;
    for (int i = 0; i < g_dev_count; ++i) {
        if (is_hidden(g_devs[i].name)) continue;
        visible++;
        if (g_devs[i].pct >= 0 && g_devs[i].pct < lowest) {
            lowest = g_devs[i].pct;
            charging = g_devs[i].charging;
        }
        WCHAR part[48];
        if (g_devs[i].pct >= 0) _snwprintf(part, 47, L"%ls%ls %d%%", i ? L" · " : L"", g_devs[i].name, g_devs[i].pct);
        else _snwprintf(part, 47, L"%ls%ls --", i ? L" · " : L"", g_devs[i].name);
        part[47] = 0;
        if (wcslen(tip) + wcslen(part) < 120) wcscat(tip, part);
    }
    if (!tip[0]) wcscpy(tip, visible == 0 && g_dev_count > 0 ? L"无线外设电量：设备已全部隐藏"
                                                             : L"无线外设电量：未发现设备");

    HICON icon = make_icon(lowest <= 100 ? lowest : -1, charging);
    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = TRAY_ID;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY;
    nid.hIcon = icon;
    wcsncpy(nid.szTip, tip, 127);
    nid.szTip[127] = 0;
    if (g_use_overlay) {
        if (g_icon) DestroyIcon(g_icon);
        g_icon = icon;
        if (g_overlay) {
            if (g_ovx < 0) {
                int ax = 0, ay = 0, aw = 88, ah = 26;
                overlay_auto_pos(&ax, &ay, &aw, &ah);
                SetWindowPos(g_overlay, HWND_TOPMOST, ax, ay, aw, ah, SWP_NOACTIVATE);
            } else {
                SetWindowPos(g_overlay, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            overlay_render();
        }
        static WCHAR last_logged[128] = {0};
        if (wcscmp(last_logged, tip) != 0) {
            wcscpy(last_logged, tip);
            bt_log(L"refresh(overlay) devs=%d tip=\"%ls\"", g_dev_count, tip);
        }
        return;
    }
    BOOL mod = Shell_NotifyIconW(NIM_MODIFY, &nid);
    bt_log(L"refresh devs=%d visible_tip=\"%ls\" modify=%d err=%lu", g_dev_count, tip, (int)mod, (unsigned long)GetLastError());
    if (g_icon) DestroyIcon(g_icon);
    g_icon = icon;
}

/* -------------------------------------------------------------------- wndproc */
static void show_menu(void) {
    POINT pt;
    GetCursorPos(&pt);
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, MF_STRING, 5, L"设置…");
    AppendMenuW(menu, MF_STRING, 4, L"显示设备列表");
    AppendMenuW(menu, MF_STRING, 1, L"立即刷新");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    if (g_dev_count == 0) {
        AppendMenuW(menu, MF_STRING | MF_GRAYED, 2, L"未发现设备");
    } else {
        for (int i = 0; i < g_dev_count && i < 8; ++i) {
            WCHAR line[96];
            if (g_devs[i].pct >= 0) _snwprintf(line, 95, L"%ls  %d%%", g_devs[i].name, g_devs[i].pct);
            else _snwprintf(line, 95, L"%ls  --", g_devs[i].name);
            line[95] = 0;
            HMENU sub = CreatePopupMenu();
            AppendMenuW(sub, MF_STRING | (is_hidden(g_devs[i].name) ? MF_UNCHECKED : MF_CHECKED),
                        100 + i, L"显示在任务栏");
            AppendMenuW(sub, MF_STRING, 250 + i, L"彻底删除");
            AppendMenuW(menu, MF_POPUP, (UINT_PTR)sub, line);
        }
        if (g_deleted_count > 0) {
            AppendMenuW(menu, MF_STRING, 260, L"恢复已删除的设备");
        }
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, 30, L"重置位置");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, 3, L"退出");
    SetForegroundWindow(g_hwnd);
    int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, g_hwnd, NULL);
    DestroyMenu(menu);
    if (cmd == 1) { if (g_wake) SetEvent(g_wake); }
    else if (cmd == 3) PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    else if (cmd == 5) settings_open();
    else if (cmd == 4) popup_toggle();
    else if (cmd >= 10 && cmd <= 12) {
        g_style = cmd - 10;
        save_settings();
        update_tray();
    } else if (cmd == 30) {
        g_ovx = -1;
        g_ovy = -1;
        save_settings();
        if (g_overlay) {
            int ax = 0, ay = 0, aw = 88, ah = 26;
            overlay_auto_pos(&ax, &ay, &aw, &ah);
            SetWindowPos(g_overlay, HWND_TOPMOST, ax, ay, aw, ah,
                         SWP_SHOWWINDOW | SWP_NOACTIVATE);
        }
    } else if (cmd >= 250 && cmd < 258 && (cmd - 250) < g_dev_count) {
        deleted_add(g_devs[cmd - 250].name);
        save_settings();
        update_tray();
    } else if (cmd == 260) {
        g_deleted_count = 0;
        save_settings();
        update_tray();
    } else if (cmd >= 100 && cmd < 108 && (cmd - 100) < g_dev_count) {
        hidden_toggle(g_devs[cmd - 100].name);
        save_settings();
        update_tray();
    }
}

/* ------------------------------------------------------------ device popup */
static void popup_paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc;
    GetClientRect(hwnd, &rc);
    HBRUSH bg = CreateSolidBrush(g_dark ? RGB(32, 32, 32) : RGB(250, 250, 250));
    FillRect(dc, &rc, bg);
    DeleteObject(bg);
    HBRUSH border = CreateSolidBrush(g_dark ? RGB(70, 70, 70) : RGB(210, 210, 210));
    FrameRect(dc, &rc, border);
    DeleteObject(border);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, g_dark ? RGB(200, 200, 200) : RGB(110, 110, 110));
    HFONT small = CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                              OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH, L"Microsoft YaHei UI");
    HGDIOBJ old = SelectObject(dc, small);
    RECT tr = {12, 8, rc.right - 12, 28};
    DrawTextW(dc, L"无线外设电量", -1, &tr, DT_LEFT | DT_SINGLELINE);
    SelectObject(dc, old);
    DeleteObject(small);

    HFONT f = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                          OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                          DEFAULT_PITCH, L"Microsoft YaHei UI");
    old = SelectObject(dc, f);
    int y = 34;
    int shown = 0;
    for (int i = 0; i < g_dev_count && i < 8; ++i) {
        if (is_hidden(g_devs[i].name)) continue;
        shown++;
        SetTextColor(dc, g_dark ? RGB(240, 240, 240) : RGB(30, 30, 30));
        RECT nr = {14, y, rc.right - 90, y + 24};
        DrawTextW(dc, g_devs[i].name, -1, &nr, DT_LEFT | DT_SINGLELINE);
        WCHAR v[24];
        if (g_devs[i].pct >= 0) _snwprintf(v, 23, L"%d%%", g_devs[i].pct);
        else wcscpy(v, L"--");
        v[23] = 0;
        COLORREF c = RGB(46, 204, 113);
        if (g_devs[i].pct >= 0 && g_devs[i].pct <= 15) c = RGB(231, 76, 60);
        else if (g_devs[i].pct >= 0 && g_devs[i].pct <= 30) c = RGB(243, 156, 18);
        SetTextColor(dc, c);
        RECT vr = {rc.right - 90, y, rc.right - 14, y + 24};
        DrawTextW(dc, v, -1, &vr, DT_RIGHT | DT_SINGLELINE);
        y += 26;
    }
    if (shown == 0) {
        SetTextColor(dc, g_dark ? RGB(170, 170, 170) : RGB(120, 120, 120));
        RECT er = {14, 40, rc.right - 14, 64};
        DrawTextW(dc, L"未发现设备（唤醒外设后重试）", -1, &er, DT_LEFT | DT_SINGLELINE);
    }
    SelectObject(dc, old);
    DeleteObject(f);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK popup_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT:
        popup_paint(hwnd);
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) ShowWindow(hwnd, SW_HIDE);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) ShowWindow(hwnd, SW_HIDE);
        return 0;
    case WM_LBUTTONDOWN:
        ShowWindow(hwnd, SW_HIDE);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void popup_init(void) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = popup_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpszClassName = L"BatteryTrayPopup";
    RegisterClassExW(&wc);
}

static void popup_toggle(void) {
    if (!g_popup) {
        popup_init();
        int h = 44 + (g_dev_count > 0 ? g_dev_count : 1) * 26 + 8;
        g_popup = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"BatteryTrayPopup", L"",
                                  WS_POPUP, 0, 0, 280, h, NULL, NULL, GetModuleHandleW(NULL), NULL);
    }
    if (IsWindowVisible(g_popup)) {
        ShowWindow(g_popup, SW_HIDE);
        return;
    }
    int h = 44 + (g_dev_count > 0 ? g_dev_count : 1) * 26 + 8;
    POINT pt;
    GetCursorPos(&pt);
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int x = pt.x - 140;
    if (x < wa.left + 8) x = wa.left + 8;
    if (x + 280 > wa.right - 8) x = wa.right - 288;
    int y = pt.y - h - 12;
    if (y < wa.top + 8) y = pt.y + 20;
    SetWindowPos(g_popup, HWND_TOPMOST, x, y, 280, h, SWP_SHOWWINDOW);
    SetForegroundWindow(g_popup);
    InvalidateRect(g_popup, NULL, TRUE);
}


/* --------------------------------------------------------- overlay fallback
 * The shell refuses Shell_NotifyIcon on this machine, so the battery is drawn into a
 * per-pixel-alpha layered window docked in the taskbar (GDI+ for smooth edges). */
static int overlay_measure(void) {
    int vis = 0;
    for (int i = 0; i < g_dev_count; ++i) {
        if (is_hidden(g_devs[i].name) || g_devs[i].pct < 0) continue;
        vis++;
    }
    if (vis == 0) vis = 1;
    return 10 + vis * (g_show_pct ? 58 : 28);
}

static void overlay_render(void) {
    if (!g_overlay) return;
    if (g_style == 0) {
        int want = overlay_measure();
        RECT wr = {0, 0, 0, 0};
        GetWindowRect(g_overlay, &wr);
        if (wr.right - wr.left != want) {
            if (g_ovx < 0) {
                int ax = 0, ay = 0, aw = want, ah = 28;
                overlay_auto_pos(&ax, &ay, &aw, &ah);
                SetWindowPos(g_overlay, HWND_TOPMOST, ax, ay, aw, ah, SWP_NOACTIVATE);
            } else {
                SetWindowPos(g_overlay, HWND_TOPMOST, wr.left, wr.top, want, 28, SWP_NOACTIVATE);
            }
        }
    }
    RECT rc;
    GetClientRect(g_overlay, &rc);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    Bitmap bmp(w, h, PixelFormat32bppPARGB);
    Graphics g(&bmp);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    /* alpha=2 background: virtually invisible, keeps the whole window hit-testable */
    g.Clear(Color(2, 0, 0, 0));

    int lowest = -1, charging = 0;
    for (int i = 0; i < g_dev_count; ++i) {
        if (is_hidden(g_devs[i].name) || g_devs[i].pct < 0) continue;
        if (lowest < 0 || g_devs[i].pct < lowest) {
            lowest = g_devs[i].pct;
            charging = g_devs[i].charging;
        }
    }

    BYTE cr = 46, cg = 204, cb = 113;
    if (lowest >= 0 && lowest <= 15) { cr = 231; cg = 76; cb = 60; }
    else if (lowest >= 0 && lowest <= 30) { cr = 243; cg = 156; cb = 18; }
    if (charging) { cr = 46; cg = 204; cb = 113; }

    BYTE fg = g_dark ? 235 : 40;
    WCHAR txt[16];
    if (lowest >= 0) _snwprintf(txt, 15, L"%d%%", lowest);
    else wcscpy(txt, L"--");
    txt[15] = 0;

    if (g_style == 1) {
        /* Number only */
        FontFamily fam(L"Segoe UI");
        Font f(&fam, 11.0f, FontStyleBold, UnitPoint);
        SolidBrush b(Color(255, cr, cg, cb));
        StringFormat sf;
        sf.SetAlignment(StringAlignmentCenter);
        sf.SetLineAlignment(StringAlignmentCenter);
        RectF r(0.0f, 0.0f, (REAL)w, (REAL)h);
        g.DrawString(txt, -1, &f, r, &sf, &b);
    } else if (g_style == 2) {
        /* Ring + number */
        float rad = h * 0.34f;
        float cx = 4.0f + rad + 1.0f;
        float cy = h / 2.0f;
        Pen back(Color(80, fg, fg, fg), 2.6f);
        back.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g.DrawEllipse(&back, cx - rad, cy - rad, rad * 2.0f, rad * 2.0f);
        if (lowest > 0) {
            Pen arc(Color(255, cr, cg, cb), 2.6f);
            arc.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawArc(&arc, cx - rad, cy - rad, rad * 2.0f, rad * 2.0f,
                      -90.0f, 360.0f * (float)lowest / 100.0f);
        }
        FontFamily fam(L"Segoe UI");
        Font f(&fam, 9.0f, FontStyleBold, UnitPoint);
        SolidBrush tcol(Color(255, fg, fg, fg));
        StringFormat sf;
        sf.SetAlignment(StringAlignmentNear);
        sf.SetLineAlignment(StringAlignmentCenter);
        RectF r(cx + rad + 5.0f, 0.0f, w - (cx + rad + 5.0f) - 2.0f, (REAL)h);
        g.DrawString(txt, -1, &f, r, &sf, &tcol);
    } else {
        /* Device icons + percentage, one group per visible device. */
        FontFamily ic_fam(L"Segoe MDL2 Assets");
        Font ic_font(&ic_fam, 12.0f, FontStyleRegular, UnitPoint);
        FontFamily tx_fam(L"Segoe UI");
        Font tx_font(&tx_fam, 9.0f, FontStyleBold, UnitPoint);
        StringFormat near_fmt;
        near_fmt.SetAlignment(StringAlignmentNear);
        near_fmt.SetLineAlignment(StringAlignmentCenter);
        float x = 4.0f;
        int shown = 0;
        for (int i = 0; i < g_dev_count && shown < 8; ++i) {
            if (is_hidden(g_devs[i].name) || g_devs[i].pct < 0) continue;
            shown++;
            WCHAR glyph[2] = {0, 0};
            switch (g_devs[i].kind) {
                case 1: glyph[0] = 0xE962; break;   /* mouse */
                case 2: glyph[0] = 0xE765; break;   /* keyboard */
                case 3: glyph[0] = 0xE7F6; break;   /* headset */
                case 4: glyph[0] = 0xE7FC; break;   /* gamepad */
                case 5: glyph[0] = 0xE720; break;   /* microphone */
                default: glyph[0] = 0xE7C9; break;  /* generic */
            }
            BYTE ir2 = fg, ig2 = fg, ib2 = fg;
            if (g_devs[i].pct <= 15) { ir2 = 231; ig2 = 76; ib2 = 60; }
            else if (g_devs[i].pct <= 30) { ir2 = 243; ig2 = 156; ib2 = 18; }
            else if (g_devs[i].charging) { ir2 = 46; ig2 = 204; ib2 = 113; }
            SolidBrush icol(Color(255, ir2, ig2, ib2));
            RectF ir(x, 0.0f, 24.0f, (REAL)h);
            g.DrawString(glyph, 1, &ic_font, ir, &near_fmt, &icol);
            if (g_show_pct) {
                WCHAR one[16];
                _snwprintf(one, 15, L"%d%%", g_devs[i].pct);
                one[15] = 0;
                SolidBrush tcol3(Color(255, ir2, ig2, ib2));
                StringFormat noWrap;
                noWrap.SetAlignment(StringAlignmentNear);
                noWrap.SetLineAlignment(StringAlignmentCenter);
                noWrap.SetFormatFlags(StringFormatFlagsNoWrap);
                RectF trr(x + 22.0f, 0.0f, 34.0f, (REAL)h);
                g.DrawString(one, -1, &tx_font, trr, &noWrap, &tcol3);
            }
            x += g_show_pct ? 58.0f : 28.0f;
        }
        if (shown == 0) {
            FontFamily family(L"Segoe UI");
            Font font(&family, 9.0f, FontStyleBold, UnitPoint);
            SolidBrush text(Color(255, fg, fg, fg));
            RectF tr(6.0f, 0.0f, w - 8.0f, (REAL)h);
            StringFormat fmt;
            fmt.SetAlignment(StringAlignmentNear);
            fmt.SetLineAlignment(StringAlignmentCenter);
            g.DrawString(L"--", -1, &font, tr, &fmt, &text);
        }
    }

    HDC screen = GetDC(NULL);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP hbmp = NULL;
    if (bmp.GetHBITMAP(Color(0, 0, 0, 0), &hbmp) == Ok && hbmp) {
        HGDIOBJ old = SelectObject(mem, hbmp);
        POINT src = {0, 0};
        SIZE size = {w, h};
        BLENDFUNCTION blend = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(g_overlay, screen, NULL, &size, mem, &src, 0, &blend, ULW_ALPHA);
        SelectObject(mem, old);
        DeleteObject(hbmp);
    }
    DeleteDC(mem);
    ReleaseDC(NULL, screen);
}

static void overlay_paint(HWND hwnd) { (void)hwnd; overlay_render(); }

static LRESULT CALLBACK overlay_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        overlay_render();
        return 0;
    }
    case WM_RBUTTONUP:
    case WM_CONTEXTMENU:
        show_menu();
        return 0;
    case WM_LBUTTONDBLCLK:
        settings_open();
        return 0;
    case WM_LBUTTONDOWN:
        SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
        return 0;
    case WM_EXITSIZEMOVE: {
        RECT r;
        if (GetWindowRect(hwnd, &r)) {
            g_ovx = r.left;
            g_ovy = r.top;
            save_settings();
        }
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) {
            int behind_tray = 0;
            HWND tray = FindWindowW(L"Shell_TrayWnd", NULL);
            if (tray) {
                for (HWND prev = GetWindow(hwnd, GW_HWNDPREV); prev; prev = GetWindow(prev, GW_HWNDPREV)) {
                    if (prev == tray) { behind_tray = 1; break; }
                }
            }
            if (g_ovx < 0) {
                int ax = 0, ay = 0, aw = 0, ah = 0;
                overlay_auto_pos(&ax, &ay, &aw, &ah);
                RECT wr = {0, 0, 0, 0};
                GetWindowRect(hwnd, &wr);
                if (behind_tray || wr.left != ax || wr.top != ay ||
                    (wr.right - wr.left) != aw || (wr.bottom - wr.top) != ah) {
                    SetWindowPos(hwnd, HWND_TOPMOST, ax, ay, aw, ah, SWP_NOACTIVATE);
                }
            } else if (behind_tray) {
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            }
            return 0;
        }
        update_tray();
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void overlay_create(void) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = overlay_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_HAND);
    wc.lpszClassName = L"BatteryTrayOverlay";
    RegisterClassExW(&wc);
    int ax = 0, ay = 0, aw = 92, ah = 28;
    overlay_auto_pos(&ax, &ay, &aw, &ah);
    int x = (g_ovx >= 0) ? g_ovx : ax;
    int y = (g_ovy >= 0) ? g_ovy : ay;
    g_overlay = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED, L"BatteryTrayOverlay", L"",
                                WS_POPUP, x, y, aw, ah,
                                NULL, NULL, wc.hInstance, NULL);
    if (g_overlay) {
        ShowWindow(g_overlay, SW_SHOWNOACTIVATE);
        overlay_render();
        SetTimer(g_overlay, 1, 500, NULL);
    }
}

static void overlay_auto_pos(int *x, int *y, int *w, int *h) {
    *w = overlay_measure();
    *h = 28;
    HWND tray = FindWindowW(L"Shell_TrayWnd", NULL);
    RECT tr = {0, 0, 1920, 1080};
    if (tray) GetWindowRect(tray, &tr);
    RECT nr = {0, 0, 0, 0};
    HWND notify = NULL;
    if (tray) notify = FindWindowExW(tray, NULL, L"TrayNotifyWnd", NULL);
    if (notify) GetWindowRect(notify, &nr);
    int right = (nr.left > 0) ? nr.left : (tr.right - 160);
    *x = right - *w - 8;
    *y = tr.top + (tr.bottom - tr.top - *h) / 2;
    if (*x < tr.left + 4) *x = tr.left + 4;
}

/* ---------------------------------------------------------- settings window */
static void settings_build(HWND h) {
    HINSTANCE inst = GetModuleHandleW(NULL);
    HFONT font = (HFONT)GetStockObject(DEFAULT_GUI_FONT);
    int y = 10;

    HWND l = CreateWindowW(L"STATIC", L"显示的设备（取消勾选即隐藏）：", WS_CHILD | WS_VISIBLE,
                           12, y, 320, 18, h, NULL, inst, NULL);
    SendMessageW(l, WM_SETFONT, (WPARAM)font, TRUE);
    y += 24;

    for (int i = 0; i < g_dev_count && i < 8; ++i) {
        if (is_deleted(g_devs[i].name)) continue;
        WCHAR label[96];
        if (g_devs[i].pct >= 0) _snwprintf(label, 95, L"%ls  (%d%%)", g_devs[i].name, g_devs[i].pct);
        else _snwprintf(label, 95, L"%ls  (--)", g_devs[i].name);
        label[95] = 0;
        HWND cb = CreateWindowW(L"BUTTON", label, WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                20, y, 330, 22, h, (HMENU)(INT_PTR)(200 + i), inst, NULL);
        SendMessageW(cb, WM_SETFONT, (WPARAM)font, TRUE);
        SendMessageW(cb, BM_SETCHECK, is_hidden(g_devs[i].name) ? BST_UNCHECKED : BST_CHECKED, 0);
        y += 24;
    }
    if (g_dev_count == 0) {
        HWND e = CreateWindowW(L"STATIC", L"（当前没有检测到设备）", WS_CHILD | WS_VISIBLE,
                               20, y, 300, 18, h, NULL, inst, NULL);
        SendMessageW(e, WM_SETFONT, (WPARAM)font, TRUE);
        y += 24;
    }

    y += 8;

    HWND pct_cb = CreateWindowW(L"BUTTON", L"常驻显示百分比", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                 20, y, 200, 22, h, (HMENU)(INT_PTR)330, inst, NULL);
    SendMessageW(pct_cb, WM_SETFONT, (WPARAM)font, TRUE);
    SendMessageW(pct_cb, BM_SETCHECK, g_show_pct ? BST_CHECKED : BST_UNCHECKED, 0);
    y += 26;


    HWND pl = CreateWindowW(L"STATIC", L"刷新间隔：", WS_CHILD | WS_VISIBLE,
                            20, y + 3, 80, 20, h, NULL, inst, NULL);
    SendMessageW(pl, WM_SETFONT, (WPARAM)font, TRUE);
    HWND pc = CreateWindowW(L"COMBOBOX", L"", WS_CHILD | WS_VISIBLE | CBS_DROPDOWNLIST | WS_VSCROLL,
                            100, y, 120, 200, h, (HMENU)(INT_PTR)340, inst, NULL);
    SendMessageW(pc, WM_SETFONT, (WPARAM)font, TRUE);
    {
        static const int mins[] = {1, 5, 10, 15, 30, 60};
        int sel = -1;
        for (int i = 0; i < 6; ++i) {
            WCHAR t[24];
            _snwprintf(t, 23, L"%d 分钟", mins[i]);
            t[23] = 0;
            SendMessageW(pc, CB_ADDSTRING, 0, (LPARAM)t);
            if (mins[i] == (int)g_poll_min) sel = i;
        }
        if (sel < 0) {
            WCHAR t[24];
            _snwprintf(t, 23, L"%d 分钟", (int)g_poll_min);
            t[23] = 0;
            sel = (int)SendMessageW(pc, CB_ADDSTRING, 0, (LPARAM)t);
        }
        SendMessageW(pc, CB_SETCURSEL, sel, 0);
    }
    y += 38;

    struct { const WCHAR *text; int id; } btns[] = {
        {L"立即刷新", 320}, {L"重置位置", 321}, {L"关闭", 322}
    };
    int bx = 20;
    for (int i = 0; i < 3; ++i) {
        HWND b = CreateWindowW(L"BUTTON", btns[i].text, WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                               bx, y, 96, 26, h, (HMENU)(INT_PTR)btns[i].id, inst, NULL);
        SendMessageW(b, WM_SETFONT, (WPARAM)font, TRUE);
        bx += 104;
    }
}

static LRESULT CALLBACK settings_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND: {
        int id = LOWORD(wp);
        if (id >= 200 && id < 208 && (id - 200) < g_dev_count) {
            hidden_toggle(g_devs[id - 200].name);
            save_settings();
            update_tray();
            return 0;
        }
        if (id >= 300 && id <= 302) {
            g_style = id - 300;
            save_settings();
            update_tray();
            return 0;
        }
        if (id == 330) {
            g_show_pct = !g_show_pct;
            save_settings();
            update_tray();
            return 0;
        }
        if (id == 340 && HIWORD(wp) == CBN_SELCHANGE) {
            static const int mins[] = {1, 5, 10, 15, 30, 60};
            int s = (int)SendMessageW((HWND)lp, CB_GETCURSEL, 0, 0);
            if (s >= 0 && s < 6) {
                g_poll_min = mins[s];
                save_settings();
                if (g_wake) SetEvent(g_wake);   /* re-arm the wait with the new interval */
            }
            return 0;
        }
        if (id == 320) { if (g_wake) SetEvent(g_wake); return 0; }
        if (id == 321) {
            g_ovx = -1; g_ovy = -1; save_settings();
            if (g_overlay) {
                int ax = 0, ay = 0, aw = 92, ah = 28;
                overlay_auto_pos(&ax, &ay, &aw, &ah);
                SetWindowPos(g_overlay, HWND_TOPMOST, ax, ay, aw, ah, SWP_NOACTIVATE);
                overlay_render();
            }
            return 0;
        }
        if (id == 322) { DestroyWindow(hwnd); return 0; }
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        g_settings = NULL;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void settings_open(void) {
    if (g_settings) {
        ShowWindow(g_settings, SW_SHOW);
        SetForegroundWindow(g_settings);
        return;
    }
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = settings_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(101));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = L"BatteryTraySettings";
    RegisterClassExW(&wc);
    RECT wa;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int w = 380, h = 140 + (g_dev_count > 0 ? g_dev_count : 1) * 24 + 130;
    g_settings = CreateWindowExW(0, L"BatteryTraySettings", L"无线外设电量 — 设置",
                                 WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                                 wa.right - w - 40, wa.bottom - h - 60, w, h,
                                 NULL, NULL, wc.hInstance, NULL);
    if (!g_settings) return;
    settings_build(g_settings);
    ShowWindow(g_settings, SW_SHOW);
    SetForegroundWindow(g_settings);
}

static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_TRAY:
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU) show_menu();
        else if (LOWORD(lp) == WM_LBUTTONDBLCLK) popup_toggle();
        else if (LOWORD(lp) == WM_LBUTTONUP) update_tray();
        return 0;
    case WM_TIMER:
        update_tray();
        return 0;
    case WM_SCAN_DONE:
        update_tray();
        return 0;
    case WM_CLOSE:
        KillTimer(hwnd, 1);
        {
            NOTIFYICONDATAW nid;
            memset(&nid, 0, sizeof(nid));
            nid.cbSize = sizeof(nid);
            nid.hWnd = hwnd;
            nid.uID = TRAY_ID;
            Shell_NotifyIconW(NIM_DELETE, &nid);
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int dump_mode(void) {
    rescan();
    for (int i = 0; i < g_dev_count; ++i) {
        if (is_hidden(g_devs[i].name)) continue;
        wprintf(L"%ls\t%d%%\t%ls\n", g_devs[i].name, g_devs[i].pct,
                g_devs[i].charging ? L"charging" : L"-");
    }
    if (g_dev_count == 0) wprintf(L"(no devices)\n");
    return 0;
}

int wmain(int argc, WCHAR **argv) {
    GdiplusStartupInput gpsi;
    GdiplusStartup(&g_gdiplus_token, &gpsi, NULL);
    init_paths();
    load_settings();
    InitializeCriticalSection(&g_lock);
    for (int i = 1; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"-v") == 0) g_verbose = 1;
    }
    for (int i = 1; i < argc; ++i) {
        if (_wcsicmp(argv[i], L"--dump") == 0) return dump_mode();
    }

    HKEY key;
    DWORD light = 1, sz = sizeof(light), type = 0;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &key) == ERROR_SUCCESS) {
        if (RegQueryValueExW(key, L"SystemUsesLightTheme", NULL, &type, (BYTE *)&light, &sz) == ERROR_SUCCESS) {
            g_dark = (light == 0);
        }
        RegCloseKey(key);
    }

    init_paths();
    load_settings();

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(101));
    wc.hIconSm = wc.hIcon;
    wc.lpszClassName = L"BatteryTrayWnd";
    RegisterClassExW(&wc);
    g_hwnd = CreateWindowExW(0, L"BatteryTrayWnd", L"BatteryTray", 0, 0, 0, 0, 0,
                             NULL, NULL, wc.hInstance, NULL);
    if (!g_hwnd) return 1;

    NOTIFYICONDATAW nid;
    memset(&nid, 0, sizeof(nid));
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_hwnd;
    nid.uID = TRAY_ID;
    nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAY;
    g_icon = make_icon(-1, 0);
    nid.hIcon = g_icon;
    wcscpy(nid.szTip, L"无线外设电量");
    BOOL added = 0;   /* the taskbar overlay strip is the UI; the shell tray icon is not used */
    DWORD add_err = GetLastError();
    bt_log(L"start pid=%lu NIM_ADD=%d err=%lu", (unsigned long)GetCurrentProcessId(), (int)added, (unsigned long)add_err);
    if (!added) {
        g_use_overlay = 1;
        bt_log(L"NIM_ADD failed, switching to overlay window");
    }

    if (g_use_overlay) overlay_create();
    g_wake = CreateEventW(NULL, TRUE, FALSE, NULL);
    rap_load_cache();   /* load cached mouse reading synchronously before first scan */
    CreateThread(NULL, 0, rap_listener, NULL, 0, NULL);
    CreateThread(NULL, 0, scan_worker, NULL, 0, NULL);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

