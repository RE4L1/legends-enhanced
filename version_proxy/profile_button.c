/* Profile button on the My Card screen (My Stuff), as on the console versions.
 *
 * The card menu (menuHomeMyCard / player cards) has an item "itemGamertag" (StringID 0xf6b99b99, the Xbox gamer card
 * button). The PC exe hides it every time it sets the card up (5 places: setActive(0) + flags |= 0x2a0) and its press
 * handler skips it. On PS4/Switch it is the "Profile" button (text 6663), labelled from a template field PC lacks.
 *
 * Here, when the "Profile Button" mod is applied (it adds text 14663 "Profile" in 13 languages):
 *  - each hide goes through profile_vis(): on the My Card screen (the card's actor id is menuHomeMyCard) the button is
 *    shown and labelled the way the exe labels "Add friend" (template loc text -> setText), with the loc id swapped
 *    for 14663; anywhere else it is hidden exactly as before;
 *  - the press handler's "skip itemGamertag" jump goes through profile_press() first, which opens the player's Steam
 *    profile in the Steam overlay (overlay.cpp).
 * Everything is found by byte pattern (Steam and AIO exes); if any pattern is missing nothing is changed.
 */
#define PROFILE_TEXT_ID   14663u
#define ID_GAMERTAG       0xf6b99b99u
#define ID_MENU_MYCARD    0x1f6c5c54u
#define TEXT_ADD_FRIEND   0x1450u

int rl_mod_applied(const char *suffix);        /* mods.cpp: a mod whose id ends with suffix is applied */
int rl_steam_profile_open(void);               /* overlay.cpp */

/* the exe's functions, found through the "Add friend" labelling code */
typedef void *(__fastcall *LocTextFn)(void *loctext, void *edx, void *out_string);   /* thiscall */
typedef void  (__fastcall *StrFreeFn)(void *str, void *edx, void *data);
typedef void  (__fastcall *FlagFn)(void *item, void *edx, int on, int flag);
typedef void  (__fastcall *GreyFn)(void *item, void *edx, int grey);
typedef void  (__fastcall *VBoolFn)(void *self, void *edx, int v);
typedef void  (__fastcall *VPtrFn)(void *self, void *edx, void *p);
typedef void *(__fastcall *FindFn)(void *card, void *edx, DWORD id);              /* thiscall: the item's text part */
static FindFn g_pb_find; static LocTextFn g_pb_loc; static StrFreeFn g_pb_free; static FlagFn g_pb_flag; static GreyFn g_pb_grey;
static BYTE *g_pb_act_target;
static int g_pb_on = -1;                       /* the mod applied? (asked once) */
static FILE *g_pb_log_f;

static int pb_enabled(void)
{
    if (g_pb_on < 0) g_pb_on = rl_mod_applied(".ProfileButton") ? 1 : 0;
    return g_pb_on;
}

static void pb_show(void *card, void *item)
{
    /* the button's own part, as the hide sites found it: show it again */
    ((VBoolFn)(*(void ***)item)[0x88 / 4])(item, 0, 1);    /* setActive(1) */
    *(DWORD *)((BYTE *)item + 0x2c) &= ~0x2a0u;
    {   /* its text part, found the way the exe finds "Add friend" before labelling it, and labelled the same way */
        void *t = g_pb_find(card, 0, ID_GAMERTAG), **vt, *s;
        BYTE *tpl = *(BYTE **)((BYTE *)card + 0xc);
        DWORD fake[16]; BYTE str[0x40]; int i, found = 0;
        static int logged;
        memcpy(fake, tpl + 0x54, 0x1c);                    /* the template's "Add friend" / "Pending invitation" text */
        for (i = 0; i < 7; i++) if (fake[i] == TEXT_ADD_FRIEND || fake[i] == TEXT_ADD_FRIEND + 1) { fake[i] = PROFILE_TEXT_ID; found = 1; break; }
        if (!logged++) {
            FILE *lf = NULL; char b[160];
            sprintf_s(b, sizeof b, "profile button: shown on My Card; text part %s, label %s", t ? "found" : "NOT found",
                      t && found ? "Profile" : "not set");
            if (g_logpath[0] && fopen_s(&lf, g_logpath, "a") == 0 && lf) { log_line(lf, b); fclose(lf); }
        }
        if (!t) return;
        vt = *(void ***)t;
        if (found) {
            memset(str, 0, sizeof str);
            s = g_pb_loc(fake, 0, str);
            ((VPtrFn)vt[0x9c / 4])(t, 0, s);               /* setText */
            if (*(DWORD *)(str + 0x10) == 0) g_pb_free(str, 0, *(void **)str);
        }
        ((VBoolFn)vt[0x88 / 4])(t, 0, 1);
        g_pb_flag(t, 0, 1, 0x80);
        g_pb_grey(t, 0, 0);
        *(DWORD *)((BYTE *)t + 0x2c) &= ~0x2a0u;
    }
}

/* called instead of the exe's "hide itemGamertag"; card = the card menu component, item = the button (may be NULL) */
static void __stdcall profile_vis(void *card, void *item)
{
    int mine = 0;
    if (!item) return;
    __try {
        BYTE *actor = *(BYTE **)((BYTE *)card + 8);
        mine = pb_enabled() && actor && *(DWORD *)(actor + 0x28) == ID_MENU_MYCARD;
        if (mine) { pb_show(card, item); return; }
    } __except (EXCEPTION_EXECUTE_HANDLER) { mine = 0; }
    ((VBoolFn)(*(void ***)item)[0x88 / 4])(item, 0, 0);    /* the exe's own: setActive(0), flags |= 0x2a0 */
    *(DWORD *)((BYTE *)item + 0x2c) |= 0x2a0u;
}

static void __stdcall profile_pressed(void)
{
    FILE *lf = NULL;
    if (g_logpath[0] && fopen_s(&lf, g_logpath, "a") == 0 && lf) { log_line(lf, "profile button: pressed"); fclose(lf); }
    if (pb_enabled()) rl_steam_profile_open();
}
static __declspec(naked) void profile_press_stub(void)
{
    __asm {
        pushad
        pushfd
        call profile_pressed
        popfd
        popad
        jmp dword ptr [g_pb_act_target]
    }
}

static BYTE *pb_find(BYTE *base, const char *hex, int *count)
{
    BYTE pat[128], mask[128]; int n = parse_hex(hex, pat, mask, 128);
    return find_code(base, pat, mask, n, count);
}
static BYTE *pb_rel(BYTE *at) { return at + 4 + *(int *)at; }   /* target of a rel32 at `at` */

static int pb_write(BYTE *at, const BYTE *b, int n)
{
    DWORD old;
    if (!VirtualProtect(at, n, PAGE_EXECUTE_READWRITE, &old)) return 0;
    memcpy(at, b, n);
    VirtualProtect(at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, n);
    return 1;
}

static void profile_button_install(BYTE *base, FILE *f)
{
    static const char *HIDE[3] = {   /* find(gamertag); item = eax -> edi or esi; if (item) item->setActive(0), flags |= 0x2a0 */
        "C7 00 99 9B B9 F6 E8 ?? ?? ?? ?? 8B F8 85 FF 74 15 8B 17 8B 82 88 00 00 00 6A 00 8B CF FF D0 81 4F 2C A0 02 00 00",
        "C7 00 99 9B B9 F6 E8 ?? ?? ?? ?? 8B F8 85 FF 74 15 8B 07 8B 90 88 00 00 00 6A 00 8B CF FF D2 81 4F 2C A0 02 00 00",
        "C7 00 99 9B B9 F6 E8 ?? ?? ?? ?? 8B F0 85 F6 74 15 8B 16 8B 82 88 00 00 00 6A 00 8B CE FF D0 81 4E 2C A0 02 00 00",
    };
    static const char *FIND = "51 8B C4 8B CF C7 00 EB E8 34 40 E8 ?? ?? ?? ?? 8B F0 85 F6 0F 84";   /* find(itemHomePlayerCardFriend) */
    static const char *ACT = "81 38 99 9B B9 F6 0F 84 ?? ?? ?? ?? 8D 4D 08 51 8B CF E8";
    static const char *TXT = "8B 4F 0C 8D 55 E8 52 8D 49 54 E8 ?? ?? ?? ?? 50 8B 83 9C 00 00 00 8B CE FF D0 83 7D F8 00 75 0C "
                             "8B 4D E8 51 8D 4D E8 E8 ?? ?? ?? ?? 8B 16 8B 82 88 00 00 00 6A 01 8B CE FF D0 68 80 00 00 00 "
                             "6A 01 8B CE E8 ?? ?? ?? ?? 6A 00 8B CE E8 ?? ?? ?? ??";
    BYTE *hide[6], *act, *txt; int nh = 0, i, k, c; char buf[160];
    g_pb_log_f = f;
    txt = pb_find(base, TXT, &c);
    if (!txt || c != 1) { sprintf_s(buf, sizeof buf, "SKIP profile button: text code matched %d times", c); log_line(f, buf); return; }
    { BYTE *fd = pb_find(base, FIND, &c);
      if (!fd || c != 1) { sprintf_s(buf, sizeof buf, "SKIP profile button: text part lookup matched %d times", c); log_line(f, buf); return; }
      g_pb_find = (FindFn)pb_rel(fd + 12); }
    act = pb_find(base, ACT, &c);
    if (!act || c != 1) { sprintf_s(buf, sizeof buf, "SKIP profile button: press handler matched %d times", c); log_line(f, buf); return; }
    for (k = 0; k < 3; k++) {          /* every match of each hide pattern (2 + 2 + 1 in v1.3.140380) */
        BYTE pat[64], mask[64]; int n = parse_hex(HIDE[k], pat, mask, 64);
        IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
        IMAGE_SECTION_HEADER *sec = IMAGE_FIRST_SECTION(nt); WORD s;
        for (s = 0; s < nt->FileHeader.NumberOfSections; s++, sec++) {
            BYTE *p = base + sec->VirtualAddress, *end = p + sec->Misc.VirtualSize;
            if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
            for (; p + n <= end && nh < 6; p++) {
                int j; for (j = 0; j < n; j++) if (mask[j] && p[j] != pat[j]) break;
                if (j == n) hide[nh++] = p;
            }
        }
    }
    if (nh != 5) { sprintf_s(buf, sizeof buf, "SKIP profile button: %d hide sites (expected 5)", nh); log_line(f, buf); return; }
    g_pb_loc = (LocTextFn)pb_rel(txt + 11); g_pb_free = (StrFreeFn)pb_rel(txt + 40);
    g_pb_flag = (FlagFn)pb_rel(txt + 68);   g_pb_grey = (GreyFn)pb_rel(txt + 77);
    for (i = 0; i < nh; i++) {
        /* edi sites: keep "mov edi,eax", replace from "test edi,edi" (25 bytes) with push edi; push esi; call profile_vis.
           esi site: the card is still in esi before "mov esi,eax": replace from there (27 bytes) with push eax; push esi;
           call (the function only pops and returns after it). The rest is NOPs. */
        BYTE *at = hide[i], code[27]; int esi_item = at[12] == 0xF0;
        BYTE *w = at + (esi_item ? 11 : 13); int len = esi_item ? 27 : 25;
        memset(code, 0x90, sizeof code);
        code[0] = esi_item ? 0x50 : 0x57; code[1] = 0x56;
        code[2] = 0xE8; *(int *)(code + 3) = (int)((BYTE *)profile_vis - (w + 7));
        pb_write(w, code, len);
    }
    g_pb_act_target = pb_rel(act + 8);
    { BYTE j[4]; *(int *)j = (int)((BYTE *)profile_press_stub - (act + 12)); pb_write(act + 8, j, 4); }
    sprintf_s(buf, sizeof buf, "OK   profile button: %d hide sites, press handler (rva %#lx); shown when the Profile Button mod is on",
              nh, (unsigned long)(act - base));
    log_line(f, buf);
}
