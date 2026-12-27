/* ---------- DualShock 4 bridge (included from version_proxy.c) ----------
 * The game reads pads two ways (decoded, see findings/input_system.txt):
 *   - DirectInput EnumDevices builds a list of up to 4 pads at InputManager+0x8b8; each entry (0xf0 bytes) is
 *     either DirectInput (entry+0xe8 = 1, generic 32-button layout) or XInput (entry+0xe8 = 0) when its VID/PID is in
 *     the XInput list built by the WMI routine called first; XInput entries are read with XInputGetState(entry+4).
 *   - There is no DualShock support: a DS4 shows up as a generic DirectInput pad.
 * Here: the DS4 is read straight from HID (USB or Bluetooth) and given to the game as an XInput pad in entry 0,
 * which always exists ("disconnected" when no DS4), so it can come and go while the game runs and the keyboard
 * keeps working. The DS4 is hidden from the DirectInput list so it is not seen twice. Real XInput pads keep working:
 * their entries get their proper XInput user index (the game used the list position). Rumble goes to the DS4.
 */
#include <stdlib.h>
#include <tlhelp32.h>
#include <setupapi.h>
#include <hidsdi.h>
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "hid.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "advapi32.lib")

typedef struct { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } XPad;
typedef struct { DWORD packet; XPad pad; } XState;
typedef struct { WORD left, right; } XVibration;
typedef DWORD (WINAPI *XGetStateFn)(DWORD, XState *);
typedef DWORD (WINAPI *XSetStateFn)(DWORD, XVibration *);
static XGetStateFn g_real_xget;
static XSetStateFn g_real_xset;

#define DS4_SLOT 0
/* development DLL: the reader also feeds a ViGEmBus virtual Xbox 360 pad (vigem_pad.c) when g_ds4_vigem is set */
static volatile LONG g_ds4_vigem;
#ifndef RL_PUBLISH
static void vigem_submit(const XPad *p); static void vigem_connected(int on);
#define DS4_VIGEM_SUBMIT(p) do { if (g_ds4_vigem) vigem_submit(p); } while (0)
#define DS4_VIGEM_CONNECTED(on) do { if (g_ds4_vigem) vigem_connected(on); } while (0)
#else
#define DS4_VIGEM_SUBMIT(p) ((void)0)
#define DS4_VIGEM_CONNECTED(on) ((void)0)
#endif
static int g_slot_user[4] = { -1, -1, -1, -1 };   /* list entry -> real XInput user index (-1 = none / ours) */
static int g_real_xinput_count;

static CRITICAL_SECTION g_ds4_lock;
static volatile LONG g_ds4_started;
static XState g_ds4_state;
static volatile LONG g_ds4_connected;
/* timing diagnostics (log only): when a button change arrived from the pad, reports and game polls per interval */
static volatile LONGLONG g_t_change; static volatile WORD g_t_change_btn; static volatile LONG g_n_reports;
static LONGLONG qpc_us(void) { static LARGE_INTEGER f; LARGE_INTEGER c; if (!f.QuadPart) QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c); return c.QuadPart * 1000000 / f.QuadPart; }
static BYTE g_rumble_big, g_rumble_small;
static volatile LONG g_rumble_dirty;
/* rumble / light bar go out on their own thread: a Bluetooth write can take a while and must never hold up reading */
static HANDLE g_rumble_ev;
static CRITICAL_SECTION g_ds4_io;                 /* the open DS4 handle (g_ds4_h) while it is written or closed */
static HANDLE g_ds4_h = INVALID_HANDLE_VALUE; static int g_ds4_bt; static USHORT g_ds4_out;

/* DS4Windows reads the DualShock 4 itself and gives the game a virtual Xbox pad: then we stay away from the DS4
   (two programs on one Bluetooth pad lag, and the game would see it twice) */
static int ds4windows_running(void)
{
    PROCESSENTRY32W pe; HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); int found = 0;
    if (s == INVALID_HANDLE_VALUE) return 0;
    pe.dwSize = sizeof pe;
    for (BOOL ok = Process32FirstW(s, &pe); ok && !found; ok = Process32NextW(s, &pe))
        if (!_wcsicmp(pe.szExeFile, L"DS4Windows.exe")) found = 1;
    CloseHandle(s);
    return found;
}

/* ---- HID side ---- */
static int ds4_pid_ok(USHORT pid) { return pid == 0x05C4 || pid == 0x09CC || pid == 0x0BA0; }

static HANDLE ds4_open(int *bt, USHORT *out_len, USHORT *in_len)
{
    GUID hid; HDEVINFO set; SP_DEVICE_INTERFACE_DATA ifd; DWORD i, need;
    HANDLE found = INVALID_HANDLE_VALUE;
    HidD_GetHidGuid(&hid);
    set = SetupDiGetClassDevsA(&hid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) return found;
    ifd.cbSize = sizeof ifd;
    for (i = 0; found == INVALID_HANDLE_VALUE && SetupDiEnumDeviceInterfaces(set, NULL, &hid, i, &ifd); i++) {
        SP_DEVICE_INTERFACE_DETAIL_DATA_A *det; HANDLE h; HIDD_ATTRIBUTES at;
        need = 0;
        SetupDiGetDeviceInterfaceDetailA(set, &ifd, NULL, 0, &need, NULL);
        if (!need || !(det = (SP_DEVICE_INTERFACE_DETAIL_DATA_A *)malloc(need))) continue;
        det->cbSize = sizeof *det;
        if (SetupDiGetDeviceInterfaceDetailA(set, &ifd, det, need, NULL, NULL)) {
            h = CreateFileA(det->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                at.Size = sizeof at;
                if (HidD_GetAttributes(h, &at) && at.VendorID == 0x054C && ds4_pid_ok(at.ProductID)) {
                    PHIDP_PREPARSED_DATA pp; HIDP_CAPS caps;
                    *out_len = 32; *in_len = 64;
                    if (HidD_GetPreparsedData(h, &pp)) {
                        if (HidP_GetCaps(pp, &caps) == HIDP_STATUS_SUCCESS) { *out_len = caps.OutputReportByteLength; *in_len = caps.InputReportByteLength; }
                        HidD_FreePreparsedData(pp);
                    }
                    *bt = *out_len > 64;                 /* USB: 32-byte output report, Bluetooth: 78+ */
                    found = h;
                } else CloseHandle(h);
            }
        }
        free(det);
    }
    SetupDiDestroyDeviceInfoList(set);
    return found;
}

static DWORD ds4_crc32(const BYTE *p, int n, DWORD crc)
{
    int k;
    crc = ~crc;
    while (n--) { crc ^= *p++; for (k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320 & (0 - (crc & 1))); }
    return ~crc;
}

static void ds4_send(HANDLE h, int bt, USHORT out_len, BYTE big, BYTE small)
{
    BYTE buf[600]; OVERLAPPED ov; DWORD n;
    int len = out_len < sizeof buf ? out_len : sizeof buf;
    memset(buf, 0, sizeof buf);
    if (!bt) {
        buf[0] = 0x05; buf[1] = 0x07;                 /* rumble + light bar */
        buf[4] = small; buf[5] = big;
        buf[6] = 0x00; buf[7] = 0x30; buf[8] = 0xC0;  /* light bar colour (blue) */
        if (len < 32) len = 32;
    } else {
        static const BYTE seed = 0xA2;
        DWORD crc;
        buf[0] = 0x11; buf[1] = 0xC0; buf[3] = 0x07;
        buf[6] = small; buf[7] = big;
        buf[8] = 0x00; buf[9] = 0x30; buf[10] = 0xC0;
        crc = ds4_crc32(&seed, 1, 0);
        crc = ds4_crc32(buf, 74, crc);
        memcpy(buf + 74, &crc, 4);
        if (len < 78) len = 78;
    }
    memset(&ov, 0, sizeof ov);
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    {
        BOOL sent = WriteFile(h, buf, len, &n, &ov);
        if (!sent && GetLastError() == ERROR_IO_PENDING)
            sent = WaitForSingleObject(ov.hEvent, 100) == WAIT_OBJECT_0 && GetOverlappedResult(h, &ov, &n, FALSE);
        if (!sent) CancelIoEx(h, &ov);
        if (ov.hEvent) CloseHandle(ov.hEvent);
        if (!sent) { static int said; if (said++ < 5) flog("ds4: rumble / light bar write failed"); }
    }
}

static DWORD WINAPI ds4_rumble_thread(LPVOID unused)
{
    (void)unused;
    for (;;) {
        WaitForSingleObject(g_rumble_ev, INFINITE);
        if (!InterlockedExchange(&g_rumble_dirty, 0)) continue;
        EnterCriticalSection(&g_ds4_io);
        if (g_ds4_h != INVALID_HANDLE_VALUE) ds4_send(g_ds4_h, g_ds4_bt, g_ds4_out, g_rumble_big, g_rumble_small);
        LeaveCriticalSection(&g_ds4_io);
    }
}
static void ds4_rumble_kick(void) { g_rumble_dirty = 1; if (g_rumble_ev) SetEvent(g_rumble_ev); }

static SHORT ds4_axis(BYTE v, int invert)
{
    int s = (int)v * 257 - 32768;                     /* 0..255 -> -32768..32767 */
    if (invert) s = -s - 1;
    return (SHORT)(s < -32768 ? -32768 : s > 32767 ? 32767 : s);
}

static void ds4_parse(const BYTE *r, DWORD n)
{
    const BYTE *p; XPad pad; BYTE hat;
    static const WORD dpad[8] = { 1, 1 | 8, 8, 8 | 2, 2, 2 | 4, 4, 4 | 1 };   /* up, up-right, right, ... */
    if (n >= 12 && r[0] == 0x01) p = r + 1;                     /* USB, or Bluetooth basic report */
    else if (n >= 14 && r[0] == 0x11) p = r + 3;                /* Bluetooth extended report */
    else return;
    memset(&pad, 0, sizeof pad);
    pad.lx = ds4_axis(p[0], 0); pad.ly = ds4_axis(p[1], 1);
    pad.rx = ds4_axis(p[2], 0); pad.ry = ds4_axis(p[3], 1);
    hat = p[4] & 0x0F;
    if (hat < 8) pad.buttons |= dpad[hat];
    if (p[4] & 0x10) pad.buttons |= 0x4000;           /* Square   -> X */
    if (p[4] & 0x20) pad.buttons |= 0x1000;           /* Cross    -> A */
    if (p[4] & 0x40) pad.buttons |= 0x2000;           /* Circle   -> B */
    if (p[4] & 0x80) pad.buttons |= 0x8000;           /* Triangle -> Y */
    if (p[5] & 0x01) pad.buttons |= 0x0100;           /* L1 */
    if (p[5] & 0x02) pad.buttons |= 0x0200;           /* R1 */
    if (p[5] & 0x10) pad.buttons |= 0x0020;           /* Share    -> Back */
    if (p[5] & 0x20) pad.buttons |= 0x0010;           /* Options  -> Start */
    if (p[5] & 0x40) pad.buttons |= 0x0040;           /* L3 */
    if (p[5] & 0x80) pad.buttons |= 0x0080;           /* R3 */
    if (p[6] & 0x02) pad.buttons |= 0x0020;           /* touchpad click -> Back */
    pad.lt = p[7]; pad.rt = p[8];
    /* The PC game binds Left/Right/Up/Down to the left stick only (Xbox defaults 0xcf7ff0, Steam 1.3.140380), so the
       D-pad does nothing on PC even with an Xbox pad. The PS4 build moves with stick OR D-pad (input_orbis movex/movey),
       so a pressed D-pad direction drives the left stick fully, like the PS4. */
    if (pad.buttons & 4) pad.lx = -32768;
    if (pad.buttons & 8) pad.lx = 32767;
    if (pad.buttons & 1) pad.ly = 32767;
    if (pad.buttons & 2) pad.ly = -32768;
    {   /* diagnostics: log button changes (first 400) with the raw hat/button bytes */
        static WORD last = 0xFFFF; static int logged;
        if (pad.buttons != last && logged < 40) {
            char m[120];
            sprintf_s(m, sizeof m, "ds4: report %02x bytes %02x %02x %02x -> xinput buttons %04x", r[0], p[4], p[5], p[6], pad.buttons);
            flog(m); logged++; last = pad.buttons;
        }
    }
    InterlockedIncrement(&g_n_reports);
    EnterCriticalSection(&g_ds4_lock);
    if (pad.buttons != g_ds4_state.pad.buttons) { g_t_change = qpc_us(); g_t_change_btn = pad.buttons; }
    {
        int changed = memcmp(&pad, &g_ds4_state.pad, sizeof pad) != 0;
        if (changed) { g_ds4_state.pad = pad; g_ds4_state.packet++; }
        LeaveCriticalSection(&g_ds4_lock);
        if (changed) DS4_VIGEM_SUBMIT(&pad);
    }
}

static DWORD WINAPI ds4_thread(LPVOID unused)
{
    char msg[128]; int said_ds4w = 0;
    (void)unused;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);   /* input: read as soon as it arrives */
    g_rumble_ev = CreateEventA(NULL, FALSE, FALSE, NULL);
    CloseHandle(CreateThread(NULL, 0, ds4_rumble_thread, NULL, 0, NULL));
    for (;;) {
        int bt = 0; USHORT out_len = 32, in_len = 64;
        HANDLE h;
        BYTE rep[600]; OVERLAPPED ov; DWORD n; int fails = 0;
        if (ds4windows_running()) {
            if (!said_ds4w) { flog("ds4: DS4Windows is running: it handles the DualShock 4, not read here"); said_ds4w = 1; }
            Sleep(2000); continue;
        }
        said_ds4w = 0;
        h = ds4_open(&bt, &out_len, &in_len);
        if (h == INVALID_HANDLE_VALUE) { Sleep(1000); continue; }
        HidD_SetNumInputBuffers(h, 2);                /* newest reports only: a late read never works through old ones */
        if (bt) {   /* Bluetooth: asking for feature report 5 puts the pad in its full report mode (0x11) */
            BYTE fr[64] = { 0x05 };
            HidD_GetFeature(h, fr, 41);
        }
        sprintf_s(msg, sizeof msg, "ds4: connected over %s (report %u bytes)", bt ? "Bluetooth" : "USB", in_len); flog(msg);
        memset(&ov, 0, sizeof ov);
        ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
        EnterCriticalSection(&g_ds4_io); g_ds4_h = h; g_ds4_bt = bt; g_ds4_out = out_len; LeaveCriticalSection(&g_ds4_io);
        InterlockedExchange(&g_ds4_connected, 1);
        DS4_VIGEM_CONNECTED(1);
        ds4_rumble_kick();                            /* light bar */
        while (fails < 20) {
            DWORD w;
            ResetEvent(ov.hEvent);
            if (!ReadFile(h, rep, in_len < sizeof rep ? in_len : sizeof rep, &n, &ov)) {
                if (GetLastError() != ERROR_IO_PENDING) {
                    char m[64]; sprintf_s(m, sizeof m, "ds4: read failed (error %lu)", GetLastError()); flog(m);
                    fails += 5; Sleep(50); continue;
                }
                w = WaitForSingleObject(ov.hEvent, 250);
                if (w != WAIT_OBJECT_0) { CancelIo(h); GetOverlappedResult(h, &ov, &n, TRUE); continue; }   /* idle pad: no report yet */
                if (!GetOverlappedResult(h, &ov, &n, FALSE)) {
                    char m[64]; sprintf_s(m, sizeof m, "ds4: read failed (error %lu)", GetLastError()); flog(m);
                    fails += 5; continue;
                }
            }
            fails = 0;
            ds4_parse(rep, n);
        }
        InterlockedExchange(&g_ds4_connected, 0);
        DS4_VIGEM_CONNECTED(0);
        EnterCriticalSection(&g_ds4_lock);
        memset(&g_ds4_state.pad, 0, sizeof g_ds4_state.pad); g_ds4_state.packet++;
        LeaveCriticalSection(&g_ds4_lock);
        CloseHandle(ov.hEvent);
        EnterCriticalSection(&g_ds4_io); g_ds4_h = INVALID_HANDLE_VALUE; CloseHandle(h); LeaveCriticalSection(&g_ds4_io);
        flog("ds4: disconnected");
    }
}

static void ds4_start(void)
{
    if (InterlockedExchange(&g_ds4_started, 1)) return;
    InitializeCriticalSection(&g_ds4_io);
    CloseHandle(CreateThread(NULL, 0, ds4_thread, NULL, 0, NULL));
}


/* ---- keyboard/mouse alongside the DS4 ----
 * The game gives player 1 either the pad or the keyboard (0xcf9f90: pad bindings when a pad is connected, keyboard
 * otherwise), so with the DS4 on, the keyboard and mouse do nothing. Here player 1's own keyboard/mouse bindings
 * (HKCU\Software\Ubisoft\Rayman Legends\Settings\Player0, as set in the game's Controls menu) are read and merged into
 * the DS4 pad, so both work at the same time. Only while the game window is in front. */
static const WCHAR *g_action_names[13] = {
    L"ActionJoinLeave", L"ActionShowMenu", L"ActionBack", L"ActionLeft", L"ActionRight", L"ActionUp", L"ActionDown",
    L"ActionJump", L"ActionHit", L"ActionSprint", L"ActionMurphy", L"ActionMurphyGyroLeft", L"ActionMurphyGyroRight" };
static BYTE g_kb_keys[13] = { 0, VK_ESCAPE, VK_BACK, VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN, VK_SPACE, 'S', VK_LSHIFT, 'W', 'Q', 'E' };
static DWORD g_kb_loaded;

static void kb_load(void)
{
    HKEY k; int i;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Ubisoft\\Rayman Legends\\Settings\\Player0", 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    for (i = 0; i < 13; i++) {
        DWORD rec[4] = { 0 }, n = sizeof rec, type = 0;
        if (RegQueryValueExW(k, g_action_names[i], NULL, &type, (BYTE *)rec, &n) == ERROR_SUCCESS && n >= 12 && rec[0] == 0)
            g_kb_keys[i] = (BYTE)rec[2];         /* type 0 = keyboard/mouse, code = virtual-key (mouse buttons are VK 1/2/4) */
    }
    RegCloseKey(k);
}

int overlay_is_open(void);   /* overlay.cpp */
static int game_in_front(void)
{
    DWORD pid = 0;
    HWND w = GetForegroundWindow();
    if (w) GetWindowThreadProcessId(w, &pid);
    return pid == GetCurrentProcessId();
}

/* Keyboard/mouse -> controller. Player 1's own bindings (Controls menu, registry Player0; mouse buttons bound there
   are VK 1/2/4/5/6) become the pad buttons the game's Xbox defaults use: ShowMenu->Start, Back->B, Jump->A, Hit->X,
   Murphy->Y, Gyro left/right->LB/RB, Sprint->RT, arrows->left stick (full tilt; opposite keys cancel, like a stick).
   Extras so a keyboard/mouse player can do everything a pad does: Enter = A (confirm in menus), mouse left = Hit (X)
   and mouse right = Jump (A) unless those buttons are already bound to something. Only while the game is in front
   and the F1 overlay is closed. */
static void kb_merge(XState *st)
{
    static const WORD btn[13] = { 0, 0x0010, 0x2000, 0, 0, 0, 0, 0x1000, 0x4000, 0, 0x8000, 0x0100, 0x0200 };
    WORD b = 0; int i, any = 0, l = 0, r = 0, u = 0, d = 0, mouse_l_bound = 0, mouse_r_bound = 0;
    DWORD now = GetTickCount();
    if (!g_kb_loaded || now - g_kb_loaded > 2000) { kb_load(); g_kb_loaded = now | 1; }   /* picks up rebinds */
    if (!game_in_front() || overlay_is_open()) return;
    for (i = 1; i < 13; i++) {
        if (g_kb_keys[i] == VK_LBUTTON) mouse_l_bound = 1;
        if (g_kb_keys[i] == VK_RBUTTON) mouse_r_bound = 1;
        if (!g_kb_keys[i] || !(GetAsyncKeyState(g_kb_keys[i]) & 0x8000)) continue;
        any = 1;
        b |= btn[i];
        switch (i) {
        case 3: l = 1; break;
        case 4: r = 1; break;
        case 5: u = 1; break;
        case 6: d = 1; break;
        case 9: st->pad.rt = 255; break;
        }
    }
    if ((GetAsyncKeyState(VK_RETURN) & 0x8000)) { b |= 0x1000; any = 1; }
    if (!mouse_l_bound && (GetAsyncKeyState(VK_LBUTTON) & 0x8000)) { b |= 0x4000; any = 1; }
    if (!mouse_r_bound && (GetAsyncKeyState(VK_RBUTTON) & 0x8000)) { b |= 0x1000; any = 1; }
    if (l != r) st->pad.lx = l ? -32768 : 32767;
    if (u != d) st->pad.ly = u ? 32767 : -32768;
    if (any) { st->pad.buttons |= b; st->packet ^= 0x40000000u | b; }
}

#ifndef DS4_HID_ONLY   /* netpad.c uses only the HID reader and keyboard merge above */
/* ---- XInput hooks ---- */
static DWORD WINAPI hk_XInputGetState(DWORD user, XState *st)
{
    ds4_start();
    if (user < 4) {   /* diagnostics: which pad slots the game polls */
        static int seen[4];
        if (!seen[user]) { char m[80]; seen[user] = 1; sprintf_s(m, sizeof m, "ds4: game polls XInput slot %lu", user); flog(m); }
    }
    if (user == DS4_SLOT) {
        if (!g_ds4_connected) return ERROR_DEVICE_NOT_CONNECTED;
        EnterCriticalSection(&g_ds4_lock);
        *st = g_ds4_state;
        LeaveCriticalSection(&g_ds4_lock);
        {   /* timing diagnostics: how long a button change waited for the game, polls / reports per 5 s, longest poll gap */
            static LONGLONG last_poll, win_start, max_gap; static LONG polls, logged; static WORD seen_btn;
            LONGLONG now = qpc_us();
            if (last_poll && now - last_poll > max_gap) max_gap = now - last_poll;
            last_poll = now; polls++;
            if (st->pad.buttons != seen_btn) {
                if (logged < 60 && st->pad.buttons == g_t_change_btn) {
                    char m[120]; sprintf_s(m, sizeof m, "ds4 timing: buttons %04x reached the game %.1f ms after the pad sent them",
                                           st->pad.buttons, (now - g_t_change) / 1000.0); flog(m); logged++;
                }
                seen_btn = st->pad.buttons;
            }
            if (!win_start) win_start = now;
            if (now - win_start >= 5000000 && logged < 60) {
                char m[160]; LONG r = InterlockedExchange(&g_n_reports, 0);
                sprintf_s(m, sizeof m, "ds4 timing: 5 s: game polls %ld (longest gap %.1f ms), pad reports %ld", polls, max_gap / 1000.0, r);
                flog(m); logged++; polls = 0; max_gap = 0; win_start = now;
            }
        }
        kb_merge(st);
        return ERROR_SUCCESS;
    }
    if (user < 4 && g_slot_user[user] >= 0 && g_real_xget) return g_real_xget(g_slot_user[user], st);
    return ERROR_DEVICE_NOT_CONNECTED;
}

static DWORD WINAPI hk_XInputSetState(DWORD user, XVibration *v)
{
    if (user == DS4_SLOT) {
        BYTE big = (BYTE)(v->left >> 8), small = (BYTE)(v->right >> 8);
        if (!g_ds4_connected) return ERROR_DEVICE_NOT_CONNECTED;
        if (big != g_rumble_big || small != g_rumble_small) { g_rumble_big = big; g_rumble_small = small; ds4_rumble_kick(); }
        return ERROR_SUCCESS;
    }
    if (user < 4 && g_slot_user[user] >= 0 && g_real_xset) return g_real_xset(g_slot_user[user], v);
    return ERROR_DEVICE_NOT_CONNECTED;
}

/* ---- pad list hooks ---- */
typedef void (__fastcall *ListFn)(BYTE *list, void *edx);
typedef BOOL (WINAPI *EnumCb)(const BYTE *inst, BYTE *list);
static ListFn g_orig_xinput_list;
static EnumCb g_orig_enum_cb;

/* replaces the call to the XInput VID/PID list builder at the start of each pad enumeration (list+8 = 0 here) */
static void __fastcall hk_build_list(BYTE *list, void *edx)
{
    BYTE *e = list + 0x10 + DS4_SLOT * 0xf0;
    g_orig_xinput_list(list, edx);
    *(void **)e = NULL;                 /* no DirectInput device */
    *(DWORD *)(e + 4) = DS4_SLOT;
    *(DWORD *)(e + 0xe8) = 0;           /* XInput entry */
    *(DWORD *)(list + 8) = DS4_SLOT + 1;
    g_slot_user[0] = g_slot_user[1] = g_slot_user[2] = g_slot_user[3] = -1;
    g_real_xinput_count = 0;
    ds4_start();
}

static BOOL WINAPI hk_enum_cb(const BYTE *inst, BYTE *list)
{
    DWORD prod = *(const DWORD *)(inst + 0x14);          /* guidProduct.Data1 = VID | PID << 16 */
    DWORD idx = *(DWORD *)(list + 8);
    BOOL r;
    if ((prod & 0xFFFF) == 0x054C && ds4_pid_ok((USHORT)(prod >> 16))) return TRUE;   /* DS4: ours, skip */
    r = g_orig_enum_cb(inst, list);
    if (idx < 4 && *(DWORD *)(list + 8) > idx && *(DWORD *)(list + 0x10 + idx * 0xf0 + 0xe8) == 0)
        g_slot_user[idx] = g_real_xinput_count++;    /* a real Xbox pad: its own XInput index */
    return r;
}

static void ds4_install(BYTE *base, FILE *f)
{
    static const char *pat_s =
        "8B F9 83 3F 00 C7 47 08 00 00 00 00 0F 84 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B 07 8B 08 8B 51 10 6A 01 57 68 ?? ?? ?? ?? 6A 04 50 FF D2";
    BYTE pat[64], mask[64], *at, *call, *push;
    int len = parse_hex(pat_s, pat, mask, 64), count = 0, xhooks = 0;
    DWORD old; char buf[200];
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress);

    InitializeCriticalSection(&g_ds4_lock);
    if (ds4windows_running()) { log_line(f, "SKIP ds4: DS4Windows is running (it gives the game its own pad)"); return; }
    at = find_code(base, pat, mask, len, &count);
    if (!at || count != 1) {
        sprintf_s(buf, sizeof buf, "SKIP ds4: pad list code matched %d times", count); log_line(f, buf); return;
    }
    /* XInputGetState / XInputSetState are imported by ordinal 2 / 3 */
    for (; imp->Name; imp++) {
        IMAGE_THUNK_DATA *names, *iat;
        if (_strnicmp((char *)(base + imp->Name), "xinput", 6) != 0) continue;
        names = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        iat = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            void *fn = NULL;
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) {
                WORD ord = (WORD)IMAGE_ORDINAL(names->u1.Ordinal);
                if (ord == 2) { g_real_xget = (XGetStateFn)iat->u1.Function; fn = (void *)hk_XInputGetState; }
                if (ord == 3) { g_real_xset = (XSetStateFn)iat->u1.Function; fn = (void *)hk_XInputSetState; }
            } else {
                const char *nm = (const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name;
                if (!strcmp(nm, "XInputGetState")) { g_real_xget = (XGetStateFn)iat->u1.Function; fn = (void *)hk_XInputGetState; }
                if (!strcmp(nm, "XInputSetState")) { g_real_xset = (XSetStateFn)iat->u1.Function; fn = (void *)hk_XInputSetState; }
            }
            if (fn && VirtualProtect(&iat->u1.Function, 4, PAGE_READWRITE, &old)) {
                iat->u1.Function = (ULONG_PTR)fn;
                VirtualProtect(&iat->u1.Function, 4, old, &old);
                xhooks++;
            }
        }
    }
    if (xhooks != 2) { sprintf_s(buf, sizeof buf, "SKIP ds4: %d of 2 XInput imports found", xhooks); log_line(f, buf); return; }

    call = at + 18;                                   /* E8 rel32 -> XInput list builder */
    push = at + 33;                                   /* 68 imm32 -> EnumDevices callback */
    g_orig_xinput_list = (ListFn)(call + 5 + *(LONG *)(call + 1));
    g_orig_enum_cb = *(EnumCb *)(push + 1);
    if (VirtualProtect(at, len, PAGE_EXECUTE_READWRITE, &old)) {
        *(LONG *)(call + 1) = (LONG)((BYTE *)hk_build_list - (call + 5));
        *(void **)(push + 1) = (void *)hk_enum_cb;
        VirtualProtect(at, len, old, &old);
        FlushInstructionCache(GetCurrentProcess(), at, len);
        sprintf_s(buf, sizeof buf, "OK   ds4: DualShock 4 bridge as pad 1 (rva %#lx)", (unsigned long)(at - base));
    } else sprintf_s(buf, sizeof buf, "FAIL ds4: VirtualProtect error %lu", GetLastError());
    log_line(f, buf);
}
#endif /* DS4_HID_ONLY */
