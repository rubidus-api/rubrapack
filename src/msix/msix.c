// src/msix/msix.c - MSIX packages from the model (include/rubrapack/msix.h; RFC-0009, RFC-0001 13).
//
// The package root is the folder of the application's executable, walked up to the folder the
// source anchors in a known location (ProgramFiles/<name> and the like): every file of the package
// must be below it (files elsewhere need VFS, P8b). Names inside the package are three forms of one
// path (RFC-0001 13.1): the ZIP entry (OPC part name, '/', percent-encoded), the block map name
// ('\', as written) and the manifest's references ('\').

#include "rubrapack/msix.h"
#include "rubrapack/lang.h"
#include "rubrapack/str.h"

#include "rubrapack/buf.h"
#include "rubrapack/crypto.h"
#include "rubrapack/deflate.h"
#include "rubrapack/in.h"
#include "rubrapack/mem.h"
#include "rubrapack/num.h"
#include "rubrapack/pal.h"
#include "rubrapack/parts.h"
#include "rubrapack/pe.h"
#include "rubrapack/pri.h"
#include "rubrapack/regf.h"
#include "rubrapack/text.h"
#include "rubrapack/zip.h"

#include "proven/encode.h"
#include "proven/hash.h"
#include "proven/map.h"
#include "proven/u8str.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { BLOCK = 65536, LEVEL = 6 };

// The bundle manifest as the ZIP and the block map name it.
#define BUNDLE_MANIFEST_ZIP "AppxMetadata/AppxBundleManifest.xml"
#define BUNDLE_MANIFEST     "AppxMetadata\\AppxBundleManifest.xml"

static const char UNSIGNED_OID[] = "OID.2.25.311729368913984317654407730594956997722=1";

// ---- small helpers ------------------------------------------------------------------------------

static void xml_text(rp_buf_t *b, const char *s) {
    for (; *s; ++s) {
        switch (*s) {
        case '&': rp_buf_puts(b, "&amp;"); break;
        case '<': rp_buf_puts(b, "&lt;"); break;
        case '>': rp_buf_puts(b, "&gt;"); break;
        case '"': rp_buf_puts(b, "&quot;"); break;
        case '\'': rp_buf_puts(b, "&apos;"); break;
        default: rp_buf_byte(b, (uint8_t)*s);
        }
    }
}

static void attr(rp_buf_t *b, const char *name, proven_u8str_view_t value) {
    rp_buf_byte(b, ' ');
    rp_buf_puts(b, name);
    rp_buf_puts(b, "=\"");
    xml_text(b, rp_cs(value));
    rp_buf_byte(b, '"');
}

static void attr_u64(rp_buf_t *b, const char *name, uint64_t v) {
    char t[24];
    (void)proven_fmt_to(t, sizeof t, "{}", proven_arg_u64((unsigned long long)v));
    attr(b, name, RP_V(t));
}

// Standard padded base64 of n bytes, NUL-terminated; out holds (n + 2) / 3 * 4 + 1 characters.
static void base64(const uint8_t *p, size_t n, char *out) {
    proven_size_t w = 0;
    if (proven_base64_encode((proven_mem_view_t){ p, n }, (proven_byte_t *)out, proven_base64_encoded_size(n), &w) != PROVEN_OK) w = 0;
    out[w] = 0;
}

// An OPC part name from a package path ('\' separated, UTF-8): '/' between segments, every byte
// outside A-Z a-z 0-9 - . _ ~ percent-encoded (as Windows' writer does, parentheses included).
static void part_name(const char *path, char *out, size_t cap) {
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)path; *p && o + 4 < cap; ++p) {
        unsigned ch = *p;
        if (ch == '\\') out[o++] = '/';
        else if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.' || ch == '_' || ch == '~') out[o++] = (char)ch;
        else {
            out[o++] = '%';
            out[o++] = hex[ch >> 4];
            out[o++] = hex[ch & 15];
        }
    }
    out[o] = 0;
}

static const char *extension(const char *path) {
    const char *dot = strrchr(path, '.'), *sep = strrchr(path, '\\');
    return dot && (!sep || dot > sep) && dot[1] ? dot + 1 : NULL;
}

static const char *content_type(const char *ext) {
    static const struct { const char *ext, *type; } map[] = {
        { "exe", "application/x-msdownload" }, { "dll", "application/x-msdownload" }, { "sys", "application/x-msdownload" },
        { "png", "image/png" }, { "jpg", "image/jpeg" }, { "jpeg", "image/jpeg" }, { "gif", "image/gif" }, { "bmp", "image/bmp" },
        { "ico", "image/vnd.microsoft.icon" }, { "svg", "image/svg+xml" }, { "txt", "text/plain" }, { "htm", "text/html" },
        { "html", "text/html" }, { "css", "text/css" }, { "js", "application/javascript" }, { "json", "application/json" },
        { "xml", "application/xml" }, { "pdf", "application/pdf" }, { "zip", "application/x-zip-compressed" },
    };
    for (size_t i = 0; ext && i < sizeof map / sizeof map[0]; ++i) {
        if (rp_ascii_ieq(ext, map[i].ext)) return map[i].type;
    }
    return "application/octet-stream";
}

// Data that deflate cannot shrink (RFC-0009 M3): stored.
static bool already_compressed(const char *ext) {
    static const char *const list[] = { "png", "jpg", "jpeg", "gif", "zip", "7z", "gz", "bz2", "xz", "zst", "cab", "msix", "appx",
                                        "docx", "xlsx", "pptx", "mp3", "mp4", "m4a", "ogg", "webm", "webp", "woff", "woff2", NULL };
    for (size_t i = 0; ext && list[i]; ++i) {
        if (rp_ascii_ieq(ext, list[i])) return true;
    }
    return false;
}

// ---- PNG: the size of a given logo; a plain default logo (RFC-0009 M4) --------------------------

static bool png_size(const uint8_t *p, size_t n, uint32_t *w, uint32_t *h) {
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    rp_in_t in = rp_in(p, n);
    const uint8_t *head = rp_in_bytes(&in, 0, 16);
    if (n < 24 || head == NULL || memcmp(head, sig, 8) != 0 || memcmp(head + 12, "IHDR", 4) != 0) return false;
    *w = rp_in32be(&in, 16);
    *h = rp_in32be(&in, 20);
    return !in.bad;
}

static void be32(rp_buf_t *b, uint32_t v) {
    rp_buf_byte(b, (uint8_t)(v >> 24));
    rp_buf_byte(b, (uint8_t)(v >> 16));
    rp_buf_byte(b, (uint8_t)(v >> 8));
    rp_buf_byte(b, (uint8_t)v);
}

static void png_chunk(rp_buf_t *b, const char *type, const uint8_t *data, size_t n) {
    be32(b, (uint32_t)n);
    size_t at = b->len;
    rp_buf_put(b, type, 4);
    rp_buf_put(b, data, n);
    be32(b, b->err == PROVEN_OK ? proven_crc32((proven_mem_view_t){ (const proven_byte_t *)(b->data + at), 4 + n }) : 0);
}

// A size x size PNG of one colour (8-bit RGB): the logo when the source gives none.
static proven_err_t default_logo(proven_allocator_t alloc, uint32_t size, uint8_t **out, size_t *len) {
    size_t row = 1 + 3 * (size_t)size, raw_len = row * size;
    uint8_t *raw = rp_mem_alloc(alloc, raw_len, 1);
    if (raw == NULL) return PROVEN_ERR_NOMEM;
    for (size_t y = 0; y < size; ++y) {
        uint8_t *r = raw + y * row;
        r[0] = 0;                                          // filter: none
        for (size_t x = 0; x < size; ++x) r[1 + 3 * x] = 0x2A, r[2 + 3 * x] = 0x5D, r[3 + 3 * x] = 0x8F;
    }
    uint8_t *def = NULL;
    size_t def_len = 0;
    proven_err_t err = rp_deflate(alloc, raw, raw_len, 9, &def, &def_len);
    uint32_t a = 1, b2 = 0;                                // Adler-32 of the raw data (zlib, RFC 1950)
    for (size_t i = 0; i < raw_len; ++i) {
        a = (a + raw[i]) % 65521;
        b2 = (b2 + a) % 65521;
    }
    rp_mem_free(alloc, raw);
    if (err != PROVEN_OK) return err;
    rp_buf_t z = rp_buf_new(alloc, 1u << 20), p = rp_buf_new(alloc, 1u << 20);
    rp_buf_byte(&z, 0x78);
    rp_buf_byte(&z, 0x01);
    rp_buf_put(&z, def, def_len);
    be32(&z, b2 << 16 | a);
    rp_mem_free(alloc, def);
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    rp_buf_put(&p, sig, 8);
    uint8_t ihdr[13] = { (uint8_t)(size >> 24), (uint8_t)(size >> 16), (uint8_t)(size >> 8), (uint8_t)size,
                         (uint8_t)(size >> 24), (uint8_t)(size >> 16), (uint8_t)(size >> 8), (uint8_t)size, 8, 2, 0, 0, 0 };
    png_chunk(&p, "IHDR", ihdr, sizeof ihdr);
    png_chunk(&p, "IDAT", z.data, z.len);
    png_chunk(&p, "IEND", NULL, 0);
    err = z.err != PROVEN_OK ? z.err : p.err;
    rp_buf_free(&z);
    if (err != PROVEN_OK) {
        rp_buf_free(&p);
        return err;
    }
    return rp_buf_take(&p, out, len);
}

// A size x size PNG (8-bit RGBA) of `rgba`, which holds size * size pixels, top row first.
static proven_err_t png_rgba(proven_allocator_t alloc, const uint8_t *rgba, uint32_t size, uint8_t **out, size_t *len) {
    size_t row = 1 + 4 * (size_t)size, raw_len = row * size;
    uint8_t *raw = rp_mem_alloc(alloc, raw_len, 1);
    if (raw == NULL) return PROVEN_ERR_NOMEM;
    for (size_t y = 0; y < size; ++y) {
        raw[y * row] = 0;                                  // filter: none
        memcpy(raw + y * row + 1, rgba + y * 4 * (size_t)size, 4 * (size_t)size);
    }
    uint8_t *def = NULL;
    size_t def_len = 0;
    proven_err_t err = rp_deflate(alloc, raw, raw_len, 9, &def, &def_len);
    uint32_t a = 1, b2 = 0;
    for (size_t i = 0; i < raw_len; ++i) {
        a = (a + raw[i]) % 65521;
        b2 = (b2 + a) % 65521;
    }
    rp_mem_free(alloc, raw);
    if (err != PROVEN_OK) return err;
    rp_buf_t z = rp_buf_new(alloc, 1u << 22), p = rp_buf_new(alloc, 1u << 22);
    rp_buf_byte(&z, 0x78);
    rp_buf_byte(&z, 0x01);
    rp_buf_put(&z, def, def_len);
    be32(&z, b2 << 16 | a);
    rp_mem_free(alloc, def);
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
    rp_buf_put(&p, sig, 8);
    uint8_t ihdr[13] = { (uint8_t)(size >> 24), (uint8_t)(size >> 16), (uint8_t)(size >> 8), (uint8_t)size,
                         (uint8_t)(size >> 24), (uint8_t)(size >> 16), (uint8_t)(size >> 8), (uint8_t)size, 8, 6, 0, 0, 0 };
    png_chunk(&p, "IHDR", ihdr, sizeof ihdr);
    png_chunk(&p, "IDAT", z.data, z.len);
    png_chunk(&p, "IEND", NULL, 0);
    err = z.err != PROVEN_OK ? z.err : p.err;
    rp_buf_free(&z);
    if (err != PROVEN_OK) {
        rp_buf_free(&p);
        return err;
    }
    return rp_buf_take(&p, out, len);
}

// A PNG of 8-bit RGB or RGBA, not interlaced, at most 1024 pixels a side, as top-down RGBA
// (RFC-0031 L7: an .ico's PNG images and [arp] logo). PROVEN_ERR_NOT_FOUND for any other kind.
static proven_err_t png_decode(proven_allocator_t alloc, const uint8_t *png, size_t n, uint8_t **out, uint32_t *ow, uint32_t *oh) {
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 13, 10, 26, 10 };
    rp_in_t in = rp_in(png, n);
    const uint8_t *head = rp_in_bytes(&in, 0, 16);
    if (n < 33 || head == NULL || memcmp(head, sig, 8) != 0 || memcmp(head + 12, "IHDR", 4) != 0) return PROVEN_ERR_NOT_FOUND;
    uint32_t w = rp_in32be(&in, 16), h = rp_in32be(&in, 20);
    uint8_t depth = rp_in8(&in, 24), type = rp_in8(&in, 25), interlace = rp_in8(&in, 28);
    if (w == 0 || h == 0 || w > 1024 || h > 1024 || depth != 8 || (type != 2 && type != 6) || interlace != 0 || rp_in8(&in, 26) ||
        rp_in8(&in, 27) || in.bad)
        return PROVEN_ERR_NOT_FOUND;
    size_t bpp = type == 6 ? 4 : 3, row = (size_t)w * bpp, raw_len = (row + 1) * h;
    rp_buf_t idat = rp_buf_new(alloc, 1u << 26);
    for (size_t at = 8; at + 12 <= n;) {
        uint32_t len = rp_in32be(&in, at);
        if (len > n - at - 12) break;
        const uint8_t *type4 = rp_in_bytes(&in, at + 4, 4), *body = rp_in_bytes(&in, at + 8, len);
        if (type4 == NULL || body == NULL) break;
        if (memcmp(type4, "IDAT", 4) == 0) rp_buf_put(&idat, body, len);
        if (memcmp(type4, "IEND", 4) == 0) break;
        at += 12 + (size_t)len;
    }
    uint8_t *raw = rp_mem_alloc(alloc, raw_len ? raw_len : 1, 1);
    size_t pos = 0, used = 0;
    proven_err_t err = idat.err != PROVEN_OK || raw == NULL ? PROVEN_ERR_NOMEM : idat.len < 2 ? PROVEN_ERR_NOT_FOUND : PROVEN_OK;
    if (err == PROVEN_OK) err = rp_inflate(idat.data + 2, idat.len - 2, raw, raw_len, &pos, &used);     // past the zlib header
    if (err == PROVEN_OK && pos != raw_len) err = PROVEN_ERR_NOT_FOUND;
    rp_buf_free(&idat);
    uint8_t *rgba = err == PROVEN_OK ? rp_mem_alloc(alloc, (size_t)w * h, 4) : NULL;
    if (err == PROVEN_OK && rgba == NULL) err = PROVEN_ERR_NOMEM;
    for (uint32_t y = 0; err == PROVEN_OK && y < h; ++y) {          // undo the filters in place
        uint8_t *line = raw + y * (row + 1) + 1, *prev = y ? raw + (y - 1) * (row + 1) + 1 : NULL;
        uint8_t f = line[-1];
        for (size_t x = 0; x < row; ++x) {
            uint8_t a = x >= bpp ? line[x - bpp] : 0, b = prev ? prev[x] : 0, c = prev && x >= bpp ? prev[x - bpp] : 0;
            int pa, pb, pc, pr;
            switch (f) {
            case 0: break;
            case 1: line[x] = (uint8_t)(line[x] + a); break;
            case 2: line[x] = (uint8_t)(line[x] + b); break;
            case 3: line[x] = (uint8_t)(line[x] + ((a + b) >> 1)); break;
            case 4:
                pr = a + b - c; pa = abs(pr - a); pb = abs(pr - b); pc = abs(pr - c);
                line[x] = (uint8_t)(line[x] + (pa <= pb && pa <= pc ? a : pb <= pc ? b : c));
                break;
            default: err = PROVEN_ERR_NOT_FOUND; x = row; break;
            }
        }
        for (uint32_t x = 0; err == PROVEN_OK && x < w; ++x) {
            uint8_t *o = rgba + ((size_t)y * w + x) * 4;
            memcpy(o, line + x * bpp, 3);
            o[3] = bpp == 4 ? line[x * bpp + 3] : 255;
        }
    }
    rp_mem_free(alloc, raw);
    if (err != PROVEN_OK) {
        rp_mem_free(alloc, rgba);
        return err;
    }
    *out = rgba;
    *ow = w;
    *oh = h;
    return PROVEN_OK;
}

// A square logo of `size` pixels from top-down RGBA w x h: scaled with bilinear weights to fit,
// centred, the rest transparent.
static proven_err_t logo_scale(proven_allocator_t alloc, const uint8_t *px, uint32_t w, uint32_t h, uint32_t size, uint8_t **out, size_t *len) {
    uint8_t *rgba = rp_mem_alloc(alloc, (size_t)size * size, 4);
    if (rgba == NULL) return PROVEN_ERR_NOMEM;
    memset(rgba, 0, (size_t)size * size * 4);
    uint32_t big = w > h ? w : h, dw = (uint32_t)((uint64_t)size * w / big), dh = (uint32_t)((uint64_t)size * h / big);
    if (dw == 0) dw = 1;
    if (dh == 0) dh = 1;
    uint32_t ox = (size - dw) / 2, oy = (size - dh) / 2;
    for (uint32_t y = 0; y < dh; ++y) {
        for (uint32_t x = 0; x < dw; ++x) {
            // The source point of this pixel's centre, in 1/256 of a source pixel.
            uint32_t fx = (uint32_t)(((uint64_t)(2 * x + 1) * w * 256) / (2 * dw)), fy = (uint32_t)(((uint64_t)(2 * y + 1) * h * 256) / (2 * dh));
            fx = fx >= 128 ? fx - 128 : 0;
            fy = fy >= 128 ? fy - 128 : 0;
            uint32_t x0 = fx >> 8, y0 = fy >> 8, ax = fx & 255, ay = fy & 255;
            uint32_t x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0;
            if (x0 >= w) x0 = x1 = w - 1;
            if (y0 >= h) y0 = y1 = h - 1;
            const uint8_t *p00 = px + ((size_t)y0 * w + x0) * 4, *p10 = px + ((size_t)y0 * w + x1) * 4;
            const uint8_t *p01 = px + ((size_t)y1 * w + x0) * 4, *p11 = px + ((size_t)y1 * w + x1) * 4;
            uint8_t *o = rgba + ((size_t)(oy + y) * size + ox + x) * 4;
            for (int c = 0; c < 4; ++c) {
                uint32_t top = p00[c] * (256 - ax) + p10[c] * ax, bot = p01[c] * (256 - ax) + p11[c] * ax;
                o[c] = (uint8_t)((top * (256 - ay) + bot * ay + 32768) >> 16);
            }
        }
    }
    proven_err_t err = png_rgba(alloc, rgba, size, out, len);
    rp_mem_free(alloc, rgba);
    return err;
}

// The largest image of an .ico file - a 32-bit bitmap or a PNG - as top-down RGBA.
// PROVEN_ERR_NOT_FOUND when the file has none of those (the caller then makes the plain logo).
static proven_err_t ico_image(proven_allocator_t alloc, const uint8_t *ico, size_t n, uint8_t **out, uint32_t *ow, uint32_t *oh) {
    rp_in_t in = rp_in(ico, n);
    if (n < 6 || rp_in8(&in, 0) || rp_in8(&in, 1) || rp_in8(&in, 2) != 1 || rp_in8(&in, 3)) return PROVEN_ERR_NOT_FOUND;
    size_t count = rp_in16(&in, 4);
    rp_in_t best = rp_in(NULL, 0);
    uint32_t bw = 0;
    bool bpng = false;
    for (size_t i = 0; i < count && 6 + 16 * (i + 1) <= n; ++i) {
        rp_in_t e = rp_in_sub(&in, 6 + 16 * i, 16);
        uint32_t bytes = rp_in32(&e, 8), at = rp_in32(&e, 12);
        if (e.bad || at > n || bytes > n - at || bytes < 40) continue;
        rp_in_t h = rp_in_sub(&in, at, bytes);
        const uint8_t *magic = rp_in_bytes(&h, 0, 4);
        if (magic != NULL && magic[0] == 0x89 && memcmp(magic + 1, "PNG", 3) == 0) {
            uint32_t iw = rp_in32be(&h, 16);
            if (!h.bad && iw > bw && iw <= 1024) { bw = iw; best = h; bpng = true; }
            continue;
        }
        uint32_t hs = rp_in32(&h, 0), iw = rp_in32(&h, 4), ih = rp_in32(&h, 8);
        uint32_t bpp = rp_in16(&h, 14), comp = rp_in32(&h, 16);
        if (h.bad || hs != 40 || bpp != 32 || comp != 0 || iw == 0 || iw > 256 || ih != 2 * iw) continue;      // the height counts the mask too
        if ((uint64_t)40 + (uint64_t)iw * iw * 4 > bytes) continue;
        if (iw > bw) { bw = iw; best = h; bpng = false; }
    }
    if (bw == 0) return PROVEN_ERR_NOT_FOUND;
    if (bpng) return png_decode(alloc, best.p, best.n, out, ow, oh);
    uint8_t *rgba = rp_mem_alloc(alloc, (size_t)bw * bw, 4);
    if (rgba == NULL) return PROVEN_ERR_NOMEM;
    for (uint32_t y = 0; y < bw; ++y) {                 // bottom up BGRA to top down RGBA
        for (uint32_t x = 0; x < bw; ++x) {
            const uint8_t *s = rp_in_bytes(&best, 40 + ((size_t)(bw - 1 - y) * bw + x) * 4, 4);
            uint8_t *o = rgba + ((size_t)y * bw + x) * 4;
            if (s == NULL) {
                rp_mem_free(alloc, rgba);
                return PROVEN_ERR_NOT_FOUND;
            }
            o[0] = s[2]; o[1] = s[1]; o[2] = s[0]; o[3] = s[3];
        }
    }
    *out = rgba;
    *ow = *oh = bw;
    return PROVEN_OK;
}

// ---- the package root and the paths inside it ----------------------------------------------------

static const rp_ir_dir_t *find_dir(const rp_ir_t *ir, const char *id) { return id ? rp_ir_find_dir(ir, RP_V(id)) : NULL; }

// The top folder of `dir` (the one anchored in a known location) and the path below it
// (components joined with '\'); false when the chain breaks.
static bool below_root(const rp_ir_t *ir, const char *dir, const rp_ir_dir_t **root, char *path, size_t cap) {
    const rp_ir_dir_t *chain[64];
    size_t n = 0;
    for (const rp_ir_dir_t *d = find_dir(ir, dir); d; d = d->base.ptr ? NULL : find_dir(ir, rp_cs(d->parent))) {
        if (n == 64) return false;
        chain[n++] = d;
    }
    if (n == 0 || chain[n - 1]->base.ptr == NULL) return false;
    *root = chain[n - 1];
    size_t o = 0;
    path[0] = 0;
    for (size_t i = n - 1; i-- > 0;) {
        for (size_t k = 0; k < chain[i]->part_count; ++k) {
            int w = rp_fmt_n(proven_fmt_to(path + o, cap - o, "{}{}", proven_arg_cstr(o ? "\\" : ""), proven_arg_cstr(chain[i]->parts[k])));
            if (w < 0 || (size_t)w >= cap - o) return false;
            o += (size_t)w;
        }
    }
    return true;
}

// ---- building --------------------------------------------------------------------------------------

typedef struct {
    const char *file_id;        // the [file.*] it comes from, or NULL
    char        path[2200];     // package path, '\' separated
    const char *source;         // file to read, or NULL for `data`
    uint8_t    *data;           // generated content (logos), owned
    size_t      data_len;
    rp_pos_t    pos;
} item_t;

typedef struct { const char *path; size_t at; } pathat_t;
typedef struct { size_t a, b; } pathpair_t;

static int cmp_pathat(const void *x, const void *y) {
    const pathat_t *a = x, *b = y;
    int r = rp_ascii_icmp(a->path, b->path);
    return r ? r : a->at < b->at ? -1 : a->at > b->at;
}

static int cmp_pathpair(const void *x, const void *y) {
    const pathpair_t *a = x, *b = y;
    if (a->a != b->a) return a->a < b->a ? -1 : 1;
    return a->b < b->b ? -1 : a->b > b->b;
}

#define DERR(pos, code, ...) rp_srcdiag_add(d, (pos), (code), false, __VA_ARGS__)

// RP1611 for every two items whose paths differ only in the case of ASCII letters.
static void same_paths(proven_allocator_t alloc, const item_t *items, size_t n, rp_srcdiags_t *d, rp_pos_t top) {
    pathat_t *by = rp_mem_alloc(alloc, n ? n : 1, sizeof *by);
    if (by == NULL) {
        DERR(top, "RP1612", "out of memory");
        return;
    }
    for (size_t i = 0; i < n; ++i) by[i] = (pathat_t){ items[i].path, i };
    rp_sort(by, n, sizeof *by, cmp_pathat);
    pathpair_t *pairs = NULL;
    size_t np = 0, cap = 0;
    bool nomem = false;
    for (size_t g = 0; g < n && !nomem;) {
        size_t e = g + 1;
        while (e < n && rp_ascii_icmp(by[g].path, by[e].path) == 0) ++e;
        for (size_t a = g; a < e && !nomem; ++a) {
            for (size_t b = a + 1; b < e; ++b) {
                if (np == cap) {
                    size_t nc = cap ? cap * 2 : 8;
                    pathpair_t *w = rp_mem_alloc(alloc, nc, sizeof *w);
                    if (w == NULL) {
                        nomem = true;
                        break;
                    }
                    if (np) memcpy(w, pairs, np * sizeof *w);
                    rp_mem_free(alloc, pairs);
                    pairs = w;
                    cap = nc;
                }
                pairs[np++] = (pathpair_t){ by[a].at, by[b].at };
            }
        }
        g = e;
    }
    rp_mem_free(alloc, by);
    if (nomem) DERR(top, "RP1612", "out of memory");
    rp_sort(pairs, np, sizeof *pairs, cmp_pathpair);
    for (size_t k = 0; k < np; ++k) {
        DERR(items[pairs[k].b].pos, "RP1611", "'{}' and '{}' are the same path in the package", proven_arg_cstr(items[pairs[k].a].path), proven_arg_cstr(items[pairs[k].b].path));
    }
    rp_mem_free(alloc, pairs);
}
#undef DERR

#define DERR(pos, code, ...) rp_srcdiag_add(d, (pos), (code), false, __VA_ARGS__)

static bool reserved(const char *path) {
    static const char *const names[] = { "AppxManifest.xml", "AppxBlockMap.xml", "[Content_Types].xml", "AppxSignature.p7x",
                                         "CodeIntegrity.cat", "resources.pri", "Registry.dat", "User.dat", "UserClasses.dat", NULL };
    for (size_t i = 0; names[i]; ++i) {
        if (rp_ascii_ieq(path, names[i])) return true;
    }
    char top[16];
    size_t n = strcspn(path, "\\");
    (void)proven_fmt_to(top, sizeof top, "{}", proven_arg_cstr_n(path, (int)(n < 15 ? n : 15)));
    return n < 15 && path[n] == '\\' && (rp_ascii_ieq(top, "AppxMetadata") || rp_ascii_ieq(top, "VFS"));
}

// The VFS folder for files anchored in a known location (RFC-0010 N5, narrowed to what Windows
// does: docs/research/2026-09-27-p8b-regf-oracle.md), or NULL with *why.
static const char *vfs_folder(const char *base, rp_arch_t arch, const char **why) {
    bool x86 = arch == RP_ARCH_X86;
    if (strcmp(base, "ProgramFiles") == 0) return x86 ? "ProgramFilesX86" : "ProgramFilesX64";
    if (strcmp(base, "ProgramFiles32") == 0) return "ProgramFilesX86";
    if (strcmp(base, "CommonFiles") == 0) return x86 ? "ProgramFilesCommonX86" : "ProgramFilesCommonX64";
    if (strcmp(base, "System") == 0) return x86 ? "SystemX86" : "SystemX64";
    if (strcmp(base, "Windows") == 0) return "Windows";
    if (strcmp(base, "CommonAppData") == 0) return TR_N("Common AppData");
    if (strcmp(base, "AppData") == 0 || strcmp(base, "LocalAppData") == 0) {
        *why = TR_N("MSIX has no virtual folder for the user's AppData; the app creates what it needs there when it runs");
    } else if (strcmp(base, "Fonts") == 0) {
        *why = TR_N("a font goes into an MSIX through a [font.*] that names it");
    } else if (strcmp(base, "Temp") == 0) {
        *why = TR_N("an MSIX cannot place files in the temporary folder");
    } else {
        *why = TR_N("Start menu, Programs, Desktop and Startup entries come from [shortcut.*] and [msix-extension.*]");
    }
    return NULL;
}

static bool is_font(const rp_ir_t *ir, const char *file_id) {
    for (size_t k = 0; k < ir->font_count; ++k) {
        if (ir->fonts[k].file.ptr && RP_EQ(ir->fonts[k].file, file_id)) return true;
    }
    return false;
}

// ---- [registry] into Registry.dat (HKLM\Software) and User.dat (HKCU) ------------------------------
//
// Measured on Windows (docs/research/2026-09-27-p8b-regf-oracle.md): a package's Registry.dat maps its
// REGISTRY\MACHINE\SOFTWARE to HKLM\Software (WOW6432Node beneath it for the 32-bit view), User.dat
// maps its root to HKCU.

// A formatted string (RFC-0004) that holds no install-time part: [\[] and [\]] become [ and ];
// false for any other [...] (a property, a file's path...), which only Windows Installer knows.
static bool literal(const char *s, char *out, size_t cap) {
    size_t o = 0;
    for (; *s; ++s) {
        if (o + 2 >= cap) return false;
        if (s[0] == '[') {
            if ((s[1] == '\\') && (s[2] == '[' || s[2] == ']') && s[3] == ']') {
                out[o++] = s[2];
                s += 3;
                continue;
            }
            return false;
        }
        out[o++] = *s;
    }
    out[o] = 0;
    return true;
}

// `s` as UTF-16LE with its terminating zero.
static bool utf16z(rp_buf_t *b, const char *s) {
    static uint16_t tmp[8192];
    rp_text_result_t r = rp_utf8_to_utf16((const uint8_t *)s, strlen(s), tmp, 8192);
    if (r.err != PROVEN_OK) return false;
    for (size_t i = 0; i < r.units; ++i) rp_buf_u16le(b, tmp[i]);
    rp_buf_u16le(b, 0);
    return b->err == PROVEN_OK;
}

// Adds one [registry.ID] to the hives; false with a diagnostic when it cannot go into an MSIX.
static bool add_registry(proven_allocator_t alloc, const rp_ir_registry_t *r, rp_regf_t *machine, rp_regf_t *user, bool *used_m, bool *used_u,
                         rp_srcdiags_t *d) {
    if (r->root == RP_ROOT_HKCR) {
        rp_srcdiag_add(d, r->pos, "RP1612", false, "[registry.{}]: HKCR does not reach outside an MSIX; use [assoc.*], [protocol.*], [com.*] or [handler.*], or msi-only = true", proven_arg_cstr(rp_cs(r->id)));
        return false;
    }
    if (r->when.ptr) rp_srcdiag_add(d, r->pos, "RP1612", false, "[registry.{}]: an MSIX writes all its values (when); use msi-only = true", proven_arg_cstr(rp_cs(r->id)));
    if (r->remove || r->keep) {
        rp_srcdiag_add(d, r->pos, "RP1612", false, "[registry.{}]: an MSIX neither removes values nor leaves them behind (remove, keep); use msi-only = true", proven_arg_cstr(rp_cs(r->id)));
        return false;
    }
    bool hkcu = r->root == RP_ROOT_HKCU;
    const char *key = rp_cs(r->key);
    if (!(strncmp(key, "Software", 8) == 0 || strncmp(key, "SOFTWARE", 8) == 0 || strncmp(key, "software", 8) == 0) || (key[8] != '\\' && key[8] != 0)) {
        rp_srcdiag_add(d, r->pos, "RP1612", false, "[registry.{}]: an MSIX carries values under {}\\Software only", proven_arg_cstr(rp_cs(r->id)), proven_arg_cstr(hkcu ? "HKCU" : "HKLM"));
        return false;
    }
    char path[2048];
    const char *below = key[8] ? key + 9 : "";
    if (hkcu) (void)proven_fmt_to(path, sizeof path, "Software{}{}", proven_arg_cstr(below[0] ? "\\" : ""), proven_arg_cstr(below));
    else (void)proven_fmt_to(path, sizeof path, "REGISTRY\\MACHINE\\SOFTWARE{}{}{}", proven_arg_cstr(r->view32 ? "\\WOW6432Node" : ""), proven_arg_cstr(below[0] ? "\\" : ""), proven_arg_cstr(below));
    rp_buf_t data = rp_buf_new(alloc, 1u << 24);
    uint32_t type = 0;
    bool ok = true;
    char text[8192];
    switch (r->type) {
    case RP_REG_STRING:
    case RP_REG_EXPAND:
        type = r->type == RP_REG_STRING ? 1 : 2;
        ok = r->value.ptr == NULL || (literal(rp_cs(r->value), text, sizeof text) && utf16z(&data, text));
        if (r->value.ptr == NULL) ok = utf16z(&data, "");
        break;
    case RP_REG_MULTI:
        type = 7;
        for (size_t i = 0; ok && i < r->item_count; ++i) ok = literal(r->items[i], text, sizeof text) && utf16z(&data, text);
        rp_buf_u16le(&data, 0);
        break;
    case RP_REG_DWORD: {
        type = 4;
        int64_t v = rp_int_or_zero(rp_cs(r->value));
        rp_buf_u32le(&data, (uint32_t)v);
        break;
    }
    case RP_REG_QWORD: {
        type = 11;
        uint64_t v = 0;
        int64_t sv = 0;
        if (strncmp(rp_cs(r->value), "0x", 2) == 0 || strncmp(rp_cs(r->value), "0X", 2) == 0) (void)rp_read_hex64(rp_cs(r->value), NULL, &v);
        else if (rp_read_i64(rp_cs(r->value), NULL, &sv)) v = (uint64_t)sv;
        rp_buf_u64le(&data, v);
        break;
    }
    case RP_REG_BINARY:
        type = 3;
        for (size_t i = 0; r->value.ptr[i] && r->value.ptr[i + 1]; i += 2) {
            unsigned hi = (unsigned)(r->value.ptr[i] <= '9' ? r->value.ptr[i] - '0' : (r->value.ptr[i] | 32) - 'a' + 10);
            unsigned lo = (unsigned)(r->value.ptr[i + 1] <= '9' ? r->value.ptr[i + 1] - '0' : (r->value.ptr[i + 1] | 32) - 'a' + 10);
            rp_buf_byte(&data, (uint8_t)(hi << 4 | lo));
        }
        break;
    }
    if (!ok) {
        rp_srcdiag_add(d, r->pos, "RP1612", false, "[registry.{}]: its value has a part Windows Installer fills in at install time ([...]); an MSIX holds fixed values only", proven_arg_cstr(rp_cs(r->id)));
        rp_buf_free(&data);
        return false;
    }
    proven_err_t err = data.err != PROVEN_OK ? data.err
                                             : rp_regf_set(hkcu ? user : machine, path, r->name.ptr ? rp_cs(r->name) : "", type, data.data, data.len);
    rp_buf_free(&data);
    if (err != PROVEN_OK) {
        rp_srcdiag_add(d, r->pos, "RP1612", false, "[registry.{}]: the key or value name cannot go into a registry hive", proven_arg_cstr(rp_cs(r->id)));
        return false;
    }
    *(hkcu ? used_u : used_m) = true;
    return true;
}

// One payload file made ready to add: its data deflated block by block (or not), its blocks'
// block map entries and its CRC. Each block is deflated and hashed on its own (a block's deflate
// stream does not depend on another's), so the blocks of many files are made at once on several
// threads (prepare_batch) and the bytes are the same whichever thread made them.
typedef struct {
    const uint8_t *data;
    size_t         n;
    bool           deflate;
    rp_buf_t       comp, blocks;
    uint32_t       crc;
    proven_err_t   err;
} payload_t;

typedef struct {                // one block of one file
    payload_t     *x;
    size_t         index;
    char           hash[48];
    uint8_t       *seg;
    size_t         seg_len;
    proven_err_t   err;
} block_job_t;

static void block_run(proven_allocator_t alloc, block_job_t *j) {
    const payload_t *x = j->x;
    size_t at = j->index * BLOCK, take = x->n - at < BLOCK ? x->n - at : BLOCK;
    uint8_t h[32];
    rp_hash(RP_HASH_SHA256, x->data + at, take, h);
    base64(h, 32, j->hash);
    j->err = x->deflate ? rp_deflate_segment(alloc, x->data + at, take, LEVEL, &j->seg, &j->seg_len) : PROVEN_OK;
}

// The file's own parts once its blocks are made: the block map entries, the deflate stream, the
// whole file's hash (2021 block map) and its CRC.
static void file_run(proven_allocator_t alloc, payload_t *x, block_job_t *jobs, size_t nblocks) {
    x->comp = rp_buf_new(alloc, (size_t)1 << 40);
    x->blocks = rp_buf_new(alloc, (size_t)1 << 30);
    x->err = PROVEN_OK;
    for (size_t i = 0; i < nblocks; ++i) {
        block_job_t *j = &jobs[i];
        if (x->err == PROVEN_OK) x->err = j->err;
        if (x->err == PROVEN_OK) {
            rp_buf_puts(&x->blocks, "<Block");
            attr(&x->blocks, "Hash", RP_V(j->hash));
            if (x->deflate) {
                rp_buf_put(&x->comp, j->seg, j->seg_len);
                attr_u64(&x->blocks, "Size", j->seg_len);
            }
            rp_buf_puts(&x->blocks, "/>");
        }
        rp_mem_free(alloc, j->seg);
        j->seg = NULL;
    }
    if (nblocks > 1) {
        uint8_t h[32];
        char b64[48];
        rp_hash(RP_HASH_SHA256, x->data, x->n, h);
        base64(h, 32, b64);
        rp_buf_puts(&x->blocks, "<b4:FileHash");
        attr(&x->blocks, "Hash", RP_V(b64));
        rp_buf_puts(&x->blocks, "/>");
    }
    if (x->deflate) rp_buf_put(&x->comp, RP_DEFLATE_END, 2);
    x->crc = proven_crc32((proven_mem_view_t){ (const proven_byte_t *)(x->data), x->n });
    if (x->err == PROVEN_OK) x->err = x->comp.err != PROVEN_OK ? x->comp.err : x->blocks.err;
}

typedef struct {
    proven_allocator_t alloc;
    payload_t         *x;
    block_job_t       *jobs;
    size_t            *first;   // each file's first job
} batch_ctx_t;

static void block_one(void *ctx, size_t i) {
    batch_ctx_t *c = ctx;
    block_run(c->alloc, &c->jobs[i]);
}

static void file_one(void *ctx, size_t k) {
    batch_ctx_t *c = ctx;
    file_run(c->alloc, &c->x[k], c->jobs + c->first[k], c->first[k + 1] - c->first[k]);
}

// Makes files x[0..nx) ready on up to `threads` threads: every block of every file, then each file.
static proven_err_t prepare_batch(proven_allocator_t alloc, payload_t *x, size_t nx, size_t threads) {
    size_t *first = rp_mem_alloc(alloc, nx + 1, sizeof *first), total = 0;
    if (first == NULL) return PROVEN_ERR_NOMEM;
    for (size_t k = 0; k < nx; ++k) {
        first[k] = total;
        total += (x[k].n + BLOCK - 1) / BLOCK;
    }
    first[nx] = total;
    block_job_t *jobs = rp_mem_alloc(alloc, total, sizeof *jobs);
    if (jobs == NULL) {
        rp_mem_free(alloc, first);
        return PROVEN_ERR_NOMEM;
    }
    for (size_t k = 0; k < nx; ++k) {
        for (size_t i = first[k]; i < first[k + 1]; ++i) jobs[i] = (block_job_t){ .x = &x[k], .index = i - first[k] };
    }
    batch_ctx_t c = { alloc, x, jobs, first };
    rp_pal_parallel_for(threads, total, block_one, &c);
    rp_pal_parallel_for(threads, nx, file_one, &c);
    rp_mem_free(alloc, jobs);
    rp_mem_free(alloc, first);
    return PROVEN_OK;
}

static void prepare(proven_allocator_t alloc, payload_t *x) {
    if (prepare_batch(alloc, x, 1, 1) != PROVEN_OK) x->err = PROVEN_ERR_NOMEM;
}

static void payload_free(payload_t *x) {
    rp_buf_free(&x->comp);
    rp_buf_free(&x->blocks);
}

// Adds a prepared payload file to the archive and its entry to the block map (in order: the
// archive's bytes are the same whichever thread prepared it).
// `zip_name` overrides the ZIP entry's name (the footprint file [Content_Types].xml keeps its own).
static proven_err_t commit(rp_zip_writer_t *z, rp_buf_t *bm, const char *path, const char *zip_name, const payload_t *x) {
    if (x->err != PROVEN_OK) return x->err;
    char part[3200];
    if (zip_name) (void)proven_fmt_to(part, sizeof part, "{}", proven_arg_cstr(zip_name));
    else part_name(path, part, sizeof part);
    size_t lfh = 0;
    rp_zip_add(z, part, x->deflate ? 8 : 0, x->deflate ? x->comp.data : x->data, x->deflate ? x->comp.len : x->n, x->crc, x->n, &lfh);
    if (bm) {
        rp_buf_puts(bm, "<File");
        attr(bm, "Name", RP_V(path));
        attr_u64(bm, "Size", x->n);
        attr_u64(bm, "LfhSize", lfh);
        if (x->blocks.len) {
            rp_buf_byte(bm, '>');
            rp_buf_put(bm, x->blocks.data, x->blocks.len);
            rp_buf_puts(bm, "</File>");
        } else {
            rp_buf_puts(bm, "/>");
        }
    }
    return PROVEN_OK;
}

// Adds one payload file: its data stored or deflated block by block, its block map entry.
static proven_err_t add_payload(proven_allocator_t alloc, rp_zip_writer_t *z, rp_buf_t *bm, const char *path, const char *zip_name,
                                const uint8_t *data, size_t n, bool deflate) {
    payload_t x = { .data = data, .n = n, .deflate = deflate };
    prepare(alloc, &x);
    proven_err_t err = commit(z, bm, path, zip_name, &x);
    payload_free(&x);
    return err;
}

typedef struct {
    char exe[2200];             // the executable's package path
    char start[2200];           // what the manifest starts: exe, or rubrapack's launcher (RFC-0019)
    char logo[3][2200];         // Square150x150, Square44x44, StoreLogo
    bool loc_display, loc_description;      // written as ms-resource: (RFC-0016 3)
} app_paths_t;

// RFC-0016 3: what resources.pri holds - texts in several languages, logos in several scales.
enum { LOC_MAX = 512, LOC_LANGS = 32 };
typedef struct {
    proven_allocator_t alloc;
    rp_pri_candidate_t c[LOC_MAX];
    size_t             n;
    char              *own[3 * LOC_MAX];
    size_t             nown;
    const char        *langs[LOC_LANGS];    // languages besides the package's, in the order first seen
    size_t             nlangs;
    const char        *default_lang;
    bool               pkg_display, pub_display;
    bool               full;
} loc_t;

static const char *loc_dup(loc_t *l, const char *fmt, const char *a, const char *b) {
    char buf[2400];
    (void)rp_fmt_strs(buf, sizeof buf, fmt, a, b);
    size_t n = strlen(buf);
    if (l->nown == sizeof l->own / sizeof l->own[0]) {
        l->full = true;
        return "";
    }
    char *s = rp_mem_alloc(l->alloc, n + 1, 1);
    if (s == NULL) {
        l->full = true;
        return "";
    }
    memcpy(s, buf, n + 1);
    l->own[l->nown++] = s;
    return s;
}

static void loc_add(loc_t *l, const char *name, int qualifier, const char *qvalue, bool unplated, bool path, const char *value) {
    for (size_t i = 0; i < l->n; ++i) {        // the same logo for two applications: once
        if (strcmp(l->c[i].name, name) == 0 && l->c[i].qualifier == qualifier && l->c[i].unplated == unplated &&
            (qvalue == NULL ? l->c[i].qvalue == NULL : l->c[i].qvalue && strcmp(l->c[i].qvalue, qvalue) == 0)) {
            return;
        }
    }
    if (l->n == LOC_MAX) {
        l->full = true;
        return;
    }
    l->c[l->n++] = (rp_pri_candidate_t){ name, qualifier, qvalue, path, value, unplated };
}

// A text with -xx variants becomes Resources/<name> in each language; false when it has none.
static bool loc_text(loc_t *l, const char *name, const char *text, const rp_ir_ltext_t *by_lang, size_t count, rp_pos_t pos, rp_srcdiags_t *d) {
    if (count == 0) return false;
    const char *res = loc_dup(l, "Resources/{}{}", name, "");
    loc_add(l, res, RP_PRI_LANGUAGE, l->default_lang, false, false, text);
    for (size_t k = 0; k < count; ++k) {
        if (strncmp(rp_cs(by_lang[k].lang), l->default_lang, 2) == 0) {
            rp_srcdiag_add(d, pos, "RP1606", false, "'-{}' is the package's own language ({}); give that text without the suffix", proven_arg_cstr(rp_cs(by_lang[k].lang)),
                           proven_arg_cstr(l->default_lang));
            continue;
        }
        loc_add(l, res, RP_PRI_LANGUAGE, rp_cs(by_lang[k].lang), false, false, rp_cs(by_lang[k].text));
        bool seen = false;
        for (size_t j = 0; j < l->nlangs; ++j) seen |= RP_EQ(l->langs[j], by_lang[k].lang);
        if (!seen && l->nlangs < LOC_LANGS) l->langs[l->nlangs++] = rp_cs(by_lang[k].lang);
    }
    return true;
}

static void loc_free(loc_t *l) {
    for (size_t i = 0; i < l->nown; ++i) rp_mem_free(l->alloc, l->own[i]);
    l->nown = 0;
}

// The namespaces the extensions use (RFC-0010 N4), declared only when used so that a package without
// extensions keeps the P8a manifest.
enum { NS_UAP3 = 1, NS_UAP4 = 2, NS_DESKTOP = 4, NS_DESKTOP7 = 8, NS_DESKTOP2 = 16, NS_DESKTOP6 = 32, NS_COM = 64,
       NS_DESKTOP4 = 128, NS_UAP6 = 256, NS_UAP7 = 512, NS_RESCAP6 = 1024, NS_DESKTOP5 = 2048, NS_DESKTOP3 = 4096, NS_UAP10 = 8192, NS_COUNT = 14 };
// Capabilities the extensions need, in the same flag word above the namespaces (RFC-0016 2).
enum { CAP_SERVICES = 1 << 16, CAP_SYSTEM_SERVICES = 1 << 17, CAP_UNVIRTUALIZED = 1 << 18 };

// [msix] capabilities (RFC-0018): the names Microsoft Learn's "App capability declarations" lists
// for packaged desktop apps, each with the element that declares it. The manifest lists the
// Capability elements first, then the DeviceCapability ones, as its schema asks.
enum { C_FOUNDATION, C_UAP, C_UAP3, C_UAP6, C_UAP7, C_RESCAP, C_DEVICE };
static const struct {
    const char *name;
    int         kind;
} capability_names[] = {
    { "internetClient", C_FOUNDATION }, { "internetClientServer", C_FOUNDATION }, { "privateNetworkClientServer", C_FOUNDATION },
    { "allJoyn", C_FOUNDATION }, { "codeGeneration", C_FOUNDATION },
    { "documentsLibrary", C_UAP }, { "picturesLibrary", C_UAP }, { "videosLibrary", C_UAP }, { "musicLibrary", C_UAP },
    { "removableStorage", C_UAP }, { "enterpriseAuthentication", C_UAP }, { "sharedUserCertificates", C_UAP },
    { "appointments", C_UAP }, { "contacts", C_UAP }, { "userAccountInformation", C_UAP }, { "objects3D", C_UAP },
    { "phoneCall", C_UAP }, { "voipCall", C_UAP }, { "chat", C_UAP }, { "blockedChatMessages", C_UAP },
    { "backgroundMediaPlayback", C_UAP3 }, { "remoteSystem", C_UAP3 }, { "userNotificationListener", C_UAP3 },
    { "graphicsCapture", C_UAP6 }, { "globalMediaControl", C_UAP7 },
    { "allowElevation", C_RESCAP }, { "unvirtualizedResources", C_RESCAP }, { "broadFileSystemAccess", C_RESCAP },
    { "packageManagement", C_RESCAP }, { "packageQuery", C_RESCAP }, { "confirmAppClose", C_RESCAP },
    { "appDiagnostics", C_RESCAP }, { "appLicensing", C_RESCAP }, { "localSystemServices", C_RESCAP },
    { "packagedServices", C_RESCAP }, { "extendedExecutionUnconstrained", C_RESCAP }, { "extendedBackgroundTaskTime", C_RESCAP },
    { "inputForegroundObservation", C_RESCAP }, { "inputObservation", C_RESCAP }, { "inputSuppression", C_RESCAP },
    { "inputInjectionBrokered", C_RESCAP }, { "uiAccess", C_RESCAP }, { "interopServices", C_RESCAP },
    { "customInstallActions", C_RESCAP }, { "modifiableApp", C_RESCAP }, { "appCaptureSettings", C_RESCAP },
    { "webcam", C_DEVICE }, { "microphone", C_DEVICE }, { "location", C_DEVICE }, { "bluetooth", C_DEVICE },
    { "proximity", C_DEVICE }, { "radios", C_DEVICE }, { "wiFiControl", C_DEVICE }, { "lowLevel", C_DEVICE },
    { "gazeInput", C_DEVICE },
};

static int capability_kind(const char *name) {
    for (size_t k = 0; k < sizeof capability_names / sizeof capability_names[0]; ++k) {
        if (strcmp(capability_names[k].name, name) == 0) return capability_names[k].kind;
    }
    return -1;
}

// Where a file of `name` in the dir `dir_id` goes in the package: below the package's own folder,
// in its Fonts folder (a [font.*]), or in its virtual file system under the folder's own path.
// 1 when placed, 0 when the folder has no place in an MSIX (*why says why, with the folder's
// base), -1 when the dir does not lead to a known location; 2 for the package's own folder, where
// names the MSIX format keeps for itself must be refused (reserved).
static int place(const rp_ir_t *ir, const rp_ir_dir_t *root, const char *dir_id, const char *name, bool font, char *out, size_t cap,
                 const char **why) {
    const rp_ir_dir_t *r = NULL;
    char dir[1024];
    if (!below_root(ir, dir_id, &r, dir, sizeof dir)) return -1;
    if (r == root) {
        (void)proven_fmt_to(out, cap, "{}{}{}", proven_arg_cstr(dir), proven_arg_cstr(dir[0] ? "\\" : ""), proven_arg_cstr(name));
        return 2;
    }
    if (RP_EQ(r->base, "Fonts") && font) {
        // A [font.*] (RFC-0010 N4): in the package's Fonts folder, shared through uap4:SharedFonts.
        (void)proven_fmt_to(out, cap, "Fonts\\{}", proven_arg_cstr(name));
        return 1;
    }
    // Elsewhere: the package's virtual file system, under the folder's own path.
    static char because[256];
    const char *vfs = vfs_folder(rp_cs(r->base), ir->arch, why);
    if (vfs == NULL) {
        (void)proven_fmt_to(because, sizeof because, "{}: {}", proven_arg_cstr(rp_cs(r->base)), proven_arg_cstr(*why ? *why : "no place in an MSIX"));
        *why = because;
        return 0;
    }
    char top[1024] = "";
    size_t o = 0;
    for (size_t k = 0; k < r->part_count && o < sizeof top; ++k) {
        int w = rp_fmt_n(proven_fmt_to(top + o, sizeof top - o, "{}{}", proven_arg_cstr(o ? "\\" : ""), proven_arg_cstr(r->parts[k])));
        if (w < 0) break;
        o += (size_t)w;
    }
    (void)proven_fmt_to(out, cap, "VFS\\{}{}{}{}{}\\{}", proven_arg_cstr(vfs), proven_arg_cstr(top[0] ? "\\" : ""), proven_arg_cstr(top), proven_arg_cstr(dir[0] ? "\\" : ""), proven_arg_cstr(dir), proven_arg_cstr(name));
    return 1;
}

// An [ini.*] value in an MSIX (RFC-0019): written when the package is built, so it may hold no
// part Windows Installer would fill in; [\[] and [\]] stand for the brackets. NULL when it has one.
static char *ini_literal(proven_allocator_t alloc, const char *v) {
    size_t n = strlen(v);
    char *o = rp_mem_alloc(alloc, n + 1, 1);
    if (o == NULL) return NULL;
    size_t w = 0;
    for (size_t i = 0; i < n;) {
        if (v[i] == '[' && i + 3 < n + 1 && v[i + 1] == '\\' && v[i + 3] == ']') {
            o[w++] = v[i + 2];
            i += 4;
        } else if (v[i] == '[') {
            rp_mem_free(alloc, o);
            return NULL;
        } else {
            o[w++] = v[i++];
        }
    }
    o[w] = '\0';
    return o;
}

// The INI files the [ini.*] tables of one file make, as Windows reads them: ASCII, or UTF-16LE with
// a BOM when a text is not ASCII; CRLF lines; sections and keys in the order the source first
// names them; `add` joins the values with commas; `remove` (for what an older version left) has
// nothing to remove in a new package.
static proven_err_t ini_file(proven_allocator_t alloc, const rp_ir_t *ir, const char *dir, const char *file, uint8_t **out, size_t *len,
                             rp_srcdiags_t *d) {
    rp_buf_t t = rp_buf_new(alloc, 1u << 24);
    // sections in first-appearance order
    for (size_t i = 0; i < ir->ini_count; ++i) {
        const rp_ir_ini_t *x = &ir->inis[i];
        if (x->msi_only || !RP_EQ(x->dir, dir) || !RP_EQ(x->file, file) || x->mode == 2) continue;
        bool seen = false;
        for (size_t j = 0; j < i && !seen; ++j) {
            const rp_ir_ini_t *y = &ir->inis[j];
            seen = !y->msi_only && y->mode != 2 && RP_EQ(y->dir, dir) && RP_EQ(y->file, file) && RP_EQ(y->section, x->section);
        }
        if (seen) continue;
        rp_buf_puts(&t, "[");
        rp_buf_putv(&t, x->section);
        rp_buf_puts(&t, "]\r\n");
        for (size_t k = i; k < ir->ini_count; ++k) {
            const rp_ir_ini_t *z = &ir->inis[k];
            if (z->msi_only || z->mode == 2 || !RP_EQ(z->dir, dir) || !RP_EQ(z->file, file) || !RP_EQ(z->section, x->section)) continue;
            bool done = false;              // a key written already (by an earlier table)
            for (size_t j = i; j < k && !done; ++j) {
                const rp_ir_ini_t *y = &ir->inis[j];
                done = !y->msi_only && y->mode != 2 && RP_EQ(y->dir, dir) && RP_EQ(y->file, file) && RP_EQ(y->section, x->section) &&
                       RP_EQ(y->key, z->key);
            }
            if (done) continue;
            rp_buf_putv(&t, z->key);
            rp_buf_puts(&t, "=");
            bool first = true;
            // set: the last set value; add: every added value after it, comma-separated
            const rp_ir_ini_t *base = NULL;
            for (size_t j = k; j < ir->ini_count; ++j) {
                const rp_ir_ini_t *y = &ir->inis[j];
                if (!y->msi_only && y->mode == 0 && RP_EQ(y->dir, dir) && RP_EQ(y->file, file) && RP_EQ(y->section, x->section) &&
                    RP_EQ(y->key, z->key)) {
                    base = y;
                }
            }
            for (size_t j = k; j < ir->ini_count; ++j) {
                const rp_ir_ini_t *y = &ir->inis[j];
                if (y->msi_only || y->mode == 2 || !RP_EQ(y->dir, dir) || !RP_EQ(y->file, file) || !RP_EQ(y->section, x->section) ||
                    !RP_EQ(y->key, z->key) || (y->mode == 0 && y != base)) {
                    continue;
                }
                if (y->when.ptr) DERR(y->pos, "RP1612", "[ini.{}]: an MSIX writes all its INI entries (when); use msi-only = true", proven_arg_cstr(rp_cs(y->id)));
                char *v = ini_literal(alloc, y->value.ptr ? rp_cs(y->value) : "");
                if (v == NULL) {
                    DERR(y->pos, "RP1612", "[ini.{}]: its value has a part Windows Installer fills in at install time ([...]); an MSIX "
                         "writes the file when it is built", proven_arg_cstr(rp_cs(y->id)));
                    continue;
                }
                if (!first) rp_buf_puts(&t, ",");
                rp_buf_puts(&t, v);
                rp_mem_free(alloc, v);
                first = false;
            }
            rp_buf_puts(&t, "\r\n");
        }
    }
    uint8_t *text = NULL;
    size_t n = 0;
    proven_err_t err = rp_buf_take(&t, &text, &n);
    if (err != PROVEN_OK) return err;
    bool ascii = true;
    for (size_t i = 0; i < n; ++i) ascii &= text[i] < 0x80;
    if (ascii) {
        *out = text;
        *len = n;
        return PROVEN_OK;
    }
    rp_text_result_t r = rp_utf8_to_utf16(text, n, NULL, 0);
    uint16_t *w = r.err == PROVEN_OK ? rp_mem_alloc(alloc, r.units + 1, sizeof *w) : NULL;
    uint8_t *b = w ? rp_mem_alloc(alloc, 2 * r.units + 2, 1) : NULL;
    if (b == NULL) {
        rp_mem_free(alloc, w);
        rp_mem_free(alloc, text);
        return PROVEN_ERR_NOMEM;
    }
    (void)rp_utf8_to_utf16(text, n, w, r.units);
    b[0] = 0xFF;
    b[1] = 0xFE;
    for (size_t i = 0; i < r.units; ++i) {
        b[2 + 2 * i] = (uint8_t)w[i];
        b[3 + 2 * i] = (uint8_t)(w[i] >> 8);
    }
    rp_mem_free(alloc, w);
    rp_mem_free(alloc, text);
    *out = b;
    *len = 2 * r.units + 2;
    return PROVEN_OK;
}

// An [env.*] value for the launcher (RFC-0019): the Windows Installer parts the IR made become what
// the launcher expands when the application starts - a dir of the package %PKG%\..., a Windows folder
// or name its environment variable; [\x] is x. False for a part an MSIX has no answer for.
static bool env_value(const rp_ir_t *ir, const rp_ir_dir_t *root, const char *v, rp_buf_t *out) {
    static const char *const props[][2] = {
        { "ProgramFiles64Folder", "%ProgramW6432%\\" }, { "ProgramFilesFolder", "%ProgramFiles(x86)%\\" },
        { "CommonFiles64Folder", "%CommonProgramW6432%\\" }, { "CommonFilesFolder", "%CommonProgramFiles(x86)%\\" },
        { "CommonAppDataFolder", "%ProgramData%\\" }, { "AppDataFolder", "%APPDATA%\\" }, { "LocalAppDataFolder", "%LOCALAPPDATA%\\" },
        { "TempFolder", "%TEMP%\\" }, { "WindowsFolder", "%SystemRoot%\\" }, { "System64Folder", "%SystemRoot%\\System32\\" },
        { "LogonUser", "%USERNAME%" }, { "ComputerName", "%COMPUTERNAME%" },
    };
    for (size_t i = 0; v[i];) {
        if (v[i] != '[') {
            rp_buf_byte(out, (uint8_t)v[i++]);
            continue;
        }
        const char *close = strchr(v + i, ']');
        if (close == NULL) return false;
        size_t n = (size_t)(close - (v + i + 1));
        const char *in = v + i + 1;
        char name[128];
        if (n == 0 || n >= sizeof name) return false;
        memcpy(name, in, n);
        name[n] = 0;
        i += n + 2;
        if (name[0] == '\\' && n == 2) {
            rp_buf_byte(out, (uint8_t)name[1]);
            continue;
        }
        if (name[0] == '%') {
            rp_buf_byte(out, '%');
            rp_buf_puts(out, name + 1);
            rp_buf_byte(out, '%');
            continue;
        }
        bool done = false;
        for (size_t k = 0; k < sizeof props / sizeof props[0] && !done; ++k) {
            if (strcmp(name, props[k][0]) == 0) {
                rp_buf_puts(out, props[k][1]);
                done = true;
            }
        }
        if (done) continue;
        const rp_ir_dir_t *r = NULL;
        char rel[1024];
        if (find_dir(ir, name) == NULL || !below_root(ir, name, &r, rel, sizeof rel) || r != root) return false;
        rp_buf_puts(out, "%PKG%\\");
        if (rel[0]) {
            rp_buf_puts(out, rel);
            rp_buf_byte(out, '\\');
        }
    }
    return true;
}

static void manifest(rp_buf_t *m, const rp_ir_t *ir, const rp_msix_options_t *opt, const app_paths_t *ap, const rp_buf_t *ext, unsigned ns,
                     const loc_t *loc, const char *store_logo) {
    static const char *const arch[] = { "x64", "arm64", "x86" };
    char version[32], publisher[8400];
    unsigned v[4] = { 0 };
    for (size_t i = 0; i < ir->version_count && i < 4; ++i) v[i] = ir->version_parts[i];
    (void)proven_fmt_to(version, sizeof version, "{}.{}.{}.{}", proven_arg_u32(v[0]), proven_arg_u32(v[1]), proven_arg_u32(v[2]), proven_arg_u32(v[3]));
    (void)proven_fmt_to(publisher, sizeof publisher, "{}{}{}", proven_arg_cstr(rp_cs(ir->msix_publisher)), proven_arg_cstr(opt->unsigned_test ? ", " : ""), proven_arg_cstr(opt->unsigned_test ? UNSIGNED_OID : ""));
    rp_buf_puts(m, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n"
                   "<Package xmlns=\"http://schemas.microsoft.com/appx/manifest/foundation/windows10\"\r\n"
                   "         xmlns:uap=\"http://schemas.microsoft.com/appx/manifest/uap/windows10\"\r\n"
                   "         xmlns:rescap=\"http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities\"\r\n");
    static const char *const ns_uri[][2] = { { "uap3", "http://schemas.microsoft.com/appx/manifest/uap/windows10/3" },
                                             { "uap4", "http://schemas.microsoft.com/appx/manifest/uap/windows10/4" },
                                             { "desktop", "http://schemas.microsoft.com/appx/manifest/desktop/windows10" },
                                             { "desktop7", "http://schemas.microsoft.com/appx/manifest/desktop/windows10/7" },
                                             { "desktop2", "http://schemas.microsoft.com/appx/manifest/desktop/windows10/2" },
                                             { "desktop6", "http://schemas.microsoft.com/appx/manifest/desktop/windows10/6" },
                                             { "com", "http://schemas.microsoft.com/appx/manifest/com/windows10" },
                                             { "desktop4", "http://schemas.microsoft.com/appx/manifest/desktop/windows10/4" },
                                             { "uap6", "http://schemas.microsoft.com/appx/manifest/uap/windows10/6" },
                                             { "uap7", "http://schemas.microsoft.com/appx/manifest/uap/windows10/7" },
                                             { "rescap6", "http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities/6" },
                                             { "desktop5", "http://schemas.microsoft.com/appx/manifest/desktop/windows10/5" },
                                             { "desktop3", "http://schemas.microsoft.com/appx/manifest/desktop/windows10/3" },
                                             { "uap10", "http://schemas.microsoft.com/appx/manifest/uap/windows10/10" } };
    for (int k = 0; k < NS_COUNT; ++k) {
        if (!(ns & (1u << k))) continue;
        rp_buf_puts(m, "         xmlns:");
        rp_buf_puts(m, ns_uri[k][0]);
        rp_buf_puts(m, "=\"");
        rp_buf_puts(m, ns_uri[k][1]);
        rp_buf_puts(m, "\"\r\n");
    }
    rp_buf_puts(m, "         IgnorableNamespaces=\"uap rescap");
    for (int k = 0; k < NS_COUNT; ++k) {
        if (!(ns & (1u << k))) continue;
        rp_buf_byte(m, ' ');
        rp_buf_puts(m, ns_uri[k][0]);
    }
    rp_buf_puts(m, "\">\r\n  <Identity");
    attr(m, "Name", ir->msix_identity_name);
    attr(m, "Publisher", RP_V(publisher));
    attr(m, "Version", RP_V(version));
    attr(m, "ProcessorArchitecture", RP_V(arch[ir->arch]));
    rp_buf_puts(m, " />\r\n  <Properties>\r\n");
    if (ir->msix_framework) rp_buf_puts(m, "    <Framework>true</Framework>\r\n");     // first in Properties (RFC-0031 B19)
    rp_buf_puts(m, "    <DisplayName>");
    xml_text(m, loc->pkg_display ? "ms-resource:PackageDisplayName" : rp_cs(ir->msix_display.ptr ? ir->msix_display : ir->name));
    rp_buf_puts(m, "</DisplayName>\r\n    <PublisherDisplayName>");
    xml_text(m, loc->pub_display ? "ms-resource:PublisherDisplayName" : rp_cs(ir->msix_publisher_display.ptr ? ir->msix_publisher_display : ir->manufacturer));
    rp_buf_puts(m, "</PublisherDisplayName>\r\n    <Logo>");
    xml_text(m, store_logo);
    rp_buf_puts(m, "</Logo>\r\n");
    // RFC-0018: write virtualization turned off (needs unvirtualizedResources, added below).
    if (ir->msix_no_fs_virt) rp_buf_puts(m, "    <desktop6:FileSystemWriteVirtualization>disabled</desktop6:FileSystemWriteVirtualization>\r\n");
    if (ir->msix_no_reg_virt) rp_buf_puts(m, "    <desktop6:RegistryWriteVirtualization>disabled</desktop6:RegistryWriteVirtualization>\r\n");
    if (ir->msix_modification) rp_buf_puts(m, "    <rescap6:ModificationPackage>true</rescap6:ModificationPackage>\r\n");    // RFC-0019
    if (ir->msix_external) rp_buf_puts(m, "    <uap10:AllowExternalContent>true</uap10:AllowExternalContent>\r\n");      // RFC-0031 B20
    rp_buf_puts(m, "  </Properties>\r\n  <Dependencies>\r\n    <TargetDeviceFamily Name=\"Windows.Desktop\"");
    attr(m, "MinVersion", RP_V(ir->msix_min_version.ptr ? rp_cs(ir->msix_min_version) : "10.0.17763.0"));
    rp_buf_puts(m, " MaxVersionTested=\"10.0.26100.0\" />\r\n");
    for (size_t k = 0; k < ir->msix_dep_count; ++k) {         // framework packages (RFC-0018)
        rp_buf_puts(m, "    <PackageDependency");
        attr(m, "Name", ir->msix_deps[k].name);
        attr(m, "Publisher", ir->msix_deps[k].publisher);
        attr(m, "MinVersion", ir->msix_deps[k].min_version);
        rp_buf_puts(m, " />\r\n");
    }
    // RFC-0019: the main package of an optional or modification package (uap4 when it names the
    // publisher; a modification package always does, its own when not given).
    if (ir->msix_main.ptr) {
        bool uap4 = ir->msix_main_publisher.ptr || ir->msix_modification;
        rp_buf_puts(m, uap4 ? "    <uap4:MainPackageDependency" : "    <uap3:MainPackageDependency");
        attr(m, "Name", ir->msix_main);
        if (uap4) attr(m, "Publisher", RP_V(ir->msix_main_publisher.ptr ? rp_cs(ir->msix_main_publisher) : publisher));
        rp_buf_puts(m, " />\r\n");
    }
    rp_buf_puts(m, "  </Dependencies>\r\n  <Resources>\r\n    <Resource");
    attr(m, "Language", RP_V(ir->language == 1042 ? "ko-KR" : "en-US"));
    rp_buf_puts(m, " />\r\n");
    for (size_t k = 0; k < loc->nlangs; ++k) {
        rp_buf_puts(m, "    <Resource");
        attr(m, "Language", RP_V(loc->langs[k]));
        rp_buf_puts(m, " />\r\n");
    }
    rp_buf_puts(m, "  </Resources>\r\n");
    if (ir->msix_app_count) rp_buf_puts(m, "  <Applications>\r\n");
    for (size_t i = 0; i < ir->msix_app_count; ++i) {
        const rp_ir_msix_app_t *a = &ir->msix_apps[i];
        const char *display = rp_cs(a->display.ptr ? a->display : ir->name);
        rp_buf_puts(m, "    <Application");
        attr(m, "Id", a->id);
        attr(m, "Executable", RP_V(ap[i].start[0] ? ap[i].start : ap[i].exe));
        // From an external location the program runs as a desktop program of medium integrity (RFC-0031 B20).
        rp_buf_puts(m, ir->msix_external ? " uap10:TrustLevel=\"mediumIL\" uap10:RuntimeBehavior=\"win32App\">\r\n      <uap:VisualElements"
                                         : " EntryPoint=\"Windows.FullTrustApplication\">\r\n      <uap:VisualElements");
        char res[160];
        (void)proven_fmt_to(res, sizeof res, "ms-resource:{}DisplayName", proven_arg_cstr(rp_cs(a->id)));
        attr(m, "DisplayName", RP_V(ap[i].loc_display ? res : display));
        (void)proven_fmt_to(res, sizeof res, "ms-resource:{}Description", proven_arg_cstr(rp_cs(a->id)));
        attr(m, "Description", RP_V(ap[i].loc_description ? res : a->description.ptr ? rp_cs(a->description) : display));
        attr(m, "BackgroundColor", RP_V(a->background.ptr ? rp_cs(a->background) : "transparent"));
        attr(m, "Square150x150Logo", RP_V(ap[i].logo[0]));
        attr(m, "Square44x44Logo", RP_V(ap[i].logo[1]));
        if (a->hidden) rp_buf_puts(m, " AppListEntry=\"none\"");
        rp_buf_puts(m, " />\r\n");
        if (ext[i].len) {
            rp_buf_puts(m, "      <Extensions>\r\n");
            rp_buf_put(m, ext[i].data, ext[i].len);
            rp_buf_puts(m, "      </Extensions>\r\n");
        }
        rp_buf_puts(m, "    </Application>\r\n");
    }
    if (ir->msix_app_count) rp_buf_puts(m, "  </Applications>\r\n");
    const rp_buf_t *pkg = &ext[ir->msix_app_count];     // package-level extensions (firewall rules)
    if (pkg->len) {
        rp_buf_puts(m, "  <Extensions>\r\n");
        rp_buf_put(m, pkg->data, pkg->len);
        rp_buf_puts(m, "  </Extensions>\r\n");
    }
    // Capabilities: those the source names (RFC-0018), in the element order of capability_names'
    // kinds, then the device capabilities; runFullTrust always, and what the features need.
    static const char *const cap_elem[] = { "Capability", "uap:Capability", "uap3:Capability", "uap6:Capability", "uap7:Capability",
                                            "rescap:Capability", "DeviceCapability" };
    // An optional or modification package has none: its main package's apply (RFC-0019); a
    // framework package cannot declare them (RFC-0031 B19).
    if (ir->msix_main.ptr || ir->msix_framework) {
        rp_buf_puts(m, "</Package>\r\n");
        return;
    }
    rp_buf_puts(m, "  <Capabilities>\r\n");
    for (int kind = C_FOUNDATION; kind <= C_DEVICE; ++kind) {
        if (kind == C_RESCAP) {
            rp_buf_puts(m, "    <rescap:Capability Name=\"runFullTrust\" />\r\n");
            if (ns & CAP_SERVICES) rp_buf_puts(m, "    <rescap:Capability Name=\"packagedServices\" />\r\n");
            if (ns & CAP_SYSTEM_SERVICES) rp_buf_puts(m, "    <rescap:Capability Name=\"localSystemServices\" />\r\n");
            if (ns & CAP_UNVIRTUALIZED) rp_buf_puts(m, "    <rescap:Capability Name=\"unvirtualizedResources\" />\r\n");
        }
        for (size_t k = 0; k < ir->msix_cap_count; ++k) {
            const char *c = ir->msix_caps[k];
            if (capability_kind(c) != kind) continue;
            if ((strcmp(c, "packagedServices") == 0 && (ns & CAP_SERVICES)) || (strcmp(c, "localSystemServices") == 0 && (ns & CAP_SYSTEM_SERVICES)) ||
                (strcmp(c, "unvirtualizedResources") == 0 && (ns & CAP_UNVIRTUALIZED))) {
                continue;               // there already
            }
            bool dup = false;
            for (size_t j = 0; j < k; ++j) dup |= strcmp(ir->msix_caps[j], c) == 0;
            if (dup) continue;
            rp_buf_puts(m, "    <");
            rp_buf_puts(m, cap_elem[kind]);
            attr(m, "Name", RP_V(c));
            rp_buf_puts(m, " />\r\n");
        }
    }
    rp_buf_puts(m, "  </Capabilities>\r\n</Package>\r\n");
}

// [Content_Types].xml: one Default per extension in order of first use, the manifest's type for
// "xml" unless a payload file took it, Overrides for files without an extension and the block map.
static void content_types(rp_buf_t *t, const item_t *items, size_t n) {
    rp_buf_puts(t, "<?xml version=\"1.0\" encoding=\"UTF-8\"?><Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">");
    const char *seen[256];
    size_t ns = 0;
    bool xml_taken = false;
    for (size_t i = 0; i < n; ++i) {
        const char *ext = extension(items[i].path);
        if (ext == NULL) continue;
        bool dup = false;
        for (size_t k = 0; k < ns && !dup; ++k) dup = rp_ascii_ieq(seen[k], ext);
        if (dup || ns == 256) continue;
        seen[ns++] = ext;
        char low[64];
        size_t l = 0;
        for (; ext[l] && l < 63; ++l) low[l] = ext[l] >= 'A' && ext[l] <= 'Z' ? (char)(ext[l] + 32) : ext[l];
        low[l] = 0;
        xml_taken |= strcmp(low, "xml") == 0;
        rp_buf_puts(t, "<Default");
        attr(t, "Extension", RP_V(low));
        attr(t, "ContentType", RP_V(content_type(low)));
        rp_buf_puts(t, " />");
    }
    if (!xml_taken) rp_buf_puts(t, "<Default Extension=\"xml\" ContentType=\"application/vnd.ms-appx.manifest+xml\" />");
    for (size_t i = 0; i < n; ++i) {
        if (extension(items[i].path)) continue;
        char part[3200] = "/";
        part_name(items[i].path, part + 1, sizeof part - 1);
        rp_buf_puts(t, "<Override");
        attr(t, "PartName", RP_V(part));
        attr(t, "ContentType", PROVEN_LIT("application/octet-stream"));
        rp_buf_puts(t, " />");
    }
    if (xml_taken) rp_buf_puts(t, "<Override PartName=\"/AppxManifest.xml\" ContentType=\"application/vnd.ms-appx.manifest+xml\" />");
    rp_buf_puts(t, "<Override PartName=\"/AppxBlockMap.xml\" ContentType=\"application/vnd.ms-appx.blockmap+xml\" /></Types>");
}

// ---- extensions (RFC-0010 N4; the support table: the manual's formats-msix, "Extensions") -----

// The build number of min-version ("10.0.17763.0" -> 17763).
static unsigned min_build(const rp_ir_t *ir) {
    const char *v = ir->msix_min_version.ptr ? rp_cs(ir->msix_min_version) : "10.0.17763.0";
    for (int dots = 0; *v && dots < 2; ++v) dots += *v == '.';
    uint64_t b = 0;
    return rp_read_u64(v, NULL, &b) && b <= 0xFFFFFFFFu ? (unsigned)b : 0;
}

// RFC-0024: the [handler.*] elements of a file type association (desktop2), for the handlers whose
// types are all among `exts` (count n); `want` 1 = those, 0 = the handlers with no type there.
static bool handler_in(const rp_ir_handler_t *h, const char *const *exts, size_t n, bool all) {
    size_t in = 0;
    for (size_t t = 0; t < h->type_count; ++t) {
        for (size_t e = 0; e < n; ++e) {
            if (h->types[t] && exts[e] && strcmp(h->types[t], exts[e]) == 0) {
                ++in;
                break;
            }
        }
    }
    return all ? in == h->type_count : in > 0;
}

// The same set of types (as sets).
static bool same_types(const rp_ir_handler_t *a, const rp_ir_handler_t *b) {
    return handler_in(a, (const char *const *)b->types, b->type_count, true) && handler_in(b, (const char *const *)a->types, a->type_count, true);
}

// A handler the package carries: thumbnail and preview handlers. A packaged property handler was
// seen giving Explorer nothing (DECISIONS 2026-10-02), so property handlers are the MSI's only.
static bool packaged_handler(const rp_ir_handler_t *h) {
    return !h->msi_only && h->kind != RP_HANDLER_PROPERTY;
}

// The handler elements of one file type association: preview handlers first, then thumbnail
// handlers (the order seen working), each for a handler whose types pass keep().
static void handler_list(rp_buf_t *b, const rp_ir_t *ir, bool (*keep)(const rp_ir_handler_t *, const void *), const void *arg) {
    static const char *const el[] = { "desktop2:DesktopPreviewHandler", "desktop2:ThumbnailHandler", "desktop2:DesktopPropertyHandler" };
    static const rp_handler_kind_t order[] = { RP_HANDLER_PREVIEW, RP_HANDLER_THUMBNAIL };
    for (size_t o = 0; o < sizeof order / sizeof order[0]; ++o) {
        for (size_t k = 0; k < ir->handler_count; ++k) {
            const rp_ir_handler_t *h = &ir->handlers[k];
            if (h->kind != order[o] || !packaged_handler(h) || !keep(h, arg)) continue;
            char guid[37];
            (void)proven_fmt_to(guid, sizeof guid, "{}", proven_arg_cstr_n(h->clsid.ptr ? rp_cs(h->clsid) + 1 : "", 36));
            rp_buf_puts(b, "            <");
            rp_buf_puts(b, el[h->kind]);
            attr(b, "Clsid", RP_V(guid));
            rp_buf_puts(b, " />\r\n");
        }
    }
}

typedef struct {
    const char *const *exts;
    size_t n;
} ext_set_t;

static bool in_exts(const rp_ir_handler_t *h, const void *arg) {
    const ext_set_t *e = arg;
    return handler_in(h, e->exts, e->n, true);
}

static bool same_as(const rp_ir_handler_t *h, const void *arg) {
    return same_types(h, arg);
}

static void handler_elements(rp_buf_t *b, const rp_ir_t *ir, const char *const *exts, size_t n) {
    ext_set_t e = { exts, n };
    handler_list(b, ir, in_exts, &e);
}

// A file type association's name: its prog-id in lower case (RFC-0010 N4).
static void type_name(const char *prog_id, char name[64]) {
    size_t o = 0;
    for (const char *q = prog_id; *q && o + 1 < 64; ++q) name[o++] = (*q >= 'A' && *q <= 'Z') ? (char)(*q + 32) : *q;
    name[o] = 0;
}

static size_t app_of_file(const rp_ir_t *ir, const char *file_id) {
    for (size_t a = 0; file_id && a < ir->msix_app_count; ++a) {
        if (ir->msix_apps[a].exe.ptr && RP_EQ(ir->msix_apps[a].exe, file_id)) return a;
    }
    return SIZE_MAX;
}

static size_t app_by_id(const rp_ir_t *ir, proven_u8str_view_t id) {
    if (id.ptr == NULL) return 0;
    for (size_t a = 0; a < ir->msix_app_count; ++a) {
        if (RP_EQ(ir->msix_apps[a].id, id)) return a;
    }
    return SIZE_MAX;
}

// The package path of a [file.*], or NULL when it does not go into the package.
static const char *item_path(const item_t *items, size_t n, proven_u8str_view_t file_id) {
    for (size_t i = 0; file_id.ptr && i < n; ++i) {
        if (items[i].file_id && RP_EQ(items[i].file_id, file_id)) return items[i].path;
    }
    return NULL;
}

// Each application's <Extensions> content into ext[a], the package's in ext[app count]; *ns gets the
// namespaces and capabilities used.
static void build_extensions(const rp_ir_t *ir, const item_t *items, size_t n, const app_paths_t *ap, rp_buf_t *ext, unsigned *ns,
                             rp_srcdiags_t *d) {
    unsigned build = min_build(ir);
    char args[4096];
    // A feature an older Windows lacks needs min-version raised (RFC-0001 13.1).
#define NEED(pos, what, b)                                                                                                  \
    do {                                                                                                                    \
        if (build < (b)) DERR(pos, "RP1614", "{} needs Windows build {} or later: set [msix] min-version = \"10.0.{}.0\"", proven_arg_cstr(what), proven_arg_u32(\
                              (unsigned)(b)), proven_arg_u32((unsigned)(b)));                                                                 \
    } while (0)
    // File types, one FileTypeAssociation per prog-id.
    for (size_t k = 0; k < ir->assoc_count; ++k) {
        const rp_ir_assoc_t *x = &ir->assocs[k];
        bool first = true;
        for (size_t j = 0; j < k; ++j) first &= !RP_EQ(ir->assocs[j].prog_id, x->prog_id);
        if (!first) continue;
        size_t a = app_of_file(ir, rp_cs(x->target_file));
        if (a == SIZE_MAX) {
            DERR(x->pos, "RP1613", "[assoc.{}]: in an MSIX a file type opens an application: target must be an [msix-app.*] executable", proven_arg_cstr(rp_cs(x->id)));
            continue;
        }
        if (!literal(rp_cs(x->args), args, sizeof args) || args[0] == ' ' || args[0] == 0) {
            DERR(x->pos, "RP1613", "[assoc.{}]: args for an MSIX must be plain text (no [...] filled in at install)", proven_arg_cstr(rp_cs(x->id)));
            continue;
        }
        NEED(x->pos, "a file type association", 14393u);
        char name[64];
        type_name(rp_cs(x->prog_id), name);
        rp_buf_t *b = &ext[a];
        rp_buf_puts(b, "        <uap:Extension Category=\"windows.fileTypeAssociation\">\r\n          <uap3:FileTypeAssociation");
        attr(b, "Name", RP_V(name));
        attr(b, "Parameters", RP_V(args));
        rp_buf_puts(b, ">\r\n");
        if (x->description.ptr) {
            rp_buf_puts(b, "            <uap:DisplayName>");
            xml_text(b, rp_cs(x->description));
            rp_buf_puts(b, "</uap:DisplayName>\r\n");
        }
        if (x->logo.ptr) {          // packaged by rp_msix_from_ir under this name
            rp_buf_puts(b, "            <uap:Logo>Assets\\Types\\");
            xml_text(b, name);
            rp_buf_puts(b, ".png</uap:Logo>\r\n");
        }
        rp_buf_puts(b, "            <uap:SupportedFileTypes>\r\n");
        const char *exts[64];
        size_t nexts = 0;
        for (size_t j = k; j < ir->assoc_count; ++j) {
            if (!RP_EQ(ir->assocs[j].prog_id, x->prog_id)) continue;
            rp_buf_puts(b, "              <uap:FileType");
            if (ir->assocs[j].content_type.ptr) attr(b, "ContentType", ir->assocs[j].content_type);
            rp_buf_byte(b, '>');
            xml_text(b, rp_cs(ir->assocs[j].extension));
            rp_buf_puts(b, "</uap:FileType>\r\n");
            if (nexts < 64) exts[nexts++] = rp_cs(ir->assocs[j].extension);
        }
        rp_buf_puts(b, "            </uap:SupportedFileTypes>\r\n");
        size_t before = b->len;
        handler_elements(b, ir, exts, nexts);
        if (b->len != before) *ns |= NS_DESKTOP2;
        rp_buf_puts(b, "          </uap3:FileTypeAssociation>\r\n        </uap:Extension>\r\n");
        *ns |= NS_UAP3;
    }
    // RFC-0024: handlers for types no [assoc] opens get a file type association of their own (no
    // verb) in the first application; one that has some types in an [assoc] must have all there.
    {
        const char *all[256];
        size_t nall = 0;
        for (size_t j = 0; j < ir->assoc_count && nall < 256; ++j) all[nall++] = rp_cs(ir->assocs[j].extension);
        for (size_t k = 0; k < ir->handler_count; ++k) {
            const rp_ir_handler_t *h = &ir->handlers[k];
            if (h->msi_only) continue;
            // A packaged property handler gave Explorer nothing on Windows 11 where the same class
            // installed by an MSI did (DECISIONS 2026-10-02): the MSI only.
            if (h->kind == RP_HANDLER_PROPERTY) {
                DERR(h->pos, "RP1612", "[handler.{}]: an MSIX carries thumbnail and preview handlers only (a packaged property handler "
                     "gave Explorer no values); msi-only = true keeps it for the MSI", proven_arg_cstr(rp_cs(h->id)));
                continue;
            }
            const rp_ir_com_t *cm = NULL;
            for (size_t j = 0; j < ir->com_count; ++j) {
                if (h->clsid.ptr && ir->coms[j].clsid.ptr && RP_EQ(ir->coms[j].clsid, h->clsid)) cm = &ir->coms[j];
            }
            if (cm && cm->msi_only) {
                DERR(h->pos, "RP1613", "[handler.{}]: its class is msi-only ([com.{}]); the MSIX would have no server for it", proven_arg_cstr(rp_cs(h->id)), proven_arg_cstr(rp_cs(cm->id)));
                continue;
            }
            // A package serves its classes from a surrogate (dllhost), which calls a class that is not
            // single-threaded on a thread without a message loop: a preview window there stays blank
            // (seen; Windows' prevhost, which the MSI uses, always calls on its own STA).
            if (cm && h->kind == RP_HANDLER_PREVIEW && cm->threading.ptr && !RP_EQ(cm->threading, "Apartment")) {
                rp_srcdiag_add(d, h->pos, "RP1612", true, "[handler.{}]: in an MSIX its class runs in a surrogate; threading = \"sta\" in "
                               "[com.{}] gives its window a message loop (with threading = {} the preview may stay blank)", proven_arg_cstr(rp_cs(h->id)), proven_arg_cstr(rp_cs(cm->id)),
                               proven_arg_cstr(RP_EQ(cm->threading, "Free") ? "\"mta\"" : RP_EQ(cm->threading, "Both") ? "\"both\"" : "\"neutral\""));
            }
            bool some = handler_in(h, all, nall, false), every = handler_in(h, all, nall, true);
            if (some && !every) {
                DERR(h->pos, "RP1613", "[handler.{}]: in an MSIX its types are all in one [assoc] file type, or none", proven_arg_cstr(rp_cs(h->id)));
                continue;
            }
            if (some) continue;
            // One association per set of types: a handler with the same types as an earlier one is
            // in that one; types shared only in part would be in two.
            bool done = false, clash = false;
            for (size_t j = 0; j < k; ++j) {
                const rp_ir_handler_t *g = &ir->handlers[j];
                if (!packaged_handler(g) || handler_in(g, all, nall, false)) continue;
                if (same_types(g, h)) done = true;
                else if (handler_in(g, (const char *const *)h->types, h->type_count, false)) clash = true;
            }
            if (clash) {
                DERR(h->pos, "RP1613", "[handler.{}]: in an MSIX handlers share all their types or none (a type is in one file type association)", proven_arg_cstr(rp_cs(h->id)));
                continue;
            }
            if (done) continue;
            if (ir->msix_app_count == 0) {
                DERR(h->pos, "RP1613", "[handler.{}]: an MSIX file type belongs to an application; add an [msix-app.*]", proven_arg_cstr(rp_cs(h->id)));
                continue;
            }
            NEED(h->pos, "an Explorer handler", 14393u);
            char name[64];
            (void)proven_fmt_to(name, sizeof name, "rp-handler-");
            size_t o = strlen(name);
            for (const char *q = rp_cs(h->id); *q && o + 1 < sizeof name; ++q) name[o++] = (*q >= 'A' && *q <= 'Z') ? (char)(*q + 32) : *q == '_' ? '-' : *q;
            name[o] = 0;
            rp_buf_t *b = &ext[0];
            rp_buf_puts(b, "        <uap:Extension Category=\"windows.fileTypeAssociation\">\r\n          <uap3:FileTypeAssociation");
            attr(b, "Name", RP_V(name));
            rp_buf_puts(b, ">\r\n            <uap:SupportedFileTypes>\r\n");
            for (size_t t = 0; t < h->type_count; ++t) {
                rp_buf_puts(b, "              <uap:FileType>");
                xml_text(b, h->types[t]);
                rp_buf_puts(b, "</uap:FileType>\r\n");
            }
            rp_buf_puts(b, "            </uap:SupportedFileTypes>\r\n");
            handler_list(b, ir, same_as, h);
            rp_buf_puts(b, "          </uap3:FileTypeAssociation>\r\n        </uap:Extension>\r\n");
            *ns |= NS_UAP3 | NS_DESKTOP2;
        }
    }
    for (size_t k = 0; k < ir->protocol_count; ++k) {
        const rp_ir_protocol_t *x = &ir->protocols[k];
        size_t a = app_of_file(ir, rp_cs(x->target_file));
        if (a == SIZE_MAX) {
            DERR(x->pos, "RP1613", "[protocol.{}]: in an MSIX a scheme opens an application: target must be an [msix-app.*] executable", proven_arg_cstr(rp_cs(x->id)));
            continue;
        }
        if (!literal(rp_cs(x->args), args, sizeof args) || args[0] == ' ' || args[0] == 0) {
            DERR(x->pos, "RP1613", "[protocol.{}]: args for an MSIX must be plain text (no [...] filled in at install)", proven_arg_cstr(rp_cs(x->id)));
            continue;
        }
        NEED(x->pos, "a protocol", 14393u);
        rp_buf_puts(&ext[a], "        <uap3:Extension Category=\"windows.protocol\">\r\n          <uap3:Protocol");
        attr(&ext[a], "Name", x->name);
        attr(&ext[a], "Parameters", RP_V(args));
        rp_buf_puts(&ext[a], " />\r\n        </uap3:Extension>\r\n");
        *ns |= NS_UAP3;
    }
    for (size_t k = 0; k < ir->msix_ext_count; ++k) {
        const rp_ir_msix_ext_t *x = &ir->msix_exts[k];
        size_t a = app_by_id(ir, x->app);
        if (a == SIZE_MAX) continue;                        // the IR said so
        rp_buf_t *b = &ext[a];
        if (x->kind != RP_MSIX_EXT_ALIAS && x->kind != RP_MSIX_EXT_STARTUP) continue;   // below
        if (x->kind == RP_MSIX_EXT_ALIAS) {
            NEED(x->pos, "an execution alias", 14393u);
            rp_buf_puts(b, "        <uap3:Extension Category=\"windows.appExecutionAlias\"");
            attr(b, "Executable", RP_V(ap[a].start[0] ? ap[a].start : ap[a].exe));
            rp_buf_puts(b, " EntryPoint=\"Windows.FullTrustApplication\">\r\n          <uap3:AppExecutionAlias>\r\n            <desktop:ExecutionAlias");
            attr(b, "Alias", x->alias);
            rp_buf_puts(b, " />\r\n          </uap3:AppExecutionAlias>\r\n        </uap3:Extension>\r\n");
            *ns |= NS_UAP3 | NS_DESKTOP;
        } else {
            NEED(x->pos, "a startup task", 14393u);
            const rp_ir_msix_app_t *app = &ir->msix_apps[a];
            rp_buf_puts(b, "        <desktop:Extension Category=\"windows.startupTask\"");
            attr(b, "Executable", RP_V(ap[a].start[0] ? ap[a].start : ap[a].exe));
            rp_buf_puts(b, " EntryPoint=\"Windows.FullTrustApplication\">\r\n          <desktop:StartupTask");
            attr(b, "TaskId", x->task_id);
            attr(b, "Enabled", RP_V(x->enabled ? "true" : "false"));
            attr(b, "DisplayName", x->display.ptr ? x->display : app->display.ptr ? app->display : ir->name);
            rp_buf_puts(b, " />\r\n        </desktop:Extension>\r\n");
            *ns |= NS_DESKTOP;
        }
    }
    // The contracts of RFC-0031 B15-B18 (element forms from Microsoft Learn's package manifest
    // schema reference), per application in ID order.
    for (size_t k = 0; k < ir->msix_ext_count; ++k) {
        const rp_ir_msix_ext_t *x = &ir->msix_exts[k];
        size_t a = app_by_id(ir, x->app);
        if (a == SIZE_MAX || x->kind < RP_MSIX_EXT_APP_EXTENSION) continue;
        const rp_ir_msix_app_t *app = &ir->msix_apps[a];
        const char *display = rp_cs(x->display.ptr ? x->display : app->display.ptr ? app->display : ir->name);
        rp_buf_t *b = &ext[a];
        if (x->args.ptr && (!literal(rp_cs(x->args), args, sizeof args) || args[0] == ' ' || args[0] == 0)) {
            DERR(x->pos, "RP1613", "[msix-extension.{}]: args must be plain text (no [...] filled in at install)", proven_arg_cstr(rp_cs(x->id)));
            continue;
        }
        if (x->kind == RP_MSIX_EXT_APP_EXTENSION) {
            NEED(x->pos, "an app extension", 14393u);
            rp_buf_puts(b, "        <uap3:Extension Category=\"windows.appExtension\">\r\n          <uap3:AppExtension");
            attr(b, "Name", x->name);
            attr(b, "Id", x->ext_id);
            if (x->folder.ptr) attr(b, "PublicFolder", x->folder);
            attr(b, "DisplayName", RP_V(display));
            if (x->description.ptr) attr(b, "Description", x->description);
            rp_buf_puts(b, " />\r\n        </uap3:Extension>\r\n");
            *ns |= NS_UAP3;
        } else if (x->kind == RP_MSIX_EXT_APP_EXTENSION_HOST) {
            NEED(x->pos, "an app extension host", 14393u);
            rp_buf_puts(b, "        <uap3:Extension Category=\"windows.appExtensionHost\">\r\n          <uap3:AppExtensionHost>\r\n");
            for (size_t j = 0; j < x->name_count; ++j) {
                rp_buf_puts(b, "            <uap3:Name>");
                xml_text(b, x->names[j]);
                rp_buf_puts(b, "</uap3:Name>\r\n");
            }
            rp_buf_puts(b, "          </uap3:AppExtensionHost>\r\n        </uap3:Extension>\r\n");
            *ns |= NS_UAP3;
        } else if (x->kind == RP_MSIX_EXT_APP_SERVICE) {
            // EntryPoint is the activatable class that serves it: Windows refuses to register an app
            // service without one, Windows.FullTrustApplication included (0x80080204).
            NEED(x->pos, x->multi ? "an app service with multiple-instances" : "an app service", x->multi ? 15063u : 14393u);
            rp_buf_puts(b, "        <uap:Extension Category=\"windows.appService\"");
            attr(b, "EntryPoint", x->entry);
            rp_buf_puts(b, ">\r\n          <uap:AppService");
            attr(b, "Name", x->name);
            if (x->multi) {
                rp_buf_puts(b, " uap4:SupportsMultipleInstances=\"true\"");
                *ns |= NS_UAP4;
            }
            rp_buf_puts(b, " />\r\n        </uap:Extension>\r\n");
        } else if (x->kind == RP_MSIX_EXT_SHARE_TARGET) {
            NEED(x->pos, "a share target", 19041u);
            rp_buf_puts(b, "        <uap:Extension Category=\"windows.shareTarget\">\r\n          <uap:ShareTarget");
            if (x->description.ptr) attr(b, "Description", x->description);
            rp_buf_puts(b, ">\r\n");
            if (x->type_count) {
                bool any = false;
                for (size_t j = 0; j < x->type_count; ++j) any |= strcmp(x->types[j], "*") == 0;
                rp_buf_puts(b, "            <uap:SupportedFileTypes>\r\n");
                for (size_t j = 0; j < x->type_count && !any; ++j) {
                    rp_buf_puts(b, "              <uap:FileType>");
                    xml_text(b, x->types[j]);
                    rp_buf_puts(b, "</uap:FileType>\r\n");
                }
                if (any) rp_buf_puts(b, "              <uap:SupportsAnyFileType />\r\n");
                rp_buf_puts(b, "            </uap:SupportedFileTypes>\r\n");
            }
            for (size_t j = 0; j < x->name_count; ++j) {
                rp_buf_puts(b, "            <uap:DataFormat>");
                xml_text(b, x->names[j]);
                rp_buf_puts(b, "</uap:DataFormat>\r\n");
            }
            rp_buf_puts(b, "          </uap:ShareTarget>\r\n        </uap:Extension>\r\n");
        } else {
            NEED(x->pos, "an AutoPlay handler", 16299u);
            char guid[37];
            (void)proven_fmt_to(guid, sizeof guid, "{}", proven_arg_cstr_n(x->clsid.ptr ? rp_cs(x->clsid) + 1 : "", 36));
            rp_buf_puts(b, "        <desktop3:Extension Category=\"windows.autoPlayHandler\">\r\n          <desktop3:AutoPlayHandler>\r\n"
                           "            <desktop3:InvokeAction");
            attr(b, "ActionDisplayName", x->action);
            attr(b, "ProviderDisplayName", RP_V(display));
            rp_buf_puts(b, ">\r\n");
            for (size_t j = 0; j < x->name_count; ++j) {
                rp_buf_puts(b, "              <desktop3:Content");
                attr(b, "ContentEvent", RP_V(x->names[j]));
                attr(b, "Verb", x->verb);
                // Windows refuses Content with both (0x80080204): a drop-target class takes the
                // place of the verb's command-line parameters.
                if (x->clsid.ptr) attr(b, "DropTargetHandler", RP_V(guid));
                else if (x->args.ptr) attr(b, "Parameters", RP_V(args));
                rp_buf_puts(b, " />\r\n");
            }
            for (size_t j = 0; j < x->event_count; ++j) {
                rp_buf_puts(b, "              <desktop3:Device");
                attr(b, "DeviceEvent", RP_V(x->events[j]));
                attr(b, "HWEventHandler", RP_V(guid));
                if (x->args.ptr) attr(b, "InitCmdLine", RP_V(args));
                rp_buf_puts(b, " />\r\n");
            }
            rp_buf_puts(b, "            </desktop3:InvokeAction>\r\n          </desktop3:AutoPlayHandler>\r\n        </desktop3:Extension>\r\n");
            *ns |= NS_DESKTOP3;
        }
    }
    // Firewall rules (RFC-0016 2): package level, one FirewallRules per program, in ID order.
    rp_buf_t *pk = &ext[ir->msix_app_count];
    for (size_t k = 0; k < ir->msix_ext_count; ++k) {
        const rp_ir_msix_ext_t *x = &ir->msix_exts[k];
        if (x->kind != RP_MSIX_EXT_FIREWALL) continue;
        size_t a = app_by_id(ir, x->app);
        const char *exe = x->file.ptr ? item_path(items, n, x->file) : a != SIZE_MAX ? ap[a].exe : NULL;
        if (exe == NULL) {
            DERR(x->pos, "RP1613", "[msix-extension.{}]: file must name a program that goes into the package", proven_arg_cstr(rp_cs(x->id)));
            continue;
        }
        bool first = true;
        for (size_t j = 0; j < k; ++j) {
            const rp_ir_msix_ext_t *y = &ir->msix_exts[j];
            if (y->kind != RP_MSIX_EXT_FIREWALL) continue;
            size_t b = app_by_id(ir, y->app);
            const char *e2 = y->file.ptr ? item_path(items, n, y->file) : b != SIZE_MAX ? ap[b].exe : NULL;
            first &= !(e2 && strcmp(e2, exe) == 0);
        }
        if (!first) continue;
        NEED(x->pos, "a firewall rule", 14393u);
        rp_buf_puts(pk, "    <desktop2:Extension Category=\"windows.firewallRules\">\r\n      <desktop2:FirewallRules");
        attr(pk, "Executable", RP_V(exe));
        rp_buf_puts(pk, ">\r\n");
        for (size_t j = k; j < ir->msix_ext_count; ++j) {
            const rp_ir_msix_ext_t *y = &ir->msix_exts[j];
            if (y->kind != RP_MSIX_EXT_FIREWALL) continue;
            size_t b = app_by_id(ir, y->app);
            const char *e2 = y->file.ptr ? item_path(items, n, y->file) : b != SIZE_MAX ? ap[b].exe : NULL;
            if (!(e2 && strcmp(e2, exe) == 0)) continue;
            char port[16];
            rp_buf_puts(pk, "        <desktop2:Rule");
            attr(pk, "Direction", RP_V(y->outbound ? "out" : "in"));
            attr(pk, "IPProtocol", RP_V(y->udp ? "UDP" : "TCP"));
            if (y->port_min) {
                (void)proven_fmt_to(port, sizeof port, "{}", proven_arg_u32(y->port_min));
                attr(pk, "LocalPortMin", RP_V(port));
                (void)proven_fmt_to(port, sizeof port, "{}", proven_arg_u32(y->port_max));
                attr(pk, "LocalPortMax", RP_V(port));
            }
            attr(pk, "Profile", RP_V(y->profile.ptr ? rp_cs(y->profile) : "all"));
            rp_buf_puts(pk, " />\r\n");
        }
        rp_buf_puts(pk, "      </desktop2:FirewallRules>\r\n    </desktop2:Extension>\r\n");
        *ns |= NS_DESKTOP2;
    }
    // Services (RFC-0016 2): [service.*] becomes desktop6:Service in the first application.
    for (size_t k = 0; k < ir->service_count; ++k) {
        const rp_ir_service_t *x = &ir->services[k];
        const char *exe = item_path(items, n, x->file);
        if (exe == NULL) {
            DERR(x->pos, "RP1613", "[service.{}]: file must name a program that goes into the package", proven_arg_cstr(rp_cs(x->id)));
            continue;
        }
        if (x->args.ptr && (!literal(rp_cs(x->args), args, sizeof args) || args[0] == ' ' || args[0] == 0)) {
            DERR(x->pos, "RP1613", "[service.{}]: args for an MSIX must be plain text (no [...] filled in at install)", proven_arg_cstr(rp_cs(x->id)));
            continue;
        }
        NEED(x->pos, "a service", 19041u);
        static const char *const accounts[] = { "localSystem", "localService", "networkService" };
        const char *start = x->start == 2 ? "auto" : x->start == 4 ? "disabled" : "manual";
        rp_buf_puts(&ext[0], "        <desktop6:Extension Category=\"windows.service\"");
        attr(&ext[0], "Executable", RP_V(exe));
        rp_buf_puts(&ext[0], " EntryPoint=\"Windows.FullTrustApplication\">\r\n          <desktop6:Service");
        attr(&ext[0], "Name", x->name);
        attr(&ext[0], "StartupType", RP_V(start));
        attr(&ext[0], "StartAccount", RP_V(accounts[x->account]));
        if (x->args.ptr) attr(&ext[0], "Arguments", RP_V(args));
        rp_buf_puts(&ext[0], " />\r\n        </desktop6:Extension>\r\n");
        *ns |= NS_DESKTOP6 | CAP_SERVICES | (x->account == 0 ? CAP_SYSTEM_SERVICES : 0);
    }
    // COM classes, toast activators and context menus (RFC-0016 2), per application: one
    // com:ComServer with an ExeServer per program class and a SurrogateServer per DLL class.
    for (size_t k = 0; k < ir->com_count; ++k) {
        const rp_ir_com_t *x = &ir->coms[k];
        if (!x->msi_only && (x->app_id.ptr || x->typelib.ptr)) {
            rp_srcdiag_add(d, x->pos, "RP1612", true, "[com.{}]: app-id and typelib are written for the MSI only; the MSIX registers the class without them", proven_arg_cstr(rp_cs(x->id)));
        }
    }
    for (size_t a = 0; a < ir->msix_app_count; ++a) {
        // The schema wants every ExeServer before the SurrogateServers: two buffers, joined at the end.
        rp_buf_t com = rp_buf_new(ext[a].alloc, 1u << 20), sur = rp_buf_new(ext[a].alloc, 1u << 20), menus = rp_buf_new(ext[a].alloc, 1u << 20),
                 pid = rp_buf_new(ext[a].alloc, 1u << 20);      // com:ProgId, after the servers (RFC-0022)
        for (size_t k = 0; k < ir->msix_ext_count; ++k) {
            const rp_ir_msix_ext_t *x = &ir->msix_exts[k];
            if ((x->kind != RP_MSIX_EXT_COM && x->kind != RP_MSIX_EXT_TOAST && x->kind != RP_MSIX_EXT_CONTEXT_MENU) || app_by_id(ir, x->app) != a) continue;
            const char *path = x->file.ptr ? item_path(items, n, x->file) : ap[a].exe;
            if (path == NULL) {
                DERR(x->pos, "RP1613", "[msix-extension.{}]: file must name a file that goes into the package", proven_arg_cstr(rp_cs(x->id)));
                continue;
            }
            size_t pl = strlen(path);
            bool dll = pl > 4 && (strcmp(path + pl - 4, ".dll") == 0 || strcmp(path + pl - 4, ".DLL") == 0);
            bool exe = pl > 4 && (strcmp(path + pl - 4, ".exe") == 0 || strcmp(path + pl - 4, ".EXE") == 0);
            if ((x->kind == RP_MSIX_EXT_CONTEXT_MENU && !dll) || (x->kind == RP_MSIX_EXT_TOAST && !exe) || (!dll && !exe)) {
                DERR(x->pos, "RP1613", "[msix-extension.{}]: file must be {}", proven_arg_cstr(rp_cs(x->id)),
                     proven_arg_cstr(x->kind == RP_MSIX_EXT_CONTEXT_MENU ? "a DLL (the context menu handler)" : x->kind == RP_MSIX_EXT_TOAST ? "a program (.exe)" : "a program (.exe) or a DLL"));
                continue;
            }
            if (x->args.ptr && (!literal(rp_cs(x->args), args, sizeof args) || args[0] == ' ' || args[0] == 0)) {
                DERR(x->pos, "RP1613", "[msix-extension.{}]: args must be plain text (no [...] filled in at install)", proven_arg_cstr(rp_cs(x->id)));
                continue;
            }
            char guid[37];
            (void)proven_fmt_to(guid, sizeof guid, "{}", proven_arg_cstr_n(x->clsid.ptr ? rp_cs(x->clsid) + 1 : "", 36));
            const rp_ir_msix_app_t *app = &ir->msix_apps[a];
            const char *display = rp_cs(x->display.ptr ? x->display : app->display.ptr ? app->display : ir->name);
            NEED(x->pos, x->kind == RP_MSIX_EXT_CONTEXT_MENU ? "a context menu" : "a COM class", x->kind == RP_MSIX_EXT_CONTEXT_MENU ? 17134u : 14393u);
            if (x->prog_id.ptr) {
                rp_buf_puts(&pid, "            <com:ProgId");
                attr(&pid, "Id", x->prog_id);
                attr(&pid, "Clsid", RP_V(guid));
                rp_buf_puts(&pid, " />\r\n");
            }
            if (exe) {
                rp_buf_puts(&com, "            <com:ExeServer");
                attr(&com, "Executable", RP_V(path));
                if (x->args.ptr) attr(&com, "Arguments", RP_V(args));
                attr(&com, "DisplayName", RP_V(display));
                rp_buf_puts(&com, ">\r\n              <com:Class");
                attr(&com, "Id", RP_V(guid));
                attr(&com, "DisplayName", RP_V(display));
                rp_buf_puts(&com, " />\r\n            </com:ExeServer>\r\n");
            } else {
                rp_buf_puts(&sur, "            <com:SurrogateServer");
                attr(&sur, "DisplayName", RP_V(display));
                rp_buf_puts(&sur, ">\r\n              <com:Class");
                attr(&sur, "Id", RP_V(guid));
                attr(&sur, "Path", RP_V(path));
                attr(&sur, "ThreadingModel", RP_V(x->threading.ptr ? rp_cs(x->threading) : "STA"));
                rp_buf_puts(&sur, " />\r\n            </com:SurrogateServer>\r\n");
            }
            if (x->kind == RP_MSIX_EXT_TOAST) {
                rp_buf_puts(&ext[a], "        <desktop:Extension Category=\"windows.toastNotificationActivation\">\r\n          <desktop:ToastNotificationActivation");
                attr(&ext[a], "ToastActivatorCLSID", RP_V(guid));
                rp_buf_puts(&ext[a], " />\r\n        </desktop:Extension>\r\n");
                *ns |= NS_DESKTOP;
            }
        }
        // Context menus, grouped by item type: every verb registered for that type.
        for (size_t k = 0; k < ir->msix_ext_count; ++k) {
            const rp_ir_msix_ext_t *x = &ir->msix_exts[k];
            if (x->kind != RP_MSIX_EXT_CONTEXT_MENU || app_by_id(ir, x->app) != a) continue;
            for (size_t t = 0; t < x->type_count; ++t) {
                bool seen = false;
                for (size_t j = 0; j <= k && !seen; ++j) {
                    const rp_ir_msix_ext_t *y = &ir->msix_exts[j];
                    if (y->kind != RP_MSIX_EXT_CONTEXT_MENU || app_by_id(ir, y->app) != a) continue;
                    for (size_t u = 0; u < (j == k ? t : y->type_count) && !seen; ++u) seen = strcmp(y->types[u], x->types[t]) == 0;
                }
                if (seen) continue;
                // Folders and the folder background are item types of the desktop5 schema.
                const char *ins = x->types[t][0] == 'D' ? "desktop5" : "desktop4";
                if (x->types[t][0] == 'D') *ns |= NS_DESKTOP5;
                rp_buf_puts(&menus, "            <");
                rp_buf_puts(&menus, ins);
                rp_buf_puts(&menus, ":ItemType");
                attr(&menus, "Type", RP_V(x->types[t]));
                rp_buf_puts(&menus, ">\r\n");
                for (size_t j = k; j < ir->msix_ext_count; ++j) {
                    const rp_ir_msix_ext_t *y = &ir->msix_exts[j];
                    if (y->kind != RP_MSIX_EXT_CONTEXT_MENU || app_by_id(ir, y->app) != a) continue;
                    for (size_t u = 0; u < y->type_count; ++u) {
                        if (strcmp(y->types[u], x->types[t]) != 0) continue;
                        char g[37];
                        (void)proven_fmt_to(g, sizeof g, "{}", proven_arg_cstr_n(y->clsid.ptr ? rp_cs(y->clsid) + 1 : "", 36));
                        rp_buf_puts(&menus, "              <");
                        rp_buf_puts(&menus, ins);
                        rp_buf_puts(&menus, ":Verb");
                        attr(&menus, "Id", y->verb);
                        attr(&menus, "Clsid", RP_V(g));
                        rp_buf_puts(&menus, " />\r\n");
                    }
                }
                rp_buf_puts(&menus, "            </");
                rp_buf_puts(&menus, ins);
                rp_buf_puts(&menus, ":ItemType>\r\n");
            }
        }
        if (menus.len) {
            rp_buf_puts(&ext[a], "        <desktop4:Extension Category=\"windows.fileExplorerContextMenus\">\r\n          <desktop4:FileExplorerContextMenus>\r\n");
            rp_buf_put(&ext[a], menus.data, menus.len);
            rp_buf_puts(&ext[a], "          </desktop4:FileExplorerContextMenus>\r\n        </desktop4:Extension>\r\n");
            *ns |= NS_DESKTOP4;
        }
        if (com.len || sur.len) {
            rp_buf_puts(&ext[a], "        <com:Extension Category=\"windows.comServer\">\r\n          <com:ComServer>\r\n");
            rp_buf_put(&ext[a], com.data, com.len);
            rp_buf_put(&ext[a], sur.data, sur.len);
            rp_buf_put(&ext[a], pid.data, pid.len);
            rp_buf_puts(&ext[a], "          </com:ComServer>\r\n        </com:Extension>\r\n");
            *ns |= NS_COM;
        }
        if (com.err != PROVEN_OK || sur.err != PROVEN_OK || menus.err != PROVEN_OK || pid.err != PROVEN_OK) ext[a].err = PROVEN_ERR_NOMEM;
        rp_buf_free(&pid);
        rp_buf_free(&com);
        rp_buf_free(&sur);
        rp_buf_free(&menus);
    }
    // Shortcuts: the Start menu entry is the application itself; the desktop gets desktop7:Shortcut.
    for (size_t k = 0; k < ir->shortcut_count; ++k) {
        const rp_ir_shortcut_t *x = &ir->shortcuts[k];
        size_t a = app_of_file(ir, rp_cs(x->target_file));
        bool desktop = RP_EQ(x->dir, "Desktop"), start = RP_EQ(x->dir, "Programs") || RP_EQ(x->dir, "StartMenu");
        if (x->advertise) {
            DERR(x->pos, "RP1613", "[shortcut.{}]: an advertised shortcut is for an MSI (an MSIX installs the whole package)", proven_arg_cstr(rp_cs(x->id)));
        } else if (!desktop && !start) {
            DERR(x->pos, "RP1613", "[shortcut.{}]: an MSIX has shortcuts on the desktop and in the Start menu only{}", proven_arg_cstr(rp_cs(x->id)),
                 proven_arg_cstr(RP_EQ(x->dir, "Startup") ? " (for Startup use [msix-extension] kind = \"startup-task\")" : ""));
        } else if (a == SIZE_MAX) {
            DERR(x->pos, "RP1613", "[shortcut.{}]: in an MSIX a shortcut starts an application: target must be an [msix-app.*] executable", proven_arg_cstr(rp_cs(x->id)));
        } else if (x->working_dir.ptr) {
            DERR(x->pos, "RP1613", "[shortcut.{}]: an MSIX shortcut has no working-dir", proven_arg_cstr(rp_cs(x->id)));
        } else if (x->when.ptr) {
            DERR(x->pos, "RP1613", "[shortcut.{}]: an MSIX shortcut is always there (when is for an MSI)", proven_arg_cstr(rp_cs(x->id)));
        } else if (x->icon_shown.ptr) {
            DERR(x->pos, "RP1613", "[shortcut.{}]: an MSIX shortcut shows its application's logo; icon is for an MSI", proven_arg_cstr(rp_cs(x->id)));
        } else if (start && x->args.ptr) {
            DERR(x->pos, "RP1613", "[shortcut.{}]: the Start menu entry of an MSIX is its application, which takes no args", proven_arg_cstr(rp_cs(x->id)));
        } else if (desktop) {
            if (x->args.ptr && (!literal(rp_cs(x->args), args, sizeof args) || args[0] == ' ' || args[0] == 0)) {
                DERR(x->pos, "RP1613", "[shortcut.{}]: args for an MSIX must be plain text (no [...] filled in at install)", proven_arg_cstr(rp_cs(x->id)));
                continue;
            }
            NEED(x->pos, "a desktop shortcut", 19645u);
            char file[600];
            (void)proven_fmt_to(file, sizeof file, "$(Desktop)\\{}.lnk", proven_arg_cstr(rp_cs(x->name)));
            rp_buf_puts(&ext[a], "        <desktop7:Extension Category=\"windows.shortcut\">\r\n          <desktop7:Shortcut");
            attr(&ext[a], "File", RP_V(file));
            attr(&ext[a], "Icon", RP_V(ap[a].exe));
            if (x->args.ptr) attr(&ext[a], "Arguments", RP_V(args));
            if (x->description.ptr) attr(&ext[a], "Description", x->description);
            rp_buf_puts(&ext[a], " />\r\n        </desktop7:Extension>\r\n");
            *ns |= NS_DESKTOP7;
        }
    }
    // Fonts, shared with other applications (uap4, in the first application).
    if (ir->font_count) {
        NEED(ir->fonts[0].pos, "a font", 15063u);
        rp_buf_puts(&ext[0], "        <uap4:Extension Category=\"windows.sharedFonts\">\r\n          <uap4:SharedFonts>\r\n");
        for (size_t k = 0; k < ir->font_count; ++k) {
            for (size_t i = 0; i < n; ++i) {
                if (items[i].file_id && RP_EQ(items[i].file_id, ir->fonts[k].file)) {
                    rp_buf_puts(&ext[0], "            <uap4:Font");
                    attr(&ext[0], "File", RP_V(items[i].path));
                    rp_buf_puts(&ext[0], " />\r\n");
                }
            }
        }
        rp_buf_puts(&ext[0], "          </uap4:SharedFonts>\r\n        </uap4:Extension>\r\n");
        *ns |= NS_UAP4;
    }
#undef NEED
}

proven_err_t rp_msix_appinstaller(proven_allocator_t alloc, const rp_ir_t *ir, const rp_msix_options_t *opt, bool bundle,
                                  uint8_t **out, size_t *len) {
    static const char *const arch[] = { "x64", "arm64", "x86" };
    *out = NULL;
    *len = 0;
    if (ir->msix_appinstaller_uri.ptr == NULL || ir->msix_package_uri.ptr == NULL) return PROVEN_OK;
    char version[32], hours[8], publisher[8400];
    unsigned v[4] = { 0 };
    for (size_t i = 0; i < ir->version_count && i < 4; ++i) v[i] = ir->version_parts[i];
    (void)proven_fmt_to(version, sizeof version, "{}.{}.{}.{}", proven_arg_u32(v[0]), proven_arg_u32(v[1]), proven_arg_u32(v[2]), proven_arg_u32(v[3]));
    (void)proven_fmt_to(hours, sizeof hours, "{}", proven_arg_i32(ir->msix_update_hours));
    (void)proven_fmt_to(publisher, sizeof publisher, "{}{}{}", proven_arg_cstr(rp_cs(ir->msix_publisher)), proven_arg_cstr(opt->unsigned_test ? ", " : ""), proven_arg_cstr(opt->unsigned_test ? UNSIGNED_OID : ""));
    rp_buf_t b = rp_buf_new(alloc, 1u << 20);
    rp_buf_puts(&b, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n<AppInstaller xmlns=\"http://schemas.microsoft.com/appx/appinstaller/2018\"");
    attr(&b, "Version", RP_V(version));
    attr(&b, "Uri", ir->msix_appinstaller_uri);
    rp_buf_puts(&b, ">\r\n  <");
    rp_buf_puts(&b, bundle ? "MainBundle" : "MainPackage");
    attr(&b, "Name", ir->msix_identity_name);
    attr(&b, "Publisher", RP_V(publisher));
    attr(&b, "Version", RP_V(version));
    if (!bundle) attr(&b, "ProcessorArchitecture", RP_V(arch[ir->arch]));
    attr(&b, "Uri", ir->msix_package_uri);
    rp_buf_puts(&b, " />\r\n  <UpdateSettings>\r\n    <OnLaunch");
    attr(&b, "HoursBetweenUpdateChecks", RP_V(hours));
    if (ir->msix_update_prompt) attr(&b, "ShowPrompt", PROVEN_LIT("true"));
    if (ir->msix_update_blocks) attr(&b, "UpdateBlocksActivation", PROVEN_LIT("true"));
    rp_buf_puts(&b, " />\r\n");
    if (ir->msix_update_background) rp_buf_puts(&b, "    <AutomaticBackgroundTask />\r\n");
    rp_buf_puts(&b, "  </UpdateSettings>\r\n</AppInstaller>\r\n");
    if (b.err != PROVEN_OK) {
        rp_buf_free(&b);
        return PROVEN_ERR_NOMEM;
    }
    return rp_buf_take(&b, out, len);
}

// A language's resource package (RFC-0019), as makeappx builds one from a packaging layout: the
// main package's identity with a ResourceId and no architecture, ResourcePackage, no execution,
// the language as its one Resource, and the language's part of resources.pri as resources.pri.
static proven_err_t langpack(proven_allocator_t alloc, const rp_ir_t *ir, const rp_msix_options_t *opt, const char *lang,
                             const char *display, const char *publisher_display, const char *store_logo, uint8_t *pri, size_t pri_len,
                             uint8_t **out, size_t *len) {
    char version[32], publisher[8400], rid[48];
    unsigned v[4] = { 0 };
    for (size_t i = 0; i < ir->version_count && i < 4; ++i) v[i] = ir->version_parts[i];
    (void)proven_fmt_to(version, sizeof version, "{}.{}.{}.{}", proven_arg_u32(v[0]), proven_arg_u32(v[1]), proven_arg_u32(v[2]), proven_arg_u32(v[3]));
    (void)proven_fmt_to(publisher, sizeof publisher, "{}{}{}", proven_arg_cstr(rp_cs(ir->msix_publisher)), proven_arg_cstr(opt->unsigned_test ? ", " : ""), proven_arg_cstr(opt->unsigned_test ? UNSIGNED_OID : ""));
    (void)proven_fmt_to(rid, sizeof rid, "language-{}", proven_arg_cstr(lang));
    rp_buf_t m = rp_buf_new(alloc, 1u << 20);
    rp_buf_puts(&m, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n"
                    "<Package xmlns=\"http://schemas.microsoft.com/appx/manifest/foundation/windows10\"\r\n"
                    "         xmlns:uap=\"http://schemas.microsoft.com/appx/manifest/uap/windows10\"\r\n"
                    "         xmlns:uap6=\"http://schemas.microsoft.com/appx/manifest/uap/windows10/6\"\r\n"
                    "         IgnorableNamespaces=\"uap uap6\">\r\n  <Identity");
    attr(&m, "Name", ir->msix_identity_name);
    attr(&m, "Publisher", RP_V(publisher));
    attr(&m, "Version", RP_V(version));
    attr(&m, "ResourceId", RP_V(rid));
    rp_buf_puts(&m, " />\r\n  <Properties>\r\n    <ResourcePackage>true</ResourcePackage>\r\n"
                    "    <uap6:AllowExecution>false</uap6:AllowExecution>\r\n    <DisplayName>");
    xml_text(&m, display);
    rp_buf_puts(&m, "</DisplayName>\r\n    <PublisherDisplayName>");
    xml_text(&m, publisher_display);
    rp_buf_puts(&m, "</PublisherDisplayName>\r\n    <Logo>");
    xml_text(&m, store_logo);
    rp_buf_puts(&m, "</Logo>\r\n  </Properties>\r\n  <Resources>\r\n    <Resource");
    attr(&m, "Language", RP_V(lang));
    rp_buf_puts(&m, " />\r\n  </Resources>\r\n  <Dependencies>\r\n    <TargetDeviceFamily Name=\"Windows.Desktop\"");
    attr(&m, "MinVersion", RP_V(ir->msix_min_version.ptr ? rp_cs(ir->msix_min_version) : "10.0.17763.0"));
    rp_buf_puts(&m, " MaxVersionTested=\"10.0.26100.0\" />\r\n  </Dependencies>\r\n</Package>\r\n");
    item_t it = { .file_id = NULL, .data = pri, .data_len = pri_len };
    (void)proven_fmt_to(it.path, sizeof it.path, "resources.pri");
    rp_zip_writer_t z;
    rp_zip_begin(&z, alloc, (size_t)1 << 40);
    rp_buf_t bm = rp_buf_new(alloc, 1u << 20), ct = rp_buf_new(alloc, 1u << 20);
    rp_buf_puts(&bm, "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"no\"?><BlockMap "
                     "xmlns=\"http://schemas.microsoft.com/appx/2010/blockmap\" xmlns:b4=\"http://schemas.microsoft.com/appx/2021/blockmap\" "
                     "IgnorableNamespaces=\"b4\" HashMethod=\"http://www.w3.org/2001/04/xmlenc#sha256\">");
    proven_err_t err = m.err;
    if (err == PROVEN_OK) err = add_payload(alloc, &z, &bm, "resources.pri", NULL, pri, pri_len, !opt->store);
    if (err == PROVEN_OK) err = add_payload(alloc, &z, &bm, "AppxManifest.xml", NULL, m.data, m.len, true);
    rp_buf_puts(&bm, "</BlockMap>");
    if (err == PROVEN_OK) err = bm.err;
    if (err == PROVEN_OK) err = add_payload(alloc, &z, NULL, "AppxBlockMap.xml", NULL, bm.data, bm.len, true);
    content_types(&ct, &it, 1);
    if (err == PROVEN_OK) err = ct.err;
    if (err == PROVEN_OK) err = add_payload(alloc, &z, NULL, "[Content_Types].xml", "[Content_Types].xml", ct.data, ct.len, true);
    if (err == PROVEN_OK) err = z.out.err;
    if (err == PROVEN_OK) err = rp_zip_finish(&z, out, len);
    else rp_zip_abort(&z);
    rp_buf_free(&m);
    rp_buf_free(&bm);
    rp_buf_free(&ct);
    return err;
}

// ---- the identity package of an MSI's [menu.*] items (plan 2026-10-09) -------------------------

// A text as part of a distinguished name or a package name: only letters, digits, '.', '-' and
// (with `spaces`) spaces stay.
static void plain_name(const char *s, bool spaces, char *out, size_t cap) {
    size_t w = 0;
    for (; s && *s && w + 1 < cap; ++s) {
        bool keep = (*s >= 'A' && *s <= 'Z') || (*s >= 'a' && *s <= 'z') || (*s >= '0' && *s <= '9') || *s == '.' || *s == '-' ||
                    (spaces && *s == ' ');
        if (keep) out[w++] = *s;
    }
    while (w && (out[w - 1] == ' ' || out[w - 1] == '.')) --w;
    out[w] = '\0';
}

void rp_msix_sparse_identity(const rp_ir_t *ir, const char *publisher, char name[160], char pub[8400]) {
    if (ir->msix_identity_name.ptr) {
        (void)proven_fmt_to(name, 160, "{}", proven_arg_cstr(rp_cs(ir->msix_identity_name)));
    } else {
        char a[64], b[64];
        plain_name(rp_cs(ir->manufacturer), false, a, sizeof a);
        plain_name(rp_cs(ir->name), false, b, sizeof b);
        (void)proven_fmt_to(name, 160, "{}{}{}.Menu", proven_arg_cstr_n(a[0] ? a : "Rp", 40), proven_arg_cstr("."), proven_arg_cstr_n(b[0] ? b : "Product", 40));
    }
    if (publisher) {
        (void)proven_fmt_to(pub, 8400, "{}", proven_arg_cstr(publisher));
    } else {
        char cn[128];
        plain_name(rp_cs(ir->manufacturer), true, cn, sizeof cn);
        (void)proven_fmt_to(pub, 8400, "CN={}, {}", proven_arg_cstr(cn[0] ? cn : "Unknown"), proven_arg_cstr(UNSIGNED_OID));
    }
}

proven_err_t rp_msix_sparse(proven_allocator_t alloc, const rp_ir_t *ir, const char *publisher, const char *executable, const char *dll,
                            uint8_t **out, size_t *len) {
    static const char *const arch[] = { "x64", "arm64", "x86" };
    char version[32], name[160], pub[8400];
    unsigned v[4] = { 0 };
    for (size_t i = 0; i < ir->version_count && i < 4; ++i) v[i] = ir->version_parts[i];
    (void)proven_fmt_to(version, sizeof version, "{}.{}.{}.{}", proven_arg_u32(v[0]), proven_arg_u32(v[1]), proven_arg_u32(v[2]), proven_arg_u32(v[3]));
    rp_msix_sparse_identity(ir, publisher, name, pub);
    *out = NULL;
    *len = 0;
    rp_buf_t m = rp_buf_new(alloc, 1u << 22);
    rp_buf_puts(&m, "<?xml version=\"1.0\" encoding=\"utf-8\"?>\r\n"
                    "<Package xmlns=\"http://schemas.microsoft.com/appx/manifest/foundation/windows10\"\r\n"
                    "         xmlns:uap=\"http://schemas.microsoft.com/appx/manifest/uap/windows10\"\r\n"
                    "         xmlns:uap10=\"http://schemas.microsoft.com/appx/manifest/uap/windows10/10\"\r\n"
                    "         xmlns:rescap=\"http://schemas.microsoft.com/appx/manifest/foundation/windows10/restrictedcapabilities\"\r\n"
                    "         xmlns:desktop4=\"http://schemas.microsoft.com/appx/manifest/desktop/windows10/4\"\r\n"
                    "         xmlns:desktop5=\"http://schemas.microsoft.com/appx/manifest/desktop/windows10/5\"\r\n"
                    "         xmlns:com=\"http://schemas.microsoft.com/appx/manifest/com/windows10\"\r\n"
                    "         IgnorableNamespaces=\"uap uap10 rescap desktop4 desktop5 com\">\r\n  <Identity");
    attr(&m, "Name", RP_V(name));
    attr(&m, "Publisher", RP_V(pub));
    attr(&m, "Version", RP_V(version));
    attr(&m, "ProcessorArchitecture", RP_V(arch[ir->arch]));
    rp_buf_puts(&m, " />\r\n  <Properties>\r\n    <DisplayName>");
    xml_text(&m, rp_cs(ir->name));
    rp_buf_puts(&m, "</DisplayName>\r\n    <PublisherDisplayName>");
    xml_text(&m, rp_cs(ir->manufacturer));
    rp_buf_puts(&m, "</PublisherDisplayName>\r\n    <Logo>Assets\\StoreLogo.png</Logo>\r\n"
                    "    <uap10:AllowExternalContent>true</uap10:AllowExternalContent>\r\n  </Properties>\r\n"
                    "  <Resources>\r\n    <Resource Language=\"en-us\" />\r\n  </Resources>\r\n  <Dependencies>\r\n"
                    "    <TargetDeviceFamily Name=\"Windows.Desktop\" MinVersion=\"10.0.19041.0\" MaxVersionTested=\"10.0.26100.0\" />\r\n"
                    "  </Dependencies>\r\n  <Capabilities>\r\n    <rescap:Capability Name=\"runFullTrust\" />\r\n"
                    "    <rescap:Capability Name=\"unvirtualizedResources\" />\r\n  </Capabilities>\r\n  <Applications>\r\n"
                    "    <Application Id=\"Menu\"");
    attr(&m, "Executable", RP_V(executable));
    rp_buf_puts(&m, " uap10:TrustLevel=\"mediumIL\" uap10:RuntimeBehavior=\"win32App\">\r\n      <uap:VisualElements AppListEntry=\"none\"");
    attr(&m, "DisplayName", ir->name);
    attr(&m, "Description", ir->name);
    rp_buf_puts(&m, " BackgroundColor=\"transparent\" Square150x150Logo=\"Assets\\Square150x150Logo.png\""
                    " Square44x44Logo=\"Assets\\Square44x44Logo.png\" />\r\n      <Extensions>\r\n"
                    "        <desktop4:Extension Category=\"windows.fileExplorerContextMenus\">\r\n          <desktop4:FileExplorerContextMenus>\r\n");
    // One ItemType per place, each with the verbs that show there. The places in a fixed order:
    // "*", the file types by name, then folders and the folder background.
    const char *types[RP_MSIX_SPARSE_TYPES];
    size_t nt = 0;
    for (size_t pass = 0; pass < 4; ++pass) {
        for (size_t k = 0; k < ir->menu_count; ++k) {
            const rp_ir_menu_t *x = &ir->menus[k];
            if (x->parent.ptr || !x->windows11) continue;
            for (size_t p = 0; p < x->on_count; ++p) {
                const char *on = x->on[p], *type = NULL;
                if (strncmp(on, "assoc:", 6) == 0) {
                    for (size_t a = 0; a < ir->assoc_count; ++a) {
                        if (RP_EQ(ir->assocs[a].id, on + 6)) on = rp_cs(ir->assocs[a].extension);
                    }
                }
                if (pass == 0 && strcmp(on, "*") == 0) type = "*";
                else if (pass == 1 && on[0] == '.') type = on;
                else if (pass == 2 && strcmp(on, "folder") == 0) type = "Directory";
                else if (pass == 3 && strcmp(on, "background") == 0) type = "Directory\\Background";
                if (type == NULL) continue;
                bool seen = false;
                for (size_t t = 0; t < nt; ++t) seen |= strcmp(types[t], type) == 0;
                if (!seen && nt < RP_MSIX_SPARSE_TYPES) types[nt++] = type;
            }
        }
        if (pass == 1) {            // the file types by name
            for (size_t i = 1; i < nt; ++i) {
                for (size_t j = i; j > 0 && types[j - 1][0] == '.' && strcmp(types[j - 1], types[j]) > 0; --j) {
                    const char *t = types[j];
                    types[j] = types[j - 1];
                    types[j - 1] = t;
                }
            }
        }
    }
    for (size_t t = 0; t < nt; ++t) {
        const char *ns = types[t][0] == 'D' ? "desktop5" : "desktop4";
        rp_buf_puts(&m, "            <");
        rp_buf_puts(&m, ns);
        rp_buf_puts(&m, ":ItemType");
        attr(&m, "Type", RP_V(types[t]));
        rp_buf_puts(&m, ">\r\n");
        for (size_t k = 0; k < ir->menu_count; ++k) {
            const rp_ir_menu_t *x = &ir->menus[k];
            if (x->parent.ptr || !x->windows11 || x->clsid.ptr == NULL) continue;
            bool here = false;
            for (size_t p = 0; p < x->on_count; ++p) {
                const char *on = x->on[p];
                if (strncmp(on, "assoc:", 6) == 0) {
                    for (size_t a = 0; a < ir->assoc_count; ++a) {
                        if (RP_EQ(ir->assocs[a].id, on + 6)) on = rp_cs(ir->assocs[a].extension);
                    }
                }
                here |= strcmp(on, types[t]) == 0 || (strcmp(on, "folder") == 0 && strcmp(types[t], "Directory") == 0) ||
                        (strcmp(on, "background") == 0 && strcmp(types[t], "Directory\\Background") == 0);
            }
            if (!here) continue;
            char clsid[40];
            (void)proven_fmt_to(clsid, sizeof clsid, "{}", proven_arg_cstr_n(rp_cs(x->clsid) + 1, 36));
            rp_buf_puts(&m, "              <");
            rp_buf_puts(&m, ns);
            rp_buf_puts(&m, ":Verb");
            attr(&m, "Id", x->id);
            attr(&m, "Clsid", RP_V(clsid));
            rp_buf_puts(&m, " />\r\n");
        }
        rp_buf_puts(&m, "            </");
        rp_buf_puts(&m, ns);
        rp_buf_puts(&m, ":ItemType>\r\n");
    }
    rp_buf_puts(&m, "          </desktop4:FileExplorerContextMenus>\r\n        </desktop4:Extension>\r\n"
                    "        <com:Extension Category=\"windows.comServer\">\r\n          <com:ComServer>\r\n"
                    "            <com:SurrogateServer");
    attr(&m, "DisplayName", ir->name);
    rp_buf_puts(&m, ">\r\n");
    for (size_t k = 0; k < ir->menu_count; ++k) {
        const rp_ir_menu_t *x = &ir->menus[k];
        if (x->parent.ptr || !x->windows11 || x->clsid.ptr == NULL) continue;
        char clsid[40];
        (void)proven_fmt_to(clsid, sizeof clsid, "{}", proven_arg_cstr_n(rp_cs(x->clsid) + 1, 36));
        rp_buf_puts(&m, "              <com:Class");
        attr(&m, "Id", RP_V(clsid));
        attr(&m, "Path", RP_V(dll));
        rp_buf_puts(&m, " ThreadingModel=\"STA\" />\r\n");
    }
    rp_buf_puts(&m, "            </com:SurrogateServer>\r\n          </com:ComServer>\r\n        </com:Extension>\r\n"
                    "      </Extensions>\r\n    </Application>\r\n  </Applications>\r\n</Package>\r\n");
    // The package: three logos, the manifest, the block map and the content types.
    static const struct { const char *path; uint32_t size; } logos[] = { { "Assets\\Square150x150Logo.png", 150 },
                                                                         { "Assets\\Square44x44Logo.png", 44 },
                                                                         { "Assets\\StoreLogo.png", 50 } };
    item_t items[3];
    memset(items, 0, sizeof items);
    rp_zip_writer_t z;
    rp_zip_begin(&z, alloc, (size_t)1 << 30);
    rp_buf_t bm = rp_buf_new(alloc, 1u << 20), ct = rp_buf_new(alloc, 1u << 20);
    rp_buf_puts(&bm, "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"no\"?><BlockMap "
                     "xmlns=\"http://schemas.microsoft.com/appx/2010/blockmap\" xmlns:b4=\"http://schemas.microsoft.com/appx/2021/blockmap\" "
                     "IgnorableNamespaces=\"b4\" HashMethod=\"http://www.w3.org/2001/04/xmlenc#sha256\">");
    proven_err_t err = m.err;
    // The picture: [arp] logo (a PNG), else the largest 32-bit or PNG image of [arp] icon, else none
    // (a plain square).
    uint8_t *ico = NULL, *pic = NULL;
    size_t ico_len = 0;
    uint32_t pw = 0, ph = 0;
    const char *from = rp_cs(ir->arp_logo_source.ptr ? ir->arp_logo_source : ir->arp_icon_source);
    if (from && rp_pal_read_file(alloc, from, 1u << 24, &ico, &ico_len) == PROVEN_OK) {
        proven_err_t pe = ir->arp_logo_source.ptr ? png_decode(alloc, ico, ico_len, &pic, &pw, &ph) : ico_image(alloc, ico, ico_len, &pic, &pw, &ph);
        if (pe != PROVEN_OK) pic = NULL;
    }
    for (size_t i = 0; i < 3 && err == PROVEN_OK; ++i) {
        (void)proven_fmt_to(items[i].path, sizeof items[i].path, "{}", proven_arg_cstr(logos[i].path));
        err = pic ? logo_scale(alloc, pic, pw, ph, logos[i].size, &items[i].data, &items[i].data_len) : PROVEN_ERR_NOT_FOUND;
        if (err == PROVEN_ERR_NOT_FOUND) err = default_logo(alloc, logos[i].size, &items[i].data, &items[i].data_len);
        if (err == PROVEN_OK) err = add_payload(alloc, &z, &bm, logos[i].path, NULL, items[i].data, items[i].data_len, false);
    }
    if (err == PROVEN_OK) err = add_payload(alloc, &z, &bm, "AppxManifest.xml", NULL, m.data, m.len, true);
    rp_buf_puts(&bm, "</BlockMap>");
    if (err == PROVEN_OK) err = bm.err;
    if (err == PROVEN_OK) err = add_payload(alloc, &z, NULL, "AppxBlockMap.xml", NULL, bm.data, bm.len, true);
    content_types(&ct, items, 3);
    if (err == PROVEN_OK) err = ct.err;
    if (err == PROVEN_OK) err = add_payload(alloc, &z, NULL, "[Content_Types].xml", "[Content_Types].xml", ct.data, ct.len, true);
    if (err == PROVEN_OK) err = z.out.err;
    if (err == PROVEN_OK) err = rp_zip_finish(&z, out, len);
    else rp_zip_abort(&z);
    for (size_t i = 0; i < 3; ++i) rp_mem_free(alloc, items[i].data);
    rp_mem_free(alloc, ico);
    rp_mem_free(alloc, pic);
    rp_buf_free(&m);
    rp_buf_free(&bm);
    rp_buf_free(&ct);
    return err;
}

proven_err_t rp_msix_from_ir(proven_allocator_t alloc, const rp_ir_t *ir, const rp_msix_options_t *opt, uint8_t **out, size_t *len,
                             rp_srcdiags_t *d) {
    *out = NULL;
    *len = 0;
    rp_pos_t top = { 1, 1 };
    size_t errors = d->errors;
    // RFC-0009 M6: what an MSIX cannot carry.
    for (size_t i = 0; i < ir->msix_block_count; ++i) {
        const rp_ir_msix_block_t *b = &ir->msix_blocks[i];
        // The table as written: [kind.ID], or [module] (a merge module's own source has no ID).
        char table[200];
        if (b->id.ptr) (void)proven_fmt_to(table, sizeof table, "{}.{}", proven_arg_cstr(rp_cs(b->kind)), proven_arg_cstr(rp_cs(b->id)));
        else (void)proven_fmt_to(table, sizeof table, "{}", proven_arg_cstr(rp_cs(b->kind)));
        DERR(b->pos, "RP1605", "[{}] cannot go into an MSIX; add msi-only = true to build the MSIX without it", proven_arg_cstr(table));
    }
    // RFC-0031 B9: an assembly is registered by Windows Installer (the GAC, WinSxS, a program's own).
    for (size_t i = 0; i < ir->file_count; ++i) {
        const rp_ir_file_t *f = &ir->files[i];
        if (f->assembly != RP_ASM_NONE && !f->msi_only) {
            char table[200];
            (void)proven_fmt_to(table, sizeof table, "file.{}", proven_arg_cstr(rp_cs(f->id)));
            DERR(f->pos, "RP1605", "[{}] cannot go into an MSIX; add msi-only = true to build the MSIX without it", proven_arg_cstr(table));
        }
    }
    // RFC-0031 B11: an author's embedded UI handler is for an MSI; an MSIX has no custom installer UI.
    if (ir->ui_embedded_source.ptr) DERR(top, "RP1605", "[ui] embedded is for an MSI; an MSIX has no installer UI of its own");
    if (!ir->has_msix) DERR(top, "RP1604", "a .msix output needs an [msix] table (identity-name, publisher)");
    // RFC-0031 B19: a framework package is used by other packages; Windows lets it declare no
    // applications, capabilities or dependencies of its own (the Framework element's remarks).
    if (ir->msix_framework) {
        const char *what = NULL;
        rp_pos_t at = ir->msix_pos;
        if (ir->msix_app_count) what = "[msix-app]", at = ir->msix_apps[0].pos;
        else if (ir->msix_cap_count) what = "capabilities", at = ir->msix_caps_pos;
        else if (ir->msix_no_fs_virt || ir->msix_no_reg_virt) what = "file-system-virtualization / registry-virtualization";
        else if (ir->msix_main.ptr) what = "main-package";
        else if (ir->msix_dep_count) what = "[msix-dependency]", at = ir->msix_deps[0].pos;
        if (what) DERR(at, "RP1617", "a framework package has no applications, capabilities or dependencies of its own ({})", proven_arg_cstr(what));
    }
    // RFC-0031 B20: a package with an external location gives identity to a program its own installer
    // puts in a folder; Windows reads the program from there (uap10:AllowExternalContent, build 19041).
    if (ir->msix_external) {
        if (ir->msix_framework || ir->msix_main.ptr) {
            DERR(ir->msix_pos, "RP1617", "external-location = true makes the identity of a program installed elsewhere: not a framework, optional or modification package");
        }
        if (min_build(ir) < 19041) DERR(ir->msix_pos, "RP1614", "external-location = true needs Windows build 19041 or later: set [msix] min-version = \"10.0.19041.0\"");
        for (size_t i = 0; i < ir->env_count; ++i) {
            if (ir->envs[i].msi_only) continue;
            DERR(ir->envs[i].pos, "RP1617", "[env.{}]: with external-location = true the package carries none of the program's files, so not rubrapack's launcher either; or msi-only = true",
                 proven_arg_cstr(rp_cs(ir->envs[i].id)));
            break;
        }
    }
    // RFC-0031 B26: the PSF starts the applications; rubrapack's own launcher ([env.*]) and a program
    // outside the package do not go with it.
    if (ir->has_psf) {
        bool env = false;
        for (size_t i = 0; i < ir->env_count && !env; ++i) env = !ir->envs[i].msi_only;
        if (ir->msix_app_count == 0) DERR(ir->psf_pos, "RP1617", "[msix-psf] starts the applications through the PSF launcher: it needs an [msix-app.ID]");
        if (ir->msix_external || env) DERR(ir->psf_pos, "RP1617", "[msix-psf] goes with neither external-location = true nor [env.*] (rubrapack's own launcher)");
        if (ir->psf_launcher.ptr == NULL && ir->arch == RP_ARCH_ARM64) {
            DERR(ir->psf_pos, "RP1617", "[msix-psf] for arm64 needs launcher = \"...\" (the PSF names its launchers PsfLauncher32.exe and PsfLauncher64.exe)");
        }
    }
    if (ir->msix_app_count == 0 && ir->msix_main.ptr == NULL && !ir->msix_framework) DERR(top, "RP1606", "a .msix output needs an [msix-app.ID] table naming the executable");
    // RFC-0019: a modification package changes its main package's files and registry; it has no
    // applications of its own.
    if (ir->msix_modification && ir->msix_app_count) DERR(ir->msix_apps[0].pos, "RP1617", "a modification package has no applications of its own");
    if (ir->msix_main.ptr && (ir->msix_cap_count || ir->msix_no_fs_virt || ir->msix_no_reg_virt)) {
        DERR(ir->msix_caps_pos.line ? ir->msix_caps_pos : ir->msix_pos, "RP1617",
             "an optional or modification package declares no capabilities and no virtualization settings: its main package's apply");
    }
    if (ir->msix_modification && min_build(ir) < 18362) {
        DERR(ir->msix_pos, "RP1614", "a modification package needs Windows build 18362 or later: set [msix] min-version = \"10.0.18362.0\"");
    }
    if (d->errors != errors) return PROVEN_ERR_INVALID_FORMAT;

    // The first application's executable decides the package root; without applications (an
    // optional or modification package) the dir INSTALLDIR does, and the rest goes to the VFS.
    const rp_ir_dir_t *root = NULL;
    char exe_dir[1024] = "";
    if (ir->msix_app_count) {
        const rp_ir_file_t *exe = NULL;
        const rp_ir_msix_app_t *first = &ir->msix_apps[0];
        for (size_t i = 0; i < ir->file_count && first->exe.ptr; ++i) {
            if (RP_EQ(ir->files[i].id, first->exe)) exe = &ir->files[i];
        }
        if (exe == NULL || exe->msi_only) {
            DERR(first->pos, "RP1607", "executable = \"{}\" must name a [file.*] that goes into the package", proven_arg_cstr(first->exe.ptr ? rp_cs(first->exe) : ""));
        } else if (!below_root(ir, rp_cs(exe->dir), &root, exe_dir, sizeof exe_dir)) {
            DERR(first->pos, "RP1609", "the executable's folder does not lead to a known location");
        }
    } else if (find_dir(ir, "INSTALLDIR") && !ir->msix_modification) {
        (void)below_root(ir, "INSTALLDIR", &root, exe_dir, sizeof exe_dir);
    }
    if (d->errors != errors) return PROVEN_ERR_INVALID_FORMAT;

    // Merge modules (RFC-0019): their files and registry values.
    rp_msix_module_t *mods = ir->merge_count ? rp_mem_alloc(alloc, ir->merge_count, sizeof *mods) : NULL;
    size_t mod_files = 0;
    if (ir->merge_count && mods == NULL) return PROVEN_ERR_NOMEM;
    if (mods) memset(mods, 0, ir->merge_count * sizeof *mods);
    for (size_t k = 0; k < ir->merge_count; ++k) {
        const rp_ir_merge_t *x = &ir->merges[k];
        if (x->msi_only) continue;
        const char *why = NULL;
        if (rp_msix_module_read(alloc, rp_cs(x->source), (const char *const *)x->config, x->config_count, &mods[k], &why) != PROVEN_OK) {
            DERR(x->pos, "RP1517", "[merge.{}]: '{}' {}; or msi-only = true", proven_arg_cstr(rp_cs(x->id)), proven_arg_cstr(x->shown.ptr ? rp_cs(x->shown) : ""), proven_arg_cstr(why ? why : "cannot be read"));
            continue;
        }
        for (size_t i = 0; i < mods[k].reg_count; ++i) {
            mods[k].regs[i].id = x->id;
            mods[k].regs[i].pos = x->pos;
        }
        mod_files += mods[k].file_count;
    }

    // RFC-0031 B26: the PSF's files, in name order (a listing has none of its own).
    char **psf_names = NULL;
    size_t npsf = 0;
    if (ir->has_psf && ir->psf_files.ptr) {
        if (rp_pal_list_dir(alloc, rp_cs(ir->psf_files), &psf_names, &npsf) != PROVEN_OK) {
            DERR(ir->psf_pos, "RP1507", "cannot read '{}'", proven_arg_cstr(rp_cs(ir->psf_files)));
            psf_names = NULL;
            npsf = 0;
        }
        for (size_t i = 1; i < npsf; ++i) {
            for (size_t k = i; k > 0 && strcmp(psf_names[k - 1], psf_names[k]) > 0; --k) {
                char *t = psf_names[k];
                psf_names[k] = psf_names[k - 1];
                psf_names[k - 1] = t;
            }
        }
    }

    // The payload.
    size_t cap = mod_files + ir->file_count + ir->copy_count + ir->ini_count + 19 * ir->msix_app_count + 15 * ir->assoc_count + 7 + npsf + 1,
           n = 0;     // + copies, INI files, logo scales, file type logos, launchers, resources.pri, the PSF
    item_t *items = rp_mem_alloc(alloc, cap, sizeof *items);
    if (items == NULL) return PROVEN_ERR_NOMEM;
    memset(items, 0, cap * sizeof *items);
    for (size_t i = 0; i < ir->file_count; ++i) {
        const rp_ir_file_t *f = &ir->files[i];
        if (f->msi_only) continue;
        if (f->keep) DERR(f->pos, "RP1612", "'{}': an MSIX removes all its files (keep); use msi-only = true", proven_arg_cstr(rp_cs(f->name)));
        if (f->when.ptr) DERR(f->pos, "RP1612", "'{}': an MSIX installs all its files (when); use msi-only = true", proven_arg_cstr(rp_cs(f->name)));
        item_t *it = &items[n];
        const char *why = NULL;
        int placed = place(ir, root, rp_cs(f->dir), rp_cs(f->name), is_font(ir, rp_cs(f->id)), it->path, sizeof it->path, &why);
        if (placed < 0) {
            DERR(f->pos, "RP1609", "'{}': its folder does not lead to a known location", proven_arg_cstr(rp_cs(f->name)));
            continue;
        }
        if (placed == 0) {
            DERR(f->pos, "RP1609", "'{}' goes to {}; or msi-only = true", proven_arg_cstr(rp_cs(f->name)), proven_arg_cstr(why));
            continue;
        }
        if (placed == 2 && reserved(it->path)) DERR(f->pos, "RP1610", "'{}' is a name the MSIX format keeps for itself", proven_arg_cstr(it->path));
        ++n;
        it->file_id = rp_cs(f->id);
        it->source = rp_cs(f->source_path);
        it->pos = f->pos;
    }
    // [copy.*] (RFC-0018): the source file once more, at the copy's place.
    for (size_t i = 0; i < ir->copy_count; ++i) {
        const rp_ir_copy_t *cp = &ir->copies[i];
        const rp_ir_file_t *f = NULL;
        for (size_t j = 0; j < ir->file_count && !f; ++j) {
            if (RP_EQ(ir->files[j].id, cp->source_file)) f = &ir->files[j];
        }
        if (cp->msi_only) continue;
        if (f == NULL || f->msi_only) {
            DERR(cp->pos, "RP1613", "[copy.{}]: its source must be a file that goes into the package", proven_arg_cstr(rp_cs(cp->id)));
            continue;
        }
        item_t *it = &items[n];
        const char *why = NULL, *name = rp_cs(cp->name.ptr ? cp->name : f->name);
        int placed = place(ir, root, rp_cs(cp->dir), name, false, it->path, sizeof it->path, &why);
        if (placed <= 0) {
            DERR(cp->pos, "RP1609", "[copy.{}] goes to {}; or msi-only = true", proven_arg_cstr(rp_cs(cp->id)), proven_arg_cstr(placed < 0 ? "a folder that does not lead to a known location" : why));
            continue;
        }
        if (placed == 2 && reserved(it->path)) DERR(cp->pos, "RP1610", "'{}' is a name the MSIX format keeps for itself", proven_arg_cstr(it->path));
        ++n;
        it->source = rp_cs(f->source_path);
        it->pos = cp->pos;
    }
    for (size_t k = 0; k < ir->merge_count; ++k) {
        const rp_ir_merge_t *x = &ir->merges[k];
        for (size_t i = 0; i < mods[k].file_count; ++i) {
            const rp_msix_module_file_t *mf = &mods[k].files[i];
            item_t *it = &items[n];
            if (mf->vfs) {
                (void)proven_fmt_to(it->path, sizeof it->path, "VFS\\{}\\{}", proven_arg_cstr(mf->vfs), proven_arg_cstr(mf->rel));
            } else {
                const char *why = NULL;
                int placed = place(ir, root, rp_cs(x->dir), mf->rel, false, it->path, sizeof it->path, &why);
                if (placed <= 0) {
                    DERR(x->pos, "RP1609", "[merge.{}] goes to {}; or msi-only = true", proven_arg_cstr(rp_cs(x->id)),
                         proven_arg_cstr(placed < 0 ? "a folder that does not lead to a known location" : why));
                    break;
                }
                if (placed == 2 && reserved(it->path)) DERR(x->pos, "RP1610", "'{}' is a name the MSIX format keeps for itself", proven_arg_cstr(it->path));
            }
            it->data = rp_mem_alloc(alloc, mf->len ? mf->len : 1, 1);
            if (it->data == NULL) {
                DERR(x->pos, "RP1612", "out of memory");
                break;
            }
            memcpy(it->data, mf->data, mf->len);
            it->data_len = mf->len;
            it->pos = x->pos;
            ++n;
        }
    }
    // [ini.*] (RFC-0019): each INI file once, made now.
    for (size_t i = 0; i < ir->ini_count; ++i) {
        const rp_ir_ini_t *x = &ir->inis[i];
        if (x->msi_only) continue;
        bool first = true;
        for (size_t j = 0; j < i && first; ++j) {
            first = ir->inis[j].msi_only || !RP_EQ(ir->inis[j].dir, x->dir) || !RP_EQ(ir->inis[j].file, x->file);
        }
        if (!first) continue;
        item_t *it = &items[n];
        const char *why = NULL;
        int placed = place(ir, root, rp_cs(x->dir), rp_cs(x->file), false, it->path, sizeof it->path, &why);
        if (placed <= 0) {
            DERR(x->pos, "RP1609", "[ini.{}] goes to {}; or msi-only = true", proven_arg_cstr(rp_cs(x->id)), proven_arg_cstr(placed < 0 ? "a folder that does not lead to a known location" : why));
            continue;
        }
        if (placed == 2 && reserved(it->path)) DERR(x->pos, "RP1610", "'{}' is a name the MSIX format keeps for itself", proven_arg_cstr(it->path));
        if (ini_file(alloc, ir, rp_cs(x->dir), rp_cs(x->file), &it->data, &it->data_len, d) != PROVEN_OK) {
            DERR(x->pos, "RP1612", "out of memory");
            continue;
        }
        it->pos = x->pos;
        ++n;
    }
    // RFC-0031 B26: the PSF's files at the package's root - the launcher among them - and its
    // config.json, which must name every application by its Id (in "applications").
    char launcher[256] = "";
    if (ir->has_psf) {
        (void)proven_fmt_to(launcher, sizeof launcher, "{}", proven_arg_cstr(ir->psf_launcher.ptr ? rp_cs(ir->psf_launcher)
                                                  : ir->arch == RP_ARCH_X86 ? "PsfLauncher32.exe" : ir->arch == RP_ARCH_X64 ? "PsfLauncher64.exe" : ""));
        bool found = false;
        for (size_t i = 0; i < npsf; ++i) {
            char path[2400];
            (void)proven_fmt_to(path, sizeof path, "{}/{}", proven_arg_cstr(rp_cs(ir->psf_files)), proven_arg_cstr(psf_names[i]));
            uint64_t size = 0;
            if (rp_pal_stat(alloc, path, &size) != RP_FS_FILE) continue;       // the PSF's own subfolders (PsfMonitor) stay out
            item_t *it = &items[n];
            (void)proven_fmt_to(it->path, sizeof it->path, "{}", proven_arg_cstr(psf_names[i]));
            if (reserved(it->path)) DERR(ir->psf_pos, "RP1610", "'{}' is a name the MSIX format keeps for itself", proven_arg_cstr(it->path));
            if (rp_pal_read_file(alloc, path, (size_t)1 << 30, &it->data, &it->data_len) != PROVEN_OK) {
                DERR(ir->psf_pos, "RP1507", "cannot read '{}'", proven_arg_cstr(path));
                continue;
            }
            it->pos = ir->psf_pos;
            found |= launcher[0] && rp_ascii_ieq(psf_names[i], launcher);
            ++n;
        }
        if (launcher[0] && !found && ir->psf_files.ptr) DERR(ir->psf_pos, "RP1617", "[msix-psf]: files has no '{}' (the launcher)", proven_arg_cstr(launcher));
        item_t *it = &items[n];
        (void)proven_fmt_to(it->path, sizeof it->path, "config.json");
        it->pos = ir->psf_pos;
        if (ir->psf_config.ptr && rp_pal_read_file(alloc, rp_cs(ir->psf_config), 1u << 24, &it->data, &it->data_len) == PROVEN_OK) {
            ++n;
            for (size_t a = 0; a < ir->msix_app_count; ++a) {
                char want[200];
                (void)proven_fmt_to(want, sizeof want, "\"{}\"", proven_arg_cstr(rp_cs(ir->msix_apps[a].id)));
                proven_u8str_view_t text = { .ptr = it->data, .size = it->data_len };
                proven_size_t at = proven_u8str_view_find(text, 0, PROVEN_LIT("\"applications\""));
                if (at == PROVEN_INDEX_NOT_FOUND || proven_u8str_view_find(text, at, proven_u8str_view_from_cstr(want)) == PROVEN_INDEX_NOT_FOUND) {
                    DERR(ir->psf_pos, "RP1617", "[msix-psf]: config '{}' does not name the application '{}' in its \"applications\"", proven_arg_cstr(rp_cs(ir->psf_config)), proven_arg_cstr(rp_cs(ir->msix_apps[a].id)));
                }
            }
        } else if (ir->psf_config.ptr) {
            DERR(ir->psf_pos, "RP1507", "cannot read '{}'", proven_arg_cstr(rp_cs(ir->psf_config)));
        }
    }
    for (size_t i = 0; i < npsf; ++i) rp_mem_free(alloc, psf_names[i]);
    rp_mem_free(alloc, psf_names);

    // Each application: its executable's package path, and its logos - the three given (checked),
    // or plain ones made here once for all applications.
    app_paths_t *ap = rp_mem_alloc(alloc, ir->msix_app_count ? ir->msix_app_count : 1, sizeof *ap);
    if (ap == NULL) {
        rp_mem_free(alloc, items);
        return PROVEN_ERR_NOMEM;
    }
    memset(ap, 0, (ir->msix_app_count ? ir->msix_app_count : 1) * sizeof *ap);
    static const uint32_t logo_px[3] = { 150, 44, 50 };
    static const char *const logo_default[3] = { "Assets\\DefaultSquare150x150Logo.png", "Assets\\DefaultSquare44x44Logo.png",
                                                 "Assets\\DefaultStoreLogo.png" };
    bool defaults_made = false;
    loc_t *lp = rp_mem_alloc(alloc, 1, sizeof *lp);
    if (lp == NULL) {
        rp_mem_free(alloc, items);
        rp_mem_free(alloc, ap);
        return PROVEN_ERR_NOMEM;
    }
    memset(lp, 0, sizeof *lp);
    loc_t *const locp = lp;
#define loc (*locp)
    loc.alloc = alloc;
    loc.default_lang = ir->language == 1042 ? "ko-KR" : "en-US";
    for (size_t a = 0; a < ir->msix_app_count; ++a) {
        const rp_ir_msix_app_t *app = &ir->msix_apps[a];
        const item_t *x = NULL;
        for (size_t i = 0; i < n && app->exe.ptr && !x; ++i) {
            if (items[i].file_id && RP_EQ(items[i].file_id, app->exe)) x = &items[i];
        }
        if (x == NULL) {
            DERR(app->pos, "RP1607", "executable = \"{}\" must name a [file.*] that goes into the package", proven_arg_cstr(app->exe.ptr ? rp_cs(app->exe) : ""));
        } else if (!rp_ascii_ieq(extension(x->path) ? extension(x->path) : "", "exe")) {
            DERR(app->pos, "RP1607", "the executable '{}' must be an .exe", proven_arg_cstr(x->path));
        } else {
            (void)proven_fmt_to(ap[a].exe, sizeof ap[a].exe, "{}", proven_arg_cstr(x->path));
            // [env.*] (RFC-0019): the application starts through rubrapack's launcher (added below).
            bool env = false;
            for (size_t i = 0; i < ir->env_count && !env; ++i) env = !ir->envs[i].msi_only;
            if (env) (void)proven_fmt_to(ap[a].start, sizeof ap[a].start, "rubrapack\\{}.exe", proven_arg_cstr(rp_cs(app->id)));
            else if (launcher[0]) (void)proven_fmt_to(ap[a].start, sizeof ap[a].start, "{}", proven_arg_cstr(launcher));      // RFC-0031 B26
        }
        for (int k = 0; k < 3; ++k) {
            // RFC-0016 3: Logo.scale-NNN.png next to the logo - the logo in several scales, found
            // through resources.pri; Logo.png itself, when there, is the scale-100 one.
            static const char *const scale_of[] = { "100", "125", "150", "200", "400" };
            static const uint32_t scale_n[] = { 100, 125, 150, 200, 400 };
            char vpath[5][2048];
            bool have[5] = { false }, any = false;
            const char *dot = app->logo_path[k] ? strrchr(app->logo_path[k], '.') : NULL, *sl = app->logo_path[k] ? strrchr(app->logo_path[k], '/') : NULL;
            for (int v = 0; dot && (!sl || dot > sl) && v < 5; ++v) {
                uint64_t size;
                (void)proven_fmt_to(vpath[v], sizeof vpath[v], "{}.scale-{}{}", proven_arg_cstr_n(app->logo_path[k], (int)(dot - app->logo_path[k])), proven_arg_cstr(scale_of[v]), proven_arg_cstr(dot));
                have[v] = rp_pal_stat(alloc, vpath[v], &size) == RP_FS_FILE;
                any |= have[v];
            }
            if (any) {
                uint64_t size;
                bool base = rp_pal_stat(alloc, app->logo_path[k], &size) == RP_FS_FILE;
                if (base && have[0]) {
                    DERR(app->pos, "RP1608", "logo '{}' and its .scale-100 variant are both there: keep one", proven_arg_cstr(app->logo[k]));
                } else if (base) {
                    have[0] = true;
                    (void)proven_fmt_to(vpath[0], sizeof vpath[0], "{}", proven_arg_cstr(app->logo_path[k]));
                }
                const char *b = strrchr(app->logo[k], '/');
                b = b ? b + 1 : app->logo[k];
                const char *bdot = strrchr(b, '.');
                bool ascii_name = true;
                for (const char *q = b; *q; ++q) ascii_name &= (unsigned char)*q < 0x80 && *q != '\\';
                if (!ascii_name || bdot == NULL) {
                    DERR(app->pos, "RP1608", "logo '{}': a logo with scale variants needs an ASCII file name with an extension", proven_arg_cstr(app->logo[k]));
                    continue;
                }
                (void)proven_fmt_to(ap[a].logo[k], sizeof ap[a].logo[k], "Assets\\{}", proven_arg_cstr(b));
                const char *res = loc_dup(&loc, "Files/Assets/{}{}", b, "");
                for (int v = 0; v < 5; ++v) {
                    if (!have[v]) continue;
                    uint8_t *png = NULL;
                    size_t pl = 0;
                    uint32_t w = 0, h = 0, want = (logo_px[k] * scale_n[v] + 50) / 100;
                    if (rp_pal_read_file(alloc, vpath[v], 16u << 20, &png, &pl) != PROVEN_OK || !png_size(png, pl, &w, &h)) {
                        DERR(app->pos, "RP1608", "logo '{}' at scale {} is not a PNG file", proven_arg_cstr(app->logo[k]), proven_arg_cstr(scale_of[v]));
                    } else if (w != want || h != want) {
                        DERR(app->pos, "RP1608", "logo '{}' at scale {} is {}x{} pixels; it must be {}x{}", proven_arg_cstr(app->logo[k]), proven_arg_cstr(scale_of[v]),
                             proven_arg_u32((unsigned)w), proven_arg_u32((unsigned)h), proven_arg_u32((unsigned)want), proven_arg_u32((unsigned)want));
                    }
                    rp_mem_free(alloc, png);
                    char pbuf[2300];
                    (void)proven_fmt_to(pbuf, sizeof pbuf, "Assets\\{}.scale-{}{}", proven_arg_cstr_n(b, (int)(bdot - b)), proven_arg_cstr(scale_of[v]), proven_arg_cstr(bdot));
                    const char *pp = loc_dup(&loc, "{}{}", pbuf, "");
                    bool dup = false;
                    for (size_t i = 0; i < n; ++i) dup |= strcmp(items[i].path, pp) == 0;
                    if (!dup) {
                        item_t *it = &items[n++];
                        (void)proven_fmt_to(it->path, sizeof it->path, "{}", proven_arg_cstr(pp));
                        it->source = loc_dup(&loc, "{}{}", vpath[v], "");
                        it->pos = app->pos;
                    }
                    loc_add(&loc, res, RP_PRI_SCALE, scale_of[v], false, true, pp);
                }
                continue;
            }
            if (app->logo_path[k]) {
                const item_t *found = NULL;
                for (size_t i = 0; i < n && !found; ++i) {
                    if (items[i].source && strcmp(items[i].source, app->logo_path[k]) == 0) found = &items[i];
                }
                uint8_t *png = NULL;
                size_t pl = 0;
                uint32_t w = 0, h = 0;
                if (rp_pal_read_file(alloc, app->logo_path[k], 16u << 20, &png, &pl) != PROVEN_OK || !png_size(png, pl, &w, &h)) {
                    DERR(app->pos, "RP1608", "logo '{}' is not a PNG file", proven_arg_cstr(app->logo[k]));
                } else if (w != logo_px[k] || h != logo_px[k]) {
                    DERR(app->pos, "RP1608", "logo '{}' is {}x{} pixels; it must be {}x{}", proven_arg_cstr(app->logo[k]), proven_arg_u32((unsigned)w), proven_arg_u32((unsigned)h),
                         proven_arg_u32((unsigned)logo_px[k]), proven_arg_u32((unsigned)logo_px[k]));
                }
                rp_mem_free(alloc, png);
                if (found) {
                    (void)proven_fmt_to(ap[a].logo[k], sizeof ap[a].logo[k], "{}", proven_arg_cstr(found->path));
                } else {
                    // Not otherwise installed: it goes in under Assets\ with its own name.
                    const char *b = strrchr(app->logo[k], '/');
                    item_t *it = &items[n++];
                    (void)proven_fmt_to(it->path, sizeof it->path, "Assets\\{}", proven_arg_cstr(b ? b + 1 : app->logo[k]));
                    it->source = app->logo_path[k];
                    it->pos = app->pos;
                    (void)proven_fmt_to(ap[a].logo[k], sizeof ap[a].logo[k], "{}", proven_arg_cstr(it->path));
                }
            } else {
                if (!defaults_made) {
                    for (int q = 0; q < 3; ++q) {
                        item_t *it = &items[n++];
                        (void)proven_fmt_to(it->path, sizeof it->path, "{}", proven_arg_cstr(logo_default[q]));
                        it->pos = app->pos;
                        if (default_logo(alloc, logo_px[q], &it->data, &it->data_len) != PROVEN_OK) DERR(top, "RP1608", "cannot make a default logo");
                    }
                    defaults_made = true;
                }
                (void)proven_fmt_to(ap[a].logo[k], sizeof ap[a].logo[k], "{}", proven_arg_cstr(logo_default[k]));
            }
        }
    }
    const char *store_logo = ir->msix_app_count ? ap[0].logo[2] : logo_default[2];
    if (ir->msix_app_count == 0) {          // the package's logo (an optional or modification package)
        item_t *it = &items[n++];
        (void)proven_fmt_to(it->path, sizeof it->path, "{}", proven_arg_cstr(logo_default[2]));
        it->pos = top;
        if (default_logo(alloc, logo_px[2], &it->data, &it->data_len) != PROVEN_OK) DERR(top, "RP1608", "cannot make a default logo");
    }
    // [assoc] logo (RFC-0010 N4): a file type's own icon, a square PNG of any size, packaged once per
    // prog-id as Assets\Types\<name>.png. Files beside it named with .scale-NNN, .targetsize-N or
    // .targetsize-N_altform-unplated (Explorer's small icons, without the tile's plate) are that
    // picture in those forms, found through resources.pri; the given file itself, when there with
    // them, is the scale-100 one.
    static const struct { const char *suffix; int qualifier; const char *qvalue; bool unplated; uint32_t px; } forms[] = {
        { ".scale-100", RP_PRI_SCALE, "100", false, 0 },
        { ".scale-125", RP_PRI_SCALE, "125", false, 0 },
        { ".scale-150", RP_PRI_SCALE, "150", false, 0 },
        { ".scale-200", RP_PRI_SCALE, "200", false, 0 },
        { ".scale-400", RP_PRI_SCALE, "400", false, 0 },
        { ".targetsize-16", RP_PRI_TARGETSIZE, "16", false, 16 },
        { ".targetsize-24", RP_PRI_TARGETSIZE, "24", false, 24 },
        { ".targetsize-32", RP_PRI_TARGETSIZE, "32", false, 32 },
        { ".targetsize-48", RP_PRI_TARGETSIZE, "48", false, 48 },
        { ".targetsize-256", RP_PRI_TARGETSIZE, "256", false, 256 },
        { ".targetsize-16_altform-unplated", RP_PRI_TARGETSIZE, "16", true, 16 },
        { ".targetsize-24_altform-unplated", RP_PRI_TARGETSIZE, "24", true, 24 },
        { ".targetsize-32_altform-unplated", RP_PRI_TARGETSIZE, "32", true, 32 },
        { ".targetsize-48_altform-unplated", RP_PRI_TARGETSIZE, "48", true, 48 },
        { ".targetsize-256_altform-unplated", RP_PRI_TARGETSIZE, "256", true, 256 },
    };
    enum { NFORMS = sizeof forms / sizeof forms[0] };
    for (size_t k = 0; k < ir->assoc_count; ++k) {
        const rp_ir_assoc_t *x = &ir->assocs[k];
        bool first = true;
        for (size_t j = 0; j < k; ++j) first &= !RP_EQ(ir->assocs[j].prog_id, x->prog_id);
        if (!first || x->logo_path.ptr == NULL || app_of_file(ir, rp_cs(x->target_file)) == SIZE_MAX) continue;    // else RP1613
        char vpath[NFORMS][2048], shown[NFORMS][1100], name[64];
        bool have[NFORMS] = { false }, any = false;
        const char *dot = strrchr(rp_cs(x->logo_path), '.'), *sl = strrchr(rp_cs(x->logo_path), '/');
        const char *sdot = strrchr(rp_cs(x->logo), '.'), *ssl = strrchr(rp_cs(x->logo), '/');
        uint64_t size;
        for (int v = 0; dot && (!sl || dot > sl) && sdot && (!ssl || sdot > ssl) && v < NFORMS; ++v) {
            (void)proven_fmt_to(vpath[v], sizeof vpath[v], "{}{}{}", proven_arg_cstr_n(rp_cs(x->logo_path), (int)(dot - rp_cs(x->logo_path))), proven_arg_cstr(forms[v].suffix), proven_arg_cstr(dot));
            (void)proven_fmt_to(shown[v], sizeof shown[v], "{}{}{}", proven_arg_cstr_n(rp_cs(x->logo), (int)(sdot - rp_cs(x->logo))), proven_arg_cstr(forms[v].suffix), proven_arg_cstr(sdot));
            have[v] = rp_pal_stat(alloc, vpath[v], &size) == RP_FS_FILE;
            any |= have[v];
        }
        bool base = rp_pal_stat(alloc, rp_cs(x->logo_path), &size) == RP_FS_FILE;
        if (base && have[0]) {
            DERR(x->pos, "RP1608", "logo '{}' and its .scale-100 variant are both there: keep one", proven_arg_cstr(rp_cs(x->logo)));
            continue;
        }
        if (!any && !base) continue;            // RP1507 already
        if (base) {
            have[0] = true;
            (void)proven_fmt_to(vpath[0], sizeof vpath[0], "{}", proven_arg_cstr(rp_cs(x->logo_path)));
            (void)proven_fmt_to(shown[0], sizeof shown[0], "{}", proven_arg_cstr(rp_cs(x->logo)));
        }
        type_name(rp_cs(x->prog_id), name);
        const char *res = any ? loc_dup(&loc, "Files/Assets/Types/{}{}", name, ".png") : NULL;
        for (int v = 0; v < NFORMS; ++v) {
            if (!have[v]) continue;
            uint8_t *png = NULL;
            size_t pl = 0;
            uint32_t w = 0, h = 0;
            if (rp_pal_read_file(alloc, vpath[v], 16u << 20, &png, &pl) != PROVEN_OK || !png_size(png, pl, &w, &h)) {
                DERR(x->pos, "RP1608", "logo '{}' is not a PNG file", proven_arg_cstr(shown[v]));
            } else if (forms[v].px && (w != forms[v].px || h != forms[v].px)) {
                DERR(x->pos, "RP1608", "logo '{}' is {}x{} pixels; it must be {}x{}", proven_arg_cstr(shown[v]), proven_arg_u32((unsigned)w), proven_arg_u32((unsigned)h), proven_arg_u32((unsigned)forms[v].px),
                     proven_arg_u32((unsigned)forms[v].px));
            } else if (w != h) {
                DERR(x->pos, "RP1608", "logo '{}' is {}x{} pixels; a file type's logo is square", proven_arg_cstr(shown[v]), proven_arg_u32((unsigned)w), proven_arg_u32((unsigned)h));
            }
            rp_mem_free(alloc, png);
            item_t *it = &items[n++];
            (void)proven_fmt_to(it->path, sizeof it->path, "Assets\\Types\\{}{}.png", proven_arg_cstr(name), proven_arg_cstr(any ? forms[v].suffix : ""));
            it->source = any ? loc_dup(&loc, "{}{}", vpath[v], "") : rp_cs(x->logo_path);
            it->pos = x->pos;
            if (any) loc_add(&loc, res, forms[v].qualifier, forms[v].qvalue, forms[v].unplated, true, loc_dup(&loc, "{}{}", it->path, ""));
        }
    }
    // Texts in several languages (RFC-0016 3), then resources.pri when anything needs it.
    loc.pkg_display = loc_text(&loc, "PackageDisplayName", rp_cs(ir->msix_display.ptr ? ir->msix_display : ir->name), ir->msix_display_by_lang,
                               ir->msix_display_by_lang_count, ir->msix_pos, d);
    loc.pub_display = loc_text(&loc, "PublisherDisplayName", rp_cs(ir->msix_publisher_display.ptr ? ir->msix_publisher_display : ir->manufacturer),
                               ir->msix_publisher_display_by_lang, ir->msix_publisher_display_by_lang_count, ir->msix_pos, d);
    for (size_t a = 0; a < ir->msix_app_count; ++a) {
        const rp_ir_msix_app_t *app = &ir->msix_apps[a];
        const char *display = rp_cs(app->display.ptr ? app->display : ir->name);
        char name[128];
        (void)proven_fmt_to(name, sizeof name, "{}DisplayName", proven_arg_cstr(rp_cs(app->id)));
        ap[a].loc_display = loc_text(&loc, name, display, app->display_by_lang, app->display_by_lang_count, app->pos, d);
        (void)proven_fmt_to(name, sizeof name, "{}Description", proven_arg_cstr(rp_cs(app->id)));
        ap[a].loc_description = loc_text(&loc, name, app->description.ptr ? rp_cs(app->description) : display, app->description_by_lang,
                                         app->description_by_lang_count, app->pos, d);
    }
    if (loc.full) DERR(top, "RP1606", "too many localized texts and logo scales for resources.pri");
    // RFC-0019: in a bundle, other languages' texts go into resource packages.
    bool split = opt->langpacks && !ir->msix_no_langpacks && loc.nlangs > 0;
    if (loc.n && d->errors == errors) {
        item_t *it = &items[n++];
        (void)proven_fmt_to(it->path, sizeof it->path, "resources.pri");
        it->pos = top;
        if (rp_pri_write_part(alloc, rp_cs(ir->msix_identity_name), loc.default_lang, loc.c, loc.n, split ? "" : NULL, &it->data, &it->data_len) !=
            PROVEN_OK) {
            DERR(top, "RP1606", "cannot write resources.pri");
        }
    }
    if (split && d->errors == errors) {
        rp_msix_langpack_t *lp = rp_mem_alloc(alloc, loc.nlangs, sizeof *lp);
        if (lp == NULL) DERR(top, "RP1606", "out of memory");
        size_t nlp = 0;
        for (size_t k = 0; lp && k < loc.nlangs; ++k) {
            uint8_t *pri = NULL;
            size_t pl = 0;
            rp_msix_langpack_t *p = &lp[nlp];
            (void)proven_fmt_to(p->language, sizeof p->language, "{}", proven_arg_cstr(loc.langs[k]));
            const char *disp = loc.pkg_display ? "ms-resource:PackageDisplayName" : rp_cs(ir->msix_display.ptr ? ir->msix_display : ir->name);
            const char *pub = loc.pub_display ? "ms-resource:PublisherDisplayName" : rp_cs(ir->msix_publisher_display.ptr ? ir->msix_publisher_display : ir->manufacturer);
            if (rp_pri_write_part(alloc, rp_cs(ir->msix_identity_name), loc.default_lang, loc.c, loc.n, loc.langs[k], &pri, &pl) != PROVEN_OK ||
                langpack(alloc, ir, opt, loc.langs[k], disp, pub, store_logo, pri, pl, &p->data, &p->len) != PROVEN_OK) {
                DERR(top, "RP1606", "cannot write the resource package of {}", proven_arg_cstr(loc.langs[k]));
            } else {
                ++nlp;
            }
            rp_mem_free(alloc, pri);
        }
        *opt->langpacks = lp;
        *opt->nlangpacks = nlp;
    }
    // [registry] values: Registry.dat and User.dat.
    rp_regf_t *machine = rp_regf_new(alloc), *user = rp_regf_new(alloc);
    bool used_m = false, used_u = false;
    if (machine == NULL || user == NULL) DERR(top, "RP1612", "out of memory");
    for (size_t i = 0; machine && user && i < ir->registry_count; ++i) {
        if (!ir->registries[i].msi_only) (void)add_registry(alloc, &ir->registries[i], machine, user, &used_m, &used_u, d);
    }
    for (size_t k = 0; k < ir->merge_count; ++k) {
        for (size_t i = 0; i < mods[k].reg_count; ++i) (void)add_registry(alloc, &mods[k].regs[i], machine, user, &used_m, &used_u, d);
    }
    // [menu.*]: what rubrapack's menu DLL reads (src/menu/rubrapack_menu.c), in the package's own
    // registry; "%PKG%" stands for the package's folder there.
    if (machine && item_path(items, n, PROVEN_LIT("RpMenuDll"))) {
        for (size_t k = 0; k < ir->menu_count; ++k) {
            const rp_ir_menu_t *x = &ir->menus[k];
            const rp_ir_menu_t *up = NULL;
            for (size_t j = 0; x->parent.ptr && j < ir->menu_count; ++j) {
                if (RP_EQ(ir->menus[j].id, x->parent)) up = &ir->menus[j];
            }
            const rp_ir_menu_t *top = up ? up : x;
            if (!top->windows11 || top->clsid.ptr == NULL) continue;
            char key[400], val[2400], text[8192];
            static const char *const multi[] = { "each", "one", "single" };
            (void)proven_fmt_to(key, sizeof key, "REGISTRY\\MACHINE\\SOFTWARE\\rubrapack\\Menu\\{}{}{}", proven_arg_cstr(rp_cs(top->clsid)), proven_arg_cstr(up ? "\\" : ""), proven_arg_cstr(up ? rp_cs(x->id) : ""));
            rp_buf_t data = rp_buf_new(alloc, 1u << 20);
#define MENU_SZ(name, value)                                                                                    \
    do {                                                                                                        \
        data.len = 0;                                                                                           \
        if (utf16z(&data, rp_cs(RP_V(value))) && rp_regf_set(machine, key, (name), 1, data.data, data.len) == PROVEN_OK) used_m = true; \
        else DERR(x->pos, "RP1612", "[menu.{}]: its values cannot go into the package's registry", proven_arg_cstr(rp_cs(x->id))); \
    } while (0)
            if (x->text.ptr) MENU_SZ("Text", x->text);
            for (size_t w = 0; w < x->text_by_lang_count; ++w) {
                bool en = RP_EQ(x->text_by_lang[w].lang, "en");
                if (en || (x->text.ptr == NULL && w == 0)) MENU_SZ("Text", x->text_by_lang[w].text);
                if (!en) {
                    (void)proven_fmt_to(val, sizeof val, "Text.{}", proven_arg_cstr(rp_cs(x->text_by_lang[w].lang)));
                    MENU_SZ(val, x->text_by_lang[w].text);
                }
            }
            const char *icon = item_path(items, n, x->icon_file.ptr ? x->icon_file : x->target_file);
            if (icon) {
                (void)proven_fmt_to(val, sizeof val, "%PKG%\\{}{}", proven_arg_cstr(icon), proven_arg_cstr(x->icon_file.ptr ? "" : ",0"));
                MENU_SZ("Icon", val);
            }
            const char *prog = item_path(items, n, x->target_file);
            if (x->target_file.ptr == NULL) {
                data.len = 0;
                for (size_t j = 0; j < ir->menu_count; ++j) {
                    if (ir->menus[j].parent.ptr && RP_EQ(ir->menus[j].parent, x->id)) (void)utf16z(&data, rp_cs(ir->menus[j].id));
                }
                rp_buf_u16le(&data, 0);
                if (data.err == PROVEN_OK && rp_regf_set(machine, key, "Items", 7, data.data, data.len) == PROVEN_OK) used_m = true;
            } else if (prog == NULL) {
                DERR(x->pos, "RP1612", "[menu.{}]: its program is not in the MSIX (msi-only?)", proven_arg_cstr(rp_cs(x->id)));
            } else {
                (void)proven_fmt_to(val, sizeof val, "%PKG%\\{}", proven_arg_cstr(prog));
                MENU_SZ("Command", val);
                if (!literal(x->args.ptr ? rp_cs(x->args) : "\"%1\"", text, sizeof text)) {
                    DERR(x->pos, "RP1612", "[menu.{}]: args has a part Windows Installer fills in at install time ([...]); an MSIX holds fixed text only", proven_arg_cstr(rp_cs(x->id)));
                } else {
                    MENU_SZ("Args", text);
                }
                MENU_SZ("Multi", multi[x->multi]);
                if (x->list.ptr) {
                    if (!literal(rp_cs(x->list), text, sizeof text)) {
                        DERR(x->pos, "RP1612", "[menu.{}]: list has a part Windows Installer fills in at install time ([...]); an MSIX holds fixed text only", proven_arg_cstr(rp_cs(x->id)));
                    } else {
                        MENU_SZ("List", text);
                    }
                }
            }
            if (x->hide_when.ptr) MENU_SZ("HideWhen", x->hide_when);
#undef MENU_SZ
            rp_buf_free(&data);
        }
    }
    for (size_t k = 0; k < ir->merge_count; ++k) {
        for (size_t i = 0; i < mods[k].reg_count; ++i) mods[k].regs[i].id = RP_NONE;     // not owned
        rp_msix_module_free(alloc, &mods[k]);
    }
    rp_mem_free(alloc, mods);
    mods = NULL;
    for (int h = 0; h < 2; ++h) {
        rp_regf_t *hive = h ? user : machine;
        if (!(h ? used_u : used_m) || d->errors != errors) continue;
        item_t *it = &items[n++];
        (void)proven_fmt_to(it->path, sizeof it->path, "{}", proven_arg_cstr(h ? "User.dat" : "Registry.dat"));
        it->pos = top;
        if (rp_regf_write(hive, &it->data, &it->data_len) != PROVEN_OK) DERR(top, "RP1612", "cannot write {}", proven_arg_cstr(it->path));
    }
    rp_regf_free(machine);
    rp_regf_free(user);
    // [env.*] (RFC-0019): every application starts through rubrapack's launcher, which gives its
    // processes the variables (an MSIX cannot change the machine's environment).
    size_t nenv = 0;
    for (size_t i = 0; i < ir->env_count; ++i) nenv += !ir->envs[i].msi_only;
    if (nenv && d->errors == errors) {
        rp_buf_t lt = rp_buf_new(alloc, 1u << 20);
        for (size_t a = 0; a < ir->msix_app_count; ++a) {
            const rp_ir_msix_app_t *app = &ir->msix_apps[a];
            rp_buf_puts(&lt, "app ");
            rp_buf_putv(&lt, app->id);
            rp_buf_puts(&lt, "\r\ntarget ");
            rp_buf_puts(&lt, ap[a].exe);
            rp_buf_puts(&lt, "\r\n");
            for (size_t i = 0; i < ir->env_count; ++i) {
                const rp_ir_env_t *e = &ir->envs[i];
                if (e->msi_only) continue;
                if (a == 0 && e->when.ptr) DERR(e->pos, "RP1612", "[env.{}]: an MSIX sets all its variables (when); use msi-only = true", proven_arg_cstr(rp_cs(e->id)));
                rp_buf_puts(&lt, e->mode == 0 ? "set " : e->mode == 1 ? "append " : "prepend ");
                rp_buf_putv(&lt, e->name);
                rp_buf_byte(&lt, '=');
                if (!env_value(ir, root, e->value.ptr ? rp_cs(e->value) : "", &lt) && a == 0) {
                    DERR(e->pos, "RP1612", "[env.{}]: its value names a place an MSIX cannot give (a folder outside the package that "
                         "is not a Windows folder, or an install-time part); use msi-only = true", proven_arg_cstr(rp_cs(e->id)));
                }
                rp_buf_puts(&lt, "\r\n");
            }
            // The launcher of the program's own kind: a console program shares its console.
            const item_t *x = NULL;
            for (size_t i = 0; i < n && !x; ++i) {
                if (items[i].file_id && strcmp(items[i].path, ap[a].exe) == 0) x = &items[i];
            }
            uint8_t *exe = NULL;
            size_t exe_len = 0;
            rp_pe_info_t pi = { 0 };
            if (x && x->source && rp_pal_read_file(alloc, x->source, 1u << 30, &exe, &exe_len) == PROVEN_OK) (void)rp_pe_read(exe, exe_len, &pi);
            rp_mem_free(alloc, exe);
            bool console = pi.subsystem == 3;
            const unsigned char *bin = ir->arch == RP_ARCH_X64 ? (console ? rp_launchc_x64 : rp_launch_x64)
                                     : ir->arch == RP_ARCH_X86 ? (console ? rp_launchc_x86 : rp_launch_x86)
                                                               : (console ? rp_launchc_arm64 : rp_launch_arm64);
            size_t bin_len = ir->arch == RP_ARCH_X64 ? (console ? rp_launchc_x64_len : rp_launch_x64_len)
                           : ir->arch == RP_ARCH_X86 ? (console ? rp_launchc_x86_len : rp_launch_x86_len)
                                                     : (console ? rp_launchc_arm64_len : rp_launch_arm64_len);
            item_t *it = &items[n++];
            (void)proven_fmt_to(it->path, sizeof it->path, "{}", proven_arg_cstr(ap[a].start));
            it->pos = app->pos;
            it->data = rp_mem_alloc(alloc, bin_len ? bin_len : 1, 1);
            if (it->data == NULL) {
                DERR(top, "RP1612", "out of memory");
                break;
            }
            memcpy(it->data, bin, bin_len);
            it->data_len = bin_len;
        }
        item_t *it = &items[n++];
        (void)proven_fmt_to(it->path, sizeof it->path, "rubrapack\\launch.txt");
        it->pos = top;
        if (rp_buf_take(&lt, &it->data, &it->data_len) != PROVEN_OK) DERR(top, "RP1612", "out of memory");
    }
    // Two paths that Windows would take for one (letters compared without case): sorted that way,
    // they sit together; each pair is reported in the order of the items.
    same_paths(alloc, items, n, d, top);
    rp_buf_t *ext = rp_mem_alloc(alloc, ir->msix_app_count + 1, sizeof *ext);    // + package level
    unsigned ns = 0;
    if (ext == NULL) {
        for (size_t i = 0; i < n; ++i) rp_mem_free(alloc, items[i].data);
        rp_mem_free(alloc, items);
        rp_mem_free(alloc, ap);
        loc_free(&loc);
        rp_mem_free(alloc, locp);
        return PROVEN_ERR_NOMEM;
    }
    for (size_t a = 0; a <= ir->msix_app_count; ++a) ext[a] = rp_buf_new(alloc, 1u << 20);
    if (d->errors == errors) build_extensions(ir, items, n, ap, ext, &ns, d);
    if (ir->msix_main.ptr) ns |= ir->msix_main_publisher.ptr || ir->msix_modification ? NS_UAP4 : NS_UAP3;     // RFC-0019
    if (ir->msix_modification) ns |= NS_RESCAP6;
    if (ir->msix_external) ns |= NS_UAP10 | CAP_UNVIRTUALIZED;     // RFC-0031 B20: Windows' own template has both
    if (ir->msix_framework && (ns & (CAP_SERVICES | CAP_SYSTEM_SERVICES))) {
        DERR(ir->msix_pos, "RP1617", "a framework package has no applications, capabilities or dependencies of its own ({})", proven_arg_cstr("[service]"));
    }
    // RFC-0018: the capabilities the source names, and write virtualization turned off.
    for (size_t k = 0; k < ir->msix_cap_count; ++k) {
        const char *c = ir->msix_caps[k];
        int kind = capability_kind(c);
        if (strcmp(c, "runFullTrust") == 0) continue;           // every package has it
        if (kind < 0) {
            DERR(ir->msix_caps_pos, "RP1616", "capability '{}' is not one rubrapack knows (the manual lists them)", proven_arg_cstr(c));
            continue;
        }
        if (kind == C_UAP3) ns |= NS_UAP3;
        if (kind == C_UAP6) ns |= NS_UAP6;
        if (kind == C_UAP7) ns |= NS_UAP7;
        if (kind == C_UAP6 && min_build(ir) < 17763) DERR(ir->msix_caps_pos, "RP1614", "capability '{}' needs Windows build 17763 or later", proven_arg_cstr(c));
        if (kind == C_UAP7 && min_build(ir) < 17763) DERR(ir->msix_caps_pos, "RP1614", "capability '{}' needs Windows build 17763 or later", proven_arg_cstr(c));
    }
    if (ir->msix_no_fs_virt || ir->msix_no_reg_virt) {
        ns |= NS_DESKTOP6 | CAP_UNVIRTUALIZED;
        if (min_build(ir) < 18362) {
            DERR(ir->msix_pos, "RP1614", "file-system-virtualization and registry-virtualization = false need Windows build 18362 or "
                 "later: set [msix] min-version = \"10.0.18362.0\"");
        }
    }
    for (size_t a = 0; a <= ir->msix_app_count; ++a) {
        if (ext[a].err != PROVEN_OK) DERR(top, "RP1613", "out of memory");
    }
    proven_err_t err = d->errors != errors ? PROVEN_ERR_INVALID_FORMAT : PROVEN_OK;
    // RFC-0031 B20: with an external location the program's own installer puts its files, copies,
    // INI files and registry values in place; the package keeps only what the manifest names of its
    // own - the logos (Assets\, given or default) and resources.pri.
    if (ir->msix_external) {
        size_t kept = 0;
        for (size_t i = 0; i < n; ++i) {
            if (strncmp(items[i].path, "Assets\\", 7) == 0 || strcmp(items[i].path, "resources.pri") == 0) {
                items[kept++] = items[i];
            } else {
                rp_mem_free(alloc, items[i].data);
            }
        }
        n = kept;
    }

    // The archive: payload, manifest, block map, content types (Windows' order).
    rp_zip_writer_t z;
    rp_zip_begin(&z, alloc, (size_t)1 << 40);
    rp_buf_t bm = rp_buf_new(alloc, (size_t)1 << 30), man = rp_buf_new(alloc, 1u << 20), ct = rp_buf_new(alloc, 1u << 20);
    rp_buf_puts(&bm, "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"no\"?><BlockMap "
                     "xmlns=\"http://schemas.microsoft.com/appx/2010/blockmap\" xmlns:b4=\"http://schemas.microsoft.com/appx/2021/blockmap\" "
                     "IgnorableNamespaces=\"b4\" HashMethod=\"http://www.w3.org/2001/04/xmlenc#sha256\">");
    // The payload in batches: up to 64 files or 64 MiB read, deflated on `jobs` threads, added in order.
    size_t jobs = opt->jobs ? opt->jobs : rp_pal_cpu_count();
    if (jobs > 64) jobs = 64;
    payload_t *batch = rp_mem_alloc(alloc, 64, sizeof *batch);
    if (batch == NULL) err = PROVEN_ERR_NOMEM;
    for (size_t i0 = 0; i0 < n && err == PROVEN_OK;) {
        size_t nb = 0, bytes = 0;
        while (i0 + nb < n && nb < 64 && bytes < ((size_t)64 << 20)) {
            const item_t *it = &items[i0 + nb];
            uint8_t *data = it->data;
            size_t dl = it->data_len;
            if (it->source) {
                err = rp_pal_read_file(alloc, it->source, (size_t)1 << 32, &data, &dl);
                if (err != PROVEN_OK) {
                    DERR(it->pos, "RP1507", "cannot read '{}'", proven_arg_cstr(it->source));
                    break;
                }
            }
            batch[nb++] = (payload_t){ .data = data, .n = dl, .deflate = !opt->store && !already_compressed(extension(it->path)) };
            bytes += dl;
        }
        if (err == PROVEN_OK) err = prepare_batch(alloc, batch, nb, jobs);
        for (size_t k = 0; k < nb; ++k) {
            if (err == PROVEN_OK) err = commit(&z, &bm, items[i0 + k].path, NULL, &batch[k]);
            payload_free(&batch[k]);                       // (empty when it was not prepared)
            if (items[i0 + k].source) rp_mem_free(alloc, (void *)(uintptr_t)batch[k].data);
        }
        i0 += nb;
    }
    rp_mem_free(alloc, batch);
    if (err == PROVEN_OK) {
        manifest(&man, ir, opt, ap, ext, ns, &loc, store_logo);
        err = man.err;
    }
    if (err == PROVEN_OK) err = add_payload(alloc, &z, &bm, "AppxManifest.xml", NULL, man.data, man.len, true);
    rp_buf_puts(&bm, "</BlockMap>");
    if (err == PROVEN_OK) err = bm.err;
    if (err == PROVEN_OK) err = add_payload(alloc, &z, NULL, "AppxBlockMap.xml", NULL, bm.data, bm.len, true);
    content_types(&ct, items, n);
    if (err == PROVEN_OK) err = ct.err;
    if (err == PROVEN_OK) err = add_payload(alloc, &z, NULL, "[Content_Types].xml", "[Content_Types].xml", ct.data, ct.len, true);
    if (err == PROVEN_OK) err = z.out.err;
    if (err == PROVEN_OK) err = rp_zip_finish(&z, out, len);
    else rp_zip_abort(&z);
    rp_buf_free(&bm);
    rp_buf_free(&man);
    rp_buf_free(&ct);
    loc_free(&loc);
    rp_mem_free(alloc, locp);
#undef loc
    for (size_t i = 0; i < n; ++i) rp_mem_free(alloc, items[i].data);
    rp_mem_free(alloc, items);
    rp_mem_free(alloc, ap);
    for (size_t a = 0; a <= ir->msix_app_count; ++a) rp_buf_free(&ext[a]);
    rp_mem_free(alloc, ext);
    return err;
}

// ---- reading --------------------------------------------------------------------------------------
//
// A minimal reader for the block map (RFC-0001 F11: rubrapack's own, for this one schema): elements
// and attributes in double quotes, the five XML entities and numeric character references.

typedef struct {
    const char *p, *end;
} xr_t;

// The next start tag named `name` (with or without a prefix match on the local name), from x->p.
// On success x->p is just after the name; *self_closing tells whether it ends in "/>".
static bool next_tag(xr_t *x, const char *name, const char **tag_end) {
    size_t nl = strlen(name);
    for (const char *q = x->p; q + 1 + nl < x->end; ++q) {
        if (q[0] == '<' && memcmp(q + 1, name, nl) == 0 && (q[1 + nl] == ' ' || q[1 + nl] == '/' || q[1 + nl] == '>' || q[1 + nl] == '\r' || q[1 + nl] == '\n' || q[1 + nl] == '\t')) {
            const char *e = memchr(q, '>', (size_t)(x->end - q));
            if (e == NULL) return false;
            x->p = q + 1 + nl;
            *tag_end = e;
            return true;
        }
    }
    return false;
}

// The value of attribute `name` between x->p and tag_end, decoded into out (NUL-terminated).
static bool attr_value(const char *from, const char *tag_end, const char *name, char *out, size_t cap) {
    size_t nl = strlen(name);
    for (const char *q = from; q + nl + 2 < tag_end; ++q) {
        if ((q[-1] == ' ' || q[-1] == '\t' || q[-1] == '\r' || q[-1] == '\n') && memcmp(q, name, nl) == 0 && q[nl] == '=' && q[nl + 1] == '"') {
            const char *v = q + nl + 2, *ve = memchr(v, '"', (size_t)(tag_end - v));
            if (ve == NULL) return false;
            size_t o = 0;
            for (const char *c = v; c < ve;) {
                if (o + 5 >= cap) return false;
                if (*c != '&') {
                    out[o++] = *c++;
                    continue;
                }
                const char *semi = memchr(c, ';', (size_t)(ve - c));
                if (semi == NULL || semi - c > 10) return false;
                size_t el = (size_t)(semi - c - 1);
                const char *ent = c + 1;
                unsigned long cp = 0;
                if (el == 3 && memcmp(ent, "amp", 3) == 0) cp = '&';
                else if (el == 2 && memcmp(ent, "lt", 2) == 0) cp = '<';
                else if (el == 2 && memcmp(ent, "gt", 2) == 0) cp = '>';
                else if (el == 4 && memcmp(ent, "quot", 4) == 0) cp = '"';
                else if (el == 4 && memcmp(ent, "apos", 4) == 0) cp = '\'';
                else if (el >= 2 && ent[0] == '#') {
                    bool hexa = ent[1] == 'x';
                    for (const char *d = ent + 1 + hexa; d < semi; ++d) {
                        int dv = *d >= '0' && *d <= '9' ? *d - '0' : hexa && (*d | 32) >= 'a' && (*d | 32) <= 'f' ? (*d | 32) - 'a' + 10 : -1;
                        if (dv < 0 || cp > 0x10FFFF) return false;
                        cp = cp * (hexa ? 16 : 10) + (unsigned long)dv;
                    }
                } else {
                    return false;
                }
                if (cp == 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) return false;
                if (cp < 0x80) out[o++] = (char)cp;
                else if (cp < 0x800) out[o++] = (char)(0xC0 | cp >> 6), out[o++] = (char)(0x80 | (cp & 63));
                else if (cp < 0x10000) out[o++] = (char)(0xE0 | cp >> 12), out[o++] = (char)(0x80 | (cp >> 6 & 63)), out[o++] = (char)(0x80 | (cp & 63));
                else out[o++] = (char)(0xF0 | cp >> 18), out[o++] = (char)(0x80 | (cp >> 12 & 63)), out[o++] = (char)(0x80 | (cp >> 6 & 63)), out[o++] = (char)(0x80 | (cp & 63));
                c = semi + 1;
            }
            out[o] = 0;
            return true;
        }
    }
    return false;
}

static bool parse_u64(const char *s, uint64_t *v) {
    *v = 0;
    if (*s == 0) return false;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9' || *v > (UINT64_MAX - 9) / 10) return false;
        *v = *v * 10 + (uint64_t)(*s - '0');
    }
    return true;
}

// Percent-decoded ZIP name with '\' for '/', compared with a block map name.
static bool zip_name_is(const char *zip, const char *bm) {
    for (; *zip; ++bm) {
        unsigned ch;
        if (zip[0] == '%') {
            int h = zip[1] >= '0' && zip[1] <= '9' ? zip[1] - '0' : (zip[1] | 32) >= 'a' && (zip[1] | 32) <= 'f' ? (zip[1] | 32) - 'a' + 10 : -1;
            int l = h < 0 ? -1 : zip[2] >= '0' && zip[2] <= '9' ? zip[2] - '0' : (zip[2] | 32) >= 'a' && (zip[2] | 32) <= 'f' ? (zip[2] | 32) - 'a' + 10 : -1;
            if (l < 0) return false;
            ch = (unsigned)(h * 16 + l);
            zip += 3;
        } else {
            ch = *zip == '/' ? '\\' : (unsigned char)*zip;
            ++zip;
        }
        if ((unsigned char)*bm != ch) return false;
    }
    return *bm == 0;
}

// A ZIP entry's name as the block map writes it (%XX decoded, '/' as '\\'), NUL-terminated in
// `out` (at least strlen(zip) + 1 bytes): what zip_name_is compares. False for a malformed %XX.
static bool zip_name_to_bm(const char *zip, char *out) {
    for (; *zip; ++out) {
        if (zip[0] == '%') {
            int h = zip[1] >= '0' && zip[1] <= '9' ? zip[1] - '0' : (zip[1] | 32) >= 'a' && (zip[1] | 32) <= 'f' ? (zip[1] | 32) - 'a' + 10 : -1;
            int l = h < 0 ? -1 : zip[2] >= '0' && zip[2] <= '9' ? zip[2] - '0' : (zip[2] | 32) >= 'a' && (zip[2] | 32) <= 'f' ? (zip[2] | 32) - 'a' + 10 : -1;
            if (l < 0 || h * 16 + l == 0) return false;     // %00 names nothing a block map can hold
            *out = (char)(h * 16 + l);
            zip += 3;
        } else {
            *out = *zip == '/' ? '\\' : *zip;
            ++zip;
        }
    }
    *out = 0;
    return true;
}

// Decodes padded base64 of exactly `n` bytes (at most 64: a digest).
static bool unbase64(const char *s, uint8_t *out, size_t n) {
    size_t sl = strlen(s);
    uint8_t t[66];
    proven_size_t w = 0;
    if (n > 64 || sl != (n + 2) / 3 * 4) return false;
    if (proven_base64_decode((proven_mem_view_t){ (const proven_byte_t *)s, sl }, t, sizeof t, &w) != PROVEN_OK || w != n) return false;
    memcpy(out, t, n);
    return true;
}

void rp_msix_files_free(proven_allocator_t alloc, rp_msix_file_t *files, size_t count) {
    for (size_t i = 0; files && i < count; ++i) {
        rp_mem_free(alloc, files[i].name);
        rp_mem_free(alloc, files[i].data);
    }
    rp_mem_free(alloc, files);
}

// A block map name: '\\'-separated parts, none empty, "." or "..".
static bool package_path_ok(const char *name) {
    for (const char *p = name;;) {
        const char *e = strchr(p, '\\');
        size_t n = e ? (size_t)(e - p) : strlen(p);
        if (n == 0 || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) return false;
        if (e == NULL) return true;
        p = e + 1;
    }
}

static int by_text(const void *a, const void *b) { return strcmp(*(char *const *)a, *(char *const *)b); }

// PROVEN_ERR_EXISTS when two of the files have names Windows takes for one.
static proven_err_t no_twins(proven_allocator_t alloc, const rp_msix_file_t *f, size_t n) {
    char **folded = rp_mem_alloc(alloc, n ? n : 1, sizeof *folded);
    if (folded == NULL) return PROVEN_ERR_NOMEM;
    proven_err_t err = PROVEN_OK;
    size_t k = 0;
    for (; k < n && err == PROVEN_OK; ++k) err = rp_name_fold(alloc, f[k].name, &folded[k]);
    if (err != PROVEN_OK) --k;
    if (err == PROVEN_OK) {
        rp_sort(folded, n, sizeof *folded, by_text);
        for (size_t i = 1; i < n && err == PROVEN_OK; ++i) {
            if (strcmp(folded[i - 1], folded[i]) == 0) err = PROVEN_ERR_EXISTS;
        }
    }
    for (size_t i = 0; i < k; ++i) rp_mem_free(alloc, folded[i]);
    rp_mem_free(alloc, folded);
    return err;
}

#define BAD(msg) do { *why = (msg); err = PROVEN_ERR_INVALID_FORMAT; goto out; } while (0)

static proven_err_t open_archive(proven_allocator_t alloc, const uint8_t *pkg, size_t len, const rp_limits_t *lim, bool allow_bundle,
                                 rp_msix_file_t **files, size_t *count, uint8_t **manifest, size_t *manifest_len, const char **why);

// What a package's manifest says of it (the first Identity; every Resource and TargetDeviceFamily).
typedef struct {
    char name[256], publisher[8400], version[64], arch[16];
} identity_t;

static bool read_identity(const char *m, size_t ml, identity_t *id) {
    return rp_xml_attr(m, ml, "Identity", "Name", id->name, sizeof id->name) &&
           rp_xml_attr(m, ml, "Identity", "Publisher", id->publisher, sizeof id->publisher) &&
           rp_xml_attr(m, ml, "Identity", "Version", id->version, sizeof id->version);
}

static proven_err_t bundle_packages(proven_allocator_t alloc, const uint8_t *pkg, const rp_limits_t *lim, const rp_zip_entry_t *e,
                                    size_t ne, bool *used, const char *man, size_t ml, rp_msix_file_t *f, size_t *nf, const char **why) {
    proven_err_t err = PROVEN_OK;
    identity_t bid;
    char archs[64][16];
    size_t narch = 0;
    if (!read_identity(man, ml, &bid)) {
        *why = TR_N("the bundle manifest has no Identity Name, Publisher and Version");
        return PROVEN_ERR_INVALID_FORMAT;
    }
    xr_t x = { man, man + ml };
    const char *te;
    while (next_tag(&x, "Package", &te)) {
        char type[32], ver[64], arch[16], file[1024], off_s[32], size_s[32];
        uint64_t off = 0, size = 0;
        const char *from = x.p - 1;
        x.p = te;
        // RFC-0031 B23: in a flat bundle a Package names a file beside the bundle (no Offset, no Size).
        bool outside = attr_value(from, te, "FileName", file, sizeof file) && !attr_value(from, te, "Offset", off_s, sizeof off_s) &&
                       !attr_value(from, te, "Size", size_s, sizeof size_s);
        if (!outside && (!attr_value(from, te, "FileName", file, sizeof file) || !attr_value(from, te, "Offset", off_s, sizeof off_s) ||
            !attr_value(from, te, "Size", size_s, sizeof size_s) || !parse_u64(off_s, &off) || !parse_u64(size_s, &size))) {
            *why = TR_N("a Package of the bundle manifest without FileName, Offset or Size");
            return PROVEN_ERR_INVALID_FORMAT;
        }
        if (!attr_value(from, te, "Type", type, sizeof type)) (void)proven_fmt_to(type, sizeof type, "application");
        // RFC-0019: a resource package (a language's resources) has a ResourceId instead of an architecture.
        bool resource = strcmp(type, "resource") == 0;
        if (!resource && strcmp(type, "application") != 0) {
            *why = TR_N("a Package of the bundle manifest of an unknown Type");
            return PROVEN_ERR_INVALID_FORMAT;
        }
        char rid[64] = "";
        if (!attr_value(from, te, "Version", ver, sizeof ver) ||
            (resource ? !attr_value(from, te, "ResourceId", rid, sizeof rid) : !attr_value(from, te, "Architecture", arch, sizeof arch))) {
            *why = resource ? "a resource Package of the bundle manifest without Version or ResourceId"
                            : "a Package of the bundle manifest without Version or Architecture";
            return PROVEN_ERR_INVALID_FORMAT;
        }
        if (resource) (void)proven_fmt_to(arch, sizeof arch, "~{}", proven_arg_cstr_n(rid, 14));   // kept apart from the architectures below
        if (outside) {
            for (size_t i = 0; i < narch; ++i) {
                if (strcmp(archs[i], arch) == 0) {
                    *why = "two packages of one architecture in the bundle";
                    return PROVEN_ERR_INVALID_FORMAT;
                }
            }
            if (narch == sizeof archs / sizeof archs[0]) {
                *why = TR_N("too many packages in the bundle");
                return PROVEN_ERR_INVALID_FORMAT;
            }
            (void)proven_fmt_to(archs[narch++], sizeof archs[0], "{}", proven_arg_cstr(arch));
            continue;
        }
        size_t k = SIZE_MAX;
        for (size_t i = 0; i < ne && k == SIZE_MAX; ++i) {
            if (!used[i] && zip_name_is(e[i].name, file)) k = i;
        }
        if (k == SIZE_MAX) {
            *why = TR_N("a package named in the bundle manifest is not in the bundle");
            return PROVEN_ERR_INVALID_FORMAT;
        }
        if (e[k].method != 0 || e[k].data_off != off || e[k].size != size) {
            *why = TR_N("a package's Offset or Size in the bundle manifest does not match where it lies (or it is compressed)");
            return PROVEN_ERR_INVALID_FORMAT;
        }
        for (size_t i = 0; i < narch; ++i) {
            if (strcmp(archs[i], arch) == 0) {
                *why = resource ? "two resource packages of one ResourceId in the bundle" : "two packages of one architecture in the bundle";
                return PROVEN_ERR_INVALID_FORMAT;
            }
        }
        if (narch == sizeof archs / sizeof archs[0]) {
            *why = TR_N("too many packages in the bundle");
            return PROVEN_ERR_INVALID_FORMAT;
        }
        (void)proven_fmt_to(archs[narch++], sizeof archs[0], "{}", proven_arg_cstr(arch));
        used[k] = true;
        // The package itself, as a package; its identity must be the one the bundle states.
        rp_msix_file_t *inner = NULL;
        size_t ni = 0, iml = 0;
        uint8_t *im = NULL;
        const char *iwhy = NULL;
        err = open_archive(alloc, pkg + off, (size_t)size, lim, false, &inner, &ni, &im, &iml, &iwhy);
        identity_t pid;
        bool bad_id = false;
        if (err == PROVEN_OK && resource) {
            char prid[64];
            bad_id = !read_identity((const char *)im, iml, &pid) || !rp_xml_attr((const char *)im, iml, "Identity", "ResourceId", prid, sizeof prid) ||
                     strcmp(pid.name, bid.name) != 0 || strcmp(pid.publisher, bid.publisher) != 0 || strcmp(pid.version, ver) != 0 ||
                     strcmp(prid, rid) != 0;
        } else if (err == PROVEN_OK) {
            bad_id = !read_identity((const char *)im, iml, &pid) ||
                     !rp_xml_attr((const char *)im, iml, "Identity", "ProcessorArchitecture", pid.arch, sizeof pid.arch) ||
                     strcmp(pid.name, bid.name) != 0 || strcmp(pid.publisher, bid.publisher) != 0 || strcmp(pid.version, ver) != 0 ||
                     strcmp(pid.arch, arch) != 0;
        }
        rp_msix_files_free(alloc, inner, ni);
        rp_mem_free(alloc, im);
        if (err != PROVEN_OK) {
            *why = err == PROVEN_ERR_NOMEM ? "out of memory" : iwhy && strcmp(iwhy, "a bundle inside a bundle") == 0 ? iwhy : "a package in the bundle is not a valid MSIX package";
            return err;
        }
        if (bad_id) {
            *why = TR_N("a package's identity differs from what the bundle manifest says of it");
            return PROVEN_ERR_INVALID_FORMAT;
        }
        rp_msix_file_t *o = &f[(*nf)++];
        o->name = rp_mem_alloc(alloc, strlen(file) + 1, 1);
        o->data = rp_mem_alloc(alloc, (size_t)size ? (size_t)size : 1, 1);
        if (o->name == NULL || o->data == NULL) return PROVEN_ERR_NOMEM;
        strcpy(o->name, file);
        memcpy(o->data, pkg + off, (size_t)size);
        o->size = size;
        o->deflated = false;
    }
    if (narch == 0) {
        *why = TR_N("a bundle without packages");
        return PROVEN_ERR_INVALID_FORMAT;
    }
    return PROVEN_OK;
}

static proven_err_t open_archive(proven_allocator_t alloc, const uint8_t *pkg, size_t len, const rp_limits_t *lim, bool allow_bundle,
                                 rp_msix_file_t **files, size_t *count, uint8_t **manifest, size_t *manifest_len, const char **why) {
    *files = NULL;
    *count = 0;
    *manifest = NULL;
    *manifest_len = 0;
    rp_zip_entry_t *e = NULL;
    size_t ne = 0, nf = 0;
    uint8_t *bm = NULL;
    rp_msix_file_t *f = NULL;
    bool *used = NULL;
    size_t *next = NULL;            // the next entry of the same block-map name (SIZE_MAX: none)
    proven_map_t by_name;           // block-map name -> its first entry (RFC-0035 F6)
    bool named = false;
    proven_err_t err = rp_zip_read(alloc, pkg, len, lim, &e, &ne, why);
    if (err != PROVEN_OK) return err;
    size_t ibm = SIZE_MAX, ict = SIZE_MAX, iman = SIZE_MAX;
    bool bundle = false;
    for (size_t i = 0; i < ne; ++i) {
        if (strcmp(e[i].name, "AppxBlockMap.xml") == 0) ibm = i;
        else if (strcmp(e[i].name, "[Content_Types].xml") == 0) ict = i;
        else if (strcmp(e[i].name, "AppxManifest.xml") == 0) iman = i;
    }
    for (size_t i = 0; i < ne && iman == SIZE_MAX; ++i) {
        if (strcmp(e[i].name, BUNDLE_MANIFEST_ZIP) == 0) iman = i, bundle = true;
    }
    if (bundle && !allow_bundle) BAD("a bundle inside a bundle");
    if (ibm == SIZE_MAX || ict == SIZE_MAX || iman == SIZE_MAX) {
        BAD("not an MSIX package or bundle (AppxBlockMap.xml, the manifest or [Content_Types].xml missing)");
    }
    err = rp_zip_data(alloc, pkg, len, &e[ibm], 64u << 20, &bm, why);
    if (err != PROVEN_OK) goto out;
    xr_t x = { (const char *)bm, (const char *)bm + e[ibm].size };
    const char *te;
    char val[4200];
    if (!next_tag(&x, "BlockMap", &te) || !attr_value(x.p - 1, te, "HashMethod", val, sizeof val)) BAD("the block map has no HashMethod");
    rp_hash_alg_t alg;
    if (strcmp(val, "http://www.w3.org/2001/04/xmlenc#sha256") == 0) alg = RP_HASH_SHA256;
    else if (strcmp(val, "http://www.w3.org/2001/04/xmldsig-more#sha384") == 0) alg = RP_HASH_SHA384;
    else if (strcmp(val, "http://www.w3.org/2001/04/xmlenc#sha512") == 0) alg = RP_HASH_SHA512;
    else BAD("the block map uses a hash rubrapack does not know");
    size_t hl = rp_hash_size(alg);
    rp_budget_t held = rp_budget(lim->max_output);
    f = rp_mem_alloc(alloc, ne ? ne : 1, sizeof *f);
    used = rp_mem_alloc(alloc, ne ? ne : 1, sizeof *used);
    if (f == NULL || used == NULL) {
        err = PROVEN_ERR_NOMEM;
        goto out;
    }
    memset(f, 0, (ne ? ne : 1) * sizeof *f);
    memset(used, 0, (ne ? ne : 1) * sizeof *used);
    // The entries by the name the block map gives them, each name's entries in order, so a File
    // finds its entry in one lookup (it once compared every entry's name: quadratic).
    next = rp_mem_alloc(alloc, ne ? ne : 1, sizeof *next);
    proven_result_map_t made = PROVEN_MAP_INIT_U8_OWNED(alloc, size_t, ne ? ne : 1);
    if (next == NULL || made.err != PROVEN_OK) {
        if (made.err == PROVEN_OK) proven_map_destroy(&made.value);
        err = PROVEN_ERR_NOMEM;
        goto out;
    }
    by_name = made.value;
    named = true;
    for (size_t i = ne; i-- > 0;) {
        next[i] = SIZE_MAX;
        if (i == ibm || i == ict) continue;
        char *bn = rp_mem_alloc(alloc, strlen(e[i].name) + 1, 1);
        if (bn == NULL) {
            err = PROVEN_ERR_NOMEM;
            goto out;
        }
        if (zip_name_to_bm(e[i].name, bn)) {
            proven_u8str_view_t key = proven_u8str_view_from_cstr(bn);
            const size_t *first = PROVEN_MAP_GET_U8_OWNED(&by_name, size_t, key);
            if (first) next[i] = *first;
            if (PROVEN_MAP_SET_U8_OWNED(&by_name, key, size_t, i) != PROVEN_OK) err = PROVEN_ERR_NOMEM;
        }
        rp_mem_free(alloc, bn);
        if (err != PROVEN_OK) goto out;
    }
    for (;;) {
        xr_t fx = x;
        if (!next_tag(&fx, "File", &te)) break;
        x = fx;
        uint64_t size, lfh;
        char sz[32], lf[32];
        if (!attr_value(x.p - 1, te, "Name", val, sizeof val) || !attr_value(x.p - 1, te, "Size", sz, sizeof sz) ||
            !attr_value(x.p - 1, te, "LfhSize", lf, sizeof lf) || !parse_u64(sz, &size) || !parse_u64(lf, &lfh)) {
            BAD("a malformed File in the block map");
        }
        if (nf == ne) BAD("the block map lists more files than the package holds");
        const size_t *first = PROVEN_MAP_GET_U8_OWNED(&by_name, size_t, proven_u8str_view_from_cstr(val));
        size_t k = first ? *first : SIZE_MAX;
        while (k != SIZE_MAX && used[k]) k = next[k];
        if (k == SIZE_MAX) BAD("a file of the block map is not in the package");
        used[k] = true;
        if (e[k].size != size || e[k].lfh_size != lfh) BAD("a file's size or local header size differs from the block map");
        rp_msix_file_t *out_f = &f[nf++];
        out_f->name = rp_mem_alloc(alloc, strlen(val) + 1, 1);
        if (out_f->name == NULL) {
            err = PROVEN_ERR_NOMEM;
            goto out;
        }
        strcpy(out_f->name, val);
        out_f->size = size;
        out_f->deflated = e[k].method == 8;
        // Each file is held in memory until the package is closed: all of them together count
        // against max_output, before any is inflated (RFC-0035 F4).
        if (size > lim->max_output || rp_budget_charge(&held, size) != PROVEN_OK) {
            *why = TR_N("a file larger than allowed");
            err = PROVEN_ERR_OUT_OF_BOUNDS;
            goto out;
        }
        err = rp_zip_data(alloc, pkg, len, &e[k], lim->max_output, &out_f->data, why);
        if (err != PROVEN_OK) goto out;
        // The blocks, up to </File> (or none for a self-closing File).
        const char *file_end = te[-1] == '/' ? te : NULL;
        if (file_end == NULL) {
            for (const char *q = te; q + 7 <= x.end; ++q) {
                if (memcmp(q, "</File>", 7) == 0) {
                    file_end = q;
                    break;
                }
            }
            if (file_end == NULL) BAD("a File without its end in the block map");
        }
        uint64_t nblocks = (size + BLOCK - 1) / BLOCK, csum = 0, seen = 0;
        xr_t bx = { te, file_end };
        const char *be;
        while (next_tag(&bx, "Block", &be)) {
            uint8_t want[RP_HASH_MAX], got[RP_HASH_MAX];
            if (seen == nblocks || !attr_value(bx.p - 1, be, "Hash", val, sizeof val) || !unbase64(val, want, hl)) BAD("a malformed Block in the block map");
            uint64_t off = seen * BLOCK, take = size - off < BLOCK ? size - off : BLOCK;
            rp_hash(alg, out_f->data + off, (size_t)take, got);
            if (memcmp(want, got, hl) != 0) BAD("a block's hash does not match the block map (the package was changed)");
            if (out_f->deflated) {
                uint64_t bs;
                if (!attr_value(bx.p - 1, be, "Size", sz, sizeof sz) || !parse_u64(sz, &bs)) BAD("a deflated file's Block has no Size");
                csum += bs;
            }
            ++seen;
            bx.p = be;
        }
        if (seen != nblocks) BAD("the block map lists the wrong number of blocks for a file");
        if (out_f->deflated && csum + 2 != e[k].csize) BAD("a deflated file's block sizes do not add up to its compressed size");
        x.p = file_end;
    }
    if (!used[iman]) BAD("the manifest is not in the block map");
    // Names Windows refuses (RFC-0009 M1): an empty part, "." or "..", and two files of one name
    // as Windows compares names - each a way to make one package read as two.
    for (size_t i = 0; i < nf; ++i) {
        if (!package_path_ok(f[i].name)) BAD("a file name in the block map is not a package path (an empty part, '.' or '..')");
    }
    err = no_twins(alloc, f, nf);
    if (err == PROVEN_ERR_EXISTS) BAD("two files of the package have one name (Windows compares names without case)");
    if (err != PROVEN_OK) goto out;
    for (size_t i = 0; i < nf; ++i) {
        if (strcmp(f[i].name, bundle ? BUNDLE_MANIFEST : "AppxManifest.xml") == 0) {
            *manifest = rp_mem_alloc(alloc, (size_t)f[i].size + 1, 1);
            if (*manifest == NULL) {
                err = PROVEN_ERR_NOMEM;
                goto out;
            }
            memcpy(*manifest, f[i].data, (size_t)f[i].size);
            (*manifest)[f[i].size] = 0;
            *manifest_len = (size_t)f[i].size;
        }
    }
    // A bundle's packages are outside its block map: its manifest names each one, where it lies
    // and how large it is, and each is a package of its own.
    if (bundle) {
        err = bundle_packages(alloc, pkg, lim, e, ne, used, (const char *)*manifest, *manifest_len, f, &nf, why);
        if (err != PROVEN_OK) goto out;
    }
    // Everything but the footprint files must be in the block map (or, in a bundle, be a package).
    for (size_t i = 0; i < ne; ++i) {
        if (used[i] || i == ibm || i == ict || strcmp(e[i].name, "AppxSignature.p7x") == 0 || strncmp(e[i].name, "AppxMetadata/", 13) == 0) continue;
        BAD(bundle ? "a file of the bundle is neither in its block map nor one of its packages" : "a file of the package is not in the block map");
    }
out:
    if (named) proven_map_destroy(&by_name);
    rp_mem_free(alloc, next);
    rp_mem_free(alloc, bm);
    rp_mem_free(alloc, used);
    rp_zip_entries_free(alloc, e, ne);
    if (err != PROVEN_OK) {
        rp_msix_files_free(alloc, f, nf);
        rp_mem_free(alloc, *manifest);
        *manifest = NULL;
        *manifest_len = 0;
        return err;
    }
    *files = f;
    *count = nf;
    return PROVEN_OK;
}

proven_err_t rp_msix_open(proven_allocator_t alloc, const uint8_t *pkg, size_t len, const rp_limits_t *lim, rp_msix_file_t **files,
                          size_t *count, uint8_t **manifest, size_t *manifest_len, const char **why) {
    return open_archive(alloc, pkg, len, lim, true, files, count, manifest, manifest_len, why);
}

bool rp_xml_attr(const char *xml, size_t len, const char *element, const char *attribute, char *out, size_t cap) {
    xr_t x = { xml, xml + len };
    const char *te;
    return next_tag(&x, element, &te) && attr_value(x.p - 1, te, attribute, out, cap);
}

// ---- bundles (RFC-0010 P8b-2) -------------------------------------------------------------------
//
// As Windows' bundle writer (IAppxBundleWriter) lays one out (docs/research/2026-09-27-p8b2-bundle-oracle.md):
// the packages stored in the order given, AppxMetadata/AppxBundleManifest.xml (each package's
// identity, languages and device families, and where its bytes lie), a block map of the manifest
// alone, [Content_Types].xml. The bundle's version is its packages' version.

// Every `element` of a manifest with its attributes `names`, written as `<prefix... a="v".../>` lines.
static void copy_elements(rp_buf_t *m, const char *man, size_t ml, const char *element, const char *out_name, const char *const *names) {
    xr_t x = { man, man + ml };
    const char *te;
    while (next_tag(&x, element, &te)) {
        const char *from = x.p - 1;
        rp_buf_puts(m, "\t\t\t\t<");
        rp_buf_puts(m, out_name);
        for (size_t i = 0; names[i]; ++i) {
            char v[1024];
            if (attr_value(from, te, names[i], v, sizeof v)) attr(m, names[i], RP_V(v));
        }
        rp_buf_puts(m, "/>\r\n");
        x.p = te;
    }
}

proven_err_t rp_msix_plain_zip(proven_allocator_t alloc, const rp_msix_part_t *parts, size_t n, bool deflate, uint8_t **out,
                               size_t *len) {
    *out = NULL;
    *len = 0;
    rp_zip_writer_t z;
    rp_zip_begin(&z, alloc, (size_t)1 << 33);
    proven_err_t err = PROVEN_OK;
    for (size_t i = 0; i < n && err == PROVEN_OK; ++i) {
        if (parts[i].len >= 0xFFFFFFFFu) {
            err = PROVEN_ERR_INVALID_ARG;
            break;
        }
        uint32_t crc = proven_crc32((proven_mem_view_t){ (const proven_byte_t *)parts[i].data, parts[i].len });
        uint8_t *c = NULL;
        size_t cl = 0;
        if (deflate) err = rp_deflate(alloc, parts[i].data, parts[i].len, 6, &c, &cl);
        if (err == PROVEN_OK) rp_zip_add_plain(&z, parts[i].file_name, deflate ? 8 : 0, deflate ? c : parts[i].data, deflate ? cl : parts[i].len, crc, parts[i].len);
        rp_mem_free(alloc, c);
    }
    if (err == PROVEN_OK) err = z.out.err;
    if (err == PROVEN_OK) return rp_zip_finish(&z, out, len);
    rp_zip_abort(&z);
    return err;
}

static proven_err_t bundle_write(proven_allocator_t alloc, const rp_msix_part_t *parts, size_t n, const rp_limits_t *lim, bool flat,
                                 uint8_t **out, size_t *len, const char **why) {
    enum { MAX_PARTS = 64 };
    *out = NULL;
    *len = 0;
    if (n == 0 || n > MAX_PARTS) {
        *why = n ? "at most 64 packages in a bundle" : "a bundle needs a package";
        return PROVEN_ERR_INVALID_ARG;
    }
    uint8_t *mans[MAX_PARTS] = { 0 };
    size_t mlens[MAX_PARTS] = { 0 };
    identity_t ids[MAX_PARTS];
    char zip_names[MAX_PARTS][1024], rids[MAX_PARTS][64];
    proven_err_t err = PROVEN_OK;
    for (size_t i = 0; i < n && err == PROVEN_OK; ++i) {
        rp_msix_file_t *files = NULL;
        size_t nfiles = 0;
        const char *iwhy = NULL;
        err = open_archive(alloc, parts[i].data, parts[i].len, lim, false, &files, &nfiles, &mans[i], &mlens[i], &iwhy);
        rp_msix_files_free(alloc, files, nfiles);
        if (err != PROVEN_OK) {
            *why = err == PROVEN_ERR_NOMEM ? "out of memory" : "a package for the bundle is not a valid MSIX package";
            break;
        }
        const char *m = (const char *)mans[i];
        const char *ext = extension(parts[i].file_name);
        // RFC-0019: a resource package names a ResourceId instead of an architecture.
        rids[i][0] = '\0';
        bool resource = rp_xml_attr(m, mlens[i], "Identity", "ResourceId", rids[i], sizeof rids[i]);
        if (!read_identity(m, mlens[i], &ids[i]) ||
            (!resource && !rp_xml_attr(m, mlens[i], "Identity", "ProcessorArchitecture", ids[i].arch, sizeof ids[i].arch))) {
            *why = TR_N("a package without Identity Name, Publisher, Version and ProcessorArchitecture (or ResourceId)");
        } else if (i && (strcmp(ids[i].name, ids[0].name) != 0 || strcmp(ids[i].publisher, ids[0].publisher) != 0 || strcmp(ids[i].version, ids[0].version) != 0)) {
            *why = TR_N("the packages of a bundle need the same Name, Publisher and Version");
        } else if (strlen(parts[i].file_name) > 255 || !ext || (!rp_ascii_ieq(ext, "msix") && !rp_ascii_ieq(ext, "appx")) || strpbrk(parts[i].file_name, "/\\")) {
            *why = TR_N("a package's name in the bundle must be a file name ending in .msix or .appx");
        } else {
            part_name(parts[i].file_name, zip_names[i], sizeof zip_names[i]);
            for (size_t k = 0; k < i && !*why; ++k) {
                if (!resource && !rids[k][0] && strcmp(ids[k].arch, ids[i].arch) == 0) *why = TR_N("two packages of one architecture in a bundle");
                else if (resource && strcmp(rids[k], rids[i]) == 0) *why = TR_N("two resource packages of one ResourceId in a bundle");
                else if (rp_ascii_ieq(parts[k].file_name, parts[i].file_name)) *why = TR_N("two packages of one name in a bundle");
            }
        }
        if (*why) err = PROVEN_ERR_INVALID_ARG;
    }
    rp_zip_writer_t z;
    rp_zip_begin(&z, alloc, (size_t)1 << 40);
    rp_buf_t man = rp_buf_new(alloc, 1u << 24), bm = rp_buf_new(alloc, 1u << 20);
    if (err == PROVEN_OK) {
        rp_buf_puts(&man, "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"no\"?>\r\n"
                          "<Bundle xmlns=\"http://schemas.microsoft.com/appx/");
        rp_buf_puts(&man, flat ? "2016" : "2013");     // MakeAppx /fb writes the 2016 schema
        rp_buf_puts(&man, "/bundle\" SchemaVersion=\"5.0\" "
                          "xmlns:b4=\"http://schemas.microsoft.com/appx/2018/bundle\" xmlns:b5=\"http://schemas.microsoft.com/appx/2019/bundle\" "
                          "IgnorableNamespaces=\"b4 b5\">\r\n\t<Identity");
        attr(&man, "Name", RP_V(ids[0].name));
        attr(&man, "Publisher", RP_V(ids[0].publisher));
        attr(&man, "Version", RP_V(ids[0].version));
        rp_buf_puts(&man, "/>\r\n\t<Packages>\r\n");
        static const char *const res[] = { "Language", NULL }, *const tdf[] = { "Name", "MinVersion", "MaxVersionTested", NULL };
        for (size_t i = 0; i < n; ++i) {
            // Stored entries: a local header of 30 bytes and the name, the bytes, a 24-byte ZIP64 descriptor.
            size_t lfh = 0, before = z.out.len;
            if (!flat) rp_zip_add(&z, zip_names[i], 0, parts[i].data, parts[i].len, proven_crc32((proven_mem_view_t){ (const proven_byte_t *)(parts[i].data), parts[i].len }), parts[i].len, &lfh);
            rp_buf_puts(&man, rids[i][0] ? "\t\t<Package Type=\"resource\"" : "\t\t<Package Type=\"application\"");
            attr(&man, "Version", RP_V(ids[i].version));
            if (rids[i][0]) attr(&man, "ResourceId", RP_V(rids[i]));
            else attr(&man, "Architecture", RP_V(ids[i].arch));
            attr(&man, "FileName", RP_V(parts[i].file_name));
            if (!flat) {                // a flat bundle's packages are files of their own
                attr_u64(&man, "Offset", before + lfh);
                attr_u64(&man, "Size", parts[i].len);
            }
            rp_buf_puts(&man, ">\r\n\t\t\t<Resources>\r\n");
            copy_elements(&man, (const char *)mans[i], mlens[i], "Resource", "Resource", res);
            rp_buf_puts(&man, "\t\t\t</Resources>\r\n\t\t\t<b4:Dependencies>\r\n");
            copy_elements(&man, (const char *)mans[i], mlens[i], "TargetDeviceFamily", "b4:TargetDeviceFamily", tdf);
            rp_buf_puts(&man, "\t\t\t</b4:Dependencies>\r\n\t\t</Package>\r\n");
        }
        rp_buf_puts(&man, "\t</Packages>\r\n</Bundle>");
        err = man.err != PROVEN_OK ? man.err : z.out.err;
    }
    if (err == PROVEN_OK) {
        rp_buf_puts(&bm, "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"no\"?>\r\n<BlockMap "
                         "xmlns=\"http://schemas.microsoft.com/appx/2010/blockmap\" xmlns:b4=\"http://schemas.microsoft.com/appx/2021/blockmap\" "
                         "IgnorableNamespaces=\"b4\" HashMethod=\"http://www.w3.org/2001/04/xmlenc#sha256\">");
        err = add_payload(alloc, &z, &bm, BUNDLE_MANIFEST, NULL, man.data, man.len, true);
    }
    rp_buf_puts(&bm, "</BlockMap>");
    if (err == PROVEN_OK) err = bm.err;
    if (err == PROVEN_OK) err = add_payload(alloc, &z, NULL, "AppxBlockMap.xml", NULL, bm.data, bm.len, true);
    static const char ct[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
                             "<Default Extension=\"msix\" ContentType=\"application/vnd.ms-appx\" />"
                             "<Default Extension=\"xml\" ContentType=\"application/vnd.ms-appx.bundlemanifest+xml\" />"
                             "<Override PartName=\"/AppxBlockMap.xml\" ContentType=\"application/vnd.ms-appx.blockmap+xml\" /></Types>";
    static const char ct_flat[] = "<?xml version=\"1.0\" encoding=\"UTF-8\"?><Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
                                  "<Default Extension=\"xml\" ContentType=\"application/vnd.ms-appx.bundlemanifest+xml\" />"
                                  "<Override PartName=\"/AppxBlockMap.xml\" ContentType=\"application/vnd.ms-appx.blockmap+xml\" /></Types>";
    if (err == PROVEN_OK) {
        err = add_payload(alloc, &z, NULL, "[Content_Types].xml", "[Content_Types].xml", (const uint8_t *)(flat ? ct_flat : ct),
                          (flat ? sizeof ct_flat : sizeof ct) - 1, true);
    }
    if (err == PROVEN_OK) err = z.out.err;
    if (err == PROVEN_OK) err = rp_zip_finish(&z, out, len);
    else rp_zip_abort(&z);
    rp_buf_free(&man);
    rp_buf_free(&bm);
    for (size_t i = 0; i < n; ++i) rp_mem_free(alloc, mans[i]);
    return err;
}

proven_err_t rp_msix_bundle(proven_allocator_t alloc, const rp_msix_part_t *parts, size_t n, const rp_limits_t *lim, uint8_t **out,
                            size_t *len, const char **why) {
    return bundle_write(alloc, parts, n, lim, false, out, len, why);
}

proven_err_t rp_msix_bundle_flat(proven_allocator_t alloc, const rp_msix_part_t *parts, size_t n, const rp_limits_t *lim, uint8_t **out,
                                 size_t *len, const char **why) {
    return bundle_write(alloc, parts, n, lim, true, out, len, why);
}
