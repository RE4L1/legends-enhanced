// region.cpp - the game's own country (player card, "My Country" tab) for regions it has no flag for. Included from
// overlay.cpp, both builds.
//
// The game asks Windows for the region's international dialling code (GetLocaleInfoW(0x400,
// LOCALE_IDEFAULTCOUNTRY | LOCALE_RETURN_NUMBER), Steam 0x8d1537) and turns it into an ISO code (0x8d16b0: 972 -> IL).
// Its flag sheet (world/common/ui/icons/textures/flags.tga) has only 136 countries; for one without a flag the
// player's own card and the My Country tab showed the wrong flag (France, Ireland) while the server's boards show US
// (rdv.py NO_FLAG_FALLBACK). So when the Windows region has no flag, the game is told dialling code 1 (US) instead.
// A region with a flag is passed through unchanged.
typedef int (WINAPI *GetLocaleInfoWFn)(LCID, LCTYPE, LPWSTR, int);
static GetLocaleInfoWFn g_rg_real;
static const char g_rg_flags[] =            /* same list as rdv.FLAG_CODES */
    "AD AE AG AI AL AN AO AR AT AU AW AZ BA BB BE BG BH BM BO BR BS BW BZ CA CH CL CN CO CR CY CZ DE DJ DK DM DO EC "
    "EE EG ER ES FI FR GB GD GF GG GH GI GP GR GT GY HK HN HR HT HU ID IE IM IN IS IT JE JM JO JP KN KR KW KY LC LI "
    "LS LT LU LV MC ME MK ML MO MQ MR MS MT MX MY MZ NA NE NG NI NL NO NZ OM PA PE PH PL PT PY QA RO RS RU SA SD SE "
    "SG SI SK SM SO SR SV SY SZ TC TD TH TR TT TW US UY VA VC VE VG VI ZA ZM ZW";

static bool rg_has_flag(void)
{
    static int known = -1;
    if (known >= 0) return known == 1;
    wchar_t w[8] = L""; char a[8] = "";
    known = 1;                                                      /* unknown region: leave the game alone */
    if (g_rg_real(LOCALE_USER_DEFAULT, LOCALE_SISO3166CTRYNAME, w, 8) == 3) {
        a[0] = (char)towupper(w[0]); a[1] = (char)towupper(w[1]); a[2] = 0;
        known = strstr(g_rg_flags, a) != NULL;
        char m[96]; sprintf_s(m, "region: Windows region %s -> %s", known ? "has a flag" : "has no flag in the game",
                              known ? "unchanged" : "the game sees US"); olog(m);
    }
    return known == 1;
}
static int WINAPI rg_GetLocaleInfoW(LCID lc, LCTYPE t, LPWSTR buf, int n)
{
    if ((t & 0xffff) == LOCALE_IDEFAULTCOUNTRY && !rg_has_flag()) {
        if (t & LOCALE_RETURN_NUMBER) {
            if (n == 0) return 2;
            if (n < 2 || !buf) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
            DWORD one = 1; memcpy(buf, &one, sizeof one); return 2;
        }
        if (n == 0) return 2;
        if (n < 2 || !buf) { SetLastError(ERROR_INSUFFICIENT_BUFFER); return 0; }
        buf[0] = L'1'; buf[1] = 0; return 2;
    }
    return g_rg_real(lc, t, buf, n);
}
static void region_install(BYTE *base)
{
    if (!hook_import(base, "kernel32.dll", "GetLocaleInfoW", (void *)rg_GetLocaleInfoW, (void **)&g_rg_real))
        olog("region: GetLocaleInfoW not imported, game country unchanged");
}
