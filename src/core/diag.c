// src/core/diag.c - one-line diagnostics on stderr (include/rubrapack/diag.h).

#include "rubrapack/diag.h"
#include "rubrapack/pal.h"
#include "rubrapack/lang.h"
#include "rubrapack/str.h"
#include "rubrapack/mem.h"
#include "rubrapack/text.h"

#include "proven/heap.h"

#include <stdio.h>
#include <string.h>

// ---- `--json` (RFC-0025) ---------------------------------------------------------------------------

static struct {
    bool   on;
    char   items[1u << 18];     // the "diagnostics" array's elements, joined
    size_t len, errors, warnings, not_shown;
    bool   full;
} json;

static void put(const char *s, size_t n) {
    if (json.full || json.len + n + 1 >= sizeof json.items) {
        json.full = true;
        return;
    }
    memcpy(json.items + json.len, s, n);
    json.len += n;
}

static void putz(const char *s) { put(s, strlen(s)); }

static void put_str(const char *s) {
    put("\"", 1);
    for (const unsigned char *p = (const unsigned char *)s; p && *p; ++p) {
        char e[8];
        if (*p == '"' || *p == '\\') {
            e[0] = '\\';
            e[1] = (char)*p;
            put(e, 2);
        } else if (*p < 0x20 || *p == 0x7F) {
            (void)proven_fmt_to(e, sizeof e, "\\u{:04x}", proven_arg_u32(*p));
            put(e, 6);
        } else {
            put((const char *)p, 1);
        }
    }
    put("\"", 1);
}

void rp_diag_json_begin(void) { json.on = true; }

bool rp_diag_json_on(void) { return json.on; }

void rp_diag_json_add(const char *path, unsigned line, unsigned col, const char *code, bool warning, const char *msg) {
    if (warning) ++json.warnings;
    else ++json.errors;
    char num[48];
    putz(json.len ? ",\n  {\"file\": " : "\n  {\"file\": ");
    if (path) put_str(path);
    else putz("null");
    (void)proven_fmt_to(num, sizeof num, ", \"line\": {}, \"column\": {}, ", proven_arg_u32(line), proven_arg_u32(col));
    putz(num);
    putz(warning ? "\"severity\": \"warning\", \"code\": " : "\"severity\": \"error\", \"code\": ");
    put_str(code);
    putz(", \"message\": ");
    put_str(msg);
    putz("}");
}

void rp_diag_json_not_shown(size_t n) { json.not_shown += n; }

void rp_diag_json_end(const char *path, int rc) {
    char head[256];
    json.on = false;
    (void)rp_pal_puts(RP_OUT_STDOUT, "{\"file\": ");
    json.items[json.len] = '\0';
    // The file name, escaped like the rest.
    size_t at = json.len;
    put_str(path);
    json.items[json.len] = '\0';
    (void)rp_pal_puts(RP_OUT_STDOUT, json.items + at);
    json.len = at;
    json.items[json.len] = '\0';
    (void)proven_fmt_to(head, sizeof head, ", \"exit\": {}, \"errors\": {}, \"warnings\": {}, \"not_shown\": {}, \"diagnostics\": [", proven_arg_i32(rc), proven_arg_u64(json.errors), proven_arg_u64(json.warnings), proven_arg_u64(json.not_shown + (json.full ? 1 : 0)));
    (void)rp_pal_puts(RP_OUT_STDOUT, head);
    (void)rp_pal_puts(RP_OUT_STDOUT, json.items);
    (void)rp_pal_puts(RP_OUT_STDOUT, json.len ? "\n]}\n" : "]}\n");
}

static void emit(const char *kind, const char *code, const char *fmt, const proven_arg_t *args, size_t nargs) {
    char msg[1024];
    int n = rp_lang_format_a(msg, sizeof msg, fmt, args, nargs);
    if (n < 0) {
        msg[0] = '\0';
    } else if ((size_t)n >= sizeof msg) {
        // The text was cut at a byte. If the last character lost bytes, drop it whole.
        size_t len = sizeof msg - 1;
        size_t p = len;
        while (p > 0 && ((unsigned char)msg[p - 1] & 0xC0u) == 0x80u) --p;
        if (p > 0) {
            unsigned char lead = (unsigned char)msg[p - 1];
            size_t need = lead < 0x80 ? 1 : lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : 2;
            if ((p - 1) + need > len) msg[p - 1] = '\0';
        }
    }

    if (json.on) {
        rp_diag_json_add(NULL, 0, 0, code, strcmp(kind, "warning") == 0, msg);
        return;
    }
    // The message may carry names from a package: no control character reaches the terminal
    // (RFC-0035 F3). Every byte grows to at most 4 (\xNN), so nothing is cut here.
    char shown[4 * sizeof msg + 1];
    (void)rp_text_escape_controls((const uint8_t *)msg, strlen(msg), true, shown, sizeof shown);
    char line[sizeof shown + 128];
    int m = rp_fmt_n(proven_fmt_to(line, sizeof line, "rubrapack: {}[{}]: {}\n", proven_arg_cstr(rp_tr(kind)), proven_arg_cstr(code), proven_arg_cstr(shown)));
    if (m < 0) return;
    size_t len = strlen(line);
    (void)rp_pal_write(RP_OUT_STDERR, (const uint8_t *)line, len);
}

bool rp_diag_write_shown(int out, const char *text, size_t len) {
    proven_allocator_t heap = proven_heap_allocator();
    size_t need = rp_text_escape_controls((const uint8_t *)text, len, true, NULL, 0);
    if (need == len) return rp_pal_write(out ? RP_OUT_STDERR : RP_OUT_STDOUT, (const uint8_t *)text, len) == PROVEN_OK;
    char *shown = rp_mem_alloc(heap, need + 1, 1);
    if (shown == NULL) return false;
    (void)rp_text_escape_controls((const uint8_t *)text, len, true, shown, need + 1);
    bool ok = rp_pal_write(out ? RP_OUT_STDERR : RP_OUT_STDOUT, (const uint8_t *)shown, need) == PROVEN_OK;
    rp_mem_free(heap, shown);
    return ok;
}

void rp_diag_error_a(const char *code, const char *fmt, const proven_arg_t *args, size_t nargs) {
    emit("error", code, fmt, args, nargs);
}

void rp_diag_warning_a(const char *code, const char *fmt, const proven_arg_t *args, size_t nargs) {
    emit("warning", code, fmt, args, nargs);
}
