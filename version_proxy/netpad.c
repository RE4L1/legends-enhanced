/* ---------- Net pads: 4 virtual controllers for LAN co-op (included from version_proxy.c) ----------
 *
 * Only active while a LAN co-op room is open (hosting or joined) - the overlay calls netpad_set() from its room poll.
 * Otherwise every hook below passes straight through and the game reads its controllers exactly as without us.
 *
 * Active: the game's pad list (InputManager+0x8b8) is rebuilt with 4 XInput entries, entry i = player i+1, and
 * XInputGetState(i) answers from here:
 *   - i == local slot (host 0, guest = its room slot - 1): this PC's own input = every real Xbox pad + a DualShock 4
 *     (HID) + player 1's keyboard bindings, merged. Also published to shared memory for the room code to send.
 *   - other slots: whatever the room code wrote into shared memory (remote players), neutral when nothing.
 * Generic DirectInput pads are not read while active (only XInput pads, DS4 and keyboard).
 *
 * Shared memory "Local\RLOnlineNetPads" (NetPadShm below) - written by version.dll (local) and the Python room
 * code (remote pads). Rebuild trigger: InputManager+0x1334 = 1 with +0x1338 = timeGetTime() 1 s ago (the game's
 * own device-change path 0xcf8d80 / 0xcfe030 rebuilds 500 ms after the flag). */
#define DS4_HID_ONLY    /* the DS4 bridge is not built (no controller input in the DLL since 2026-12-26) */
#include "ds4_bridge.c"
#include <mmsystem.h>
#pragma comment(lib, "winmm.lib")

#define NETPAD_MAGIC 0x504E4C52u   /* 'RLNP' */
typedef struct {
    DWORD magic, version;
    volatile LONG active;          /* 1 = virtual pads in use */
    volatile LONG local_slot;      /* 0..3 */
    volatile DWORD local_packet;   /* bumps when local changes */
    XPad local;                    /* this PC's merged input */
    volatile DWORD packet[4];      /* written by the room code */
    XPad pad[4];                   /* remote players' input (local slot ignored) */
    volatile DWORD frames;         /* XInputGetState calls on slot 0 (liveness) */
    /* ---- lockstep (offset 100) - see the lockstep section below and online_emu/lockstep.py ---- */
    volatile LONG ls_state;        /* 0 off, 1 start requested (Python), 2 running, 3 stalled out (dll gave up) */
    volatile LONG ls_delay;        /* input delay in frames (1..60) */
    volatile LONG ls_seed;         /* shared random seed, applied with the game's srand at frame 0 */
    volatile LONG ls_mask;         /* bit i = player i+1 is in the session */
    volatile LONG ls_frame;        /* last frame this game simulated (-1 before the first) */
    volatile LONG ls_local_hi;     /* local frames 0..ls_local_hi-1 are in the ring */
    volatile LONG ls_wait_ms;      /* how long the current frame has been waiting for input */
    volatile LONG ls_waits;        /* frames that had to wait (count) */
    volatile LONG ls_session;      /* bumps on every start (Python checks it) */
    volatile LONG ls_reserved[3];
    volatile DWORD ls_tag[4][256]; /* frame + 1 when inputs[s][frame % 256] is valid */
    XPad ls_in[4][256];
    volatile DWORD ls_chk[256];    /* per frame: checksum of the game's random state at the start of the frame */
} NetPadShm;
#define LS_RING 256

static NetPadShm *g_np;
static NetPadShm g_np_fallback;
static volatile LONG g_np_want = 0, g_np_slot = 0;   /* requested by the overlay */
static volatile LONG g_np_built = 0;                 /* the pad list currently holds our entries */
static BYTE *g_inmgr;                                /* InputManager (pad list - 0x8b8) */
/* The game does not reset player bindings when pads disappear (0xcfd830 only reassigns present entries), so leaving
   LAN co-op kept player 1 on the gone virtual pad 0 and the keyboard did nothing. Bindings working copy (+0xcb4) and
   defaults (+0xff4), 2 x 0x340 bytes, are saved when the virtual pads go on and put back after they go off. */
#define NP_BIND_OFF 0xcb4
#define NP_BIND_LEN 0x680
static BYTE g_np_saved_bind[NP_BIND_LEN];
static volatile LONG g_np_have_saved, g_np_restore_at;

typedef void (__fastcall *NpListFn)(BYTE *list, void *edx);
typedef BOOL (WINAPI *NpEnumCb)(const BYTE *inst, BYTE *list);
static NpListFn g_np_orig_list;
static NpEnumCb g_np_orig_enum;
static XGetStateFn g_np_real_get;
static XSetStateFn g_np_real_set;

static void np_request_rebuild(void)
{
    if (!g_inmgr) return;
    *(volatile DWORD *)(g_inmgr + 0x1338) = timeGetTime() - 1000;
    *(volatile DWORD *)(g_inmgr + 0x1334) = 1;
}

/* called by the overlay (any thread): on = a LAN room is open; slot = this PC's player index 0..3 */
void netpad_set(int on, int slot)
{
    char m[120];
    if (!g_np) return;
    if (slot < 0 || slot > 3) slot = 0;
    if (InterlockedExchange(&g_np_slot, slot) != slot && on) { g_np->local_slot = slot; }
    if (InterlockedExchange(&g_np_want, on ? 1 : 0) == (on ? 1 : 0)) return;
    g_np->local_slot = slot;
    sprintf_s(m, sizeof m, "netpad: LAN co-op %s - virtual pads %s (this PC = player %d)", on ? "on" : "off",
              on ? "on" : "off", slot + 1);
    flog(m);
    if (on) ds4_start();
    np_request_rebuild();
}

/* ---------- overlay support ----------
 * While the overlay is open this PC's pads drive the overlay only. Blocking happens here, at this PC's own input,
 * so LAN co-op and lockstep sessions keep getting a (neutral) input from this player and stay in sync. Without a
 * session the overlay's last XInputGetState hook (overlay.cpp) zeroes what the game reads. */
static volatile LONG g_pad_block;
void rl_pad_block(int on) { g_pad_block = on ? 1 : 0; }
extern volatile LONG g_ls_running;
int netpad_active(void) { return (g_np_built || g_ls_running) ? 1 : 0; }

/* tests: RLONLINE_TEST_PAD=<file> holding "buttons" in hex (and optional "lx ly") stands in for pad 0 */
int rl_test_pad(XPad *p)
{
    static char path[MAX_PATH]; static int state;      /* 0 unknown, 1 on, 2 off */
    FILE *f = NULL; char line[64] = ""; unsigned b = 0; int lx = 0, ly = 0;
    if (!state) state = GetEnvironmentVariableA("RLONLINE_TEST_PAD", path, sizeof path) ? 1 : 2;
    if (state != 1) return 0;
    memset(p, 0, sizeof *p);
    if (!fopen_s(&f, path, "r") && f) { if (fgets(line, sizeof line, f)) sscanf_s(line, "%x %d %d", &b, &lx, &ly); fclose(f); }
    p->buttons = (WORD)b; p->lx = (SHORT)lx; p->ly = (SHORT)ly;
    return 1;
}

/* this PC's pads, merged, as they really are (no keyboard, not blocked): what the overlay reads */
int rl_pad_poll(XPad *out)
{
    static XGetStateFn xget; static int tried;
    XState st; DWORD i; int any = 0;
    memset(out, 0, sizeof *out);
    if (rl_test_pad(out)) return 1;
    ds4_start();                                             /* DualShock 4 over HID (once) */
    if (!tried) {
        static const char *dlls[] = { "xinput1_4.dll", "xinput1_3.dll", "xinput9_1_0.dll" };
        tried = 1;
        for (i = 0; i < 3 && !xget; i++) { HMODULE m = LoadLibraryA(dlls[i]); if (m) xget = (XGetStateFn)GetProcAddress(m, "XInputGetState"); }
    }
    for (i = 0; i < 4 && xget; i++) {
        static DWORD absent_until[4];                         /* an empty slot is slow to ask: once a second */
        DWORD now = GetTickCount();
        if (absent_until[i] && (LONG)(now - absent_until[i]) < 0) continue;
        memset(&st, 0, sizeof st);
        if (xget(i, &st) != ERROR_SUCCESS) { absent_until[i] = now + 1000; continue; }
        absent_until[i] = 0;
        any = 1;
        out->buttons |= st.pad.buttons;
        if (st.pad.lt > out->lt) out->lt = st.pad.lt;
        if (st.pad.rt > out->rt) out->rt = st.pad.rt;
        if (abs(st.pad.lx) + abs(st.pad.ly) > abs(out->lx) + abs(out->ly)) { out->lx = st.pad.lx; out->ly = st.pad.ly; }
        if (abs(st.pad.rx) + abs(st.pad.ry) > abs(out->rx) + abs(out->ry)) { out->rx = st.pad.rx; out->ry = st.pad.ry; }
    }
    if (g_ds4_connected) {
        XPad d;
        EnterCriticalSection(&g_ds4_lock); d = g_ds4_state.pad; LeaveCriticalSection(&g_ds4_lock);
        any = 1;
        out->buttons |= d.buttons;
        if (d.lt > out->lt) out->lt = d.lt;
        if (d.rt > out->rt) out->rt = d.rt;
        if (abs(d.lx) + abs(d.ly) > abs(out->lx) + abs(out->ly)) { out->lx = d.lx; out->ly = d.ly; }
        if (abs(d.rx) + abs(d.ry) > abs(out->rx) + abs(out->ry)) { out->rx = d.rx; out->ry = d.ry; }
    }
    return any;
}

static void np_read_local(XPad *out)
{
    XState st; DWORD i; int have_axes = 0;
    memset(out, 0, sizeof *out);
    for (i = 0; i < 4 && g_np_real_get; i++) {              /* real Xbox pads, merged */
        memset(&st, 0, sizeof st);
        if (g_np_real_get(i, &st) != ERROR_SUCCESS) continue;
        out->buttons |= st.pad.buttons;
        if (st.pad.lt > out->lt) out->lt = st.pad.lt;
        if (st.pad.rt > out->rt) out->rt = st.pad.rt;
        if (!have_axes || abs(st.pad.lx) + abs(st.pad.ly) > abs(out->lx) + abs(out->ly)) { out->lx = st.pad.lx; out->ly = st.pad.ly; }
        if (!have_axes || abs(st.pad.rx) + abs(st.pad.ry) > abs(out->rx) + abs(out->ry)) { out->rx = st.pad.rx; out->ry = st.pad.ry; }
        have_axes = 1;
    }
    if (g_ds4_connected) {                                   /* DualShock 4 over HID */
        XPad d;
        EnterCriticalSection(&g_ds4_lock); d = g_ds4_state.pad; LeaveCriticalSection(&g_ds4_lock);
        out->buttons |= d.buttons;
        if (d.lt > out->lt) out->lt = d.lt;
        if (d.rt > out->rt) out->rt = d.rt;
        if (abs(d.lx) + abs(d.ly) > abs(out->lx) + abs(out->ly)) { out->lx = d.lx; out->ly = d.ly; }
        if (abs(d.rx) + abs(d.ry) > abs(out->rx) + abs(out->ry)) { out->rx = d.rx; out->ry = d.ry; }
    }
    st.packet = 0; st.pad = *out;                            /* keyboard (player 1's bindings) */
    kb_merge(&st);
    *out = st.pad;
    if (g_pad_block) memset(out, 0, sizeof *out);            /* overlay open: this PC's player stands still */
}

/* ---------- Lockstep ----------
 * Every PC in a sync session runs the same frames with the same inputs. Tick = the game's per-frame input update
 * (call to 0xcfe030 inside 0xc4f8f0, which the main loop runs once per simulated frame). At frame f this PC:
 *   1. records its own input for frame f + delay (its ring slot; Python sends it to the other PCs),
 *   2. waits until every session player's input for frame f is there (frames < delay: neutral for everyone),
 *   3. lets the game read exactly those inputs (XInputGetState answers from g_ls_pad, the own player included).
 * The input update is normally skipped while the window is not in front (0xc4f909 GetForegroundWindow ==
 * [esi+0x78]); during a session it always runs (hk_ls_fg), or the PCs would see different inputs.
 * While a session runs, the game's own keyboard/mouse reading is blocked (overlay hooks), so only the shared
 * inputs reach the game. Waits longer than 15 s end the session on this PC (ls_state 3). */
typedef void (__fastcall *InputUpdFn)(BYTE *mgr, void *edx);
typedef void (__cdecl *SrandFn)(unsigned int);
typedef BYTE *(__cdecl *GetPtdFn)(void);
static InputUpdFn g_ls_orig_update;
static SrandFn g_ls_srand;
static GetPtdFn g_ls_getptd;
void *g_ls_real_getfg;                  /* GetForegroundWindow (read by the naked hook) */
volatile LONG g_ls_running;             /* session running on this PC */
static LONG g_ls_frame, g_ls_session;
static XPad g_ls_pad[4];

int netpad_blocks_input(void) { return g_ls_running ? 1 : 0; }

static DWORD ls_checksum(void)
{
    BYTE *ptd = g_ls_getptd ? g_ls_getptd() : NULL;
    return ptd ? *(DWORD *)(ptd + 0x14) : 0;       /* MSVCR100 _tiddata._holdrand of the game thread */
}

static void ls_tick(void)
{
    NetPadShm *s = g_np;
    LONG st, f, d, i, mask, me;
    char m[160];
    if (!g_np_built) { g_ls_running = 0; return; }
    st = s->ls_state;
    if (st == 1) {                                  /* start: frame 0 from here on every PC */
        g_ls_frame = 0;
        s->ls_frame = -1; s->ls_local_hi = 0; s->ls_waits = 0; s->ls_wait_ms = 0;
        memset((void *)s->ls_tag[s->local_slot], 0, sizeof s->ls_tag[0]);
        if (g_ls_srand) g_ls_srand((unsigned int)s->ls_seed);
        g_ls_session = ++s->ls_session;
        s->ls_state = st = 2;
        sprintf_s(m, sizeof m, "lockstep: session started (players mask %lx, delay %ld frames, this PC = player %ld)",
                  s->ls_mask, s->ls_delay, s->local_slot + 1);
        flog(m);
    }
    if (st != 2) {
        if (g_ls_running) { g_ls_running = 0; flog("lockstep: session ended"); }
        return;
    }
    g_ls_running = 1;
    f = g_ls_frame; d = s->ls_delay; mask = s->ls_mask; me = s->local_slot;
    if (d < 1) d = 1; if (d > 60) d = 60;
    {   /* 1. own input for frame f + d */
        XPad p; LONG k = (f + d) % LS_RING;
        np_read_local(&p);
        if (memcmp(&p, &s->local, sizeof p)) { s->local = p; s->local_packet++; }
        s->ls_in[me][k] = p;
        MemoryBarrier();
        s->ls_tag[me][k] = (DWORD)(f + d + 1);
        s->ls_local_hi = f + d + 1;
    }
    s->ls_chk[f % LS_RING] = ls_checksum();
    /* 2. wait for everyone's input for frame f */
    if (f >= d) {
        DWORD t0 = GetTickCount(), waited = 0;
        for (i = 0; i < 4; i++) {
            if (!(mask & (1 << i))) continue;
            while (s->ls_tag[i][f % LS_RING] != (DWORD)(f + 1)) {
                MSG msg;
                if (s->ls_state != 2) { g_ls_running = 0; flog("lockstep: session ended while waiting"); return; }
                waited = GetTickCount() - t0;
                s->ls_wait_ms = (LONG)waited;
                if (waited > 15000) {
                    sprintf_s(m, sizeof m, "lockstep: no input from player %ld for frame %ld in 15 s - session stopped", i + 1, f);
                    flog(m);
                    s->ls_state = 3; g_ls_running = 0;
                    return;
                }
                PeekMessageA(&msg, NULL, 0, 0, PM_NOREMOVE);   /* keeps Windows from marking the game "not responding" */
                Sleep(waited < 4 ? 0 : 1);
            }
        }
        if (waited) s->ls_waits++;
        s->ls_wait_ms = 0;
    }
    /* 3. this frame's inputs */
    for (i = 0; i < 4; i++) {
        if ((mask & (1 << i)) && f >= d) g_ls_pad[i] = s->ls_in[i][f % LS_RING];
        else memset(&g_ls_pad[i], 0, sizeof g_ls_pad[i]);
    }
    s->ls_frame = f;
    g_ls_frame = f + 1;
}

static void __fastcall hk_ls_update(BYTE *mgr, void *edx)
{
    ls_tick();
    g_ls_orig_update(mgr, edx);
}

/* replaces `call [GetForegroundWindow]` (+nop) at the start of the input-update condition; esi = the caller's object */
__declspec(naked) static void hk_ls_fg(void)
{
    __asm {
        cmp g_ls_running, 0
        je real
        mov eax, [esi + 0x78]
        ret
    real:
        jmp dword ptr [g_ls_real_getfg]
    }
}

static void *np_find_import(BYTE *base, const char *dll_prefix, const char *name)
{
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_IMPORT_DESCRIPTOR *imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT].VirtualAddress);
    for (; imp->Name; imp++) {
        IMAGE_THUNK_DATA *names, *iat;
        if (_strnicmp((char *)(base + imp->Name), dll_prefix, strlen(dll_prefix)) != 0) continue;
        names = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        iat = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++)
            if (!IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal) &&
                !strcmp((const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name, name))
                return (void *)iat->u1.Function;
    }
    return NULL;
}

static void lockstep_install(BYTE *base, FILE *f)
{
    static const char *pat_s =
        "FF 15 ?? ?? ?? ?? 8B 0D ?? ?? ?? ?? 85 C9 74 10 3B 46 78 74 06 83 7E 0C 00 74 05 E8 ?? ?? ?? ??";
    BYTE pat[64], mask[64], *at, *call; int len = parse_hex(pat_s, pat, mask, 64), count = 0;
    DWORD old; char buf[200]; HMODULE crt;
    at = find_code(base, pat, mask, len, &count);
    if (!at || count != 1) { sprintf_s(buf, sizeof buf, "SKIP lockstep: input-update code matched %d times", count); log_line(f, buf); return; }
    g_ls_srand = (SrandFn)np_find_import(base, "msvcr", "srand");
    crt = GetModuleHandleA("msvcr100.dll");
    g_ls_getptd = crt ? (GetPtdFn)GetProcAddress(crt, "_getptd") : NULL;
    g_ls_real_getfg = **(void ***)(at + 2);
    call = at + 27;
    g_ls_orig_update = (InputUpdFn)(call + 5 + *(LONG *)(call + 1));
    if (VirtualProtect(at, len, PAGE_EXECUTE_READWRITE, &old)) {
        at[0] = 0xE8; *(LONG *)(at + 1) = (LONG)((BYTE *)hk_ls_fg - (at + 5)); at[5] = 0x90;
        *(LONG *)(call + 1) = (LONG)((BYTE *)hk_ls_update - (call + 5));
        VirtualProtect(at, len, old, &old);
        FlushInstructionCache(GetCurrentProcess(), at, len);
        sprintf_s(buf, sizeof buf, "OK   lockstep: frame gate on the input update (rva %#lx, srand %s, checksum %s)",
                  (unsigned long)(at - base), g_ls_srand ? "found" : "MISSING", g_ls_getptd ? "on" : "off");
    } else sprintf_s(buf, sizeof buf, "FAIL lockstep: VirtualProtect error %lu", GetLastError());
    log_line(f, buf);
}

static DWORD WINAPI hk_np_XInputGetState(DWORD user, XState *st)
{
    if (!g_np_built) return g_np_real_get ? g_np_real_get(user, st) : ERROR_DEVICE_NOT_CONNECTED;
    if (user >= 4) return ERROR_DEVICE_NOT_CONNECTED;
    if (user == 0) g_np->frames++;
    if (g_ls_running) { st->pad = g_ls_pad[user]; st->packet = (DWORD)g_ls_frame; return ERROR_SUCCESS; }
    if ((LONG)user == g_np->local_slot) {
        XPad p;
        np_read_local(&p);
        if (memcmp(&p, &g_np->local, sizeof p)) { g_np->local = p; g_np->local_packet++; }
        st->pad = p; st->packet = g_np->local_packet;
    } else {
        st->pad = g_np->pad[user]; st->packet = g_np->packet[user];
    }
    return ERROR_SUCCESS;
}

static DWORD WINAPI hk_np_XInputSetState(DWORD user, XVibration *v)
{
    DWORD i;
    if (!g_np_built) return g_np_real_set ? g_np_real_set(user, v) : ERROR_DEVICE_NOT_CONNECTED;
    if (user >= 4) return ERROR_DEVICE_NOT_CONNECTED;
    if ((LONG)user == g_np->local_slot) {                    /* rumble only this PC's own pads */
        BYTE big = (BYTE)(v->left >> 8), small = (BYTE)(v->right >> 8);
        for (i = 0; i < 4 && g_np_real_set; i++) g_np_real_set(i, v);
        if (big != g_rumble_big || small != g_rumble_small) { g_rumble_big = big; g_rumble_small = small; ds4_rumble_kick(); }
    }
    return ERROR_SUCCESS;
}

/* replaces the call to the XInput VID/PID list builder at the start of each pad enumeration (list+8 = 0 here) */
static void __fastcall hk_np_build_list(BYTE *list, void *edx)
{
    int i;
    LONG was = g_np_built;
    g_inmgr = list - 0x8b8;
    if (!was && g_np_want) {            /* going on: remember this PC's own bindings */
        memcpy(g_np_saved_bind, g_inmgr + NP_BIND_OFF, NP_BIND_LEN);
        g_np_have_saved = 1;
    }
    g_np_orig_list(list, edx);
    g_np_built = g_np_want;
    if (was && !g_np_built && g_np_have_saved) g_np_restore_at = (LONG)(GetTickCount() + 600) | 1;
    g_np->active = g_np_built;
    if (!g_np_built) { g_np->ls_state = 0; g_ls_running = 0; flog("netpad: pad list rebuilt - real controllers"); return; }
    for (i = 0; i < 4; i++) {
        BYTE *e = list + 0x10 + i * 0xf0;
        *(void **)e = NULL;             /* no DirectInput device */
        *(DWORD *)(e + 4) = i;          /* XInput user index the game will poll */
        *(DWORD *)(e + 0xe8) = 0;       /* XInput entry */
    }
    *(DWORD *)(list + 8) = 4;
    flog("netpad: pad list rebuilt - 4 virtual pads");
}

static BOOL WINAPI hk_np_enum_cb(const BYTE *inst, BYTE *list)
{
    if (g_np_built) return TRUE;        /* DIENUM_CONTINUE without adding: all 4 entries are ours */
    return g_np_orig_enum(inst, list);
}

static DWORD WINAPI np_restore_thread(LPVOID unused)
{
    (void)unused;
    for (;;) {
        LONG at = g_np_restore_at;
        Sleep(100);
        if (!at || g_np_built || (LONG)(GetTickCount() - (DWORD)at) < 0) continue;
        if (InterlockedCompareExchange(&g_np_restore_at, 0, at) != at) continue;
        memcpy(g_inmgr + NP_BIND_OFF, g_np_saved_bind, NP_BIND_LEN);   /* after the game's own reassignment */
        g_np_have_saved = 0;
        flog("netpad: put back this PC's own controller bindings");
    }
}

static void netpad_install(BYTE *base, FILE *f)
{
    static const char *pat_s =
        "8B F9 83 3F 00 C7 47 08 00 00 00 00 0F 84 ?? ?? ?? ?? E8 ?? ?? ?? ?? 8B 07 8B 08 8B 51 10 6A 01 57 68 ?? ?? ?? ?? 6A 04 50 FF D2";
    static const char *flag_s = "56 8B F1 C7 86 34 13 00 00 01 00 00 00 FF 15 ?? ?? ?? ?? 89 86 38 13 00 00 5E C3";
    BYTE pat[64], mask[64], *at, *call, *push;
    int len = parse_hex(pat_s, pat, mask, 64), count = 0, fcount = 0, xhooks = 0;
    DWORD old; char buf[200]; HANDLE map;
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY *dir = &nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    IMAGE_IMPORT_DESCRIPTOR *imp = (IMAGE_IMPORT_DESCRIPTOR *)(base + dir->VirtualAddress);

    InitializeCriticalSection(&g_ds4_lock);
    map = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(NetPadShm), "Local\\RLOnlineNetPads");
    g_np = map ? (NetPadShm *)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(NetPadShm)) : NULL;
    if (!g_np) g_np = &g_np_fallback;
    memset(g_np, 0, sizeof *g_np);
    g_np->magic = NETPAD_MAGIC; g_np->version = 1;

    at = find_code(base, pat, mask, len, &count);
    { BYTE fp[40], fm[40]; int fl = parse_hex(flag_s, fp, fm, 40); find_code(base, fp, fm, fl, &fcount); }
    if (!at || count != 1 || fcount != 1) {
        sprintf_s(buf, sizeof buf, "SKIP netpad: pad list code matched %d times, rebuild flag code %d times", count, fcount);
        log_line(f, buf); return;
    }
    for (; imp->Name; imp++) {                               /* XInputGetState / SetState: ordinal 2 / 3 */
        IMAGE_THUNK_DATA *names, *iat;
        if (_strnicmp((char *)(base + imp->Name), "xinput", 6) != 0) continue;
        names = (IMAGE_THUNK_DATA *)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        iat = (IMAGE_THUNK_DATA *)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; names++, iat++) {
            void *fn = NULL; int get = -1;
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) {
                WORD ord = (WORD)IMAGE_ORDINAL(names->u1.Ordinal);
                if (ord == 2) get = 1; else if (ord == 3) get = 0;
            } else {
                const char *nm = (const char *)((IMAGE_IMPORT_BY_NAME *)(base + names->u1.AddressOfData))->Name;
                if (!strcmp(nm, "XInputGetState")) get = 1; else if (!strcmp(nm, "XInputSetState")) get = 0;
            }
            if (get == 1) { g_np_real_get = (XGetStateFn)iat->u1.Function; fn = (void *)hk_np_XInputGetState; }
            if (get == 0) { g_np_real_set = (XSetStateFn)iat->u1.Function; fn = (void *)hk_np_XInputSetState; }
            if (fn && VirtualProtect(&iat->u1.Function, 4, PAGE_READWRITE, &old)) {
                iat->u1.Function = (ULONG_PTR)fn;
                VirtualProtect(&iat->u1.Function, 4, old, &old);
                xhooks++;
            }
        }
    }
    if (xhooks != 2) { sprintf_s(buf, sizeof buf, "SKIP netpad: %d of 2 XInput imports found", xhooks); log_line(f, buf); return; }

    call = at + 18;                                          /* E8 rel32 -> XInput list builder */
    push = at + 33;                                          /* 68 imm32 -> EnumDevices callback */
    g_np_orig_list = (NpListFn)(call + 5 + *(LONG *)(call + 1));
    g_np_orig_enum = *(NpEnumCb *)(push + 1);
    if (VirtualProtect(at, len, PAGE_EXECUTE_READWRITE, &old)) {
        *(LONG *)(call + 1) = (LONG)((BYTE *)hk_np_build_list - (call + 5));
        *(void **)(push + 1) = (void *)hk_np_enum_cb;
        VirtualProtect(at, len, old, &old);
        FlushInstructionCache(GetCurrentProcess(), at, len);
        CloseHandle(CreateThread(NULL, 0, np_restore_thread, NULL, 0, NULL));
        lockstep_install(base, f);
        sprintf_s(buf, sizeof buf, "OK   netpad: virtual pads ready, off until a LAN co-op room opens (rva %#lx)", (unsigned long)(at - base));
    } else sprintf_s(buf, sizeof buf, "FAIL netpad: VirtualProtect error %lu", GetLastError());
    log_line(f, buf);
}
