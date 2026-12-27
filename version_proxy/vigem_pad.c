/* ---------- DualShock 4 -> virtual Xbox 360 pad through ViGEmBus (development DLL only; included from version_proxy.c)
 * The DS4 is read from HID (ds4_bridge.c's reader) and fed to a virtual Xbox 360 controller on the ViGEmBus driver
 * (Nefarius, installed with DS4Windows), the way DS4Windows does it. The game then finds a real-looking Xbox 360 pad
 * (045E:028E) on its own XInput path: nothing in the game's input code is changed. Only the real DS4 is left out of
 * the game's DirectInput pad list, so it is not seen twice. Rumble from the game goes back to the DS4.
 * Off when: the publishing build, ViGEmBus is missing, DS4Windows runs (it does all this itself), enhanced.ini
 * [dev] vigem=0. The virtual pad goes away by itself when the game ends (ViGEmBus unplugs a closed handle's pads).
 * Bus protocol: ViGEmClient (MIT) / ViGEmBus 1.17+ IOCTLs, written here from its public headers. */
#include <winioctl.h>
static const GUID k_vigem_bus = { 0x96E42B22, 0xF5E9, 0x42F8, { 0xB0, 0x43, 0xED, 0x0F, 0x93, 0x2F, 0x01, 0x4F } };
#define VIGEM_IOCTL_W(i)  CTL_CODE(FILE_DEVICE_BUS_EXTENDER, i, METHOD_BUFFERED, FILE_WRITE_DATA)
#define VIGEM_IOCTL_RW(i) CTL_CODE(FILE_DEVICE_BUS_EXTENDER, i, METHOD_BUFFERED, FILE_WRITE_DATA | FILE_READ_DATA)
#define IOCTL_VIGEM_PLUGIN_TARGET       VIGEM_IOCTL_W(0x801)
#define IOCTL_VIGEM_UNPLUG_TARGET       VIGEM_IOCTL_W(0x802)
#define IOCTL_VIGEM_CHECK_VERSION       VIGEM_IOCTL_W(0x803)
#define IOCTL_VIGEM_WAIT_DEVICE_READY   VIGEM_IOCTL_W(0x804)
#define IOCTL_XUSB_REQUEST_NOTIFICATION VIGEM_IOCTL_RW(0xA01)
#define IOCTL_XUSB_SUBMIT_REPORT        VIGEM_IOCTL_W(0xA02)
typedef struct { ULONG Size, Version; } VgVersion;
typedef struct { ULONG Size, SerialNo; int TargetType; USHORT VendorId, ProductId; } VgPlugin;   /* 0 = Xbox 360 */
typedef struct { ULONG Size, SerialNo; } VgSerial;
typedef struct { ULONG Size, SerialNo; XPad Report; } VgReport;
typedef struct { ULONG Size, SerialNo; UCHAR LargeMotor, SmallMotor, LedNumber; } VgNotify;

static HANDLE g_vg_bus = INVALID_HANDLE_VALUE;
static volatile LONG g_vg_serial;                 /* plugged pad's serial, 0 = none */
static CRITICAL_SECTION g_vg_lock;

static BOOL vg_ioctl(DWORD code, void *in, DWORD inlen, void *out, DWORD outlen, DWORD wait_ms)
{
    OVERLAPPED ov; DWORD n = 0; BOOL ok;
    memset(&ov, 0, sizeof ov);
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    ok = DeviceIoControl(g_vg_bus, code, in, inlen, out, outlen, &n, &ov);
    if (!ok && GetLastError() == ERROR_IO_PENDING) {
        if (WaitForSingleObject(ov.hEvent, wait_ms) == WAIT_OBJECT_0) ok = GetOverlappedResult(g_vg_bus, &ov, &n, FALSE);
        else { CancelIoEx(g_vg_bus, &ov); GetOverlappedResult(g_vg_bus, &ov, &n, TRUE); ok = FALSE; }
    }
    CloseHandle(ov.hEvent);
    return ok;
}

static int vg_open(void)                          /* 1 = the bus is there and speaks our version */
{
    HDEVINFO set = SetupDiGetClassDevsA(&k_vigem_bus, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    SP_DEVICE_INTERFACE_DATA ifd; DWORD need = 0; VgVersion v;
    if (set == INVALID_HANDLE_VALUE) return 0;
    ifd.cbSize = sizeof ifd;
    if (SetupDiEnumDeviceInterfaces(set, NULL, &k_vigem_bus, 0, &ifd)) {
        SP_DEVICE_INTERFACE_DETAIL_DATA_A *det;
        SetupDiGetDeviceInterfaceDetailA(set, &ifd, NULL, 0, &need, NULL);
        if (need && (det = (SP_DEVICE_INTERFACE_DETAIL_DATA_A *)malloc(need)) != NULL) {
            det->cbSize = sizeof *det;
            if (SetupDiGetDeviceInterfaceDetailA(set, &ifd, det, need, NULL, NULL))
                g_vg_bus = CreateFileA(det->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                       OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_NO_BUFFERING | FILE_FLAG_WRITE_THROUGH | FILE_FLAG_OVERLAPPED, NULL);
            free(det);
        }
    }
    SetupDiDestroyDeviceInfoList(set);
    if (g_vg_bus == INVALID_HANDLE_VALUE) return 0;
    v.Size = sizeof v; v.Version = 0x0001;
    if (!vg_ioctl(IOCTL_VIGEM_CHECK_VERSION, &v, sizeof v, NULL, 0, 2000)) { CloseHandle(g_vg_bus); g_vg_bus = INVALID_HANDLE_VALUE; return 0; }
    return 1;
}

static DWORD WINAPI vg_rumble_thread(LPVOID arg)  /* the game's rumble for the virtual pad -> the DS4 */
{
    ULONG serial = (ULONG)(ULONG_PTR)arg;
    while ((ULONG)g_vg_serial == serial) {
        VgNotify n; memset(&n, 0, sizeof n); n.Size = sizeof n; n.SerialNo = serial;
        if (!vg_ioctl(IOCTL_XUSB_REQUEST_NOTIFICATION, &n, sizeof n, &n, sizeof n, 1000)) continue;   /* 1 s: re-check */
        if (n.LargeMotor != g_rumble_big || n.SmallMotor != g_rumble_small) {
            g_rumble_big = n.LargeMotor; g_rumble_small = n.SmallMotor; ds4_rumble_kick();
        }
    }
    return 0;
}

static void vg_plug(void)                         /* the DS4 connected: a virtual Xbox 360 pad appears */
{
    ULONG s; char m[96];
    if (g_vg_bus == INVALID_HANDLE_VALUE || g_vg_serial) return;
    EnterCriticalSection(&g_vg_lock);
    for (s = 1; s <= 16 && !g_vg_serial; s++) {
        VgPlugin p = { sizeof(VgPlugin), s, 0, 0x045E, 0x028E };
        if (vg_ioctl(IOCTL_VIGEM_PLUGIN_TARGET, &p, sizeof p, NULL, 0, 3000)) {
            VgSerial w = { sizeof(VgSerial), s };
            vg_ioctl(IOCTL_VIGEM_WAIT_DEVICE_READY, &w, sizeof w, NULL, 0, 5000);
            InterlockedExchange(&g_vg_serial, (LONG)s);
            CloseHandle(CreateThread(NULL, 0, vg_rumble_thread, (LPVOID)(ULONG_PTR)s, 0, NULL));
        }
    }
    LeaveCriticalSection(&g_vg_lock);
    sprintf_s(m, sizeof m, g_vg_serial ? "vigem: virtual Xbox 360 pad plugged in (serial %ld)" : "vigem: could not plug in a virtual pad", g_vg_serial);
    flog(m);
}

static void vg_unplug(void)                       /* the DS4 went away: so does the virtual pad */
{
    LONG s = InterlockedExchange(&g_vg_serial, 0);
    if (s) { VgSerial u = { sizeof(VgSerial), (ULONG)s }; vg_ioctl(IOCTL_VIGEM_UNPLUG_TARGET, &u, sizeof u, NULL, 0, 3000); flog("vigem: virtual pad unplugged"); }
}

static void vigem_submit(const XPad *p)           /* every changed DS4 state, straight from the HID reader */
{
    LONG s = g_vg_serial;
    if (s) { VgReport r; r.Size = sizeof r; r.SerialNo = (ULONG)s; r.Report = *p; vg_ioctl(IOCTL_XUSB_SUBMIT_REPORT, &r, sizeof r, NULL, 0, 50); }
}
/* the DS4 dropping out (Bluetooth hiccup, pad off) leaves the virtual pad plugged in, at rest: the game never has to
   find its controller again. It goes away with the game. */
static void vigem_connected(int on)
{
    if (on) { vg_plug(); return; }
    { XPad rest; memset(&rest, 0, sizeof rest); vigem_submit(&rest); }
    (void)vg_unplug;
}

/* the game's DirectInput pad list: leave the real DS4 out (the virtual Xbox 360 pad stands for it) */
typedef BOOL (WINAPI *VgEnumCb)(const BYTE *inst, BYTE *list);
static VgEnumCb g_vg_orig_enum_cb;
static BOOL WINAPI hk_vg_enum_cb(const BYTE *inst, BYTE *list)
{
    DWORD prod = *(const DWORD *)(inst + 0x14);          /* guidProduct.Data1 = VID | PID << 16 */
    if ((prod & 0xFFFF) == 0x054C && ds4_pid_ok((USHORT)(prod >> 16))) return TRUE;
    return g_vg_orig_enum_cb(inst, list);
}

static void vigem_install(BYTE *base, FILE *f)
{
    static const char *pat_s =
        "8B F9 83 3F 00 C7 47 08 00 00 00 00 0F 84 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B 07 8B 08 8B 51 10 6A 01 57 68 ?? ?? ?? ?? 6A 04 50 FF D2";
    BYTE pat[64], mask[64], *at, *push; int len = parse_hex(pat_s, pat, mask, 64), count = 0; DWORD old;
    char buf[160], ini[MAX_PATH], *sl;
    InitializeCriticalSection(&g_vg_lock);
    strcpy_s(ini, MAX_PATH, g_logpath);
    if (ini[0] && (sl = strrchr(ini, '\\')) != NULL) {
        strcpy_s(sl + 1, MAX_PATH - (sl + 1 - ini), "enhanced.ini");
        if (!GetPrivateProfileIntA("dev", "vigem", 1, ini)) { log_line(f, "OFF  vigem: [dev] vigem=0"); return; }
    }
    if (ds4windows_running()) { log_line(f, "SKIP vigem: DS4Windows is running (it gives the game its own Xbox pad)"); return; }
    if (!vg_open()) { log_line(f, "SKIP vigem: ViGEmBus driver not found: the game reads the DS4 as stock"); return; }
    at = find_code(base, pat, mask, len, &count);
    if (!at || count != 1) { sprintf_s(buf, sizeof buf, "SKIP vigem: pad list code matched %d times", count); log_line(f, buf);
                             CloseHandle(g_vg_bus); g_vg_bus = INVALID_HANDLE_VALUE; return; }
    push = at + 33;                                   /* 68 imm32 -> DirectInput EnumDevices callback */
    g_vg_orig_enum_cb = *(VgEnumCb *)(push + 1);
    if (!VirtualProtect(push + 1, 4, PAGE_EXECUTE_READWRITE, &old)) { log_line(f, "FAIL vigem: VirtualProtect"); return; }
    *(void **)(push + 1) = (void *)hk_vg_enum_cb;
    VirtualProtect(push + 1, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), push, 5);
    g_ds4_vigem = 1;
    ds4_start();                                      /* HID reader: plugs the virtual pad in when the DS4 is there */
    sprintf_s(buf, sizeof buf, "OK   vigem: DualShock 4 -> virtual Xbox 360 pad (ViGEmBus); real DS4 left out of the game's list (rva %#lx)",
              (unsigned long)(push - base));
    log_line(f, buf);
}
