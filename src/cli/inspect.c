// src/cli/inspect.c - `rubrapack inspect <file.msi> [table|--summary|--files|--streams]` (RFC-0001 7).
// Results go to stdout as UTF-8 (IDT for tables, as MsiDatabaseExport writes it); diagnostics
// to stderr.

#include "rubrapack/cli.h"
#include "rubrapack/buf.h"
#include "rubrapack/cab.h"
#include "rubrapack/cfb.h"
#include "rubrapack/chain.h"
#include "rubrapack/diag.h"
#include "rubrapack/inspect.h"
#include "rubrapack/json.h"
#include "rubrapack/mem.h"
#include "rubrapack/msi.h"
#include "rubrapack/msix.h"
#include "rubrapack/pal.h"
#include "rubrapack/suminfo.h"

#include <string.h>

#include "proven/heap.h"

enum { MAX_INPUT = 1u << 30 };

static const uint16_t summary_name[] = { 5, 'S', 'u', 'm', 'm', 'a', 'r', 'y', 'I', 'n', 'f', 'o', 'r', 'm', 'a', 't', 'i', 'o', 'n' };

static int emit(const uint8_t *p, size_t n) {
    return rp_pal_write(RP_OUT_STDOUT, p, n) == PROVEN_OK ? RP_EXIT_OK : RP_EXIT_IO;
}

// A listing for people (names from the package in it): control characters shown as escapes
// (RFC-0035 F3). Exports - IDT tables, --summary - go out through emit() as they are.
static int emit_buf(rp_buf_t *b) {
    uint8_t *p;
    size_t n;
    if (rp_buf_take(b, &p, &n) != PROVEN_OK) return RP_EXIT_IO;
    int rc = rp_diag_write_shown(0, (const char *)p, n) ? RP_EXIT_OK : RP_EXIT_IO;
    rp_mem_free(b->alloc, p);
    return rc;
}

// Reads the summary stream; *si is empty when the package has none.
static proven_err_t load_summary(const rp_cfb_t *cfb, proven_allocator_t alloc, uint8_t **buf, rp_suminfo_t *si) {
    uint32_t id;
    *buf = NULL;
    memset(si, 0, sizeof *si);
    if (rp_cfb_find(cfb, 0, summary_name, sizeof summary_name / sizeof summary_name[0], &id) != PROVEN_OK) {
        return PROVEN_OK;
    }
    size_t n = (size_t)cfb->entries[id].size;
    *buf = rp_mem_alloc(alloc, n, 1);
    if (*buf == NULL) return PROVEN_ERR_NOMEM;
    proven_err_t err = rp_cfb_read(cfb, id, *buf, n);
    if (err == PROVEN_OK) err = rp_suminfo_parse(*buf, n, si);
    return err;
}

static int overview(const rp_msi_t *msi, const rp_suminfo_t *si, proven_allocator_t alloc) {
    rp_buf_t b = rp_buf_new(alloc, (size_t)1 << 26);
    rp_buf_puts(&b, "code page: ");
    rp_buf_long(&b, msi->codepage);
    rp_buf_puts(&b, "\nstrings: ");
    rp_buf_long(&b, (long long)msi->string_count - 1);
    rp_buf_puts(&b, msi->long_refs ? " (3-byte references)\ntables: " : "\ntables: ");
    rp_buf_long(&b, (long long)msi->table_count);
    rp_buf_puts(&b, "\n");
    for (size_t t = 0; t < msi->table_count; ++t) {
        const uint8_t *p;
        size_t n;
        rp_msi_rows_t rows;
        (void)rp_msi_string(msi, msi->tables[t].name, &p, &n);
        rp_buf_puts(&b, "  ");
        rp_buf_put(&b, p, n);
        if (rp_msi_read_rows(msi, t, &rows) == PROVEN_OK) {
            rp_buf_puts(&b, "  rows=");
            rp_buf_long(&b, (long long)rows.row_count);
            rp_msi_rows_free(msi, &rows);
        } else {
            rp_buf_puts(&b, "  rows=unreadable");
        }
        rp_buf_puts(&b, " columns=");
        rp_buf_long(&b, (long long)msi->tables[t].column_count);
        rp_buf_puts(&b, "\n");
    }
    rp_buf_puts(&b, "summary:\n");
    for (size_t k = 0; k < si->count; ++k) {
        const rp_suminfo_prop_t *p = &si->props[k];
        rp_buf_puts(&b, "  ");
        rp_buf_long(&b, p->pid);
        rp_buf_puts(&b, " = ");
        if (p->type == RP_VT_LPSTR) rp_buf_put(&b, p->str, p->str_len);
        else if (p->type == RP_VT_FILETIME) {
            char t[20];
            rp_filetime_text(p->filetime, t);
            rp_buf_puts(&b, t);
            rp_buf_puts(&b, " UTC");
        }
        else rp_buf_long(&b, p->i);
        rp_buf_puts(&b, "\n");
    }
    return emit_buf(&b);
}

static int streams(const rp_cfb_t *cfb, proven_allocator_t alloc) {
    size_t n = 0;
    if (rp_cfb_children(cfb, 0, NULL, 0, &n) != PROVEN_OK) return RP_EXIT_IO;
    uint32_t *ids = rp_mem_alloc(alloc, n, sizeof *ids);
    if (ids == NULL || rp_cfb_children(cfb, 0, ids, n, &n) != PROVEN_OK) {
        rp_mem_free(alloc, ids);
        return RP_EXIT_IO;
    }
    rp_buf_t b = rp_buf_new(alloc, (size_t)1 << 26);
    for (size_t i = 0; i < n; ++i) {
        const rp_cfb_entry_t *e = &cfb->entries[ids[i]];
        char name[160];
        bool table = false;
        if (rp_msi_unpack_name(e->name, e->name_len, name, sizeof name, &table) != PROVEN_OK) strcpy(name, "?");
        if (name[0] == 5) name[0] = '!';    // \005SummaryInformation, printable
        rp_buf_puts(&b, table ? "table  " : "stream ");
        rp_buf_long(&b, (long long)e->size);
        rp_buf_byte(&b, '\t');
        rp_buf_puts(&b, name);
        rp_buf_byte(&b, '\n');
    }
    rp_mem_free(alloc, ids);
    return emit_buf(&b);
}

// ---- --files -------------------------------------------------------------------------------

typedef struct {
    rp_msi_rows_t rows;
    size_t        table;
    bool          present;
} tab_t;

static bool load_table(const rp_msi_t *msi, const char *name, tab_t *t) {
    memset(t, 0, sizeof *t);
    if (rp_msi_find_table(msi, name, &t->table) != PROVEN_OK) return true;     // absent is fine
    t->present = true;
    return rp_msi_read_rows(msi, t->table, &t->rows) == PROVEN_OK;
}

static int column_of(const rp_msi_t *msi, const tab_t *t, const char *name) {
    if (!t->present) return -1;
    const rp_msi_table_t *tb = &msi->tables[t->table];
    size_t n = strlen(name);
    for (size_t c = 0; c < tb->column_count; ++c) {
        const uint8_t *p;
        size_t len;
        if (rp_msi_string(msi, tb->columns[c].name, &p, &len) == PROVEN_OK && len == n && memcmp(p, name, n) == 0) {
            return (int)c;
        }
    }
    return -1;
}

static rp_msi_value_t cell(const tab_t *t, size_t row, int col) {
    return rp_msi_rcell(&t->rows, row, col);
}

// The long name of a "short|long" name; a DefaultDir's "target:source" gives the target
// (`split`; a FileName has no such part).
static void long_name(const rp_msi_t *msi, rp_msi_value_t v, bool split, const uint8_t **p, size_t *n) {
    *p = (const uint8_t *)"";
    *n = 0;
    if (v.kind != RP_MSI_STR || rp_msi_string(msi, v.s, p, n) != PROVEN_OK) return;
    const uint8_t *colon = split ? memchr(*p, ':', *n) : NULL;
    if (colon) *n = (size_t)(colon - *p);
    const uint8_t *bar = memchr(*p, '|', *n);
    if (bar) {
        *n -= (size_t)(bar + 1 - *p);
        *p = bar + 1;
    }
}

// Directory keys that Windows Installer resolves itself (system folder properties).
static bool standard_folder(const uint8_t *p, size_t n) {
    static const char *const names[] = {
        "AdminToolsFolder", "AppDataFolder", "CommonAppDataFolder", "CommonFiles64Folder", "CommonFilesFolder",
        "DesktopFolder", "FavoritesFolder", "FontsFolder", "LocalAppDataFolder", "MyPicturesFolder",
        "NetHoodFolder", "PersonalFolder", "PrintHoodFolder", "ProgramFiles64Folder", "ProgramFilesFolder",
        "ProgramMenuFolder", "RecentFolder", "SendToFolder", "StartMenuFolder", "StartupFolder",
        "System16Folder", "System64Folder", "SystemFolder", "TempFolder", "TemplateFolder",
        "WindowsFolder", "WindowsVolume",
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; ++i) {
        if (strlen(names[i]) == n && memcmp(names[i], p, n) == 0) return true;
    }
    return false;
}

// Appends the target path of directory row `row` (parents first). Roots - TARGETDIR and the
// system folder properties - print as [Name].
// A table's rows by the string in one column (its id in the string pool; string cells only),
// then by row: --files looks up a component and a directory for every file, and a parent for
// every directory, which a scan of the table made quadratic in its rows.
typedef struct { uint32_t s; size_t row; } sidrow_t;
typedef struct { sidrow_t *v; size_t n; } sidx_t;

static int cmp_sidrow(const void *x, const void *y) {
    const sidrow_t *a = x, *b = y;
    if (a->s != b->s) return a->s < b->s ? -1 : 1;
    return a->row < b->row ? -1 : a->row > b->row;
}

static bool sidx_make(proven_allocator_t alloc, const tab_t *t, int col, sidx_t *out) {
    *out = (sidx_t){ 0 };
    size_t rows = t->present ? t->rows.row_count : 0;
    out->v = rp_mem_alloc(alloc, rows ? rows : 1, sizeof *out->v);
    if (out->v == NULL) return false;
    for (size_t r = 0; col >= 0 && r < rows; ++r) {
        rp_msi_value_t v = cell(t, r, col);
        if (v.kind == RP_MSI_STR) out->v[out->n++] = (sidrow_t){ v.s, r };
    }
    rp_sort(out->v, out->n, sizeof *out->v, cmp_sidrow);
    return true;
}

// The position of the first entry of string s (or past the entries below it).
static size_t sidx_first(const sidx_t *x, uint32_t s) {
    size_t lo = 0, hi = x->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (x->v[mid].s < s) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

// The last row whose cell is string s, as a scan that keeps the last match finds it; SIZE_MAX if none.
static size_t sidx_last(const sidx_t *x, uint32_t s) {
    size_t at = sidx_first(x, s), row = SIZE_MAX;
    for (; at < x->n && x->v[at].s == s; ++at) row = x->v[at].row;
    return row;
}

static bool dir_path(const rp_msi_t *msi, const tab_t *dir, const sidx_t *by_key, int c_key, int c_parent, int c_default, size_t row,
                     rp_buf_t *b, size_t depth) {
    if (depth > dir->rows.row_count) return false;      // the parent chain loops
    rp_msi_value_t parent = cell(dir, row, c_parent), key = cell(dir, row, c_key);
    const uint8_t *p;
    size_t n;
    (void)rp_msi_string(msi, key.s, &p, &n);
    bool root = parent.kind != RP_MSI_STR || parent.s == key.s || standard_folder(p, n);
    if (root) {
        rp_buf_byte(b, '[');
        rp_buf_put(b, p, n);
        rp_buf_byte(b, ']');
        return true;
    }
    size_t prow = sidx_last(by_key, parent.s);
    if (prow == SIZE_MAX) return false;
    if (!dir_path(msi, dir, by_key, c_key, c_parent, c_default, prow, b, depth + 1)) return false;
    long_name(msi, cell(dir, row, c_default), true, &p, &n);
    if (!(n == 1 && p[0] == '.')) {
        rp_buf_byte(b, '\\');
        rp_buf_put(b, p, n);
    }
    return true;
}

static int cmp_line(const void *x, const void *y) {
    const rp_buf_t *a = x, *b = y;
    size_t m = a->len < b->len ? a->len : b->len;
    int c = m ? memcmp(a->data, b->data, m) : 0;
    return c ? c : a->len < b->len ? -1 : a->len > b->len;
}

static int files(const rp_msi_t *msi, proven_allocator_t alloc) {
    tab_t file, comp, dir, hash;
    int rc = RP_EXIT_OK;
    // All four are loaded (each starts empty) even when one fails: every one is read and freed below.
    bool ok_file = load_table(msi, "File", &file), ok_comp = load_table(msi, "Component", &comp),
         ok_dir = load_table(msi, "Directory", &dir), ok_hash = load_table(msi, "MsiFileHash", &hash);
    if (!ok_file || !ok_comp || !ok_dir || !ok_hash) {
        rp_diag_error(RP_DIAG_BAD_PACKAGE, "table '{}' is unreadable",
                      proven_arg_cstr(!ok_file ? "File" : !ok_comp ? "Component" : !ok_dir ? "Directory" : "MsiFileHash"));
        rc = RP_EXIT_IO;
    }
    int f_ver = column_of(msi, &file, "Version"), f_lang = column_of(msi, &file, "Language");
    int h_key = column_of(msi, &hash, "File_"), h_part = column_of(msi, &hash, "HashPart1");
    int f_key = column_of(msi, &file, "File"), f_comp = column_of(msi, &file, "Component_"),
        f_name = column_of(msi, &file, "FileName"), f_size = column_of(msi, &file, "FileSize");
    int c_key = column_of(msi, &comp, "Component"), c_dir = column_of(msi, &comp, "Directory_");
    int d_key = column_of(msi, &dir, "Directory"), d_parent = column_of(msi, &dir, "Directory_Parent"),
        d_default = column_of(msi, &dir, "DefaultDir");
    if (rc == RP_EXIT_OK && file.present &&
        (f_key < 0 || f_comp < 0 || f_name < 0 || f_size < 0 || c_key < 0 || c_dir < 0 || d_key < 0 || d_parent < 0 ||
         d_default < 0)) {
        rp_diag_error(RP_DIAG_BAD_PACKAGE, "File, Component or Directory table lacks a standard column");
        rc = RP_EXIT_IO;
    }
    // One line per file: path, size, File key, Component, version, language, MD5 (MsiFileHash);
    // sorted by bytes.
    size_t n = file.present ? file.rows.row_count : 0;
    // Every line starts empty, so the ones a broken chain stops before are freed safely.
    rp_buf_t *lines = rp_mem_alloc(alloc, n, sizeof *lines);
    if (lines == NULL) {
        rp_diag_error(RP_DIAG_NOMEM, "out of memory");
        rc = RP_EXIT_IO;
        n = 0;
    }
    for (size_t r = 0; r < n; ++r) lines[r] = rp_buf_new(alloc, 1u << 16);
    sidx_t comp_by = { 0 }, dir_by = { 0 }, hash_by = { 0 };
    if (rc == RP_EXIT_OK && (!sidx_make(alloc, &comp, c_key, &comp_by) || !sidx_make(alloc, &dir, d_key, &dir_by) ||
                             !sidx_make(alloc, &hash, h_part >= 0 ? h_key : -1, &hash_by))) {
        rp_diag_error(RP_DIAG_NOMEM, "out of memory");
        rc = RP_EXIT_IO;
    }
    for (size_t r = 0; rc == RP_EXIT_OK && r < n; ++r) {
        rp_msi_value_t compref = cell(&file, r, f_comp);
        size_t crow = compref.kind == RP_MSI_STR ? sidx_last(&comp_by, compref.s) : SIZE_MAX;
        size_t drow = SIZE_MAX;
        if (crow != SIZE_MAX) {
            rp_msi_value_t dref = cell(&comp, crow, c_dir);
            if (dref.kind == RP_MSI_STR) drow = sidx_last(&dir_by, dref.s);
        }
        if (drow == SIZE_MAX || !dir_path(msi, &dir, &dir_by, d_key, d_parent, d_default, drow, &lines[r], 0)) {
            rp_diag_error(RP_DIAG_BAD_PACKAGE, "a file's component or directory chain is broken");
            rc = RP_EXIT_IO;
            break;
        }
        const uint8_t *p;
        size_t len;
        long_name(msi, cell(&file, r, f_name), false, &p, &len);
        rp_buf_byte(&lines[r], '\\');
        rp_buf_put(&lines[r], p, len);
        rp_buf_byte(&lines[r], '\t');
        rp_msi_value_t size = cell(&file, r, f_size);
        if (size.kind == RP_MSI_INT) rp_buf_long(&lines[r], size.i);
        rp_buf_byte(&lines[r], '\t');
        (void)rp_msi_string(msi, cell(&file, r, f_key).s, &p, &len);
        rp_buf_put(&lines[r], p, len);
        rp_buf_byte(&lines[r], '\t');
        (void)rp_msi_string(msi, compref.s, &p, &len);
        rp_buf_put(&lines[r], p, len);
        int text_cols[2] = { f_ver, f_lang };
        for (int k = 0; k < 2; ++k) {
            rp_buf_byte(&lines[r], '\t');
            rp_msi_value_t v = text_cols[k] >= 0 ? cell(&file, r, text_cols[k]) : (rp_msi_value_t){ 0 };
            if (v.kind == RP_MSI_STR && rp_msi_string(msi, v.s, &p, &len) == PROVEN_OK) rp_buf_put(&lines[r], p, len);
        }
        rp_buf_byte(&lines[r], '\t');
        rp_msi_value_t fkey = cell(&file, r, f_key);
        for (size_t q = fkey.kind == RP_MSI_STR ? sidx_first(&hash_by, fkey.s) : hash_by.n; q < hash_by.n && hash_by.v[q].s == fkey.s; ++q) {
            size_t h = hash_by.v[q].row;        // every hash row of the file, in row order
            static const char hex[] = "0123456789abcdef";
            for (int part = 0; part < 4; ++part) {
                rp_msi_value_t v = cell(&hash, h, h_part + part);
                uint32_t w = v.kind == RP_MSI_INT ? (uint32_t)v.i : 0;
                for (int b = 0; b < 4; ++b) {
                    uint8_t byte = (uint8_t)(w >> (8 * b));
                    rp_buf_byte(&lines[r], (uint8_t)hex[byte >> 4]);
                    rp_buf_byte(&lines[r], (uint8_t)hex[byte & 15]);
                }
            }
        }
        rp_buf_byte(&lines[r], '\n');
    }
    if (rc == RP_EXIT_OK) {
        rp_sort(lines, n, sizeof *lines, cmp_line);       // by bytes (equal lines print the same)
        rp_buf_t out = rp_buf_new(alloc, (size_t)1 << 26);
        for (size_t i = 0; i < n; ++i) rp_buf_put(&out, lines[i].data, lines[i].len);
        rc = emit_buf(&out);
    }
    for (size_t i = 0; lines && i < n; ++i) rp_buf_free(&lines[i]);
    rp_mem_free(alloc, lines);
    rp_mem_free(alloc, comp_by.v);
    rp_mem_free(alloc, dir_by.v);
    rp_mem_free(alloc, hash_by.v);
    rp_msi_rows_free(msi, &file.rows);
    rp_msi_rows_free(msi, &comp.rows);
    rp_msi_rows_free(msi, &dir.rows);
    rp_msi_rows_free(msi, &hash.rows);
    return rc;
}

// `inspect <file.cab>`: one line per file, size and name, in stored order.
static int inspect_cab(const char *path, const uint8_t *data, size_t len, proven_allocator_t alloc) {
    rp_limits_t limits = rp_limits_default();
    rp_cab_file_t *files = NULL;
    size_t n = 0;
    uint8_t *arena = NULL;
    if (rp_cab_read(alloc, data, len, &limits, &files, &n, &arena) != PROVEN_OK) {
        rp_diag_error(RP_DIAG_BAD_PACKAGE, "'{}' is not a cabinet rubrapack can read (stored or MSZIP)", proven_arg_cstr(path));
        return RP_EXIT_IO;
    }
    rp_buf_t b = rp_buf_new(alloc, (size_t)1 << 26);
    for (size_t i = 0; i < n; ++i) {
        rp_buf_long(&b, (long long)files[i].size);
        rp_buf_byte(&b, '\t');
        rp_buf_puts(&b, files[i].name);
        rp_buf_byte(&b, '\n');
    }
    rp_mem_free(alloc, files);
    rp_mem_free(alloc, arena);
    return emit_buf(&b);
}

// A setup program: the chain's name, then one line per package - ID, size, ProductCode, version,
// vital or optional, whether its SHA-256 matches, its msiexec properties, its kind (msi, msix,
// msixbundle, msp; an MSIX has its family name and version, a patch its code and targets).
static int inspect_chain(const char *path, const uint8_t *data, size_t len, proven_allocator_t heap) {
    char name[256];
    rp_chain_entry_t *e = NULL;
    size_t n = 0;
    proven_err_t err = rp_chain_read(heap, data, len, name, sizeof name, &e, &n);
    if (err != PROVEN_OK) {
        rp_diag_error(RP_DIAG_BAD_PACKAGE, "'{}' is not a rubrapack setup program{}", proven_arg_cstr(path), proven_arg_cstr(err == PROVEN_ERR_NOT_FOUND ? "" : " (its payload is damaged)"));
        return RP_EXIT_IO;
    }
    rp_buf_t b = rp_buf_new(heap, 1u << 20);
    rp_buf_puts(&b, "chain\t");
    rp_buf_puts(&b, name);
    rp_buf_byte(&b, '\n');
    for (size_t i = 0; i < n; ++i) {
        rp_buf_puts(&b, e[i].id);
        rp_buf_byte(&b, '\t');
        rp_buf_long(&b, (long long)e[i].size);
        rp_buf_byte(&b, '\t');
        rp_buf_puts(&b, e[i].product_code);
        rp_buf_byte(&b, '\t');
        rp_buf_puts(&b, e[i].version);
        rp_buf_puts(&b, e[i].vital ? "\tvital" : "\toptional");
        rp_buf_puts(&b, e[i].hash_ok ? "\tsha256-ok\t" : "\tsha256-MISMATCH\t");
        rp_buf_puts(&b, e[i].properties);
        rp_buf_byte(&b, '\t');
        rp_buf_puts(&b, e[i].ext + 1);
        rp_buf_byte(&b, '\n');
    }
    rp_mem_free(heap, e);
    return emit_buf(&b);
}

int rp_cmd_inspect(int argc, char **argv) {
    // `inspect <file.msi> [table|--summary] --json` (RFC-0025).
    if (argc >= 4 && strcmp(argv[argc - 1], "--json") == 0) {
        if (argc > 5 || (argc == 5 && argv[3][0] == '-' && strcmp(argv[3], "--summary") != 0)) {
            rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "usage: rubrapack inspect <file.msi> [table|--summary] --json");
            return RP_EXIT_USAGE;
        }
        return rp_inspect_json(argv[2], argc == 5 ? argv[3] : NULL);
    }
    size_t n0 = argc >= 3 ? strlen(argv[2]) : 0;
    if (n0 > 4 && (strcmp(argv[2] + n0 - 4, ".msp") == 0 || strcmp(argv[2] + n0 - 4, ".MSP") == 0) && argc == 5 &&
        strcmp(argv[3], "--base") == 0) {
        return rp_msp_inspect(argv[2], argv[4]);
    }
    if (n0 > 4 && (strcmp(argv[2] + n0 - 4, ".mst") == 0 || strcmp(argv[2] + n0 - 4, ".MST") == 0) &&
        !(argc == 4 && strcmp(argv[3], "--streams") == 0)) {
        bool base = argc == 5 && strcmp(argv[3], "--base") == 0;
        if (!base && argc != 4) {
            rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "usage: rubrapack inspect <file.mst> --base <base.msi> | --summary | --streams");
            return RP_EXIT_USAGE;
        }
        return rp_mst_inspect(argv[2], base ? NULL : argv[3], base ? argv[4] : NULL);
    }
    if (argc == 5 && strcmp(argv[3], "--transform") == 0) {     // RFC-0031 B12: an embedded instance transform
        return rp_instance_inspect(argv[2], argv[4]);
    }
    if (argc < 3 || argc > 4) {
        (void)rp_cli_usage_error("inspect");
        return RP_EXIT_USAGE;
    }
    const char *path = argv[2], *what = argc == 4 ? argv[3] : NULL;
    if (what && what[0] == '-' && strcmp(what, "--summary") != 0 && strcmp(what, "--streams") != 0 &&
        strcmp(what, "--files") != 0 && strcmp(what, "--manifest") != 0) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "unknown inspect option (use a table name, --summary, --files or --streams)");
        return RP_EXIT_USAGE;
    }

    proven_allocator_t heap = proven_heap_allocator();
    rp_limits_t limits = rp_limits_default();
    uint8_t *data = NULL, *sum = NULL;
    size_t len = 0;
    proven_err_t err = rp_pal_read_file(heap, path, MAX_INPUT, &data, &len);
    if (err != PROVEN_OK) {
        rp_diag_error(RP_DIAG_INPUT, "cannot read '{}' ({})", proven_arg_cstr(path),
                      proven_arg_cstr(err == PROVEN_ERR_NOT_FOUND ? "not found" : err == PROVEN_ERR_OUT_OF_BOUNDS ? "too large" : "read error"));
        return RP_EXIT_IO;
    }
    size_t pl = strlen(path);
    if (len >= 2 && memcmp(data, "MZ", 2) == 0) {                  // a chain's setup program (RFC-0016 3)
        int crc = what ? RP_EXIT_USAGE : inspect_chain(path, data, len, heap);
        if (what) rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "usage: rubrapack inspect <setup.exe> (no table or option)");
        rp_mem_free(heap, data);
        return crc;
    }
    if (len >= 4 && memcmp(data, "PK\3\4", 4) == 0) {             // a ZIP: an MSIX package
        rp_mem_free(heap, data);
        return rp_msix_inspect(path, what);
    }
    if (pl > 4 && (strcmp(path + pl - 4, ".cab") == 0 || strcmp(path + pl - 4, ".CAB") == 0)) {
        int crc = what ? RP_EXIT_USAGE : inspect_cab(path, data, len, heap);
        if (what) rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "usage: rubrapack inspect <file.cab> (no table or option)");
        rp_mem_free(heap, data);
        return crc;
    }
    rp_cfb_t cfb;
    rp_msi_t msi;
    const char *why = NULL;
    int rc = RP_EXIT_OK;
    if (rp_cfb_open(&cfb, heap, data, len, &limits, &why) != PROVEN_OK) {
        rp_diag_error(RP_DIAG_BAD_PACKAGE, "'{}' is not a valid package: {}", proven_arg_cstr(path), proven_arg_cstr(why ? why : "unreadable"));
        rp_mem_free(heap, data);
        return RP_EXIT_IO;
    }
    if (what && strcmp(what, "--streams") == 0) {
        rc = streams(&cfb, heap);
        rp_cfb_close(&cfb);
        rp_mem_free(heap, data);
        return rc;
    }
    if (rp_msi_open(&msi, heap, &cfb, &limits, &why) != PROVEN_OK) {
        rp_diag_error(RP_DIAG_BAD_PACKAGE, "'{}' is not a valid MSI database: {}", proven_arg_cstr(path), proven_arg_cstr(why ? why : "unreadable"));
        rp_cfb_close(&cfb);
        rp_mem_free(heap, data);
        return RP_EXIT_IO;
    }
    rp_suminfo_t si;
    if (load_summary(&cfb, heap, &sum, &si) != PROVEN_OK) {
        rp_diag_error(RP_DIAG_BAD_PACKAGE, "'{}' has an unreadable summary information stream", proven_arg_cstr(path));
        rc = RP_EXIT_IO;
    } else if (what == NULL) {
        rc = overview(&msi, &si, heap);
    } else if (strcmp(what, "--files") == 0) {
        rc = files(&msi, heap);
    } else if (strcmp(what, "--summary") == 0) {
        uint8_t *out;
        size_t n;
        if (rp_suminfo_export_idt(&si, heap, &out, &n) != PROVEN_OK) {
            rp_diag_error(RP_DIAG_BAD_PACKAGE, "summary information cannot be shown as IDT yet");
            rc = RP_EXIT_IO;
        } else {
            rc = emit(out, n);
            rp_mem_free(heap, out);
        }
    } else {
        size_t t;
        uint8_t *out;
        size_t n;
        if (strcmp(what, "_ForceCodepage") == 0) {
            if (rp_msi_export_codepage(&msi, &out, &n) == PROVEN_OK) {
                rc = emit(out, n);
                rp_mem_free(heap, out);
            }
        } else if (rp_msi_find_table(&msi, what, &t) != PROVEN_OK) {
            rp_diag_error(RP_DIAG_NO_TABLE, "no table '{}' in '{}'", proven_arg_cstr(what), proven_arg_cstr(path));
            rc = RP_EXIT_USAGE;
        } else if (rp_msi_export_idt(&msi, t, &out, &n) != PROVEN_OK) {
            rp_diag_error(RP_DIAG_BAD_PACKAGE, "table '{}' is unreadable", proven_arg_cstr(what));
            rc = RP_EXIT_IO;
        } else {
            rc = emit(out, n);
            rp_mem_free(heap, out);
        }
    }
    rp_mem_free(heap, sum);
    rp_msi_close(&msi);
    rp_cfb_close(&cfb);
    rp_mem_free(heap, data);
    return rc;
}
