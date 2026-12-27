/* unpack.c - the archive formats the Legendary Upgrade install needs, with no outside code:
 *   CRC-32, inflate (raw DEFLATE, zlib streams, IPK entries, .zip members), LZMA/LZMA2, and .7z archives whose
 *   folders are one LZMA2 or LZMA coder (all of the pack's GameBanana downloads; BCJ and other filters are refused).
 * Extraction streams: each member is handed to a callback in pieces, nothing is held in memory but the dictionary.
 * Plain C, 32- and 64-bit; file access through stdio with 64-bit offsets.
 *
 *   int up_7z_list(FILE *f, up_member_cb cb, void *ctx)   // calls cb(ctx, name, size, NULL, 0) for each file, in order
 *   int up_7z_extract(FILE *f, up_member_cb cb, void *ctx) // cb(ctx, name, size, NULL, 0) at a member's start, then
 *                                                          // cb(ctx, NULL, 0, data, n) for its bytes; returns 0 on success
 *   int up_zip_extract(FILE *f, up_member_cb cb, void *ctx)
 *   int up_inflate(const uint8_t *in, size_t n, uint8_t *out, size_t outn, int zlib_hdr)   // 0 = ok and exactly outn
 * The callback returns 0 to go on; non-zero stops (returned as is). Names are UTF-8 with '/' separators.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#ifdef _MSC_VER
#define up_seek(f, o) _fseeki64(f, (long long)(o), SEEK_SET)
#define up_tell(f) _ftelli64(f)
#else
#define up_seek(f, o) fseeko(f, (off_t)(o), SEEK_SET)
#define up_tell(f) ftello(f)
#endif

typedef int (*up_member_cb)(void *ctx, const char *name, uint64_t size, const uint8_t *data, size_t n);

enum { UP_OK = 0, UP_EIO = -1, UP_EFORMAT = -2, UP_EUNSUPPORTED = -3, UP_EMEM = -4, UP_ECRC = -5 };

/* ---------------------------------------------------------------- CRC-32 */
static uint32_t up_crc_tab[256];
static void up_crc_init(void)
{
    uint32_t i, j, c;
    if (up_crc_tab[1]) return;
    for (i = 0; i < 256; i++) { for (c = i, j = 0; j < 8; j++) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1; up_crc_tab[i] = c; }
}
static uint32_t up_crc(uint32_t crc, const uint8_t *p, size_t n)
{
    up_crc_init(); crc = ~crc;
    while (n--) crc = up_crc_tab[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

/* ---------------------------------------------------------------- buffered input */
typedef struct { FILE *f; uint8_t buf[1 << 16]; size_t pos, len; uint64_t left, used; int err; } up_in;
static void in_open(up_in *s, FILE *f, uint64_t off, uint64_t len) { s->f = f; s->pos = s->len = 0; s->left = len; s->used = 0; s->err = up_seek(f, off) != 0; }
static int in_byte(up_in *s)
{
    if (s->pos == s->len) {
        size_t want = sizeof s->buf;
        if (s->err || !s->left) { s->err = 1; return 0; }
        if (want > s->left) want = (size_t)s->left;
        s->len = fread(s->buf, 1, want, s->f); s->pos = 0;
        if (!s->len) { s->err = 1; return 0; }
        s->left -= s->len;
    }
    s->used++;
    return s->buf[s->pos++];
}

/* ---------------------------------------------------------------- inflate (RFC 1951) */
typedef struct { uint16_t count[16], sym[288]; } up_huff;
typedef struct {
    const uint8_t *in; size_t inn, ip; uint32_t bitbuf; int bitcnt;
    uint8_t *out; size_t outn, op;
} up_inf;

static int inf_bits(up_inf *s, int need)
{
    uint32_t v;
    while (s->bitcnt < need) {
        if (s->ip >= s->inn) return -1;
        s->bitbuf |= (uint32_t)s->in[s->ip++] << s->bitcnt; s->bitcnt += 8;
    }
    v = s->bitbuf & ((1u << need) - 1); s->bitbuf >>= need; s->bitcnt -= need;
    return (int)v;
}
static int huff_build(up_huff *h, const uint8_t *len, int n)
{
    uint16_t offs[16]; int i, left = 1;
    memset(h->count, 0, sizeof h->count);
    for (i = 0; i < n; i++) h->count[len[i]]++;
    if (h->count[0] == n) return 0;
    for (i = 1; i < 16; i++) { left <<= 1; left -= h->count[i]; if (left < 0) return -1; }
    offs[1] = 0;
    for (i = 1; i < 15; i++) offs[i + 1] = offs[i] + h->count[i];
    for (i = 0; i < n; i++) if (len[i]) h->sym[offs[len[i]]++] = (uint16_t)i;
    return left;   /* > 0 = incomplete (allowed for a single distance code) */
}
static int huff_decode(up_inf *s, const up_huff *h)
{
    int code = 0, first = 0, index = 0, len, b;
    for (len = 1; len < 16; len++) {
        if ((b = inf_bits(s, 1)) < 0) return -1;
        code |= b; {
            int count = h->count[len];
            if (code - count < first) return h->sym[index + (code - first)];
            index += count; first += count; first <<= 1; code <<= 1;
        }
    }
    return -1;
}
static const uint16_t inf_lbase[29] = { 3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258 };
static const uint8_t inf_lext[29] = { 0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0 };
static const uint16_t inf_dbase[30] = { 1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577 };
static const uint8_t inf_dext[30] = { 0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13 };

static int inf_codes(up_inf *s, const up_huff *lc, const up_huff *dc)
{
    for (;;) {
        int sym = huff_decode(s, lc), e, len, dist;
        if (sym < 0) return -1;
        if (sym < 256) { if (s->op >= s->outn) return -1; s->out[s->op++] = (uint8_t)sym; continue; }
        if (sym == 256) return 0;
        sym -= 257; if (sym >= 29) return -1;
        if ((e = inf_bits(s, inf_lext[sym])) < 0) return -1;
        len = inf_lbase[sym] + e;
        if ((sym = huff_decode(s, dc)) < 0 || sym >= 30) return -1;
        if ((e = inf_bits(s, inf_dext[sym])) < 0) return -1;
        dist = inf_dbase[sym] + e;
        if ((size_t)dist > s->op || s->op + len > s->outn) return -1;
        while (len--) { s->out[s->op] = s->out[s->op - dist]; s->op++; }
    }
}
static int inflate_raw(up_inf *s)
{
    static const uint8_t ord[19] = { 16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15 };
    int last, type, i;
    do {
        if ((last = inf_bits(s, 1)) < 0 || (type = inf_bits(s, 2)) < 0) return -1;
        if (type == 0) {
            unsigned n;
            s->bitbuf = 0; s->bitcnt = 0;
            if (s->ip + 4 > s->inn) return -1;
            n = s->in[s->ip] | s->in[s->ip + 1] << 8;
            if ((n ^ 0xFFFF) != (unsigned)(s->in[s->ip + 2] | s->in[s->ip + 3] << 8)) return -1;
            s->ip += 4;
            if (s->ip + n > s->inn || s->op + n > s->outn) return -1;
            memcpy(s->out + s->op, s->in + s->ip, n); s->ip += n; s->op += n;
        } else if (type == 1) {
            static up_huff fl, fd; static int made;
            if (!made) {
                uint8_t l[288];
                for (i = 0; i < 144; i++) l[i] = 8;
                for (; i < 256; i++) l[i] = 9;
                for (; i < 280; i++) l[i] = 7;
                for (; i < 288; i++) l[i] = 8;
                huff_build(&fl, l, 288);
                for (i = 0; i < 30; i++) l[i] = 5;
                huff_build(&fd, l, 30); made = 1;
            }
            if (inf_codes(s, &fl, &fd)) return -1;
        } else if (type == 2) {
            uint8_t l[320]; up_huff lc, dc; int nlen, ndist, ncode, idx = 0;
            if ((nlen = inf_bits(s, 5)) < 0 || (ndist = inf_bits(s, 5)) < 0 || (ncode = inf_bits(s, 4)) < 0) return -1;
            nlen += 257; ndist += 1; ncode += 4;
            if (nlen > 286 || ndist > 30) return -1;
            memset(l, 0, 19);
            for (i = 0; i < ncode; i++) { int b = inf_bits(s, 3); if (b < 0) return -1; l[ord[i]] = (uint8_t)b; }
            if (huff_build(&lc, l, 19) != 0) return -1;
            while (idx < nlen + ndist) {
                int sym = huff_decode(s, &lc), rep, v = 0;
                if (sym < 0) return -1;
                if (sym < 16) { l[idx++] = (uint8_t)sym; continue; }
                if (sym == 16) { if (!idx) return -1; v = l[idx - 1]; rep = inf_bits(s, 2); if (rep < 0) return -1; rep += 3; }
                else if (sym == 17) { rep = inf_bits(s, 3); if (rep < 0) return -1; rep += 3; }
                else { rep = inf_bits(s, 7); if (rep < 0) return -1; rep += 11; }
                if (idx + rep > nlen + ndist) return -1;
                while (rep--) l[idx++] = (uint8_t)v;
            }
            if (!l[256]) return -1;
            i = huff_build(&lc, l, nlen); if (i < 0 || (i > 0 && nlen - lc.count[0] != 1)) return -1;
            i = huff_build(&dc, l + nlen, ndist); if (i < 0 || (i > 0 && ndist - dc.count[0] != 1)) return -1;
            if (inf_codes(s, &lc, &dc)) return -1;
        } else return -1;
    } while (!last);
    return 0;
}
int up_inflate(const uint8_t *in, size_t n, uint8_t *out, size_t outn, int zlib_hdr)
{
    up_inf s; memset(&s, 0, sizeof s);
    s.in = in; s.inn = n; s.out = out; s.outn = outn;
    if (zlib_hdr) {
        if (n < 6 || (in[0] & 0x0F) != 8 || ((in[0] << 8) | in[1]) % 31 || (in[1] & 0x20)) return UP_EFORMAT;
        s.ip = 2;
    }
    if (inflate_raw(&s) || s.op != outn) return UP_EFORMAT;
    if (zlib_hdr) {   /* Adler-32 */
        uint32_t a = 1, b = 0, want; size_t i, p = s.ip;
        for (i = 0; i < outn; i++) { a = (a + out[i]) % 65521; b = (b + a) % 65521; }
        if (p + 4 > n) return UP_EFORMAT;
        want = (uint32_t)in[p] << 24 | (uint32_t)in[p + 1] << 16 | (uint32_t)in[p + 2] << 8 | in[p + 3];
        if (want != (b << 16 | a)) return UP_ECRC;
    }
    return UP_OK;
}

/* ---------------------------------------------------------------- LZMA / LZMA2 (streaming, circular dictionary) */
#define LZ_PROB_INIT 1024
typedef uint16_t lzp;
enum { LZ_STATES = 12, LZ_POS_STATES_MAX = 16, LZ_LEN_LOW = 8, LZ_LEN_MID = 8, LZ_LEN_HIGH = 256 };
typedef struct { lzp choice, choice2, low[LZ_POS_STATES_MAX][LZ_LEN_LOW], mid[LZ_POS_STATES_MAX][LZ_LEN_MID], high[LZ_LEN_HIGH]; } lz_len;
typedef struct {
    /* range coder */
    up_in *in; uint32_t range, code;
    /* model */
    int lc, lp, pb; unsigned state; uint32_t rep0, rep1, rep2, rep3;
    lzp is_match[LZ_STATES][LZ_POS_STATES_MAX], is_rep[LZ_STATES], is_rep_g0[LZ_STATES], is_rep_g1[LZ_STATES],
        is_rep_g2[LZ_STATES], is_rep0_long[LZ_STATES][LZ_POS_STATES_MAX], pos_slot[4][64], pos_dec[115], align[16];
    lz_len len, rep_len;
    lzp *lit; size_t lit_n;
    /* dictionary + output */
    uint8_t *dict; uint32_t dsize, dpos, dflushed; uint64_t total, grand; int dfull;   /* total: since the last dictionary reset */
    int (*sink)(void *ctx, const uint8_t *p, size_t n); void *sctx; int serr;
} lzma_dec;

static void lz_flush(lzma_dec *d)
{
    if (d->dpos > d->dflushed && !d->serr) d->serr = d->sink(d->sctx, d->dict + d->dflushed, d->dpos - d->dflushed);
    d->dflushed = d->dpos;
    if (d->dpos == d->dsize) { d->dpos = d->dflushed = 0; d->dfull = 1; }
}
static void lz_put(lzma_dec *d, uint8_t b) { d->dict[d->dpos++] = b; d->total++; d->grand++; if (d->dpos == d->dsize) lz_flush(d); }
static uint8_t lz_get(const lzma_dec *d, uint32_t dist)   /* dist 1 = the last byte */
{
    return d->dict[d->dpos >= dist ? d->dpos - dist : d->dsize + d->dpos - dist];
}
static int lz_set_props(lzma_dec *d, int props)
{
    size_t n;
    if (props >= 9 * 5 * 5) return -1;
    d->lc = props % 9; props /= 9; d->lp = props % 5; d->pb = props / 5;
    n = (size_t)0x300 << (d->lc + d->lp);
    if (n != d->lit_n) { free(d->lit); d->lit = (lzp *)malloc(n * sizeof(lzp)); d->lit_n = d->lit ? n : 0; if (!d->lit) return -1; }
    return 0;
}
static void lz_reset_state(lzma_dec *d)
{
    size_t i; lzp *p;
    #define LZ_FILL(a) for (p = (lzp *)&(a), i = 0; i < sizeof(a) / sizeof(lzp); i++) p[i] = LZ_PROB_INIT
    LZ_FILL(d->is_match); LZ_FILL(d->is_rep); LZ_FILL(d->is_rep_g0); LZ_FILL(d->is_rep_g1); LZ_FILL(d->is_rep_g2);
    LZ_FILL(d->is_rep0_long); LZ_FILL(d->pos_slot); LZ_FILL(d->pos_dec); LZ_FILL(d->align); LZ_FILL(d->len); LZ_FILL(d->rep_len);
    #undef LZ_FILL
    for (i = 0; i < d->lit_n; i++) d->lit[i] = LZ_PROB_INIT;
    d->state = 0; d->rep0 = d->rep1 = d->rep2 = d->rep3 = 0;
}
static int rc_init(lzma_dec *d)
{
    int i;
    if (in_byte(d->in) != 0) return -1;
    d->code = 0; d->range = 0xFFFFFFFFu;
    for (i = 0; i < 4; i++) d->code = d->code << 8 | (uint32_t)in_byte(d->in);
    return d->in->err ? -1 : 0;
}
#define RC_NORM(d) do { if ((d)->range < (1u << 24)) { (d)->range <<= 8; (d)->code = (d)->code << 8 | (uint32_t)in_byte((d)->in); } } while (0)
static int rc_bit(lzma_dec *d, lzp *p)
{
    uint32_t bound;
    RC_NORM(d);
    bound = (d->range >> 11) * *p;
    if (d->code < bound) { d->range = bound; *p += (2048 - *p) >> 5; return 0; }
    d->range -= bound; d->code -= bound; *p -= *p >> 5; return 1;
}
static uint32_t rc_direct(lzma_dec *d, int n)
{
    uint32_t r = 0;
    while (n--) {
        RC_NORM(d); d->range >>= 1;
        if (d->code >= d->range) { d->code -= d->range; r = r << 1 | 1; } else r <<= 1;
    }
    return r;
}
static uint32_t rc_tree(lzma_dec *d, lzp *p, int bits)
{
    uint32_t m = 1; int i;
    for (i = 0; i < bits; i++) m = m << 1 | (uint32_t)rc_bit(d, p + m);
    return m - (1u << bits);
}
static uint32_t rc_rtree(lzma_dec *d, lzp *p, int bits)
{
    uint32_t m = 1, sym = 0; int i;
    for (i = 0; i < bits; i++) { uint32_t b = (uint32_t)rc_bit(d, p + m); m = m << 1 | b; sym |= b << i; }
    return sym;
}
static uint32_t lz_len_dec(lzma_dec *d, lz_len *l, uint32_t ps)
{
    if (!rc_bit(d, &l->choice)) return rc_tree(d, l->low[ps], 3);
    if (!rc_bit(d, &l->choice2)) return 8 + rc_tree(d, l->mid[ps], 3);
    return 16 + rc_tree(d, l->high, 8);
}
/* decode until `out` more bytes are produced (LZMA2 chunk, no end marker) or, with out = UINT64_MAX, the end marker */
static int lz_run(lzma_dec *d, uint64_t out)
{
    uint64_t end = out == UINT64_MAX ? UINT64_MAX : d->total + out;
    uint32_t pbm = (1u << d->pb) - 1, lpm = (1u << d->lp) - 1;
    while (d->total < end) {
        uint32_t ps = (uint32_t)d->total & pbm, len;
        if (d->in->err || d->serr) return -1;
        if (!rc_bit(d, &d->is_match[d->state][ps])) {
            uint32_t prev = (d->total || d->dfull) ? lz_get(d, 1) : 0, sym = 1;
            lzp *p = d->lit + 0x300 * (size_t)((((uint32_t)d->total & lpm) << d->lc) + (prev >> (8 - d->lc)));
            if (d->state >= 7) {
                uint32_t mb = lz_get(d, d->rep0 + 1);
                do {
                    uint32_t mbit = (mb >> 7) & 1, b; mb <<= 1;
                    b = (uint32_t)rc_bit(d, p + ((1 + mbit) << 8) + sym); sym = sym << 1 | b;
                    if (mbit != b) break;
                } while (sym < 0x100);
            }
            while (sym < 0x100) sym = sym << 1 | (uint32_t)rc_bit(d, p + sym);
            lz_put(d, (uint8_t)sym);
            d->state = d->state < 4 ? 0 : d->state < 10 ? d->state - 3 : d->state - 6;
            continue;
        }
        if (rc_bit(d, &d->is_rep[d->state])) {
            if (!d->total && !d->dfull) return -1;
            if (!rc_bit(d, &d->is_rep_g0[d->state])) {
                if (!rc_bit(d, &d->is_rep0_long[d->state][ps])) {
                    d->state = d->state < 7 ? 9 : 11; lz_put(d, lz_get(d, d->rep0 + 1)); continue;
                }
            } else {
                uint32_t dist;
                if (!rc_bit(d, &d->is_rep_g1[d->state])) dist = d->rep1;
                else { if (!rc_bit(d, &d->is_rep_g2[d->state])) dist = d->rep2; else { dist = d->rep3; d->rep3 = d->rep2; } d->rep2 = d->rep1; }
                d->rep1 = d->rep0; d->rep0 = dist;
            }
            len = lz_len_dec(d, &d->rep_len, ps);
            d->state = d->state < 7 ? 8 : 11;
        } else {
            uint32_t slot, dist;
            d->rep3 = d->rep2; d->rep2 = d->rep1; d->rep1 = d->rep0;
            len = lz_len_dec(d, &d->len, ps);
            d->state = d->state < 7 ? 7 : 10;
            slot = rc_tree(d, d->pos_slot[len < 4 ? len : 3], 6);
            if (slot < 4) dist = slot;
            else {
                int nd = (int)(slot >> 1) - 1;
                dist = (2 | (slot & 1)) << nd;
                if (slot < 14) dist += rc_rtree(d, d->pos_dec + dist - slot, nd);
                else { dist += rc_direct(d, nd - 4) << 4; dist += rc_rtree(d, d->align, 4); }
                if (dist == 0xFFFFFFFFu) return out == UINT64_MAX ? 0 : -1;   /* end marker */
            }
            d->rep0 = dist;
            if (dist >= d->dsize || (!d->dfull && dist >= d->total)) return -1;
        }
        len += 2;
        if (d->total + len > end) return -1;
        while (len--) lz_put(d, lz_get(d, d->rep0 + 1));
    }
    return d->in->err ? -1 : 0;
}
static int lz_alloc_dict(lzma_dec *d, uint32_t dsize)
{
    if (dsize < 4096) dsize = 4096;
    d->dict = (uint8_t *)malloc(dsize); d->dsize = dsize;
    return d->dict ? 0 : -1;
}
static void lz_free(lzma_dec *d) { free(d->dict); free(d->lit); d->dict = NULL; d->lit = NULL; }

/* LZMA2 stream from `in` into sink; out_size = the expected total */
static int lzma2_decode(up_in *in, int dict_prop, uint64_t out_size, int (*sink)(void *, const uint8_t *, size_t), void *sctx)
{
    lzma_dec d; int need_props = 1, need_dict = 1, r = UP_EFORMAT;
    uint32_t ds = dict_prop >= 40 ? 0xFFFFFFFFu : (2u | (dict_prop & 1)) << (dict_prop / 2 + 11);
    memset(&d, 0, sizeof d);
    if (dict_prop > 40) return UP_EFORMAT;
    if ((uint64_t)ds > out_size) ds = (uint32_t)(out_size ? out_size : 1);
    d.in = in; d.sink = sink; d.sctx = sctx;
    if (lz_alloc_dict(&d, ds)) return UP_EMEM;
    for (;;) {
        int c = in_byte(in);
        if (in->err) break;
        if (c == 0) { lz_flush(&d); r = d.serr ? d.serr : d.grand == out_size ? UP_OK : UP_EFORMAT; break; }
        if (c == 1 || c == 2) {
            uint32_t n = (uint32_t)in_byte(in) << 8; n = (n | (uint32_t)in_byte(in)) + 1;
            if (c == 1) { d.dpos = d.dflushed = 0; d.dfull = 0; d.total = 0; need_dict = 0; } else if (need_dict) break;
            while (n--) lz_put(&d, (uint8_t)in_byte(in));
            lz_flush(&d);
            continue;
        }
        if (c < 0x80) break;
        {
            uint32_t un = (uint32_t)(c & 0x1F) << 16, pk;
            un |= (uint32_t)in_byte(in) << 8; un = (un | (uint32_t)in_byte(in)) + 1;
            pk = (uint32_t)in_byte(in) << 8; pk = (pk | (uint32_t)in_byte(in)) + 1;
            int mode = (c >> 5) & 3; uint64_t start;
            if (mode == 3) { d.dpos = d.dflushed = 0; d.dfull = 0; d.total = 0; need_dict = 0; }
            else if (need_dict) break;
            if (mode >= 2) { if (lz_set_props(&d, in_byte(in)) || d.lc + d.lp > 4) break; need_props = 0; }
            else if (need_props) break;
            if (mode >= 1) lz_reset_state(&d);
            start = in->used;
            if (rc_init(&d) || lz_run(&d, un)) break;
            /* the range decoder normalizes lazily: the chunk's last byte may still be unread */
            if (in->used - start > pk) break;
            while (in->used - start < pk && !in->err) in_byte(in);
            lz_flush(&d);
        }
    }
    lz_free(&d);
    return r;
}
/* LZMA (5 property bytes: lc/lp/pb + dictionary size) */
static int lzma1_decode(up_in *in, const uint8_t *props, uint64_t out_size, int (*sink)(void *, const uint8_t *, size_t), void *sctx)
{
    lzma_dec d; int r = UP_EFORMAT;
    uint32_t ds = props[1] | (uint32_t)props[2] << 8 | (uint32_t)props[3] << 16 | (uint32_t)props[4] << 24;
    memset(&d, 0, sizeof d);
    if ((uint64_t)ds > out_size) ds = (uint32_t)(out_size ? out_size : 1);
    d.in = in; d.sink = sink; d.sctx = sctx;
    if (lz_alloc_dict(&d, ds)) return UP_EMEM;
    if (!lz_set_props(&d, props[0])) {
        lz_reset_state(&d);
        if (!rc_init(&d) && !lz_run(&d, out_size)) { lz_flush(&d); r = d.serr ? d.serr : UP_OK; }
    }
    lz_free(&d);
    return r;
}

/* ---------------------------------------------------------------- .7z */
typedef struct { const uint8_t *p; size_t n, o; int err; } rd;
static int rd_byte(rd *r) { if (r->o >= r->n) { r->err = 1; return 0; } return r->p[r->o++]; }
static uint64_t rd_num(rd *r)
{
    int first = rd_byte(r), mask = 0x80, i; uint64_t v = 0;
    for (i = 0; i < 8; i++) {
        if (!(first & mask)) { v |= (uint64_t)(first & (mask - 1)) << (8 * i); return v; }
        v |= (uint64_t)rd_byte(r) << (8 * i); mask >>= 1;
    }
    return v;
}
static uint32_t rd_u32(rd *r) { uint32_t v = 0; int i; for (i = 0; i < 4; i++) v |= (uint32_t)rd_byte(r) << (8 * i); return v; }
static void rd_skip(rd *r, uint64_t n) { if (n > r->n - r->o) { r->err = 1; r->o = r->n; } else r->o += (size_t)n; }

enum { K_END, K_HEADER, K_ARCHPROPS, K_ADDSTREAMS, K_MAINSTREAMS, K_FILES, K_PACKINFO, K_UNPACKINFO, K_SUBSTREAMS,
       K_SIZE, K_CRC, K_FOLDER, K_CODERSUNPACK, K_NUMUNPACK, K_EMPTYSTREAM, K_EMPTYFILE, K_ANTI, K_NAME = 0x11,
       K_ENCODED = 0x17, K_DUMMY = 0x19 };

typedef struct { uint8_t method[8]; int mlen; uint8_t props[8]; int plen; uint64_t unpack; uint32_t crc; int has_crc; } sz_folder;
typedef struct {
    uint64_t pack_pos; uint32_t npack; uint64_t *pack_sizes;
    uint32_t nfold; sz_folder *fold;
    uint32_t *nsub;                 /* per folder */
    uint64_t *sub_size; uint32_t *sub_crc; uint8_t *sub_has_crc; uint32_t nsubtotal;
} sz_streams;
static void sz_free_streams(sz_streams *s) { free(s->pack_sizes); free(s->fold); free(s->nsub); free(s->sub_size); free(s->sub_crc); free(s->sub_has_crc); memset(s, 0, sizeof *s); }

static void rd_digests(rd *r, uint32_t n, uint32_t *crc, uint8_t *has)
{
    uint32_t i; int all = rd_byte(r), mask = 0, b = 0;
    for (i = 0; i < n; i++) {
        int h;
        if (all) h = 1; else { if (!mask) { b = rd_byte(r); mask = 0x80; } h = (b & mask) != 0; mask >>= 1; }
        if (has) has[i] = (uint8_t)h;
        if (h) { uint32_t c = rd_u32(r); if (crc) crc[i] = c; }
    }
}
static int sz_read_streams(rd *r, sz_streams *s)
{
    uint32_t i;
    for (;;) {
        uint64_t t = rd_num(r);
        if (r->err) return UP_EFORMAT;
        if (t == K_END) break;
        if (t == K_PACKINFO) {
            s->pack_pos = rd_num(r); s->npack = (uint32_t)rd_num(r);
            if (s->npack > 1024) return UP_EUNSUPPORTED;
            s->pack_sizes = (uint64_t *)calloc(s->npack + 1, sizeof(uint64_t));
            for (;;) {
                uint64_t k = rd_num(r);
                if (r->err) return UP_EFORMAT;
                if (k == K_END) break;
                if (k == K_SIZE) for (i = 0; i < s->npack; i++) s->pack_sizes[i] = rd_num(r);
                else if (k == K_CRC) rd_digests(r, s->npack, NULL, NULL);
                else return UP_EFORMAT;
            }
        } else if (t == K_UNPACKINFO) {
            if (rd_num(r) != K_FOLDER) return UP_EFORMAT;
            s->nfold = (uint32_t)rd_num(r);
            if (s->nfold > 65536 || rd_byte(r) != 0) return UP_EUNSUPPORTED;
            s->fold = (sz_folder *)calloc(s->nfold + 1, sizeof(sz_folder));
            for (i = 0; i < s->nfold; i++) {
                int ncoders = (int)rd_num(r), fl;
                if (ncoders != 1) return UP_EUNSUPPORTED;          /* one coder: no BCJ/delta/encryption chains */
                fl = rd_byte(r);
                if (fl & 0x10 || (fl & 0x0F) > 8) return UP_EUNSUPPORTED;
                s->fold[i].mlen = fl & 0x0F;
                memcpy(s->fold[i].method, r->p + r->o, s->fold[i].mlen); rd_skip(r, s->fold[i].mlen);
                if (fl & 0x20) {
                    uint64_t pl = rd_num(r);
                    if (pl > 8) return UP_EUNSUPPORTED;
                    s->fold[i].plen = (int)pl; memcpy(s->fold[i].props, r->p + r->o, (size_t)pl); rd_skip(r, pl);
                }
            }
            for (;;) {
                uint64_t k = rd_num(r);
                if (r->err) return UP_EFORMAT;
                if (k == K_END) break;
                if (k == K_CODERSUNPACK) for (i = 0; i < s->nfold; i++) s->fold[i].unpack = rd_num(r);
                else if (k == K_CRC) {
                    uint32_t *c = (uint32_t *)calloc(s->nfold + 1, 4); uint8_t *h = (uint8_t *)calloc(s->nfold + 1, 1);
                    if (!c || !h) { free(c); free(h); return UP_EMEM; }
                    rd_digests(r, s->nfold, c, h);
                    for (i = 0; i < s->nfold; i++) { s->fold[i].crc = c[i]; s->fold[i].has_crc = h[i]; }
                    free(c); free(h);
                }
                else return UP_EFORMAT;
            }
        } else if (t == K_SUBSTREAMS) {
            uint32_t tot = 0, j, k2 = 0;
            s->nsub = (uint32_t *)calloc(s->nfold + 1, sizeof(uint32_t));
            for (i = 0; i < s->nfold; i++) s->nsub[i] = 1;
            t = rd_num(r);
            if (t == K_NUMUNPACK) { for (i = 0; i < s->nfold; i++) s->nsub[i] = (uint32_t)rd_num(r); t = rd_num(r); }
            for (i = 0; i < s->nfold; i++) tot += s->nsub[i];
            if (tot > 10000000) return UP_EFORMAT;
            s->nsubtotal = tot;
            s->sub_size = (uint64_t *)calloc(tot + 1, sizeof(uint64_t));
            s->sub_crc = (uint32_t *)calloc(tot + 1, sizeof(uint32_t)); s->sub_has_crc = (uint8_t *)calloc(tot + 1, 1);
            for (i = 0; i < s->nfold; i++) {
                uint64_t sum = 0;
                if (!s->nsub[i]) continue;
                for (j = 0; j + 1 < s->nsub[i]; j++) {
                    uint64_t v = t == K_SIZE ? rd_num(r) : 0; s->sub_size[k2++] = v; sum += v;
                }
                if (sum > s->fold[i].unpack) return UP_EFORMAT;
                s->sub_size[k2++] = s->fold[i].unpack - sum;
            }
            if (t == K_SIZE) t = rd_num(r);
            /* a folder with one stream and a folder CRC: that CRC; the digests list the other streams */
            for (i = 0, k2 = 0; i < s->nfold; i++) {
                if (s->nsub[i] == 1 && s->fold[i].has_crc) { s->sub_crc[k2] = s->fold[i].crc; s->sub_has_crc[k2] = 1; }
                k2 += s->nsub[i];
            }
            while (t != K_END && !r->err) {
                if (t == K_CRC) {
                    uint32_t nd = 0, q, m2;
                    uint32_t *c; uint8_t *h;
                    for (i = 0; i < s->nfold; i++) if (!(s->nsub[i] == 1 && s->fold[i].has_crc)) nd += s->nsub[i];
                    c = (uint32_t *)calloc(nd + 1, 4); h = (uint8_t *)calloc(nd + 1, 1);
                    if (!c || !h) { free(c); free(h); return UP_EMEM; }
                    rd_digests(r, nd, c, h);
                    for (i = 0, k2 = 0, q = 0; i < s->nfold; i++) {
                        if (s->nsub[i] == 1 && s->fold[i].has_crc) { k2++; continue; }
                        for (m2 = 0; m2 < s->nsub[i]; m2++, k2++, q++) { s->sub_crc[k2] = c[q]; s->sub_has_crc[k2] = h[q]; }
                    }
                    free(c); free(h);
                } else return UP_EFORMAT;
                t = rd_num(r);
            }
        } else return UP_EFORMAT;
    }
    if (s->nfold && !s->nsub) {
        s->nsub = (uint32_t *)calloc(s->nfold, sizeof(uint32_t)); s->sub_size = (uint64_t *)calloc(s->nfold, sizeof(uint64_t));
        s->sub_crc = (uint32_t *)calloc(s->nfold, sizeof(uint32_t)); s->sub_has_crc = (uint8_t *)calloc(s->nfold, 1);
        for (i = 0; i < s->nfold; i++) { s->nsub[i] = 1; s->sub_size[i] = s->fold[i].unpack; s->sub_crc[i] = s->fold[i].crc; s->sub_has_crc[i] = (uint8_t)s->fold[i].has_crc; }
        s->nsubtotal = s->nfold;
    }
    return r->err ? UP_EFORMAT : UP_OK;
}

/* decode folder `fi` of `s` (archive data starts at byte 32) into sink */
static int sz_decode_folder(FILE *f, const sz_streams *s, uint32_t fi, int (*sink)(void *, const uint8_t *, size_t), void *sctx)
{
    static up_in in;   /* 64 KB: not on the stack */
    uint64_t off = 32 + s->pack_pos; uint32_t i;
    const sz_folder *fo = &s->fold[fi];
    if (fi >= s->npack) return UP_EUNSUPPORTED;
    for (i = 0; i < fi; i++) off += s->pack_sizes[i];
    in_open(&in, f, off, s->pack_sizes[fi]);
    if (fo->mlen == 1 && fo->method[0] == 0x21 && fo->plen == 1) return lzma2_decode(&in, fo->props[0], fo->unpack, sink, sctx);
    if (fo->mlen == 3 && fo->method[0] == 3 && fo->method[1] == 1 && fo->method[2] == 1 && fo->plen == 5)
        return lzma1_decode(&in, fo->props, fo->unpack, sink, sctx);
    if (fo->mlen == 1 && fo->method[0] == 0) {   /* stored */
        uint64_t left = fo->unpack; uint8_t b[4096];
        while (left) { size_t n = left > sizeof b ? sizeof b : (size_t)left, k; for (k = 0; k < n; k++) b[k] = (uint8_t)in_byte(&in);
            if (in.err) return UP_EIO; { int e = sink(sctx, b, n); if (e) return e; } left -= n; }
        return UP_OK;
    }
    return UP_EUNSUPPORTED;
}

typedef struct { uint8_t *p; size_t n, cap; } membuf;
static int mem_sink(void *c, const uint8_t *p, size_t n)
{
    membuf *m = (membuf *)c;
    if (m->n + n > m->cap) return UP_EFORMAT;
    memcpy(m->p + m->n, p, n); m->n += n; return 0;
}

typedef struct { char *name; uint64_t size; int empty, dir; } sz_file;
typedef struct { sz_streams st; sz_file *files; uint32_t nfiles; uint8_t *hdr; } sz_arc;
static void sz_free(sz_arc *a)
{
    uint32_t i;
    for (i = 0; i < a->nfiles; i++) free(a->files[i].name);
    free(a->files); free(a->hdr); sz_free_streams(&a->st); memset(a, 0, sizeof *a);
}
static char *utf16_to_utf8(const uint8_t *p, size_t chars)
{
    char *o = (char *)malloc(chars * 3 + 1), *q = o; size_t i;
    if (!o) return NULL;
    for (i = 0; i < chars; i++) {
        uint32_t c = p[2 * i] | (uint32_t)p[2 * i + 1] << 8;
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < chars) {
            uint32_t c2 = p[2 * i + 2] | (uint32_t)p[2 * i + 3] << 8;
            if (c2 >= 0xDC00 && c2 < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00); i++; }
        }
        if (c == '\\') c = '/';
        if (c < 0x80) *q++ = (char)c;
        else if (c < 0x800) { *q++ = (char)(0xC0 | c >> 6); *q++ = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { *q++ = (char)(0xE0 | c >> 12); *q++ = (char)(0x80 | ((c >> 6) & 63)); *q++ = (char)(0x80 | (c & 63)); }
        else { *q++ = (char)(0xF0 | c >> 18); *q++ = (char)(0x80 | ((c >> 12) & 63)); *q++ = (char)(0x80 | ((c >> 6) & 63)); *q++ = (char)(0x80 | (c & 63)); }
    }
    *q = 0; return o;
}
static int sz_open(FILE *f, sz_arc *a)
{
    uint8_t sh[32]; uint64_t noff, nsize; rd r; int e;
    memset(a, 0, sizeof *a);
    if (up_seek(f, 0) || fread(sh, 1, 32, f) != 32) return UP_EIO;
    if (memcmp(sh, "7z\xBC\xAF\x27\x1C", 6)) return UP_EFORMAT;
    if (up_crc(0, sh + 12, 20) != (sh[8] | (uint32_t)sh[9] << 8 | (uint32_t)sh[10] << 16 | (uint32_t)sh[11] << 24)) return UP_ECRC;
    { rd t = { sh + 12, 20, 0, 0 }; uint32_t w0, w1, w2, w3; w0 = rd_u32(&t); w1 = rd_u32(&t); w2 = rd_u32(&t); w3 = rd_u32(&t);   /* in order: one statement each */
      noff = w0 | (uint64_t)w1 << 32; nsize = w2 | (uint64_t)w3 << 32;
      if (nsize > (64u << 20) || !nsize) return UP_EUNSUPPORTED;
      a->hdr = (uint8_t *)malloc((size_t)nsize);
      if (!a->hdr) return UP_EMEM;
      if (up_seek(f, 32 + noff) || fread(a->hdr, 1, (size_t)nsize, f) != nsize) return UP_EIO;
      if (up_crc(0, a->hdr, (size_t)nsize) != rd_u32(&t)) return UP_ECRC; }
    r.p = a->hdr; r.n = (size_t)nsize; r.o = 0; r.err = 0;
    while (r.p[0] == K_ENCODED) {   /* the real header, compressed */
        sz_streams hs; membuf m;
        memset(&hs, 0, sizeof hs); r.o = 1;
        if ((e = sz_read_streams(&r, &hs)) || hs.nfold != 1 || hs.fold[0].unpack > (64u << 20)) { sz_free_streams(&hs); return e ? e : UP_EUNSUPPORTED; }
        m.cap = (size_t)hs.fold[0].unpack; m.n = 0; m.p = (uint8_t *)malloc(m.cap ? m.cap : 1);
        if (!m.p) { sz_free_streams(&hs); return UP_EMEM; }
        e = sz_decode_folder(f, &hs, 0, mem_sink, &m);
        if (!e && hs.fold[0].has_crc && up_crc(0, m.p, m.n) != hs.fold[0].crc) e = UP_ECRC;
        if (!e && hs.sub_has_crc && hs.sub_has_crc[0] && up_crc(0, m.p, m.n) != hs.sub_crc[0]) e = UP_ECRC;
        sz_free_streams(&hs);
        if (e || m.n != m.cap) { free(m.p); return e ? e : UP_EFORMAT; }
        free(a->hdr); a->hdr = m.p; r.p = m.p; r.n = m.n; r.o = 0;
    }
    if (rd_num(&r) != K_HEADER) return UP_EFORMAT;
    for (;;) {
        uint64_t t = rd_num(&r);
        if (r.err) return UP_EFORMAT;
        if (t == K_END) break;
        if (t == K_ARCHPROPS || t == K_ADDSTREAMS) return UP_EUNSUPPORTED;
        if (t == K_MAINSTREAMS) { if ((e = sz_read_streams(&r, &a->st))) return e; continue; }
        if (t == K_FILES) {
            uint32_t n = (uint32_t)rd_num(&r), i; uint8_t *empty_stream, *empty_file; uint32_t nempty = 0;
            if (n > 10000000) return UP_EFORMAT;
            a->nfiles = n; a->files = (sz_file *)calloc(n + 1, sizeof(sz_file));
            empty_stream = (uint8_t *)calloc(n + 1, 1); empty_file = (uint8_t *)calloc(n + 1, 1);
            for (;;) {
                uint64_t pt = rd_num(&r), ps; size_t start;
                if (r.err) break;
                if (pt == K_END) break;
                ps = rd_num(&r); start = r.o;
                if (pt == K_EMPTYSTREAM || pt == K_EMPTYFILE) {
                    uint8_t *v = pt == K_EMPTYSTREAM ? empty_stream : empty_file; uint32_t cnt = pt == K_EMPTYSTREAM ? n : nempty, k, j = 0;
                    if (pt == K_EMPTYSTREAM) {
                        for (k = 0; k < cnt; k++) { v[k] = (r.p[start + k / 8] >> (7 - k % 8)) & 1; nempty += v[k]; }
                    } else {
                        for (k = 0; k < cnt; k++) v[k] = (r.p[start + k / 8] >> (7 - k % 8)) & 1;
                        (void)j;
                    }
                } else if (pt == K_NAME) {
                    size_t o = start + 1, k0;
                    if (r.p[start] != 0) { r.err = 1; break; }
                    for (i = 0; i < n; i++) {
                        k0 = o;
                        while (o + 1 < start + ps && (r.p[o] | r.p[o + 1])) o += 2;
                        a->files[i].name = utf16_to_utf8(r.p + k0, (o - k0) / 2); o += 2;
                    }
                }
                rd_skip(&r, ps); (void)start;
            }
            {   uint32_t ei = 0, si = 0;
                for (i = 0; i < n; i++) {
                    if (!a->files[i].name) a->files[i].name = (char *)calloc(1, 1);
                    if (empty_stream[i]) { a->files[i].empty = 1; a->files[i].dir = !empty_file[ei++]; a->files[i].size = 0; }
                    else { if (si >= a->st.nsubtotal) { r.err = 1; break; } a->files[i].size = a->st.sub_size[si++]; }
                }
                if (si != a->st.nsubtotal) r.err = 1;
            }
            free(empty_stream); free(empty_file);
            continue;
        }
        return UP_EFORMAT;
    }
    return r.err ? UP_EFORMAT : UP_OK;
}

typedef struct {
    const sz_arc *a; up_member_cb cb; void *ctx;
    uint32_t fi;             /* next file index */
    uint32_t si;             /* substream index */
    uint64_t left;           /* bytes left in the current member */
    uint32_t crc; int err;
} sz_x;
static int sz_next_member(sz_x *x)
{
    /* skip to the next file with data, announcing empty files and folders on the way */
    while (x->fi < x->a->nfiles) {
        const sz_file *fl = &x->a->files[x->fi++];
        if (fl->empty) { if (!fl->dir) { int e = x->cb(x->ctx, fl->name, 0, NULL, 0); if (e) return e; } continue; }
        { int e = x->cb(x->ctx, fl->name, fl->size, NULL, 0); if (e) return e; }
        x->left = fl->size; x->crc = 0;
        if (!fl->size) { if (x->a->st.sub_has_crc[x->si] && x->a->st.sub_crc[x->si] != 0) return UP_ECRC; x->si++; continue; }
        return 0;
    }
    return 1;   /* no more */
}
static int sz_sink(void *c, const uint8_t *p, size_t n)
{
    sz_x *x = (sz_x *)c;
    while (n) {
        size_t k;
        if (!x->left) { int e = sz_next_member(x); if (e == 1) return UP_EFORMAT; if (e) return e; }
        k = n < x->left ? n : (size_t)x->left;
        x->crc = up_crc(x->crc, p, k);
        { int e = x->cb(x->ctx, NULL, 0, p, k); if (e) return e; }
        p += k; n -= k; x->left -= k;
        if (!x->left) { if (x->a->st.sub_has_crc[x->si] && x->a->st.sub_crc[x->si] != x->crc) return UP_ECRC; x->si++; }
    }
    return 0;
}
int up_7z_extract(FILE *f, up_member_cb cb, void *ctx)
{
    sz_arc a; sz_x x; int e; uint32_t fo;
    if ((e = sz_open(f, &a))) { sz_free(&a); return e; }
    memset(&x, 0, sizeof x); x.a = &a; x.cb = cb; x.ctx = ctx;
    for (fo = 0; fo < a.st.nfold && !e; fo++) e = sz_decode_folder(f, &a.st, fo, sz_sink, &x);
    if (!e && x.left) e = UP_EFORMAT;
    if (!e) { e = sz_next_member(&x); e = e == 1 ? 0 : e ? e : UP_EFORMAT; }   /* trailing empty files; none with data may be left */
    sz_free(&a);
    return e;
}
int up_7z_list(FILE *f, up_member_cb cb, void *ctx)
{
    sz_arc a; uint32_t i; int e = sz_open(f, &a);
    for (i = 0; !e && i < a.nfiles; i++) if (!a.files[i].dir) e = cb(ctx, a.files[i].name, a.files[i].size, NULL, 0);
    sz_free(&a);
    return e;
}

/* ---------------------------------------------------------------- .zip (stored and deflate; central directory) */
int up_zip_extract(FILE *f, up_member_cb cb, void *ctx)
{
    uint8_t tail[65557], *cd = NULL; long long fsz; size_t tn, i; uint32_t cdoff = 0, cdsize = 0, n = 0, k; size_t o; int e = 0;
    if (fseek(f, 0, SEEK_END)) return UP_EIO;
    fsz = up_tell(f); tn = fsz < (long long)sizeof tail ? (size_t)fsz : sizeof tail;
    if (up_seek(f, fsz - (long long)tn) || fread(tail, 1, tn, f) != tn) return UP_EIO;
    for (i = tn >= 22 ? tn - 22 : 0; ; i--) {
        if (!memcmp(tail + i, "PK\5\6", 4)) {
            n = tail[i + 10] | tail[i + 11] << 8; cdsize = tail[i + 12] | tail[i + 13] << 8 | tail[i + 14] << 16 | (uint32_t)tail[i + 15] << 24;
            cdoff = tail[i + 16] | tail[i + 17] << 8 | tail[i + 18] << 16 | (uint32_t)tail[i + 19] << 24; break;
        }
        if (!i) return UP_EFORMAT;
    }
    if (cdoff == 0xFFFFFFFFu || n == 0xFFFF) return UP_EUNSUPPORTED;   /* zip64 */
    cd = (uint8_t *)malloc(cdsize + 1);
    if (!cd || up_seek(f, cdoff) || fread(cd, 1, cdsize, f) != cdsize) { free(cd); return UP_EIO; }
    for (o = 0, k = 0; k < n && !e; k++) {
        uint16_t flags, method, nl, xl, cl; uint32_t crc, csz, usz, lho; char *name; uint8_t lh[30];
        if (o + 46 > cdsize || memcmp(cd + o, "PK\1\2", 4)) { e = UP_EFORMAT; break; }
        flags = cd[o + 8] | cd[o + 9] << 8; method = cd[o + 10] | cd[o + 11] << 8;
        crc = cd[o + 16] | cd[o + 17] << 8 | cd[o + 18] << 16 | (uint32_t)cd[o + 19] << 24;
        csz = cd[o + 20] | cd[o + 21] << 8 | cd[o + 22] << 16 | (uint32_t)cd[o + 23] << 24;
        usz = cd[o + 24] | cd[o + 25] << 8 | cd[o + 26] << 16 | (uint32_t)cd[o + 27] << 24;
        nl = cd[o + 28] | cd[o + 29] << 8; xl = cd[o + 30] | cd[o + 31] << 8; cl = cd[o + 32] | cd[o + 33] << 8;
        lho = cd[o + 42] | cd[o + 43] << 8 | cd[o + 44] << 16 | (uint32_t)cd[o + 45] << 24;
        if (o + 46 + nl > cdsize) { e = UP_EFORMAT; break; }
        name = (char *)malloc(nl + 1); memcpy(name, cd + o + 46, nl); name[nl] = 0;
        for (i = 0; i < nl; i++) if (name[i] == '\\') name[i] = '/';
        o += 46 + nl + xl + cl;
        if (flags & 1) { free(name); e = UP_EUNSUPPORTED; break; }   /* encrypted */
        if (nl && name[nl - 1] == '/') { free(name); continue; }      /* folder */
        if (up_seek(f, lho) || fread(lh, 1, 30, f) != 30 || memcmp(lh, "PK\3\4", 4)) { free(name); e = UP_EFORMAT; break; }
        {
            uint64_t dpos = (uint64_t)lho + 30 + (lh[26] | lh[27] << 8) + (lh[28] | lh[29] << 8);
            uint8_t *cbuf = (uint8_t *)malloc(csz ? csz : 1), *ubuf = method == 0 ? cbuf : (uint8_t *)malloc(usz ? usz : 1);
            if (!cbuf || !ubuf) e = UP_EMEM;
            else if (up_seek(f, dpos) || fread(cbuf, 1, csz, f) != csz) e = UP_EIO;
            else if (method == 0) { if (csz != usz) e = UP_EFORMAT; }
            else if (method == 8) e = up_inflate(cbuf, csz, ubuf, usz, 0);
            else e = UP_EUNSUPPORTED;
            if (!e && up_crc(0, ubuf, usz) != crc) e = UP_ECRC;
            if (!e) e = cb(ctx, name, usz, NULL, 0);
            if (!e && usz) e = cb(ctx, NULL, 0, ubuf, usz);
            if (ubuf != cbuf) free(ubuf);
            free(cbuf);
        }
        free(name);
    }
    free(cd);
    return e;
}
