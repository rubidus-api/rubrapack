#ifndef RUBRAPACK_SRCDIAG_H
#define RUBRAPACK_SRCDIAG_H

// include/rubrapack/srcdiag.h - diagnostics about a source file (RFC-0002 section 10):
// `path:line:col: error[RP1xxx]: text`, collected up to a limit per stage.

#include <stddef.h>
#include <stdint.h>

#include "rubrapack/diag.h"

typedef struct {
    uint32_t line;      // 1-based
    uint32_t col;       // 1-based, in Unicode code points
} rp_pos_t;

enum { RP_SRCDIAG_MAX = 20 };

typedef struct {
    rp_pos_t pos;
    char     code[8];
    char     msg[1100];        // RP1902 lists every place
    bool     warning;
} rp_srcdiag_t;

typedef struct {
    rp_srcdiag_t items[RP_SRCDIAG_MAX];
    size_t       count;
    size_t       errors;        // errors seen, including dropped ones
    size_t       warnings;      // warnings seen, including dropped ones
    size_t       dropped;
} rp_srcdiags_t;

// A diagnostic: a proven format and its proven_arg_* values (diag.h's RP_ARGS), in the command
// line's language.
#define rp_srcdiag_add(d, pos, code, warning, fmt, ...) rp_srcdiag_add_a(d, pos, code, warning, fmt, RP_ARGS(__VA_ARGS__))
void rp_srcdiag_add_a(rp_srcdiags_t *d, rp_pos_t pos, const char *code, bool warning, const char *fmt, const proven_arg_t *args, size_t nargs);

// Prints every collected diagnostic to stderr, prefixed with `path`.
void rp_srcdiag_print(const rp_srcdiags_t *d, const char *path);

#endif // RUBRAPACK_SRCDIAG_H
