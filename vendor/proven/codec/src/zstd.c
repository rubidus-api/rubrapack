#include "proven/zstd.h"
#include "proven_internal_zstd.h"
#if !defined(PROVEN_FREESTANDING) && (defined(__x86_64__) || defined(__i386__)) && (defined(__GNUC__) || defined(__clang__))
#define ZDEC_BMI2 1
#include "../platform/proven_sys_cpu.h"
#else
#define ZDEC_BMI2 0
#endif
/* The block decoder's parts, inlined into each of its two builds (see compressed_block). */
#if defined(__GNUC__) || defined(__clang__)
#define ZDEC_HOT static inline __attribute__((always_inline))
#else
#define ZDEC_HOT static inline
#endif

/* Zstandard decompression (RFC 8878).
 *
 * The frame and block headers are read a byte at a time as they arrive, and can stop
 * anywhere. A compressed block is decoded only when all of it is there: its Huffman streams
 * and its sequences are read from their ends. Each block is decoded into `hist`, after the
 * history it may refer to, and handed out from there. Every corner case that the format
 * leaves to the decoder is settled as the reference decoder (libzstd) settles it, or more
 * strictly: a damaged stream that libzstd reads through may be refused here - its fast
 * Huffman decoder does not check that each of four streams was read exactly, and this one
 * does - but nothing libzstd refuses is accepted here. */

#define BLOCK_MAX ZSTD_BLOCK_MAX
#define WILD 32                         /* bytes after `hist` and `lits` that copies eight at a time may touch */
#define WINDOW_MIN ((proven_u64)1024)
#define WINDOW_LIMIT ((proven_u64)1 << 31)


/* One state of a sequence table: the FSE state as above, with what its symbol means made out -
 * the base value of the literal length, match length or offset, and how many more bits are
 * added to it - so that decoding a sequence looks nothing else up. */
typedef struct {
    proven_u32 base;
    proven_u16 next;
    proven_u8 bits;
    proven_u8 extra;
} proven_seq_t;

/* One entry of a Huffman table indexed by the next `log` bits: the symbol in the low byte, its
 * code's length in the high one - one load for both. */
typedef proven_u16 proven_huf_t;

enum { Z_MAGIC, Z_SKIP_SIZE, Z_SKIP, Z_FHD, Z_HEADER, Z_BLOCK, Z_RAW, Z_RLE, Z_DATA, Z_DRAIN, Z_CHECK };

struct proven_zstd_decoder {
    proven_allocator_t alloc;
    proven_u64 window_max;
    proven_err_t error;
    int state;
    int after;                          /* Z_DRAIN: where to go once everything is out */
    bool boundary;                      /* a frame has ended and nothing after it has been taken */
    proven_byte_t hdr[16];
    unsigned have, need;
    proven_u64 skip;
    /* the frame */
    proven_u64 window, fcs, total;
    bool has_fcs, has_check, last;
    proven_size_t block_max, full;      /* `full`: the most `hist` will ever need for this frame */
    unsigned block_type;
    proven_size_t block_size, block_have;
    proven_u64 rep[3];
    proven_xxh64_t xxh;
    /* buffers, grown on demand and kept */
    proven_byte_t *hist, *inbuf, *lits;
    proven_size_t hist_cap, inbuf_cap, lits_cap;
    /* A frame whose size is stated and fits in the caller's buffer is decoded straight into it
     * when proven_zstd_decode_all asks (`direct`), or when the whole frame is in the call's input
     * - `hist` is then lent (`lent`), its own buffer kept in `own`, and `slack` is what of the
     * caller's buffer lies past the frame (WILD at most) for the wide copies. The frame ends in
     * the call; nothing reads `hist` again before the next frame's header, which takes it back
     * (or lends it again). */
    bool direct, lent;
    proven_byte_t *own;
    proven_size_t own_cap, slack;
    /* A dictionary (proven_zstd_decoder_use_dictionary): `dict` holds what was read of it and its
     * tables; `dict_frame` says the frame being decoded starts from it - its content ahead of the
     * frame's output in `hist`, from 0 - and `dict_here` that `hist` holds that content still. */
    struct proven_zstd_ddict *dict;
    bool dict_frame, dict_here;
    proven_size_t hist_pos;             /* what this frame has produced and `hist` still holds ends here */
    proven_size_t drain;                /* and what has not been handed out yet begins here */
    /* entropy tables: what the last block left, for the next to repeat */
    bool huf_ok;
    unsigned huf_log;
    const proven_seq_t *llt, *oft, *mlt;
    unsigned lll, ofl, mll;
    proven_huf_t huf[1u << HUF_LOG_MAX];
    proven_seq_t ll_dyn[1u << LL_LOG], of_dyn[1u << OF_LOG], ml_dyn[1u << ML_LOG];
    proven_seq_t ll_def[64], of_def[32], ml_def[64];
};

/* A dictionary as the decoder keeps it: as read, and a formatted one's tables built. */
struct proven_zstd_ddict {
    proven_zstd_dict_t_ d;
    unsigned huf_log;
    proven_huf_t huf[1u << HUF_LOG_MAX];
    proven_seq_t ll[1u << LL_LOG], of[1u << OF_LOG], ml[1u << ML_LOG];
};

/* A sequence table from an FSE table of `1 << al` states: each symbol's base and extra bits
 * from the code tables of RFC 8878 section 3.1.1.3.2.1 (offsets: base 2^code, code bits). For
 * the predefined and RLE tables; one that is described goes straight there (seq_build). */
enum { SEQ_LL, SEQ_ML, SEQ_OF };

static void seq_from(proven_seq_t *dst, const proven_fse_t *src, unsigned al, int kind) {
    for (proven_u32 u = 0; u < (1u << al); ++u) {
        const unsigned c = src[u].symbol;
        dst[u].next = src[u].next;
        dst[u].bits = src[u].bits;
        if (kind == SEQ_LL) { dst[u].base = LL_BASE[c]; dst[u].extra = LL_BITS[c]; }
        else if (kind == SEQ_ML) { dst[u].base = ML_BASE[c]; dst[u].extra = ML_BITS[c]; }
        else { dst[u].base = (proven_u32)1 << c; dst[u].extra = (proven_u8)c; }
    }
}

// -----------------------------------------------------------------------------
// Making, freeing, starting over
// -----------------------------------------------------------------------------

static void start(proven_zstd_decoder_t *z) {
    z->error = PROVEN_OK;
    z->state = Z_MAGIC;
    z->boundary = false;
    z->have = 0;
    z->hist_pos = 0;
    z->drain = 0;
}

proven_err_t proven_zstd_decoder_create(proven_allocator_t alloc, proven_u64 window_max, proven_zstd_decoder_t **out) {
    if (!out) return PROVEN_ERR_INVALID_ARG;
    *out = NULL;
    if (window_max == 0) window_max = PROVEN_ZSTD_WINDOW_DEFAULT;
    if (!proven_alloc_is_valid(alloc) || window_max < WINDOW_MIN || window_max > WINDOW_LIMIT) return PROVEN_ERR_INVALID_ARG;
    proven_result_mem_mut_t m = alloc.alloc_fn(alloc.ctx, sizeof(proven_zstd_decoder_t), 16);
    if (m.err != PROVEN_OK) return PROVEN_ERR_NOMEM;
    proven_zstd_decoder_t *z = (proven_zstd_decoder_t *)(void *)m.value.ptr;
    *z = (proven_zstd_decoder_t){ .alloc = alloc, .window_max = window_max, .slack = WILD };
    /* The predefined distributions are valid by construction. */
    proven_fse_t t[64];
    (void)fse_build(t, LL_DEFAULT, 36, 6); seq_from(z->ll_def, t, 6, SEQ_LL);
    (void)fse_build(t, OF_DEFAULT, 29, 5); seq_from(z->of_def, t, 5, SEQ_OF);
    (void)fse_build(t, ML_DEFAULT, 53, 6); seq_from(z->ml_def, t, 6, SEQ_ML);
    start(z);
    *out = z;
    return PROVEN_OK;
}

void proven_zstd_decoder_destroy(proven_zstd_decoder_t *z) {
    if (!z) return;
    proven_byte_t *h = z->lent ? z->own : z->hist;
    if (h) z->alloc.free_fn(z->alloc.ctx, h);
    if (z->inbuf) z->alloc.free_fn(z->alloc.ctx, z->inbuf);
    if (z->lits) z->alloc.free_fn(z->alloc.ctx, z->lits);
    if (z->dict) z->alloc.free_fn(z->alloc.ctx, z->dict);
    z->alloc.free_fn(z->alloc.ctx, z);
}

void proven_zstd_decoder_reset(proven_zstd_decoder_t *z) {
    if (z) start(z);
}

/* Make `*buf` hold at least `want` bytes, keeping what it holds, with `slack` more after them
 * (zeroed: they may be read, never used). */
static proven_err_t grow(proven_zstd_decoder_t *z, proven_byte_t **buf, proven_size_t *cap, proven_size_t want, proven_size_t slack) {
    if (*cap >= want && *buf) return PROVEN_OK;
    proven_result_mem_mut_t m = *buf ? z->alloc.realloc_fn(z->alloc.ctx, *buf, *cap + slack, want + slack, 1)
                                     : z->alloc.alloc_fn(z->alloc.ctx, want + slack, 1);
    if (m.err != PROVEN_OK) return PROVEN_ERR_NOMEM;
    *buf = m.value.ptr;
    *cap = want;
    for (proven_size_t i = 0; i < slack; ++i) (*buf)[want + i] = 0;
    return PROVEN_OK;
}

/* Room for `room` more bytes after `hist_pos`: grow `hist` by doubling, up to what the frame
 * can need, and once it is that large, keep only the window's worth of history. */
static proven_err_t make_room(proven_zstd_decoder_t *z, proven_size_t room) {
    if (z->hist_cap - z->hist_pos >= room) return PROVEN_OK;
    if (z->lent) return PROVEN_ERR_INVALID_FORMAT;     /* not reached: no block passes the stated size */
    const proven_size_t want = z->hist_pos + room;
    if (z->hist_cap < z->full) {
        proven_size_t to = z->hist_cap < z->full / 2 ? z->hist_cap * 2 : z->full;
        if (to < want) to = want;
        if (to < 4096) to = 4096;
        if (to > z->full) to = z->full;
        proven_err_t e = grow(z, &z->hist, &z->hist_cap, to, WILD);
        if (e != PROVEN_OK) return e;
        if (z->hist_cap - z->hist_pos >= room) return PROVEN_OK;
    }
    /* While the frame has produced no more than its window, a dictionary's content may still be
     * referred to: all of it is kept (`full` has room for it). */
    if (z->dict_frame && z->dict_here && z->total <= z->window) return PROVEN_ERR_INVALID_FORMAT;   /* not reached: `full` holds it */
    const proven_size_t keep = z->hist_pos < z->window ? z->hist_pos : (proven_size_t)z->window;
    z->dict_here = false;
    (void)proven_mem_move(z->hist, z->hist_cap, (proven_mem_view_t){ .ptr = z->hist + z->hist_pos - keep, .size = keep });
    z->hist_pos = keep;
    z->drain = keep;
    return z->hist_cap - z->hist_pos >= room ? PROVEN_OK : PROVEN_ERR_INVALID_FORMAT;
}

// -----------------------------------------------------------------------------
// Literals (RFC 8878, section 3.1.1.3.1)
// -----------------------------------------------------------------------------

/* The Huffman table description: weights, given directly or FSE-coded, from which the code
 * follows (section 4.2.1). */
static bool huf_build(proven_huf_t *huf, const proven_u8 *w, unsigned n, unsigned log) {
    proven_u32 rank[HUF_LOG_MAX + 2] = { 0 };
    for (unsigned i = 0; i < n; ++i) rank[w[i]]++;
    proven_u32 startpos[HUF_LOG_MAX + 2], next = 0;
    for (unsigned k = 1; k <= log; ++k) { startpos[k] = next; next += rank[k] << (k - 1); }
    for (unsigned s = 0; s < n; ++s) {
        if (w[s] == 0) continue;
        const proven_u32 count = 1u << (w[s] - 1);
        const proven_huf_t e = (proven_huf_t)(s | (log + 1 - w[s]) << 8);
        for (proven_u32 u = 0; u < count; ++u) huf[startpos[w[s]] + u] = e;
        startpos[w[s]] += count;
    }
    return true;
}


static bool huf_read(proven_zstd_decoder_t *z, const proven_byte_t *p, proven_size_t len, proven_size_t *used) {
    proven_u8 w[256];
    unsigned n = 0, log = 0;
    if (!huf_weights(p, len, w, &n, &log, used) || !huf_build(z->huf, w, n, log)) return false;
    z->huf_log = log;
    z->huf_ok = true;
    return true;
}

ZDEC_HOT proven_byte_t huf_one(const proven_huf_t *t, unsigned log, proven_bits_t *b) {
    const proven_huf_t e = t[bits_look(b, log)];
    b->used += e >> 8;
    return (proven_byte_t)e;
}

/* One Huffman stream of exactly `count` symbols, read to its beginning exactly. Four symbols
 * take at most 48 bits: one reload for every four. */
ZDEC_HOT bool huf_stream(const proven_zstd_decoder_t *z, const proven_byte_t *p, proven_size_t len, proven_byte_t *out, proven_size_t count) {
    proven_bits_t b;
    if (!bits_init(&b, p, len)) return false;
    const unsigned log = z->huf_log;
    const proven_huf_t *t = z->huf;
    proven_size_t i = 0;
    for (; i + 4 <= count; i += 4) {
        bits_reload(&b);
        out[i] = huf_one(t, log, &b);
        out[i + 1] = huf_one(t, log, &b);
        out[i + 2] = huf_one(t, log, &b);
        out[i + 3] = huf_one(t, log, &b);
    }
    bits_reload(&b);
    for (; i < count; ++i) out[i] = huf_one(t, log, &b);
    return bits_exact(&b);
}

/* How many rounds of five symbols huf_four's fast loop may decode: as many as `left` symbols
 * of the last stream make, and as every stream, read back to `i0`..`i3`, has 7 bytes for before
 * its beginning. */
ZDEC_HOT proven_size_t huf_rounds(const proven_bits_t b[4], const proven_byte_t *i0, const proven_byte_t *i1,
                                  const proven_byte_t *i2, const proven_byte_t *i3, proven_size_t left) {
    proven_size_t n = left / 5, k;
    if ((k = (proven_size_t)(i0 - b[0].start) / 7) < n) n = k;
    if ((k = (proven_size_t)(i1 - b[1].start) / 7) < n) n = k;
    if ((k = (proven_size_t)(i2 - b[2].start) / 7) < n) n = k;
    if ((k = (proven_size_t)(i3 - b[3].start) / 7) < n) n = k;
    return n;
}

/* Four streams, the first three `seg` symbols long and the last `last`, decoded side by side:
 * the four are independent, so the processor can work on all of them at once. Most of them in
 * the fast loop below, the rest four symbols at a time with a checked reload. */
ZDEC_HOT bool huf_four(const proven_zstd_decoder_t *z, const proven_byte_t *q, const proven_size_t sz[4], proven_byte_t *out, proven_size_t seg, proven_size_t last) {
    proven_bits_t b[4];
    const proven_byte_t *at = q;
    for (int k = 0; k < 4; ++k) {
        if (!bits_init(&b[k], at, sz[k])) return false;
        at += sz[k];
    }
    const unsigned log = z->huf_log;
    const proven_huf_t *t = z->huf;
    proven_byte_t *o0 = out, *o1 = out + seg, *o2 = out + 2 * seg, *o3 = out + 3 * seg;
    proven_size_t i = 0;
    if (log <= 11 && huf_rounds(b, b[0].p, b[1].p, b[2].p, b[3].p, last) > 0) {
        /* The fast loop: five symbols from each stream a round - at most 55 bits, so 11 is the
         * longest code it takes - then a reload without checks. Each container holds its bits
         * from the top and a marker bit below them; taking bits shifts them out, so how many were
         * taken since the load is where the marker now is. A round moves a stream back by at most
         * 7 bytes: huf_rounds counts the rounds every stream has room for, they run, and it counts
         * again until none is left; then the loop below goes on from the same place, as if it had
         * done all of it. (One round needs every stream to be 15 bytes long at least: the eight
         * bytes each load reads are its own. Shorter streams do not come here.) */
        const proven_byte_t *i0 = b[0].p, *i1 = b[1].p, *i2 = b[2].p, *i3 = b[3].p;
        proven_u64 v0 = (le64(i0) | 1) << b[0].used, v1 = (le64(i1) | 1) << b[1].used,
                   v2 = (le64(i2) | 1) << b[2].used, v3 = (le64(i3) | 1) << b[3].used;
        const unsigned sh = 64 - log;
        proven_size_t iters;
        while ((iters = huf_rounds(b, i0, i1, i2, i3, last - i)) > 0) {
            proven_byte_t *q0 = o0 + i, *q1 = o1 + i, *q2 = o2 + i, *q3 = o3 + i;
            proven_byte_t *const qend = q3 + 5 * iters;
            do {
#define HUF5(j) { const proven_huf_t e0 = t[v0 >> sh], e1 = t[v1 >> sh], e2 = t[v2 >> sh], e3 = t[v3 >> sh]; \
                  v0 <<= (e0 >> 8); v1 <<= (e1 >> 8); v2 <<= (e2 >> 8); v3 <<= (e3 >> 8); \
                  q0[j] = (proven_byte_t)e0; q1[j] = (proven_byte_t)e1; q2[j] = (proven_byte_t)e2; q3[j] = (proven_byte_t)e3; }
                HUF5(0) HUF5(1) HUF5(2) HUF5(3) HUF5(4)
#undef HUF5
                q0 += 5; q1 += 5; q2 += 5; q3 += 5;
#define HUF_RELOAD(vk, ik) { const unsigned c = ctz64(vk); ik -= c >> 3; vk = (le64(ik) | 1) << (c & 7); }
                HUF_RELOAD(v0, i0) HUF_RELOAD(v1, i1) HUF_RELOAD(v2, i2) HUF_RELOAD(v3, i3)
#undef HUF_RELOAD
            } while (q3 != qend);
            i += 5 * iters;
        }
        b[0].p = i0; b[0].c = le64(i0); b[0].used = ctz64(v0);
        b[1].p = i1; b[1].c = le64(i1); b[1].used = ctz64(v1);
        b[2].p = i2; b[2].c = le64(i2); b[2].used = ctz64(v2);
        b[3].p = i3; b[3].c = le64(i3); b[3].used = ctz64(v3);
    }
    for (; i + 4 <= last; i += 4) {
        bits_reload(&b[0]); bits_reload(&b[1]); bits_reload(&b[2]); bits_reload(&b[3]);
        for (int k = 0; k < 4; ++k) {
            o0[i + k] = huf_one(t, log, &b[0]);
            o1[i + k] = huf_one(t, log, &b[1]);
            o2[i + k] = huf_one(t, log, &b[2]);
            o3[i + k] = huf_one(t, log, &b[3]);
        }
    }
    for (int k = 0; k < 4; ++k) bits_reload(&b[k]);
    for (proven_size_t j = i; j < seg; ++j) {
        if (((j - i) & 3) == 0) { bits_reload(&b[0]); bits_reload(&b[1]); bits_reload(&b[2]); bits_reload(&b[3]); }
        o0[j] = huf_one(t, log, &b[0]);
        o1[j] = huf_one(t, log, &b[1]);
        o2[j] = huf_one(t, log, &b[2]);
        if (j < last) o3[j] = huf_one(t, log, &b[3]);
    }
    return bits_exact(&b[0]) && bits_exact(&b[1]) && bits_exact(&b[2]) && bits_exact(&b[3]);
}

ZDEC_HOT proven_err_t literals(proven_zstd_decoder_t *z, const proven_byte_t *src, proven_size_t n,
                             const proven_byte_t **lit, proven_size_t *nlit, proven_size_t *used) {
    if (n < 1) return PROVEN_ERR_INVALID_FORMAT;
    const unsigned b0 = src[0], type = b0 & 3, sf = (b0 >> 2) & 3;
    if (type <= 1) {
        proven_size_t regen, hs;
        if (sf == 0 || sf == 2) { regen = b0 >> 3; hs = 1; }
        else if (sf == 1) { if (n < 2) return PROVEN_ERR_INVALID_FORMAT; regen = (b0 >> 4) + ((proven_size_t)src[1] << 4); hs = 2; }
        else { if (n < 3) return PROVEN_ERR_INVALID_FORMAT; regen = (b0 >> 4) + ((proven_size_t)src[1] << 4) + ((proven_size_t)src[2] << 12); hs = 3; }
        if (regen > z->block_max) return PROVEN_ERR_INVALID_FORMAT;
        if (type == 0) {
            if (hs + regen > n) return PROVEN_ERR_INVALID_FORMAT;
            *lit = src + hs;
            *used = hs + regen;
        } else {
            if (hs + 1 > n) return PROVEN_ERR_INVALID_FORMAT;
            proven_err_t e = grow(z, &z->lits, &z->lits_cap, regen, WILD);
            if (e != PROVEN_OK) return e;
            for (proven_size_t i = 0; i < regen; ++i) z->lits[i] = src[hs];
            *lit = z->lits;
            *used = hs + 1;
        }
        *nlit = regen;
        return PROVEN_OK;
    }
    proven_size_t hs, regen, csize;
    const bool four = sf != 0;
    if (sf <= 1) {
        if (n < 3) return PROVEN_ERR_INVALID_FORMAT;
        const proven_u32 v = (proven_u32)src[0] | ((proven_u32)src[1] << 8) | ((proven_u32)src[2] << 16);
        hs = 3; regen = (v >> 4) & 0x3FF; csize = (v >> 14) & 0x3FF;
    } else if (sf == 2) {
        if (n < 4) return PROVEN_ERR_INVALID_FORMAT;
        const proven_u32 v = le32(src);
        hs = 4; regen = (v >> 4) & 0x3FFF; csize = (v >> 18) & 0x3FFF;
    } else {
        if (n < 5) return PROVEN_ERR_INVALID_FORMAT;
        const proven_u64 v = (proven_u64)le32(src) | ((proven_u64)src[4] << 32);
        hs = 5; regen = (proven_size_t)((v >> 4) & 0x3FFFF); csize = (proven_size_t)((v >> 22) & 0x3FFFF);
    }
    if (regen > z->block_max || hs + csize > n) return PROVEN_ERR_INVALID_FORMAT;
    if (four && regen < 6) return PROVEN_ERR_INVALID_FORMAT;
    const proven_byte_t *p = src + hs;
    proven_size_t m = csize;
    if (type == 2) {
        proven_size_t tu = 0;
        if (!huf_read(z, p, m, &tu)) { z->huf_ok = false; return PROVEN_ERR_INVALID_FORMAT; }
        p += tu;
        m -= tu;
    } else if (!z->huf_ok) {
        return PROVEN_ERR_INVALID_FORMAT;
    }
    proven_err_t e = grow(z, &z->lits, &z->lits_cap, regen, WILD);
    if (e != PROVEN_OK) return e;
    if (!four) {
        if (!huf_stream(z, p, m, z->lits, regen)) return PROVEN_ERR_INVALID_FORMAT;
    } else {
        if (m < 6) return PROVEN_ERR_INVALID_FORMAT;
        const proven_size_t s1 = (proven_size_t)p[0] | ((proven_size_t)p[1] << 8);
        const proven_size_t s2 = (proven_size_t)p[2] | ((proven_size_t)p[3] << 8);
        const proven_size_t s3 = (proven_size_t)p[4] | ((proven_size_t)p[5] << 8);
        if (6 + s1 + s2 + s3 > m) return PROVEN_ERR_INVALID_FORMAT;
        const proven_size_t s4 = m - 6 - s1 - s2 - s3;
        const proven_size_t seg = (regen + 3) / 4;
        if (3 * seg > regen) return PROVEN_ERR_INVALID_FORMAT;
        const proven_size_t sz[4] = { s1, s2, s3, s4 };
        if (!huf_four(z, p + 6, sz, z->lits, seg, regen - 3 * seg)) return PROVEN_ERR_INVALID_FORMAT;
    }
    *lit = z->lits;
    *nlit = regen;
    *used = hs + csize;
    return PROVEN_OK;
}

// -----------------------------------------------------------------------------
// Sequences (RFC 8878, section 3.1.1.3.2) and their execution
// -----------------------------------------------------------------------------


/* An FSE table description straight to a sequence table (fse_build, then seq_from, in one).
 * Without symbols of probability "less than 1" the spread is done as libzstd does it: each
 * symbol written out in a row, eight bytes at a time, then placed two at a time. */
static bool seq_build(proven_seq_t *dst, const proven_i16 *norm, unsigned nsym, unsigned al, int kind) {
    const proven_u32 size = 1u << al, mask = size - 1;
    const proven_u32 step = (size >> 1) + (size >> 3) + 3;
    proven_u32 high = size - 1;
    proven_u16 next[64];
    proven_u8 sym[1u << LL_LOG];
    for (unsigned s = 0; s < nsym; ++s) {
        if (norm[s] == -1) { sym[high--] = (proven_u8)s; next[s] = 1; }
        else next[s] = (proven_u16)norm[s];
    }
    if (high == size - 1) {
        proven_u8 row[(1u << LL_LOG) + 8];
        proven_u32 pos = 0;
        proven_u64 add = 0;
        for (unsigned s = 0; s < nsym; ++s, add += 0x0101010101010101ull) {
            const int n = norm[s];
            for (int i = 0; i < n; i += 8) __builtin_memcpy(row + pos + i, &add, 8);
            pos += (proven_u32)n;
        }
        if (pos != size) return false;
        proven_u32 at = 0;
        for (proven_u32 u = 0; u < size; u += 2) {
            sym[at] = row[u];
            sym[(at + step) & mask] = row[u + 1];
            at = (at + 2 * step) & mask;
        }
        if (at != 0) return false;
    } else {
        proven_u32 pos = 0;
        for (unsigned s = 0; s < nsym; ++s) {
            for (int i = 0; i < norm[s]; ++i) {
                sym[pos] = (proven_u8)s;
                do pos = (pos + step) & mask; while (pos > high);
            }
        }
        if (pos != 0) return false;
    }
    for (proven_u32 u = 0; u < size; ++u) {
        const unsigned c = sym[u];
        const proven_u32 ns = next[c]++;
        const unsigned nb = al - highbit32(ns);
        proven_seq_t e;
        e.next = (proven_u16)((ns << nb) - size);
        e.bits = (proven_u8)nb;
        if (kind == SEQ_LL) { e.base = LL_BASE[c]; e.extra = LL_BITS[c]; }
        else if (kind == SEQ_ML) { e.base = ML_BASE[c]; e.extra = ML_BITS[c]; }
        else { e.base = (proven_u32)1 << c; e.extra = (proven_u8)c; }
        dst[u] = e;
    }
    return true;
}

static bool seq_table(unsigned mode, const proven_byte_t *p, proven_size_t n, proven_size_t *at,
                      const proven_seq_t **cur, unsigned *curlog, proven_seq_t *dyn, const proven_seq_t *def, unsigned deflog,
                      unsigned max_sym, unsigned max_log, int kind) {
    switch (mode) {
        case 0:
            *cur = def;
            *curlog = deflog;
            return true;
        case 1: {
            if (*at >= n || p[*at] > max_sym) return false;
            const proven_fse_t one = { .next = 0, .symbol = p[*at], .bits = 0 };
            seq_from(dyn, &one, 0, kind);
            (*at)++;
            *cur = dyn;
            *curlog = 0;
            return true; }
        case 2: {
            proven_i16 norm[64];
            unsigned nsym = 0, al = 0;
            proven_size_t u = 0;
            if (!fse_read(p + *at, n - *at, max_sym, max_log, norm, &nsym, &al, &u)) return false;
            if (!seq_build(dyn, norm, nsym, al, kind)) return false;
            *at += u;
            *cur = dyn;
            *curlog = al;
            return true; }
        default:
            return *cur != NULL;
    }
}

static void copy_bytes(proven_byte_t *d, const proven_byte_t *s, proven_size_t n) {
    if (n == 0) return;
    if (n >= 32) { (void)proven_mem_copy(d, n, (proven_mem_view_t){ .ptr = s, .size = n }); return; }
    for (proven_size_t i = 0; i < n; ++i) d[i] = s[i];
}

/* Eight and sixteen bytes at once; the compiler makes each one load and one store. */
ZDEC_HOT void copy8(proven_byte_t *d, const proven_byte_t *s) { __builtin_memcpy(d, s, 8); }
ZDEC_HOT void copy16(proven_byte_t *d, const proven_byte_t *s) { __builtin_memcpy(d, s, 16); }

/* `n` bytes from `s` to `d`, sixteen at a time: up to fifteen beyond the end are written, and
 * read. The caller has checked that both have that slack and that they do not overlap. */
ZDEC_HOT void copy_wild(proven_byte_t *d, const proven_byte_t *s, proven_size_t n) {
    copy16(d, s);                                /* most are sixteen or fewer: one copy, no loop */
    for (proven_size_t i = 16; i < n; i += 16) copy16(d + i, s + i);
}

/* A match: `off` back, `len` long. When `off` is shorter than `len` the copy reads what it
 * has just written, and that is what it means: each block copied at once must lie wholly in
 * what was written before it. So 16 at a time from 16 back, 8 at a time from 8 back, and
 * closer than 8 the first bytes one at a time, until the pattern of period `off` is written
 * out to `step` bytes - the smallest multiple of `off` that is at least 8 - and the rest eight
 * at a time from `step` back, which repeats the same pattern. `room`: bytes that may be
 * written from `d`, the slack included - the wide copies write up to fifteen beyond the match. */
ZDEC_HOT void copy_match(proven_byte_t *d, proven_size_t off, proven_size_t len, proven_size_t room) {
    const proven_byte_t *s = d - off;
    if (len + 16 <= room) {
        if (off >= 16) { copy_wild(d, s, len); return; }
        if (off >= 8) { for (proven_size_t i = 0; i < len; i += 8) copy8(d + i, s + i); return; }
        const proven_size_t step = off * ((8 + off - 1) / off);
        proven_size_t i = 0;
        for (; i < step && i < len; ++i) d[i] = s[i];
        for (; i < len; i += 8) copy8(d + i, d + i - step);
        return;
    }
    for (proven_size_t i = 0; i < len; ++i) d[i] = s[i];
}


/* The fast path's copies (sequences), as libzstd makes them. Both may write up to 31 bytes past
 * the end, and copy_lit read as far past its source: the caller leaves 32.
 * Literals: sixteen bytes, most often all there are, then thirty-two at a time. */
ZDEC_HOT void copy_lit(proven_byte_t *d, const proven_byte_t *s, proven_size_t n) {
    copy16(d, s);
    if (ZSTD_UNLIKELY(n > 16)) {
        copy16(d + 16, s + 16);
        for (proven_size_t i = 32; i < n; i += 32) { copy16(d + i, s + i); copy16(d + i + 16, s + i + 16); }
    }
}
/* A match, `off` back (at least 1) and `len` long (at least 3). Each block copied at once lies
 * wholly in what was written before it (copy_match): sixteen bytes at a time from 16 back or
 * more, eight from 8 back or more. Closer, the first eight bytes are four one at a time and four
 * from `add[off]` on, which by then hold the pattern of period `off`; after them the pattern
 * repeats `dist[off]` back - a multiple of `off`, at least 8 - and the rest goes eight at a
 * time from there (libzstd's tables). */
ZDEC_HOT void match_fast(proven_byte_t *d, proven_size_t off, proven_size_t len) {
    const proven_byte_t *s = d - off;
    if (ZSTD_LIKELY(off >= 16)) {
        copy16(d, s);
        copy16(d + 16, s + 16);
        for (proven_size_t i = 32; i < len; i += 32) { copy16(d + i, s + i); copy16(d + i + 16, s + i + 16); }
        return;
    }
    proven_size_t dist = off;
    if (off < 8) {
        static const proven_u8 add[8] = { 0, 1, 2, 1, 4, 4, 4, 4 }, back[8] = { 0, 8, 8, 9, 8, 10, 12, 14 };
        d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = s[3];
        __builtin_memcpy(d + 4, s + add[off], 4);
        dist = back[off];
    } else {
        copy8(d, s);
    }
    for (proven_size_t i = 8; i < len; i += 8) copy8(d + i, d + i - dist);
}

ZDEC_HOT proven_err_t sequences(proven_zstd_decoder_t *z, const proven_byte_t *p, proven_size_t n,
                              const proven_byte_t *lit, proven_size_t nlit, proven_size_t limit) {
    if (n < 1) return PROVEN_ERR_INVALID_FORMAT;
    proven_size_t nseq, at;
    const unsigned b0 = p[0];
    if (b0 == 0) {
        if (n != 1) return PROVEN_ERR_INVALID_FORMAT;
        nseq = 0; at = 1;
    } else if (b0 < 128) {
        nseq = b0; at = 1;
    } else if (b0 < 255) {
        if (n < 2) return PROVEN_ERR_INVALID_FORMAT;
        nseq = ((proven_size_t)(b0 - 128) << 8) + p[1]; at = 2;
    } else {
        if (n < 3) return PROVEN_ERR_INVALID_FORMAT;
        nseq = (proven_size_t)p[1] + ((proven_size_t)p[2] << 8) + 0x7F00; at = 3;
    }
    if (nseq == 0 && at != n) return PROVEN_ERR_INVALID_FORMAT;
    proven_byte_t *h = z->hist;
    proven_size_t lp = 0;
    proven_size_t op = z->hist_pos;
    if (nseq > 0) {
        if (at >= n) return PROVEN_ERR_INVALID_FORMAT;
        const unsigned modes = p[at++];
        if ((modes & 3) != 0) return PROVEN_ERR_INVALID_FORMAT;
        if (!seq_table(modes >> 6, p, n, &at, &z->llt, &z->lll, z->ll_dyn, z->ll_def, 6, LL_MAX, LL_LOG, SEQ_LL) ||
            !seq_table((modes >> 4) & 3, p, n, &at, &z->oft, &z->ofl, z->of_dyn, z->of_def, 5, OF_MAX, OF_LOG, SEQ_OF) ||
            !seq_table((modes >> 2) & 3, p, n, &at, &z->mlt, &z->mll, z->ml_dyn, z->ml_def, 6, ML_MAX, ML_LOG, SEQ_ML)) {
            return PROVEN_ERR_INVALID_FORMAT;
        }
        proven_bits_t b;
        if (!bits_init(&b, p + at, n - at)) return PROVEN_ERR_INVALID_FORMAT;
        const proven_seq_t *llt = z->llt, *oft = z->oft, *mlt = z->mlt;
        proven_u32 ls = (proven_u32)bits_read(&b, z->lll), os = (proven_u32)bits_read(&b, z->ofl), ms = (proven_u32)bits_read(&b, z->mll);
        /* What may be written from `h` and read from `lit`, the slack included. */
        const proven_size_t wend = z->hist ? z->hist_cap + z->slack : 0, lend = lit && lit == z->lits ? z->lits_cap + WILD : nlit;
        lp = 0;
        /* In locals for the loop: every byte stored through `h` might, for the compiler, be a
         * store to `*z`, which would make it read these again on every sequence. */
        proven_u64 rep0 = z->rep[0], rep1 = z->rep[1], rep2 = z->rep[2];
        const proven_u64 window = z->window;
        /* With a dictionary, while the frame has produced no more than its window, an offset may
         * reach any byte of the content (RFC 8878, section 5), which lies before the output. */
        const proven_size_t reach_to = z->dict_frame && z->dict_here ? z->dict->d.content_len + (proven_size_t)window : 0;
        /* For the fast path: 32 bytes more than may be written and read, or the slack's end. */
        const proven_size_t ocap = wend < limit + 32 ? wend : limit + 32;
        const proven_size_t lcap = lend < nlit + 32 ? lend : nlit + 32;
        proven_err_t verdict = PROVEN_OK;
        proven_size_t i = 0;
        /* Fast loop: while at least 24 bytes remain in the bit stream before `b.start` (three
         * reloads read back at most 8 + 4 + 8 = 20 bytes) and another sequence follows, every
         * reload stays inside `[b.start, p]` without bounds checks, and no out-of-line call
         * happens inside the loop. Separate ZSTD_UNLIKELY checks avoid Clang boolean flags. */
        while (i < nseq) {
            proven_size_t s_ll = 0, s_ml = 0;
            proven_u64 s_off = 0;
            bool have_slow = false;
            /* Clang rotates cleanly with an explicit preheader guard, whereas GCC keeps tighter
             * register allocation and loop peeling when `b.used <= 64` stays in the condition. */
#if defined(__clang__)
            if (i + 1 < nseq && b.used <= 64 && (proven_size_t)(b.p - b.start) >= 24)
                for (; i + 1 < nseq && (proven_size_t)(b.p - b.start) >= 24; ++i) {
#else
            for (; i + 1 < nseq && b.used <= 64 && (proven_size_t)(b.p - b.start) >= 24; ++i) {
#endif
                    b.p -= b.used >> 3;
                    b.used &= 7;
                    b.c = le64(b.p);
                    const proven_seq_t *const o = oft + os;
                    const proven_seq_t *const m = mlt + ms;
                    const proven_seq_t *const l = llt + ls;
                    const proven_u64 ofv = (proven_u64)o->base + bits_read(&b, o->extra);
                    if (ZSTD_UNLIKELY(b.used + m->extra + l->extra > 64)) { b.p -= b.used >> 3; b.used &= 7; b.c = le64(b.p); }
                    const proven_size_t ml = m->base + (proven_size_t)bits_read(&b, m->extra);
                    const proven_size_t ll = l->base + (proven_size_t)bits_read(&b, l->extra);
                    if (ZSTD_UNLIKELY(b.used + LL_LOG + ML_LOG + OF_LOG > 64)) { b.p -= b.used >> 3; b.used &= 7; b.c = le64(b.p); }
                    ls = l->next + (proven_u32)bits_read(&b, l->bits);
                    ms = m->next + (proven_u32)bits_read(&b, m->bits);
                    os = o->next + (proven_u32)bits_read(&b, o->bits);
                    proven_u64 off;
                    if (ZSTD_LIKELY(ofv > 3)) {
                        off = ofv - 3;
                        rep2 = rep1; rep1 = rep0; rep0 = off;
                    } else {
                        const unsigned idx = (unsigned)ofv - 1 + (ll == 0);
                        if (idx == 0) {
                            off = rep0;
                        } else {
                            off = idx == 1 ? rep1 : idx == 2 ? rep2 : rep0 - 1;
                            if (idx != 1) rep2 = rep1;
                            rep1 = rep0;
                            rep0 = off;
                        }
                    }
                    const proven_size_t opl = op + ll;
                    if (ZSTD_UNLIKELY(lp + ll + 32 > lcap) || ZSTD_UNLIKELY(opl + ml + 32 > ocap) ||
                        ZSTD_UNLIKELY(off - 1 >= opl) || ZSTD_UNLIKELY(off > window)) {
                        s_ll = ll; s_ml = ml; s_off = off; have_slow = true;
                        break;
                    }
                    copy_lit(h + op, lit + lp, ll);
                    match_fast(h + opl, (proven_size_t)off, ml);
                    op = opl + ml;
                    lp += ll;
                }
            if (!have_slow) {
                if (i >= nseq) break;
                /* At most 31 bits, then 32, then 26. After a reload at least 56 are held (`used`
                 * at most 7), so a second reload is needed only when what follows would run past
                 * 64 - rarely: long offsets with long extra bits. */
                bits_reload(&b);
                const proven_seq_t o = oft[os], m = mlt[ms], l = llt[ls];
                const proven_u64 ofv = (proven_u64)o.base + bits_read(&b, o.extra);
                if (b.used + m.extra + l.extra > 64) bits_reload(&b);
                s_ml = m.base + (proven_size_t)bits_read(&b, m.extra);
                s_ll = l.base + (proven_size_t)bits_read(&b, l.extra);
                if (ofv > 3) {
                    s_off = ofv - 3;
                    rep2 = rep1; rep1 = rep0; rep0 = s_off;
                } else {
                    const unsigned idx = (unsigned)ofv - 1 + (s_ll == 0);
                    if (idx == 0) {
                        s_off = rep0;
                    } else {
                        s_off = idx == 1 ? rep1 : idx == 2 ? rep2 : rep0 - 1;
                        if (idx != 1) rep2 = rep1;
                        rep1 = rep0;
                        rep0 = s_off;
                    }
                }
                if (i + 1 < nseq) {
                    if (b.used + LL_LOG + ML_LOG + OF_LOG > 64) bits_reload(&b);
                    ls = l.next + (proven_u32)bits_read(&b, l.bits);
                    ms = m.next + (proven_u32)bits_read(&b, m.bits);
                    os = o.next + (proven_u32)bits_read(&b, o.bits);
                }
            }
            if (s_ll > nlit - lp || s_ll > limit - op) { verdict = PROVEN_ERR_INVALID_FORMAT; break; }
            /* With the slack, sixteen bytes are copied even when there are none: no branch on a
             * length that is zero about as often as not. What lands beyond the literals is
             * written over by the match, or by what follows, before anything reads it. */
            if (op + s_ll + 16 <= wend && lp + s_ll + 16 <= lend) copy_wild(h + op, lit + lp, s_ll);
            else copy_bytes(h + op, lit + lp, s_ll);
            op += s_ll;
            lp += s_ll;
            /* Further back than this frame has produced, or than its window reaches. */
            if (s_ml > limit - op || s_off == 0 || s_off > op || (s_off > window && op > reach_to)) { verdict = PROVEN_ERR_INVALID_FORMAT; break; }
            if (s_ml > 0) copy_match(h + op, (proven_size_t)s_off, s_ml, wend - op);
            op += s_ml;
            ++i;
        }
        z->rep[0] = rep0; z->rep[1] = rep1; z->rep[2] = rep2;
        if (verdict != PROVEN_OK) return verdict;
        if (!bits_exact(&b)) return PROVEN_ERR_INVALID_FORMAT;
        nlit -= lp;
    } else {
        lp = 0;
    }
    if (nlit > limit - op) return PROVEN_ERR_INVALID_FORMAT;
    if (nlit > 0) copy_bytes(h + op, lit + lp, nlit);
    z->hist_pos = op + nlit;
    return PROVEN_OK;
}

/* The most this block may produce: its maximum, and what the frame's stated size leaves. */
static proven_size_t block_room(const proven_zstd_decoder_t *z) {
    proven_size_t room = z->block_max;
    if (z->has_fcs && z->fcs - z->total < room) room = (proven_size_t)(z->fcs - z->total);
    return room;
}

/* Decode a whole compressed block after `hist_pos`; `*from` is where its output begins.
 * Under Clang, keeping `literals` and `sequences` in separate non-inlined functions avoids
 * spilling the sequence loop's pointers and fields across the combined frame. */
#if defined(__clang__)
__attribute__((noinline))
static proven_err_t lit_plain(proven_zstd_decoder_t *z, const proven_byte_t *src, proven_size_t n,
                              const proven_byte_t **lit, proven_size_t *nlit, proven_size_t *used) {
    return literals(z, src, n, lit, nlit, used);
}

__attribute__((noinline))
static proven_err_t seq_plain(proven_zstd_decoder_t *z, const proven_byte_t *p, proven_size_t n,
                              const proven_byte_t *lit, proven_size_t nlit, proven_size_t limit) {
    return sequences(z, p, n, lit, nlit, limit);
}

static proven_err_t block_plain(proven_zstd_decoder_t *z, const proven_byte_t *src, proven_size_t n, proven_size_t *from) {
    const proven_size_t room = block_room(z);
    proven_err_t e = make_room(z, room);
    if (e != PROVEN_OK) return e;
    *from = z->hist_pos;
    const proven_byte_t *lit = NULL;
    proven_size_t nlit = 0, used = 0;
    e = lit_plain(z, src, n, &lit, &nlit, &used);
    if (e != PROVEN_OK) return e;
    return seq_plain(z, src + used, n - used, lit, nlit, z->hist_pos + room);
}
#else
ZDEC_HOT proven_err_t block_body(proven_zstd_decoder_t *z, const proven_byte_t *src, proven_size_t n, proven_size_t *from) {
    const proven_size_t room = block_room(z);
    proven_err_t e = make_room(z, room);
    if (e != PROVEN_OK) return e;
    *from = z->hist_pos;
    const proven_byte_t *lit = NULL;
    proven_size_t nlit = 0, used = 0;
    e = literals(z, src, n, &lit, &nlit, &used);
    if (e != PROVEN_OK) return e;
    return sequences(z, src + used, n - used, lit, nlit, z->hist_pos + room);
}

/* The block decoder twice: as the build compiles it, and on x86 once more with BMI2 allowed. The
 * bit readers shift by amounts in registers, an instruction of three micro-operations without
 * BMI2 and one with it: 17 to 30 % fewer cycles a byte (2026-11-10). The same C and the same
 * output; which one runs is asked of the processor once. */
static proven_err_t block_plain(proven_zstd_decoder_t *z, const proven_byte_t *src, proven_size_t n, proven_size_t *from) {
    return block_body(z, src, n, from);
}
#endif

#if ZDEC_BMI2
#if defined(__clang__)
__attribute__((noinline, target("bmi2")))
static proven_err_t lit_bmi2(proven_zstd_decoder_t *z, const proven_byte_t *src, proven_size_t n,
                             const proven_byte_t **lit, proven_size_t *nlit, proven_size_t *used) {
    return literals(z, src, n, lit, nlit, used);
}

__attribute__((noinline, target("bmi2")))
static proven_err_t seq_bmi2(proven_zstd_decoder_t *z, const proven_byte_t *p, proven_size_t n,
                             const proven_byte_t *lit, proven_size_t nlit, proven_size_t limit) {
    return sequences(z, p, n, lit, nlit, limit);
}

static proven_err_t block_bmi2(proven_zstd_decoder_t *z, const proven_byte_t *src, proven_size_t n, proven_size_t *from) {
    const proven_size_t room = block_room(z);
    proven_err_t e = make_room(z, room);
    if (e != PROVEN_OK) return e;
    *from = z->hist_pos;
    const proven_byte_t *lit = NULL;
    proven_size_t nlit = 0, used = 0;
    e = lit_bmi2(z, src, n, &lit, &nlit, &used);
    if (e != PROVEN_OK) return e;
    return seq_bmi2(z, src + used, n - used, lit, nlit, z->hist_pos + room);
}
#else
__attribute__((target("bmi2")))
static proven_err_t block_bmi2(proven_zstd_decoder_t *z, const proven_byte_t *src, proven_size_t n, proven_size_t *from) {
    return block_body(z, src, n, from);
}
#endif

static int g_zdec_bmi2 = -1;                     /* -1: not asked yet */

void proven_zstd_decode_force_plain_(bool on) {
    __atomic_store_n(&g_zdec_bmi2, on ? 0 : -1, __ATOMIC_RELAXED);
}

static bool dec_use_bmi2(void) {
    int v = __atomic_load_n(&g_zdec_bmi2, __ATOMIC_RELAXED);
    if (v < 0) {
        v = proven_sys_cpu_bmi2() ? 1 : 0;
        __atomic_store_n(&g_zdec_bmi2, v, __ATOMIC_RELAXED);
    }
    return v != 0;
}
#else
void proven_zstd_decode_force_plain_(bool on) { (void)on; }
#endif

static proven_err_t compressed_block(proven_zstd_decoder_t *z, const proven_byte_t *src, proven_size_t n, proven_size_t *from) {
#if ZDEC_BMI2
    if (dec_use_bmi2()) return block_bmi2(z, src, n, from);
#endif
    return block_plain(z, src, n, from);
}

// -----------------------------------------------------------------------------
// Frames
// -----------------------------------------------------------------------------

#define MAGIC ZSTD_MAGIC
#define SKIP_MAGIC 0x184D2A50u

/* A frame that starts from the dictionary: its content in `hist` ahead of the output (copied once,
 * and again only after `hist` has moved), its repeat offsets, a formatted one's tables in force. */
static proven_err_t dict_begin(proven_zstd_decoder_t *z) {
    const struct proven_zstd_ddict *d = z->dict;
    const proven_size_t n = d->d.content_len;
    if (!z->dict_here) {
        const proven_size_t more = z->full - n < 4096 ? z->full - n : 4096;
        proven_err_t e = grow(z, &z->hist, &z->hist_cap, n + more, WILD);
        if (e != PROVEN_OK) return e;
        copy_bytes(z->hist, d->d.content, n);
        z->dict_here = true;
    }
    z->hist_pos = n;
    z->drain = n;
    z->rep[0] = d->d.rep[0]; z->rep[1] = d->d.rep[1]; z->rep[2] = d->d.rep[2];
    if (d->d.formatted) {
        for (proven_size_t i = 0; i < (1u << d->huf_log); ++i) z->huf[i] = d->huf[i];
        z->huf_log = d->huf_log;
        z->huf_ok = true;
        z->llt = d->ll; z->lll = d->d.log[ZDICT_LL];
        z->oft = d->of; z->ofl = d->d.log[ZDICT_OF];
        z->mlt = d->ml; z->mll = d->d.log[ZDICT_ML];
    }
    return PROVEN_OK;
}

proven_err_t proven_zstd_decoder_use_dictionary(proven_zstd_decoder_t *z, proven_mem_view_t dict) {
    if (!z || (dict.size > 0 && !dict.ptr)) return PROVEN_ERR_INVALID_ARG;
    start(z);
    z->dict_here = false;
    if (dict.size == 0) {
        if (z->dict) z->alloc.free_fn(z->alloc.ctx, z->dict);
        z->dict = NULL;
        return PROVEN_OK;
    }
    proven_zstd_dict_t_ r;
    proven_err_t e = zstd_dict_read(dict, &r);
    if (e != PROVEN_OK) return e;
    if (!z->dict) {
        proven_result_mem_mut_t m = z->alloc.alloc_fn(z->alloc.ctx, sizeof(struct proven_zstd_ddict), 16);
        if (m.err != PROVEN_OK) return PROVEN_ERR_NOMEM;
        z->dict = (struct proven_zstd_ddict *)(void *)m.value.ptr;
    }
    struct proven_zstd_ddict *d = z->dict;
    d->d = r;
    if (r.formatted) {
        (void)huf_build(d->huf, r.huf_w, r.huf_n, r.huf_log);
        d->huf_log = r.huf_log;
        proven_fse_t t[1u << LL_LOG];
        (void)fse_build(t, r.norm[ZDICT_LL], r.nsym[ZDICT_LL], r.log[ZDICT_LL]); seq_from(d->ll, t, r.log[ZDICT_LL], SEQ_LL);
        (void)fse_build(t, r.norm[ZDICT_OF], r.nsym[ZDICT_OF], r.log[ZDICT_OF]); seq_from(d->of, t, r.log[ZDICT_OF], SEQ_OF);
        (void)fse_build(t, r.norm[ZDICT_ML], r.nsym[ZDICT_ML], r.log[ZDICT_ML]); seq_from(d->ml, t, r.log[ZDICT_ML], SEQ_ML);
    }
    return PROVEN_OK;
}

proven_u32 proven_zstd_dictionary_id(proven_mem_view_t dict) {
    if (!dict.ptr || dict.size < ZSTD_DICT_MIN || le32(dict.ptr) != ZSTD_DICT_MAGIC) return 0;
    return le32(dict.ptr + 4);
}

static proven_err_t frame_header(proven_zstd_decoder_t *z) {
    const unsigned fhd = z->hdr[0];
    const unsigned fcs_flag = fhd >> 6, did_flag = fhd & 3;
    const bool single = (fhd >> 5) & 1;
    if (fhd & 0x08) return PROVEN_ERR_INVALID_FORMAT;           /* the reserved bit */
    unsigned at = 1;
    proven_u64 window = 0;
    if (!single) {
        const unsigned wd = z->hdr[at++];
        const unsigned wlog = 10 + (wd >> 3);
        const proven_u64 base = (proven_u64)1 << wlog;
        window = base + (base >> 3) * (wd & 7);
    }
    static const unsigned DID_SIZE[4] = { 0, 1, 2, 4 };
    proven_u32 did = 0;
    for (unsigned i = 0; i < DID_SIZE[did_flag]; ++i) did |= (proven_u32)z->hdr[at + i] << (8 * i);
    at += DID_SIZE[did_flag];
    const unsigned fcs_size = fcs_flag == 0 ? (single ? 1 : 0) : 1u << fcs_flag;
    proven_u64 fcs = 0;
    for (unsigned i = 0; i < fcs_size; ++i) fcs |= (proven_u64)z->hdr[at + i] << (8 * i);
    if (fcs_size == 2) fcs += 256;
    if (single) window = fcs;
    /* A frame that names a dictionary needs that one; one that names none takes the one set, if any. */
    if (did != 0 && (!z->dict || z->dict->d.id != did)) return PROVEN_ERR_UNSUPPORTED;
    if (window > z->window_max) return PROVEN_ERR_OUT_OF_BOUNDS;
    z->window = window;
    z->has_fcs = fcs_size > 0;
    z->fcs = fcs;
    z->has_check = (fhd >> 2) & 1;
    z->block_max = window < BLOCK_MAX ? (proven_size_t)window : BLOCK_MAX;
    z->full = (proven_size_t)window + z->block_max;
    if (z->has_fcs && fcs < z->full) z->full = (proven_size_t)fcs;
    z->dict_frame = z->dict != NULL;
    if (z->dict_frame) z->full += z->dict->d.content_len;
    z->total = 0;
    z->hist_pos = 0;
    z->drain = 0;
    z->rep[0] = 1; z->rep[1] = 4; z->rep[2] = 8;
    z->huf_ok = false;
    z->llt = z->oft = z->mlt = NULL;
    xxh_init(&z->xxh);
    return PROVEN_OK;
}

/* Gather header bytes into `hdr` until there are `need`. */
/* Whether the rest of the frame's blocks, from `at`, are all in `in`: then they are decoded
 * within this call, and may be decoded into the caller's buffer. */
static bool frame_here(proven_mem_view_t in, proven_size_t at) {
    for (;;) {
        if (in.size - at < 3) return false;
        const proven_u32 v = (proven_u32)in.ptr[at] | ((proven_u32)in.ptr[at + 1] << 8) | ((proven_u32)in.ptr[at + 2] << 16);
        const unsigned type = (v >> 1) & 3;
        if (type == 3) return false;                       /* refused on the ordinary path */
        const proven_size_t size = type == 1 ? 1 : v >> 3;
        at += 3;
        if (in.size - at < size) return false;
        at += size;
        if (v & 1) break;
    }
    return true;                                       /* its checksum needs no history */
}

static bool gather(proven_zstd_decoder_t *z, proven_mem_view_t in, proven_size_t *ia) {
    while (z->have < z->need && *ia < in.size) z->hdr[z->have++] = in.ptr[(*ia)++];
    return z->have == z->need;
}

/* Bytes [from, hist_pos) are new output of this frame. */
static void produced_now(proven_zstd_decoder_t *z, proven_size_t from) {
    const proven_size_t n = z->hist_pos - from;
    if (n == 0) return;
    if (z->has_check) xxh_update(&z->xxh, z->hist + from, n);
    z->total += n;
}

static proven_err_t bad(proven_zstd_decoder_t *z, proven_err_t e) {
    z->error = e;
    return e;
}

proven_err_t proven_zstd_decode(proven_zstd_decoder_t *z, proven_mem_view_t in, proven_size_t *consumed,
                                proven_mem_mut_t out, proven_size_t *produced, bool *done) {
    if (consumed) *consumed = 0;
    if (produced) *produced = 0;
    if (done) *done = false;
    if (!z || !consumed || !produced || !done || (in.size > 0 && !in.ptr) || (out.size > 0 && !out.ptr)) return PROVEN_ERR_INVALID_ARG;
    if (z->error != PROVEN_OK) return z->error;
    proven_size_t ia = 0, oa = 0;
    proven_err_t result = PROVEN_OK;
    bool going = true;
    while (going) {
        switch (z->state) {
            case Z_MAGIC:
                if (z->boundary && ia == in.size) { going = false; break; }
                z->need = 4;
                if (!gather(z, in, &ia)) { if (z->have > 0) z->boundary = false; going = false; break; }
                z->boundary = false;
                z->have = 0;
                {
                    const proven_u32 magic = le32(z->hdr);
                    if (magic == MAGIC) {
                        z->state = Z_FHD;
                    } else if ((magic & 0xFFFFFFF0u) == SKIP_MAGIC) {
                        z->state = Z_SKIP_SIZE;
                    } else {
                        result = bad(z, PROVEN_ERR_INVALID_FORMAT); going = false;
                    }
                }
                break;
            case Z_SKIP_SIZE:
                z->need = 4;
                if (!gather(z, in, &ia)) { going = false; break; }
                z->have = 0;
                z->skip = le32(z->hdr);
                z->state = Z_SKIP;
                break;
            case Z_SKIP: {
                const proven_size_t avail = in.size - ia;
                const proven_size_t k = z->skip < avail ? (proven_size_t)z->skip : avail;
                ia += k;
                z->skip -= k;
                if (z->skip > 0) { going = false; break; }
                z->state = Z_MAGIC;
                z->boundary = true;
                going = false;
                break; }
            case Z_FHD: {
                z->need = 1;
                if (!gather(z, in, &ia)) { going = false; break; }
                const unsigned fhd = z->hdr[0], fcs_flag = fhd >> 6;
                const bool single = (fhd >> 5) & 1;
                static const unsigned DID_SIZE[4] = { 0, 1, 2, 4 };
                z->need = 1 + (single ? 0 : 1) + DID_SIZE[fhd & 3] + (fcs_flag == 0 ? (single ? 1 : 0) : 1u << fcs_flag);
                z->state = Z_HEADER;
                break; }
            case Z_HEADER: {
                if (!gather(z, in, &ia)) { going = false; break; }
                z->have = 0;
                proven_err_t e = frame_header(z);
                if (e != PROVEN_OK) { result = bad(z, e); going = false; break; }
                if (!z->dict_frame && out.ptr && z->has_fcs && z->fcs <= out.size - oa && (z->direct || (in.ptr && frame_here(in, ia)))) {
                    if (!z->lent) { z->own = z->hist; z->own_cap = z->hist_cap; z->lent = true; }
                    z->hist = out.ptr + oa;
                    z->hist_cap = (proven_size_t)z->fcs;
                    const proven_size_t past = out.size - oa - z->hist_cap;
                    z->slack = past < WILD ? past : WILD;
                } else if (z->lent) {
                    z->hist = z->own; z->hist_cap = z->own_cap; z->lent = false; z->slack = WILD;
                }
                if (z->dict_frame) {
                    e = dict_begin(z);
                    if (e != PROVEN_OK) { result = bad(z, e); going = false; break; }
                }
                z->state = Z_BLOCK;
                break; }
            case Z_BLOCK: {
                z->need = 3;
                if (!gather(z, in, &ia)) { going = false; break; }
                z->have = 0;
                const proven_u32 v = (proven_u32)z->hdr[0] | ((proven_u32)z->hdr[1] << 8) | ((proven_u32)z->hdr[2] << 16);
                z->last = v & 1;
                z->block_type = (v >> 1) & 3;
                z->block_size = v >> 3;
                z->block_have = 0;
                if (z->block_type == 3 || z->block_size > z->block_max ||
                    (z->block_type != 2 && z->block_size > block_room(z))) {
                    result = bad(z, PROVEN_ERR_INVALID_FORMAT); going = false; break;
                }
                if (z->block_type == 2) {
                    /* A compressed block of no bytes falls through to the literals, which
                     * refuse it: RFC 8878 gives it two section headers. libzstd's streaming
                     * decoder takes it as empty, its one-call decoder refuses it. */
                    if (in.size - ia >= z->block_size) {
                        /* All of it is here: decoded where it lies. */
                        proven_size_t from = 0;
                        proven_err_t e = compressed_block(z, in.ptr ? in.ptr + ia : in.ptr, z->block_size, &from);
                        if (e != PROVEN_OK) { result = bad(z, e); going = false; break; }
                        ia += z->block_size;
                        produced_now(z, from);
                        z->state = Z_DRAIN;
                        z->after = z->last ? Z_CHECK : Z_BLOCK;
                    } else {
                        proven_err_t e = grow(z, &z->inbuf, &z->inbuf_cap, z->block_size, 0);
                        if (e != PROVEN_OK) { result = bad(z, e); going = false; break; }
                        z->state = Z_DATA;
                    }
                } else {
                    proven_err_t e = make_room(z, z->block_size);
                    if (e != PROVEN_OK) { result = bad(z, e); going = false; break; }
                    z->state = z->block_type == 0 ? Z_RAW : Z_RLE;
                }
                break; }
            case Z_DATA: {
                const proven_size_t want = z->block_size - z->block_have, avail = in.size - ia;
                const proven_size_t k = want < avail ? want : avail;
                copy_bytes(z->inbuf + z->block_have, in.ptr + ia, k);
                z->block_have += k;
                ia += k;
                if (z->block_have < z->block_size) { going = false; break; }
                proven_size_t from = 0;
                proven_err_t e = compressed_block(z, z->inbuf, z->block_size, &from);
                if (e != PROVEN_OK) { result = bad(z, e); going = false; break; }
                produced_now(z, from);
                z->state = Z_DRAIN;
                z->after = z->last ? Z_CHECK : Z_BLOCK;
                break; }
            case Z_RAW: {
                const proven_size_t want = z->block_size - z->block_have, avail = in.size - ia;
                const proven_size_t k = want < avail ? want : avail;
                const proven_size_t from = z->hist_pos;
                if (k > 0) copy_bytes(z->hist + z->hist_pos, in.ptr + ia, k);
                z->hist_pos += k;
                z->block_have += k;
                ia += k;
                produced_now(z, from);
                z->state = Z_DRAIN;
                z->after = z->block_have < z->block_size ? Z_RAW : z->last ? Z_CHECK : Z_BLOCK;
                if (k == 0 && z->block_have < z->block_size) going = false;
                break; }
            case Z_RLE: {
                if (ia == in.size) { going = false; break; }
                const proven_byte_t b = in.ptr[ia++];
                const proven_size_t from = z->hist_pos;
                for (proven_size_t i = 0; i < z->block_size; ++i) z->hist[z->hist_pos + i] = b;
                z->hist_pos += z->block_size;
                produced_now(z, from);
                z->state = Z_DRAIN;
                z->after = z->last ? Z_CHECK : Z_BLOCK;
                break; }
            case Z_DRAIN: {
                const proven_size_t pending = z->hist_pos - z->drain, space = out.size - oa;
                const proven_size_t k = pending < space ? pending : space;
                if (k > 0 && out.ptr + oa != z->hist + z->drain) copy_bytes(out.ptr + oa, z->hist + z->drain, k);
                oa += k;
                z->drain += k;
                if (z->drain < z->hist_pos) { going = false; break; }
                z->state = z->after;
                if (z->state == Z_CHECK) {
                    if (z->has_fcs && z->total != z->fcs) { result = bad(z, PROVEN_ERR_INVALID_FORMAT); going = false; break; }
                    if (!z->has_check) { z->state = Z_MAGIC; z->boundary = true; going = false; }
                }
                break; }
            case Z_CHECK: {
                z->need = 4;
                if (!gather(z, in, &ia)) { going = false; break; }
                z->have = 0;
                if (le32(z->hdr) != (proven_u32)xxh_digest(&z->xxh)) { result = bad(z, PROVEN_ERR_INVALID_FORMAT); going = false; break; }
                z->state = Z_MAGIC;
                z->boundary = true;
                going = false;
                break; }
            default:
                going = false;
                break;
        }
    }
    *consumed = ia;
    *produced = oa;
    *done = z->state == Z_MAGIC && z->boundary && z->have == 0;
    return result;
}

proven_err_t proven_zstd_decode_all(proven_allocator_t alloc, proven_mem_view_t in, proven_mem_mut_t out, proven_size_t *written) {
    return proven_zstd_decode_all_max(alloc, 0, in, out, written);
}

proven_err_t proven_zstd_decode_all_max(proven_allocator_t alloc, proven_u64 window_max, proven_mem_view_t in, proven_mem_mut_t out, proven_size_t *written) {
    if (written) *written = 0;
    if (!written || (in.size > 0 && !in.ptr) || (out.size > 0 && !out.ptr)) return PROVEN_ERR_INVALID_ARG;
    proven_zstd_decoder_t *z = NULL;
    proven_err_t e = proven_zstd_decoder_create(alloc, window_max, &z);
    if (e != PROVEN_OK) return e;
    z->direct = true;
    proven_size_t ia = 0, oa = 0;
    for (;;) {
        proven_size_t used = 0, made = 0;
        bool done = false;
        e = proven_zstd_decode(z, (proven_mem_view_t){ .ptr = in.ptr ? in.ptr + ia : in.ptr, .size = in.size - ia }, &used,
                               (proven_mem_mut_t){ .ptr = out.ptr ? out.ptr + oa : out.ptr, .size = out.size - oa }, &made, &done);
        ia += used;
        oa += made;
        if (e != PROVEN_OK) break;
        if (done && ia == in.size) break;
        if (used == 0 && made == 0) {
            /* No progress: output waiting for room, or input that ended inside a frame. */
            e = z->drain < z->hist_pos ? PROVEN_ERR_OUT_OF_BOUNDS : PROVEN_ERR_INVALID_FORMAT;
            break;
        }
    }
    proven_zstd_decoder_destroy(z);
    if (e == PROVEN_OK) *written = oa;
    return e;
}
