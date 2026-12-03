// src/msi/lower.c - IR -> MSI tables, cabinet and summary (include/rubrapack/build.h).
//
// Identity rules: DECISIONS 2026-09-26 "P2 identity rules". Column types are the ones msi.dll
// writes for the standard tables (P1a fixtures). One component per file, key path = the file.

#include "rubrapack/buf.h"
#include "rubrapack/build.h"
#include "rubrapack/str.h"
#include "rubrapack/cab.h"
#include "rubrapack/cfb.h"
#include "rubrapack/ident.h"
#include "rubrapack/lint.h"
#include "proven/hash_legacy.h"
#include "rubrapack/mem.h"
#include "proven/map.h"
#include "rubrapack/merge.h"
#include "rubrapack/msi.h"
#include "rubrapack/msix.h"
#include "rubrapack/num.h"
#include "rubrapack/pal.h"
#include "rubrapack/parts.h"
#include "rubrapack/pe.h"
#include "rubrapack/sign.h"
#include "rubrapack/suminfo.h"
#include "rubrapack/text.h"
#include "rubrapack/transform.h"
#include "rubrapack/lang.h"
#include "rubrapack/ui.h"
#include "rubrapack/version.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "proven/sha2.h"

// ---- string keeping --------------------------------------------------------------------------

typedef struct {
    proven_allocator_t alloc;
    char             **v;
    size_t             count, cap;
    bool               nomem;
} keep_t;

static char *keep(keep_t *k, char *s) {
    if (s == NULL) {
        k->nomem = true;
        return NULL;
    }
    if (k->count == k->cap) {
        size_t ncap = k->cap ? k->cap * 2 : 64;
        char **v = rp_mem_alloc(k->alloc, ncap, sizeof *v);
        if (v == NULL) {
            k->nomem = true;
            rp_mem_free(k->alloc, s);
            return NULL;
        }
        if (k->count) memcpy(v, k->v, k->count * sizeof *v);
        rp_mem_free(k->alloc, k->v);
        k->v = v;
        k->cap = ncap;
    }
    k->v[k->count++] = s;
    return s;
}

static char *kprintf(keep_t *k, const char *fmt, const char *a, const char *b) {
    size_t n = strlen(fmt) + (a ? strlen(a) : 0) + (b ? strlen(b) : 0) + 1;
    char *s = rp_mem_alloc(k->alloc, n, 1);
    if (s) (void)rp_fmt_strs(s, n, fmt, a ? a : "", b ? b : "");
    return keep(k, s);
}

static char *kdup(keep_t *k, const char *s) { return kprintf(k, "{}", s, NULL); }

static void keep_free(keep_t *k) {
    for (size_t i = 0; i < k->count; ++i) rp_mem_free(k->alloc, k->v[i]);
    rp_mem_free(k->alloc, k->v);
}

// ---- table rows ------------------------------------------------------------------------------

typedef struct {
    rp_msi_wtable_t  t;
    rp_msi_cell_t   *cells;
    size_t           cap;           // cells allocated
    size_t           filled;        // cells written
    proven_allocator_t alloc;
    bool             nomem;
} rows_t;

static void rows_init(rows_t *r, proven_allocator_t alloc, const char *name, const rp_msi_wcolumn_t *cols, size_t n) {
    memset(r, 0, sizeof *r);
    r->alloc = alloc;
    r->t.name = name;
    r->t.columns = cols;
    r->t.column_count = n;
}

static rp_msi_cell_t *next_cell(rows_t *r) {
    if (r->filled == r->cap) {
        size_t ncap = r->cap ? r->cap * 2 : 64;
        rp_msi_cell_t *v = rp_mem_alloc(r->alloc, ncap, sizeof *v);
        if (v == NULL) {
            r->nomem = true;
            return NULL;
        }
        if (r->filled) memcpy(v, r->cells, r->filled * sizeof *v);
        rp_mem_free(r->alloc, r->cells);
        r->cells = v;
        r->cap = ncap;
    }
    rp_msi_cell_t *c = &r->cells[r->filled++];
    memset(c, 0, sizeof *c);
    return c;
}

static void s_(rows_t *r, proven_u8str_view_t s) {       // string cell (absent -> null)
    rp_msi_cell_t *c = next_cell(r);
    if (c == NULL) return;
    if (s.ptr == NULL) return;
    c->kind = RP_MSI_STR;
    c->bytes = s.ptr;
    c->len = s.size;
}

static void i_(rows_t *r, int32_t v) {
    rp_msi_cell_t *c = next_cell(r);
    if (c == NULL) return;
    c->kind = RP_MSI_INT;
    c->i = v;
}

static void null_(rows_t *r) { (void)next_cell(r); }

static void b_(rows_t *r, const uint8_t *data, size_t len) {  // binary (stream) cell
    rp_msi_cell_t *c = next_cell(r);
    if (c == NULL) return;
    c->kind = RP_MSI_BINARY;
    c->bytes = data;
    c->len = len;
}

static void rows_finish(rows_t *r) {
    r->t.cells = r->cells;
    r->t.row_count = r->t.column_count ? r->filled / r->t.column_count : 0;
}

// ---- schemas (column types as msi.dll writes them) -------------------------------------------

#define KEY_S(n)  (0x2D00u | (n))
#define S(n)      (0x0D00u | (n))
#define S_N(n)    (0x1D00u | (n))
#define L(n)      (0x0F00u | (n))
#define L_N(n)    (0x1F00u | (n))
#define I2        0x0502u
#define I2_N      0x1502u
#define KEY_I2    0x2502u
#define I4        0x0104u
#define I4_N      0x1104u
#define KEY_I4    0x2104u
#define KEY_S_N(n) (0x3D00u | (n))
#define KEY_L(n)  (0x2F00u | (n))

static const rp_msi_wcolumn_t property_cols[] = { { "Property", KEY_S(72) }, { "Value", L(0) } };
static const rp_msi_wcolumn_t directory_cols[] = { { "Directory", KEY_S(72) }, { "Directory_Parent", S_N(72) },
                                                   { "DefaultDir", L(255) } };
static const rp_msi_wcolumn_t component_cols[] = { { "Component", KEY_S(72) }, { "ComponentId", S_N(38) },
                                                   { "Directory_", S(72) }, { "Attributes", I2 },
                                                   { "Condition", S_N(255) }, { "KeyPath", S_N(72) } };
static const rp_msi_wcolumn_t feature_cols[] = { { "Feature", KEY_S(38) }, { "Feature_Parent", S_N(38) },
                                                 { "Title", L_N(64) }, { "Description", L_N(255) },
                                                 { "Display", I2_N }, { "Level", I2 },
                                                 { "Directory_", S_N(72) }, { "Attributes", I2 } };
static const rp_msi_wcolumn_t featurecomp_cols[] = { { "Feature_", KEY_S(38) }, { "Component_", KEY_S(72) } };
static const rp_msi_wcolumn_t file_cols[] = { { "File", KEY_S(72) }, { "Component_", S(72) }, { "FileName", L(255) },
                                              { "FileSize", I4 }, { "Version", S_N(72) }, { "Language", S_N(20) },
                                              { "Attributes", I2_N }, { "Sequence", I4 } };
static const rp_msi_wcolumn_t createfolder_cols[] = { { "Directory_", KEY_S(72) }, { "Component_", KEY_S(72) } };
static const rp_msi_wcolumn_t filehash_cols[] = { { "File_", KEY_S(72) }, { "Options", I2 }, { "HashPart1", I4 },
                                                  { "HashPart2", I4 }, { "HashPart3", I4 }, { "HashPart4", I4 } };
static const rp_msi_wcolumn_t media_cols[] = { { "DiskId", KEY_I2 }, { "LastSequence", I4 }, { "DiskPrompt", L_N(64) },
                                               { "Cabinet", S_N(255) }, { "VolumeLabel", S_N(32) }, { "Source", S_N(72) } };
static const rp_msi_wcolumn_t upgrade_cols[] = { { "UpgradeCode", KEY_S(38) }, { "VersionMin", KEY_S_N(20) },
                                                 { "VersionMax", KEY_S_N(20) }, { "Language", KEY_S_N(255) },
                                                 { "Attributes", KEY_I4 }, { "Remove", S_N(255) },
                                                 { "ActionProperty", S(72) } };
static const rp_msi_wcolumn_t customaction_cols[] = { { "Action", KEY_S(72) }, { "Type", I2 }, { "Source", S_N(72) },
                                                      { "Target", S_N(255) } };
static const rp_msi_wcolumn_t registry_cols[] = { { "Registry", KEY_S(72) }, { "Root", I2 }, { "Key", L(255) },
                                                  { "Name", L_N(255) }, { "Value", L_N(0) }, { "Component_", S(72) } };
static const rp_msi_wcolumn_t removereg_cols[] = { { "RemoveRegistry", KEY_S(72) }, { "Root", I2 }, { "Key", L(255) },
                                                   { "Name", L_N(255) }, { "Component_", S(72) } };
static const rp_msi_wcolumn_t shortcut_cols[] = { { "Shortcut", KEY_S(72) }, { "Directory_", S(72) }, { "Name", L(128) },
                                                  { "Component_", S(72) }, { "Target", S(72) }, { "Arguments", S_N(255) },
                                                  { "Description", L_N(255) }, { "Hotkey", I2_N }, { "Icon_", S_N(72) },
                                                  { "IconIndex", I2_N }, { "ShowCmd", I2_N }, { "WkDir", S_N(72) } };
static const rp_msi_wcolumn_t removefile_cols[] = { { "FileKey", KEY_S(72) }, { "Component_", S(72) }, { "FileName", L_N(255) },
                                                    { "DirProperty", S(72) }, { "InstallMode", I2 } };
static const rp_msi_wcolumn_t duplicate_cols[] = { { "FileKey", KEY_S(72) }, { "Component_", S(72) }, { "File_", S(72) },
                                                   { "DestName", L_N(255) }, { "DestFolder", S_N(72) } };
// RFC-0031 wave 1.
static const rp_msi_wcolumn_t movefile_cols[] = { { "FileKey", KEY_S(72) }, { "Component_", S(72) }, { "SourceName", L_N(255) },
                                                  { "DestName", L_N(255) }, { "SourceFolder", S_N(72) }, { "DestFolder", S(72) },
                                                  { "Options", I2 } };
static const rp_msi_wcolumn_t odbcdriver_cols[] = { { "Driver", KEY_S(72) }, { "Component_", S(72) }, { "Description", L(255) },
                                                    { "File_", S(72) }, { "File_Setup", S_N(72) } };
static const rp_msi_wcolumn_t odbcattr_cols[] = { { "Driver_", KEY_S(72) }, { "Attribute", KEY_S(40) }, { "Value", L_N(255) } };
static const rp_msi_wcolumn_t odbcsource_cols[] = { { "DataSource", KEY_S(72) }, { "Component_", S(72) }, { "Description", L(255) },
                                                    { "DriverDescription", L(255) }, { "Registration", I2 } };
static const rp_msi_wcolumn_t odbcsattr_cols[] = { { "DataSource_", KEY_S(72) }, { "Attribute", KEY_S(32) }, { "Value", L_N(255) } };
static const rp_msi_wcolumn_t publish_cols[] = { { "ComponentId", KEY_S(38) }, { "Qualifier", KEY_S(255) }, { "Component_", KEY_S(72) },
                                                 { "AppData", L_N(255) }, { "Feature_", S(38) } };
static const rp_msi_wcolumn_t isolated_cols[] = { { "Component_Shared", KEY_S(72) }, { "Component_Application", KEY_S(72) } };
static const rp_msi_wcolumn_t environment_cols[] = { { "Environment", KEY_S(72) }, { "Name", L(255) }, { "Value", L_N(255) },
                                                     { "Component_", S(72) } };
static const rp_msi_wcolumn_t inifile_cols[] = { { "IniFile", KEY_S(72) }, { "FileName", L(255) }, { "DirProperty", S_N(72) },
                                                 { "Section", L(96) }, { "Key", L(128) }, { "Value", L(255) },
                                                 { "Action", I2 }, { "Component_", S(72) } };
static const rp_msi_wcolumn_t removeini_cols[] = { { "RemoveIniFile", KEY_S(72) }, { "FileName", L(255) },
                                                   { "DirProperty", S_N(72) }, { "Section", L(96) }, { "Key", L(128) },
                                                   { "Value", L_N(255) }, { "Action", I2 }, { "Component_", S(72) } };
static const rp_msi_wcolumn_t launch_cols[] = { { "Condition", KEY_S(255) }, { "Description", L(255) } };
static const rp_msi_wcolumn_t appsearch_cols[] = { { "Property", KEY_S(72) }, { "Signature_", KEY_S(72) } };
static const rp_msi_wcolumn_t reglocator_cols[] = { { "Signature_", KEY_S(72) }, { "Root", I2 }, { "Key", S(255) },
                                                    { "Name", S_N(255) }, { "Type", I2_N } };
static const rp_msi_wcolumn_t drlocator_cols[] = { { "Signature_", KEY_S(72) }, { "Parent", KEY_S_N(72) },
                                                   { "Path", KEY_S_N(255) }, { "Depth", I2_N } };
static const rp_msi_wcolumn_t signature_cols[] = { { "Signature", KEY_S(72) }, { "FileName", S(255) }, { "MinVersion", S_N(20) },
                                                   { "MaxVersion", S_N(20) }, { "MinSize", I4_N }, { "MaxSize", I4_N },
                                                   { "MinDate", I4_N }, { "MaxDate", I4_N }, { "Languages", S_N(255) } };
static const rp_msi_wcolumn_t complocator_cols[] = { { "Signature_", KEY_S(72) }, { "ComponentId", S(38) }, { "Type", I2_N } };
static const rp_msi_wcolumn_t svcinstall_cols[] = { { "ServiceInstall", KEY_S(72) }, { "Name", S(255) }, { "DisplayName", L_N(255) },
                                                    { "ServiceType", I4 }, { "StartType", I4 }, { "ErrorControl", I4 },
                                                    { "LoadOrderGroup", S_N(255) }, { "Dependencies", S_N(255) },
                                                    { "StartName", S_N(255) }, { "Password", S_N(255) },
                                                    { "Arguments", S_N(255) }, { "Component_", S(72) },
                                                    { "Description", L_N(255) } };
static const rp_msi_wcolumn_t svccontrol_cols[] = { { "ServiceControl", KEY_S(72) }, { "Name", L(255) }, { "Event", I2 },
                                                    { "Arguments", S_N(255) }, { "Wait", I2_N }, { "Component_", S(72) } };
static const rp_msi_wcolumn_t font_cols[] = { { "File_", KEY_S(72) }, { "FontTitle", S_N(128) } };
static const rp_msi_wcolumn_t lockperm_cols[] = { { "MsiLockPermissionsEx", KEY_S(72) }, { "LockObject", S(72) },
                                                  { "Table", S(32) }, { "SDDLText", S(0) }, { "Condition", S_N(255) } };
static const rp_msi_wcolumn_t binary_cols[] = { { "Name", KEY_S(72) }, { "Data", 0x0900u } };
static const rp_msi_wcolumn_t icon_cols[] = { { "Name", KEY_S(72) }, { "Data", 0x0900u } };
// RFC-0031 B11: the author's embedded UI handler DLL and its bytes.
// RFC-0031 B9 (Microsoft Learn: "MsiAssembly Table", "MsiAssemblyName Table").
static const rp_msi_wcolumn_t assembly_cols[] = { { "Component_", KEY_S(72) }, { "Feature_", S(38) }, { "File_Manifest", S_N(72) },
                                                  { "File_Application", S_N(72) }, { "Attributes", I2_N } };
static const rp_msi_wcolumn_t assemblyname_cols[] = { { "Component_", KEY_S(72) }, { "Name", KEY_S(255) }, { "Value", S(255) } };
// RFC-0031 B13 (Microsoft Learn: "MsiDigitalSignature Table", "MsiDigitalCertificate Table").
static const rp_msi_wcolumn_t digsig_cols[] = { { "Table", KEY_S(32) }, { "SignObject", KEY_S(72) }, { "DigitalCertificate_", S(72) },
                                                { "Hash", 0x1900u } };
static const rp_msi_wcolumn_t digcert_cols[] = { { "DigitalCertificate", KEY_S(72) }, { "CertData", 0x0900u } };
// The helper's own messages per language (plan 2026-12-01-texts-in-tables M1), read by RpPreflight,
// RpMaintain, RpReportPrepare, RpGuardDirs and RpSaveLog - not properties.
static const rp_msi_wcolumn_t rpmsg_cols[] = { { "Lang", KEY_S(16) }, { "Id", KEY_S(72) }, { "Text", L_N(0) } };
static const rp_msi_wcolumn_t embeddedui_cols[] = { { "MsiEmbeddedUI", KEY_S(72) }, { "FileName", S(255) }, { "Attributes", I2 },
    { "MessageFilter", I4_N }, { "Data", 0x0900u } };
static const rp_msi_wcolumn_t condition_cols[] = { { "Feature_", KEY_S(38) }, { "Level", KEY_I2 }, { "Condition", S_N(255) } };
static const rp_msi_wcolumn_t sequence_cols[] = { { "Action", KEY_S(72) }, { "Condition", S_N(255) }, { "Sequence", I2_N } };

// ---- directories and short names -------------------------------------------------------------

typedef struct {
    char *key;
    char *parent;           // NULL for TARGETDIR
    char *logical;          // stable path text used for derived keys
    char *long_name;        // NULL for TARGETDIR and standard folders
    char *short_name;
    rp_pos_t pos;           // the [dir.*] or [folder.*] that made it (for diagnostics)
} dnode_t;

typedef struct {
    keep_t        *k;
    dnode_t       *v;
    size_t         count, cap;
    const rp_ir_t *ir;
    char         **sc_short;    // short names of ir->shortcuts, same order
    char         **cp_short;    // short names of ir->copies, same order
    char         **ini_short;   // short names of ir->inis' files, same order
} dirs_t;

static dnode_t *find_node(dirs_t *d, const char *key) {
    for (size_t i = 0; i < d->count; ++i) {
        if (strcmp(d->v[i].key, key) == 0) return &d->v[i];
    }
    return NULL;
}

static dnode_t *add_node(dirs_t *d, char *key, char *parent, char *logical, char *long_name) {
    if (d->count == d->cap) {
        size_t ncap = d->cap ? d->cap * 2 : 16;
        dnode_t *v = rp_mem_alloc(d->k->alloc, ncap, sizeof *v);
        if (v == NULL) {
            d->k->nomem = true;
            return NULL;
        }
        if (d->count) memcpy(v, d->v, d->count * sizeof *v);
        rp_mem_free(d->k->alloc, d->v);
        d->v = v;
        d->cap = ncap;
    }
    dnode_t *n = &d->v[d->count++];
    *n = (dnode_t){ key, parent, logical, long_name, NULL, { 0, 0 } };
    return n;
}

static const char *standard_folder(const char *base, rp_arch_t arch) {
    bool w64 = arch != RP_ARCH_X86;
    static const char *const map[][3] = {
        { "ProgramFiles", "ProgramFiles64Folder", "ProgramFilesFolder" },
        { "ProgramFiles32", "ProgramFilesFolder", "ProgramFilesFolder" },
        { "CommonFiles", "CommonFiles64Folder", "CommonFilesFolder" },
        { "AppData", "AppDataFolder", "AppDataFolder" },
        { "LocalAppData", "LocalAppDataFolder", "LocalAppDataFolder" },
        { "CommonAppData", "CommonAppDataFolder", "CommonAppDataFolder" },
        { "StartMenu", "StartMenuFolder", "StartMenuFolder" },
        { "Programs", "ProgramMenuFolder", "ProgramMenuFolder" },
        { "Desktop", "DesktopFolder", "DesktopFolder" },
        { "Startup", "StartupFolder", "StartupFolder" },
        { "Windows", "WindowsFolder", "WindowsFolder" },
        { "System", "System64Folder", "SystemFolder" },
        { "Fonts", "FontsFolder", "FontsFolder" },
        { "Temp", "TempFolder", "TempFolder" },
        { "TARGETDIR", "TARGETDIR", "TARGETDIR" },      // a merge module's root
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; ++i) {
        if (strcmp(base, map[i][0]) == 0) return map[i][w64 ? 1 : 2];
    }
    return NULL;
}

// Logical path of an IR dir's final folder: "<standard folder>/<part>/..." (recursive).
static char *ir_dir_logical(dirs_t *d, const rp_ir_dir_t *dir, size_t depth) {
    if (depth > d->ir->dir_count) return NULL;
    const char *head;
    if (dir->base.ptr) {
        head = standard_folder(rp_cs(dir->base), d->ir->arch);
    } else {
        const rp_ir_dir_t *p = rp_ir_find_dir(d->ir, dir->parent);
        head = p ? ir_dir_logical(d, p, depth + 1) : NULL;
    }
    if (head == NULL) return NULL;
    char *s = kdup(d->k, head);
    for (size_t i = 0; s && i < dir->part_count; ++i) s = kprintf(d->k, "{}/{}", s, dir->parts[i]);
    return s;
}

static bool valid_83(const char *name) {
    size_t n = strlen(name);
    const char *dot = strchr(name, '.');
    if (n == 0 || n > 12 || (dot && strchr(dot + 1, '.'))) return false;
    size_t base = dot ? (size_t)(dot - name) : n, ext = dot ? n - base - 1 : 0;
    if (base == 0 || base > 8 || ext > 3 || (dot && ext == 0)) return false;
    for (size_t i = 0; i < n; ++i) {
        char c = name[i];
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

typedef struct {
    const char *long_name;
    char      **short_out;
    size_t      at;             // place before sorting (assign_short)
} sib_t;

static int cmp_sib(const void *x, const void *y) {
    const sib_t *a = x, *b = y;
    int r = strcmp(a->long_name, b->long_name);
    return r ? r : a->at < b->at ? -1 : a->at > b->at;      // equal names keep their order
}

// The short names a folder has taken, upper cased (8.3 names are ASCII), and for each stem and
// extension the number its next STEM~N.EXT starts from. Names are only ever added, so every
// number below the last one a stem took is still taken. Without the maps (out of memory) the
// names are compared one by one, as before.
typedef struct {
    proven_map_t taken, next;
    bool         ok;
    sib_t       *s;
    size_t       n;
} shortset_t;

static void upper_83(const char *in, char out[16]) {
    size_t i = 0;
    for (; in[i] && i < 15; ++i) out[i] = in[i] >= 'a' && in[i] <= 'z' ? (char)(in[i] - 32) : in[i];
    out[i] = '\0';
}

static bool short_taken(const shortset_t *t, const char *cand, size_t self) {
    if (t->ok) {
        char up[16];
        upper_83(cand, up);
        return PROVEN_MAP_GET_U8_OWNED(&t->taken, bool, proven_u8str_view_from_cstr(up)) != NULL;
    }
    for (size_t j = 0; j < t->n; ++j) {
        if (j != self && *t->s[j].short_out && rp_ascii_ieq(*t->s[j].short_out, cand)) return true;
    }
    return false;
}

static void short_take(shortset_t *t, const char *name) {
    if (!t->ok) return;
    char up[16];
    upper_83(name, up);
    if (PROVEN_MAP_SET_U8_OWNED(&t->taken, proven_u8str_view_from_cstr(up), bool, true) != PROVEN_OK) t->ok = false;
}

// Short names for one folder's children, independent of source order: children sorted by long
// name; a valid 8.3 long name is its own short name; others get STEM~N.EXT, unique in the folder.
static void assign_short(keep_t *k, sib_t *s, size_t n) {
    for (size_t i = 0; i < n; ++i) s[i].at = i;
    rp_sort(s, n, sizeof *s, cmp_sib);
    shortset_t set = { .s = s, .n = n };
    proven_result_map_t rt = PROVEN_MAP_INIT_U8_OWNED(k->alloc, bool, n ? n : 1);
    proven_result_map_t rn = PROVEN_MAP_INIT_U8_OWNED(k->alloc, unsigned, 16);
    set.ok = rt.err == PROVEN_OK && rn.err == PROVEN_OK;
    if (rt.err == PROVEN_OK) set.taken = rt.value;
    if (rn.err == PROVEN_OK) set.next = rn.value;
    for (size_t i = 0; i < n; ++i) {
        *s[i].short_out = valid_83(s[i].long_name) ? kdup(k, s[i].long_name) : NULL;
        if (*s[i].short_out) short_take(&set, *s[i].short_out);
    }
    for (size_t i = 0; i < n; ++i) {
        if (*s[i].short_out) continue;
        const char *nm = s[i].long_name, *dot = strrchr(nm, '.');
        char stem[8] = "", ext[4] = "";
        size_t sn = 0, en = 0;
        for (const char *p = nm; *p && p != dot && sn < 6; ++p) {
            char c = *p;
            if (c >= 'a' && c <= 'z') c = (char)(c - 32);
            if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') stem[sn++] = c;
        }
        if (dot) {
            for (const char *p = dot + 1; *p && en < 3; ++p) {
                char c = *p;
                if (c >= 'a' && c <= 'z') c = (char)(c - 32);
                if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-') ext[en++] = c;
            }
        }
        if (sn == 0) {
            memcpy(stem, "RP", 3);
            sn = 2;
        }
        stem[sn] = '\0';
        ext[en] = '\0';
        char se[16];                        // the stem and extension the number counts for
        (void)proven_fmt_to(se, sizeof se, "{}|{}", proven_arg_cstr(stem), proven_arg_cstr(ext));
        const unsigned *from = set.ok ? PROVEN_MAP_GET_U8_OWNED(&set.next, unsigned, proven_u8str_view_from_cstr(se)) : NULL;
        for (unsigned num = from ? *from : 1; num < 1000000; ++num) {
            char cand[16], digits[8];
            int dn = rp_fmt_n(proven_fmt_to(digits, sizeof digits, "{}", proven_arg_u32(num)));
            size_t keepn = sn;
            if (keepn + 1 + (size_t)dn > 8) keepn = 8 - 1 - (size_t)dn;
            (void)proven_fmt_to(cand, sizeof cand, "{}~{}{}{}", proven_arg_cstr_n(stem, (int)keepn), proven_arg_cstr(digits), proven_arg_cstr(en ? "." : ""), proven_arg_cstr(ext));
            if (!short_taken(&set, cand, i)) {
                *s[i].short_out = kdup(k, cand);
                if (*s[i].short_out) short_take(&set, cand);
                if (set.ok && PROVEN_MAP_SET_U8_OWNED(&set.next, proven_u8str_view_from_cstr(se), unsigned, num + 1) != PROVEN_OK) set.ok = false;
                break;
            }
        }
    }
    if (rt.err == PROVEN_OK) proven_map_destroy(&set.taken);
    if (rn.err == PROVEN_OK) proven_map_destroy(&set.next);
}

// ---- lowering --------------------------------------------------------------------------------

typedef struct {
    const rp_ir_file_t *f;
    char               *key;
    char               *comp;
    char               *dir_key;
    char               *short_name;
    const uint8_t      *data;       // mapped (RFC-0013 E1)
    size_t              size;
    rp_map_t           *map;
    uint8_t             md5[16];    // of the bytes as first read; checked again at the end
} lfile_t;

// `SHORT|Long` (or Long alone when it is its own short name) must fit a `width`-wide column
// (255; Shortcut.Name 128). Returns 0 when it fits, else the long name's length; *most is the
// longest name that would fit.
static size_t name_cell_excess_w(const char *short_name, const char *long_name, size_t width, size_t *most) {
    rp_text_result_t a = rp_utf8_to_utf16((const uint8_t *)long_name, strlen(long_name), NULL, 0);
    size_t extra = strcmp(short_name, long_name) != 0 ? strlen(short_name) + 1 : 0;   // ASCII short name and '|'
    *most = width - extra;
    return a.err == PROVEN_OK && a.units + extra <= width ? 0 : a.units;
}

static size_t name_cell_excess(const char *short_name, const char *long_name, size_t *most) {
    return name_cell_excess_w(short_name, long_name, 255, most);
}

// The Directory key of a dir ID: a [dir.*] that is a known folder itself (path = "Fonts") has no
// row of its own and stands for the standard folder property.
static const char *dkey(const rp_ir_t *ir, proven_u8str_view_t id) {
    for (size_t i = 0; id.ptr && i < ir->dir_count; ++i) {
        const rp_ir_dir_t *d = &ir->dirs[i];
        if (d->part_count == 0 && d->base.ptr && RP_EQ(d->id, id)) {
            const char *std = standard_folder(rp_cs(d->base), ir->arch);
            return std ? std : rp_cs(id);
        }
    }
    return rp_cs(id);
}

// The Directory key a shortcut goes to: a known folder's standard property, or its dir.
static const char *shortcut_dir_key(const rp_ir_t *ir, const rp_ir_shortcut_t *sc) {
    const char *std = standard_folder(rp_cs(sc->dir), ir->arch);
    bool known = RP_EQ(sc->dir, "Programs") || RP_EQ(sc->dir, "Desktop") || RP_EQ(sc->dir, "StartMenu") ||
                 RP_EQ(sc->dir, "Startup");
    return known && std ? std : dkey(ir, sc->dir);
}

typedef struct { const char *key; size_t at; } keyat_t;

static int cmp_keyat(const void *x, const void *y) {
    const keyat_t *a = x, *b = y;
    int r = strcmp(a->key, b->key);
    return r ? r : a->at < b->at ? -1 : a->at > b->at;      // equal keys keep their order
}

// The index in v (sorted by cmp_keyat) of the first element whose key is not below `key`.
static size_t first_with(const keyat_t *v, size_t n, const char *key) {
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(v[mid].key, key) < 0) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

// The place of the last element of v (sorted by cmp_keyat) whose key is `key`, or SIZE_MAX.
static size_t last_with(const keyat_t *v, size_t n, const char *key) {
    size_t lo = 0, hi = n;                  // the first element after the keys <= key
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(v[mid].key, key) <= 0) lo = mid + 1;
        else hi = mid;
    }
    return lo > 0 && strcmp(v[lo - 1].key, key) == 0 ? v[lo - 1].at : SIZE_MAX;
}

// The files in File key byte order.
static proven_err_t sort_by_key(proven_allocator_t alloc, lfile_t *files, size_t n) {
    keyat_t *ord = rp_mem_alloc(alloc, n, sizeof *ord);
    lfile_t *tmp = rp_mem_alloc(alloc, n, sizeof *tmp);
    if (ord == NULL || tmp == NULL) {
        rp_mem_free(alloc, ord);
        rp_mem_free(alloc, tmp);
        return PROVEN_ERR_NOMEM;
    }
    for (size_t i = 0; i < n; ++i) ord[i] = (keyat_t){ files[i].key, i };
    rp_sort(ord, n, sizeof *ord, cmp_keyat);
    for (size_t i = 0; i < n; ++i) tmp[i] = files[ord[i].at];
    memcpy(files, tmp, n * sizeof *files);
    rp_mem_free(alloc, ord);
    rp_mem_free(alloc, tmp);
    return PROVEN_OK;
}

static const char *arch_text(rp_arch_t a) { return a == RP_ARCH_X64 ? "x64" : a == RP_ARCH_ARM64 ? "arm64" : "x86"; }

// Text that goes into a Formatted column shows brackets literally (RFC-0002 6).
static char *escape_formatted(keep_t *k, proven_u8str_view_t s) {
    rp_buf_t b = rp_buf_new(k->alloc, 1u << 20);
    for (size_t i = 0; i < s.size; ++i) {
        if (s.ptr[i] == '[') rp_buf_puts(&b, "[\\[]");
        else if (s.ptr[i] == ']') rp_buf_puts(&b, "[\\]]");
        else rp_buf_byte(&b, s.ptr[i]);
    }
    rp_buf_byte(&b, 0);
    uint8_t *out;
    size_t n;
    if (rp_buf_take(&b, &out, &n) != PROVEN_OK) return keep(k, NULL);
    return keep(k, (char *)out);
}

void rp_build_files_free(proven_allocator_t alloc, rp_build_file_t *files, size_t count) {
    for (size_t i = 0; files && i < count; ++i) {
        rp_mem_free(alloc, files[i].name);
        rp_mem_free(alloc, files[i].data);
    }
    rp_mem_free(alloc, files);
}

// The face of a license shown as text: the language's ([ui] font-xx or its built-in face) by a
// name RTF can carry, else the language's built-in face (the model warns, RP1319); a license common
// to every language gets the Korean face when it has Hangul (the face also shows Latin), else
// English's.
static const char *rtf_face(const char *face, const char *code) {
    const char *a = rp_ui_face_ascii(face);
    if (a) return a;
    static const char *const builtin[][2] = { { "ko", "Malgun Gothic" }, { "ja", "Yu Gothic UI" }, { "zh", "Microsoft YaHei UI" }, { "zh_TW", "Microsoft JhengHei UI" },
                                              { "th", "Leelawadee UI" } };
    for (size_t k = 0; k < sizeof builtin / sizeof builtin[0]; ++k) {
        if (strcmp(code, builtin[k][0]) == 0) return builtin[k][1];
    }
    return "Segoe UI";
}

static bool has_hangul(const uint8_t *t, size_t n) {
    for (size_t i = 0; i + 2 < n; ++i) {
        if (t[i] == 0xEA && t[i + 1] >= 0xB0) return true;      // U+AC00..U+AFFF
        if (t[i] >= 0xEB && t[i] <= 0xEC) return true;          // U+B000..U+CFFF
        if (t[i] == 0xED && t[i + 1] <= 0x9E) return true;      // U+D000..U+D7BF
        if (t[i] == 0xE1 && t[i + 1] >= 0x84 && t[i + 1] <= 0x87) return true;   // U+1100..U+11FF jamo
    }
    return false;
}

static bool ends_with_rtf(const char *s) {
    size_t n = strlen(s);
    return n > 4 && s[n - 4] == '.' && (s[n - 3] | 32) == 'r' && (s[n - 2] | 32) == 't' && (s[n - 1] | 32) == 'f';
}

// An .ico loaded into the Icon table (RFC-0013 A1).
typedef struct {
    const char *source, *name;
    uint8_t    *data;
} icon_t;

static const char *icon_name(proven_allocator_t alloc, keep_t *k, rows_t *icon, icon_t *icons, size_t *n, const char *source,
                             proven_err_t *err) {
    if (source == NULL || *err != PROVEN_OK) return NULL;
    for (size_t i = 0; i < *n; ++i) {
        if (strcmp(icons[i].source, source) == 0) return icons[i].name;
    }
    uint8_t *data = NULL;
    size_t len = 0;
    *err = rp_pal_read_file(alloc, source, 1u << 22, &data, &len);
    if (*err != PROVEN_OK) return NULL;
    char num[24];
    (void)proven_fmt_to(num, sizeof num, "{}", proven_arg_u64(*n + 1));
    const char *name = kprintf(k, "RpIcon{}.ico", num, NULL);
    icons[(*n)++] = (icon_t){ source, name, data };
    s_(icon, RP_V(name)); b_(icon, data, len);
    return name;
}

// The tables of one package, and what their parts share while write_package fills them in order.
typedef struct {
    proven_allocator_t alloc;
    const rp_ir_t     *ir;
    keep_t            *k;
    lfile_t           *files;
    size_t             nfiles;
    dirs_t            *dirs;
    rp_srcdiags_t     *diags;
    rows_t property, directory, component, feature, featurecomp, file, filehash, media, upgrade, customaction, iexec, iui,
        aexec, aui, advt, createfolder, registry, removereg, shortcut, removefile, duplicate, environment, inifile, removeini, launch,
        appsearch, reglocator, drlocator, signature, complocator, svcinstall, svccontrol, font, lockperm, binary, icon, condition,
        movefile, odbcdriver, odbcattr, odbcsource, odbcsattr, publish, isolated, embeddedui, digsig, digcert, assembly, assemblyname,
        rpmsg;
    rp_cab_signer_t *signer;            // RFC-0031 B13: external cabinets signed (NULL: not)
    icon_t          *icons;            // the Icon table's .ico files, in order of first use
    size_t           nicons;
    proven_err_t     icon_err;
    int32_t          comp_attr;        // a file's or folder's component: 64-bit unless x86
    bool             any_write, any_remove, any_qword, any_rplan, any_purge, any_others, cleanup, preflight, reg_bad, menu, maintain, details, report, ready, browse;
    bool             extra;            // the preflight looks for what was not installed in the product's folders (extra-files)
    const char      *qplan;            // RP_QWORDS
    const char      *rplan;            // RP_REMOVES ([remove] upgrade = false)
    const char      *pplan;            // RP_PURGE ([remove] recursive, [registry] on = "uninstall")
    const char      *newer_cond, *older_cond;   // RP_RefuseDowngrade's and RP_RefuseOld's conditions (refusal)
    size_t          *group_end, ngroups;   // cabinet g holds files [group_end[g - 1], group_end[g])
    rp_msi_wstream_t *streams;         // embedded cabinets
    rp_build_file_t *ext;              // or external ones
    size_t           nstreams;
    rp_ui_t         *ui;
    uint8_t         *lic, *rtf, *banner, *lang_rtf[RP_UI_LANG_MAX];
    rp_ui_control_image_t *ctl_imgs;    // B10: bitmap dialog-controls' bytes, alive until the package is written
    size_t           nctl_img;
    rp_ui_control_image_t *bb_imgs;     // B10: billboards' bytes
    size_t           nbb_img;
    uint8_t         *act_bin[64];      // RFC-0031 B6: Binary-table DLLs of single actions, freed at the end
    size_t           act_bin_count;
    int              instance;         // RFC-0031 B12: 0 = the base package, K >= 1 = the K-th instance variant
    size_t           folder_searches;  // lower_profile_dirs' AppSearch rows
} pkg_t;

// RFC-0031 B12: the UUID namespace for a component GUID. The base (instance 0) keeps the original
// namespace so every existing package is byte-identical; each instance derives distinct component
// GUIDs, which the MSI component rules require for an instance in its own folder.
static const char *comp_ns(const pkg_t *pk) {
    if (pk->instance == 0) return "rubrapack.component";
    char num[16];
    (void)proven_fmt_to(num, sizeof num, "{}", proven_arg_i32(pk->instance));
    return kprintf(pk->k, "rubrapack.component/i{}", num, NULL);
}

// Property: identity, scope, [arp], [property.*] and the lists of secure and hidden properties.
// The package's upgrade code - or, for an instance (RFC-0031 B12), one of its own derived from it and
// the instance's number: instances that shared one found each other in FindRelatedProducts, so a new
// instance was refused as a downgrade and a later version would have removed its siblings (x80-vm).
// Each instance's later versions carry the same derived code and upgrade that instance alone.
static const char *upgrade_code_of(pkg_t *pk) {
    if (pk->instance <= 0) return rp_cs(pk->ir->upgrade_code);
    char ik[16], guid[39];
    (void)proven_fmt_to(ik, sizeof ik, "i{}", proven_arg_i32(pk->instance));
    const char *fields[] = { rp_cs(pk->ir->upgrade_code), ik };
    rp_uuid_derive("rubrapack.instance-upgrade", fields, 2, guid);
    return kdup(pk->k, guid);
}

static void lower_properties(pkg_t *pk, const char *product_code) {
    proven_allocator_t alloc = pk->alloc;
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    char version3[24];
    (void)proven_fmt_to(version3, sizeof version3, "{}.{}.{}", proven_arg_u32(ir->version_parts[0]), proven_arg_u32(ir->version_parts[1]), proven_arg_u32(ir->version_parts[2]));
    char lang[8];
    (void)proven_fmt_to(lang, sizeof lang, "{}", proven_arg_u32(ir->language));
    s_(&pk->property, PROVEN_LIT("ProductCode")); s_(&pk->property, RP_V(product_code));
    // RFC-0031 B12: an instance variant has its own name so Installed apps shows it separately and
    // its [ProductName]-keyed registry (Shortcuts, Components) does not collide with the base's.
    const char *prodname = rp_cs(ir->name);
    if (pk->instance > 0) {
        char suffix[24];
        (void)proven_fmt_to(suffix, sizeof suffix, " (instance {})", proven_arg_i32(pk->instance));
        prodname = kprintf(k, "{}{}", rp_cs(ir->name), suffix);
    }
    s_(&pk->property, PROVEN_LIT("ProductName")); s_(&pk->property, RP_V(prodname));
    s_(&pk->property, PROVEN_LIT("ProductVersion")); s_(&pk->property, ir->version);
    s_(&pk->property, PROVEN_LIT("Manufacturer")); s_(&pk->property, ir->manufacturer);
    s_(&pk->property, PROVEN_LIT("ProductLanguage")); s_(&pk->property, RP_V(kdup(k, lang)));
    s_(&pk->property, PROVEN_LIT("UpgradeCode")); s_(&pk->property, RP_V(upgrade_code_of(pk)));
    // Scope (RFC-0004 H3): machine ALLUSERS=1; user and dual use the single-package form ALLUSERS=2
    // with MSIINSTALLPERUSER=1 (per-user by default; dual installs per machine with ALLUSERS=1
    // MSIINSTALLPERUSER="" on the command line).
    if (ir->scope == 0) { s_(&pk->property, PROVEN_LIT("ALLUSERS")); s_(&pk->property, PROVEN_LIT("1")); }
    else { s_(&pk->property, PROVEN_LIT("ALLUSERS")); s_(&pk->property, PROVEN_LIT("2")); s_(&pk->property, PROVEN_LIT("MSIINSTALLPERUSER")); s_(&pk->property, PROVEN_LIT("1")); }
    if (ir->reboot_suppress) { s_(&pk->property, PROVEN_LIT("REBOOT")); s_(&pk->property, PROVEN_LIT("ReallySuppress")); }
    // Never close the user's programs to free a file (RFC-0003 X4): at /qn Restart Manager shuts
    // down every process holding a file, and fails the installation if one does not close. It is
    // authored here, not passed on the command line, so the old package's removal inside an
    // upgrade obeys it too (observed).
    s_(&pk->property, PROVEN_LIT("MSIRESTARTMANAGERCONTROL")); s_(&pk->property, PROVEN_LIT("Disable"));
    // [arp] and [property.*] (RFC-0003 1). Secure and hidden properties are listed for the engine.
    // Icons (RFC-0013 A1): every .ico once in the Icon table (stream Icon.<Name>), named in order of
    // first use: the installed apps list first, then the shortcuts in ID order.
    pk->icons = rp_mem_alloc(alloc, ir->shortcut_count + 1, sizeof *pk->icons);
    if (pk->icons == NULL) pk->icon_err = PROVEN_ERR_NOMEM;
    const char *arp_icon = pk->icons ? icon_name(alloc, k, &pk->icon, pk->icons, &pk->nicons, rp_cs(ir->arp_icon_source), &pk->icon_err) : NULL;
    if (arp_icon) { s_(&pk->property, PROVEN_LIT("ARPPRODUCTICON")); s_(&pk->property, RP_V(arp_icon)); }
    if (ir->arp_no_modify) { s_(&pk->property, PROVEN_LIT("ARPNOMODIFY")); s_(&pk->property, PROVEN_LIT("1")); }
    if (ir->arp_no_repair) { s_(&pk->property, PROVEN_LIT("ARPNOREPAIR")); s_(&pk->property, PROVEN_LIT("1")); }
    if (ir->arp_no_remove) { s_(&pk->property, PROVEN_LIT("ARPNOREMOVE")); s_(&pk->property, PROVEN_LIT("1")); }
    if (ir->arp_help.ptr) { s_(&pk->property, PROVEN_LIT("ARPHELPLINK")); s_(&pk->property, ir->arp_help); }
    if (ir->arp_about.ptr) { s_(&pk->property, PROVEN_LIT("ARPURLINFOABOUT")); s_(&pk->property, ir->arp_about); }
    char *secure = kdup(k, ir->refuse_below.ptr ? "RP_NEWER_FOUND;RP_OLDER_FOUND;RP_REFUSED_OLD" : "RP_NEWER_FOUND;RP_OLDER_FOUND");
    if (!ir->no_preflight && !ir->module) secure = kprintf(k, "{};{}", secure, "RPCLOSE");     // the answer for a run without UI
    bool users_all = false;         // RFC-0030: the other users' too, for a removal without UI
    for (size_t i = 0; i < ir->remove_count; ++i) users_all |= ir->removes[i].users_all;
    for (size_t i = 0; i < ir->registry_count; ++i) users_all |= ir->registries[i].users_all;
    if (users_all) secure = kprintf(k, "{};{}", secure, "RPPURGEUSERS");
    for (size_t i = 0; i < ir->replace_count; ++i) {      // x47: the replaced products' action properties
        char n[40];
        (void)proven_fmt_to(n, sizeof n, "RP_REPLACED_{}", proven_arg_u32((unsigned)(i & 15)));
        secure = kprintf(k, "{};{}", secure, n);
    }
    char *hidden = NULL;
    for (size_t i = 0; i < ir->property_count; ++i) {
        const rp_ir_property_t *p = &ir->properties[i];
        s_(&pk->property, p->id);
        s_(&pk->property, p->value);
        if (p->secure) secure = kprintf(k, "{};{}", secure, rp_cs(p->id));
        if (p->hidden) hidden = hidden ? kprintf(k, "{};{}", hidden, rp_cs(p->id)) : kdup(k, rp_cs(p->id));
    }
    for (size_t i = 0; i < ir->search_count; ++i) secure = kprintf(k, "{};{}", secure, rp_cs(ir->searches[i].property));
    // What an author's dialog collects runs the elevated part too (RFC-0005 K4).
    for (size_t i = 0; i < ir->dialog_control_count; ++i) {
        const char *pn = rp_cs(ir->dialog_controls[i].property);
        bool listed = false;
        for (size_t j = 0; pn && j < ir->property_count; ++j) listed |= ir->properties[j].secure && RP_EQ(ir->properties[j].id, pn);
        if (pn && !listed) secure = kprintf(k, "{};{}", secure, pn);
    }
    // The language chosen in the dialogs reaches the elevated part (the guard's message, RFC-0012).
    if (ir->ui_lang_count > 1) secure = kprintf(k, "{};{}", secure, "RPLANGUAGE");
    s_(&pk->property, PROVEN_LIT("SecureCustomProperties")); s_(&pk->property, RP_V(secure));
    if (hidden) { s_(&pk->property, PROVEN_LIT("MsiHiddenProperties")); s_(&pk->property, RP_V(hidden)); }
}

// Directory: the folder tree with short|long names.
static void lower_directories(pkg_t *pk) {
    keep_t *k = pk->k;
    dirs_t *dirs = pk->dirs;
    for (size_t i = 0; i < dirs->count; ++i) {
        dnode_t *n = &dirs->v[i];
        s_(&pk->directory, RP_V(n->key));
        s_(&pk->directory, RP_V(n->parent));
        // RFC-0031 B12: an instance variant's top product folder (one directly under a known folder,
        // whose parent has no literal name) gets an " (instance K)" suffix so the instances install
        // to separate folders. Nested folders keep their names (the suffix is only on the top one).
        const char *lname = n->long_name;
        if (pk->instance > 0 && lname && n->parent) {
            const dnode_t *par = find_node(dirs, n->parent);
            if (par && par->long_name == NULL) {
                char suffix[24];
                (void)proven_fmt_to(suffix, sizeof suffix, " (instance {})", proven_arg_i32(pk->instance));
                lname = kprintf(k, "{}{}", n->long_name, suffix);
            }
        }
        if (n->parent == NULL) s_(&pk->directory, PROVEN_LIT("SourceDir"));
        else if (lname == NULL) s_(&pk->directory, PROVEN_LIT("."));
        else if (strcmp(n->short_name, lname) == 0) s_(&pk->directory, RP_V(lname));
        else s_(&pk->directory, RP_V(kprintf(k, "{}|{}", n->short_name, lname)));
    }
}

// Features (Display: 0 hidden, then odd numbers in ID order)
static void lower_features(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    int display = 1;
    for (size_t i = 0; i < ir->feature_count; ++i) {
        const rp_ir_feature_t *f = &ir->features[i];
        s_(&pk->feature, f->id);
        s_(&pk->feature, f->parent);
        s_(&pk->feature, f->title);
        s_(&pk->feature, f->description);
        i_(&pk->feature, f->hidden ? 0 : display);
        if (!f->hidden) display += 2;
        i_(&pk->feature, f->level);
        null_(&pk->feature);
        i_(&pk->feature, (f->required ? 0x10 : 0) | (f->follow_parent ? 0x2 : 0) | (f->no_advertise ? 0x8 : 0));    // UIDisallowAbsent, FollowParent (RFC-0013 A3), DisallowAdvertise (B8)
        if (f->when.ptr) {                  // off (level 0) unless its condition holds (RFC-0013 A2)
            // Only at the first installation: at removal the property is gone, and a feature turned
            // off then would keep its files (observed, r1-vm).
            s_(&pk->condition, f->id); i_(&pk->condition, 0); s_(&pk->condition, RP_V(kprintf(k, "NOT Installed AND NOT ({})", rp_cs(f->when), NULL)));
        }
        if (f->default_when.ptr) {          // x48: level 1 - installed by default - when its condition holds
            s_(&pk->condition, f->id); i_(&pk->condition, 1); s_(&pk->condition, RP_V(kprintf(k, "NOT Installed AND ({})", rp_cs(f->default_when), NULL)));
        }
    }
}

// The dir `id` lies in the user's profile: it is one of the profile's known folders, or its base is.
static bool dir_in_profile(const rp_ir_t *ir, proven_u8str_view_t id) {
    static const char *const profile[] = { "AppData", "LocalAppData", "StartMenu", "Programs", "Desktop", "Startup" };
    for (size_t depth = 0; id.ptr && depth <= ir->dir_count; ++depth) {
        const rp_ir_dir_t *d = rp_ir_find_dir(ir, id);     // IDs are unique once the model is built
        const char *base = d ? rp_cs(d->base) : rp_cs(id);
        if (d == NULL || d->base.ptr) {
            for (size_t i = 0; i < sizeof profile / sizeof profile[0]; ++i) {
                if (strcmp(base, profile[i]) == 0) return true;
            }
            return false;
        }
        id = d->parent;
    }
    return false;
}

#define PROFILE_COMPONENTS "Software\\[Manufacturer]\\[ProductName]\\Components"

// A component in the user's profile (RFC-0029): its key path is an HKCU value, as a shortcut's is
// (ICE38) - Software\[Manufacturer]\[ProductName]\Components, named after the component. The value
// is the component's folder, [dir_key] (2026-11-10): an HKCU value tells Windows nothing about where
// the files are, so the parts read it to know which folders an installed product has files in, and
// lower_profile_dirs finds the profile components by these rows. (0.47.0-0.52.0 wrote 1.)
// Returns the Registry row's key; the caller puts it in KeyPath and 4 in Attributes.
static const char *profile_keypath(pkg_t *pk, const char *ckey, const char *dir_key) {
    keep_t *k = pk->k;
    char rk[23];
    rp_key_derive('R', kprintf(k, "component-keypath:{}", ckey, NULL), rk);
    const char *rkey = kdup(k, rk);
    s_(&pk->registry, RP_V(rkey)); i_(&pk->registry, 1); s_(&pk->registry, PROVEN_LIT(PROFILE_COMPONENTS));
    s_(&pk->registry, RP_V(ckey)); s_(&pk->registry, RP_V(kprintf(k, "[{}]", dir_key, NULL))); s_(&pk->registry, RP_V(ckey));
    pk->any_write = true;
    return rkey;
}

// Whether component `ckey` is removed with the product: not kept (Permanent) and without a condition.
static bool comp_removed(const pkg_t *pk, const char *ckey) {
    const rows_t *t = &pk->component;
    for (size_t r = 0; r + 6 <= t->filled; r += 6) {
        const rp_msi_cell_t *c = &t->cells[r];
        if (c->len == strlen(ckey) && memcmp(c->bytes, ckey, c->len) == 0) return !(t->cells[r + 3].i & 16) && t->cells[r + 4].kind == RP_MSI_NULL;
    }
    return false;
}

// A cell holds exactly the `n` bytes at `p`.
static bool cell_is(const rp_msi_cell_t *c, const char *p, size_t n) {
    return c->kind == RP_MSI_STR && c->len == n && memcmp(c->bytes, p, n) == 0;
}

// Directory `dir` (n bytes) is the Directory row `top` or lies below it.
static bool dir_at_or_below(const pkg_t *pk, const uint8_t *dir, size_t n, const rp_msi_cell_t *top) {
    const rows_t *d = &pk->directory;
    for (size_t depth = 0; depth <= d->filled / 3; ++depth) {
        if (cell_is(top, (const char *)dir, n)) return true;
        const rp_msi_cell_t *parent = NULL;
        for (size_t r = 0; r + 3 <= d->filled && parent == NULL; r += 3) {
            if (cell_is(&d->cells[r], (const char *)dir, n)) parent = &d->cells[r + 1];
        }
        if (parent == NULL || parent->kind != RP_MSI_STR) return false;
        dir = parent->bytes;
        n = parent->len;
    }
    return false;
}

// A Directory key a user can set on the command line or the folder page: a public property
// (upper-case letters, digits, '_' and '.'), not TARGETDIR.
static bool public_dir(const rp_msi_cell_t *c) {
    if (c->kind != RP_MSI_STR || c->len == 0 || c->len > 60 || cell_is(c, "TARGETDIR", 9)) return false;
    bool letter = false;
    for (size_t i = 0; i < c->len; ++i) {
        uint8_t b = c->bytes[i];
        if (b >= 'A' && b <= 'Z') letter = true;
        else if (!(b >= '0' && b <= '9') && b != '_' && b != '.') return false;
    }
    return letter;
}

// RFC-0029 as amended 2026-11-10: Windows finds an installed component's folder from its key path;
// an HKCU value names none, so a per-user product installed elsewhere than its default folder was
// removed and repaired at the default one (observed: x54's inner product, 1721). Each public
// directory with a profile component at or below it keeps its path in
// HKCU\Software\[Manufacturer]\[ProductName]\Folders (a row of such a component, one removed with
// the product when there is one), and AppSearch gives it back at the installed product's own
// maintenance - not to a new version, which goes to its default folder as a per-machine package's
// does (observed). A value on the command line wins. 0.47.0-0.52.0 products have no Folders value.
static void lower_profile_dirs(pkg_t *pk) {
    keep_t *k = pk->k;
    const rows_t *d = &pk->directory;
    const size_t nreg = pk->registry.filled;        // the Components rows; ours are added after
    const size_t pcn = strlen(PROFILE_COMPONENTS);
    for (size_t r = 0; r + 3 <= d->filled; r += 3) {
        const rp_msi_cell_t *top = &d->cells[r];
        if (!public_dir(top)) continue;
        const rp_msi_cell_t *comp = NULL;
        for (size_t g = 0; g + 6 <= nreg; g += 6) {
            const rp_msi_cell_t *c = &pk->registry.cells[g];
            if (!cell_is(&c[2], PROFILE_COMPONENTS, pcn) || c[4].kind != RP_MSI_STR || c[4].len < 3) continue;
            if (!dir_at_or_below(pk, c[4].bytes + 1, c[4].len - 2, top)) continue;      // "[dir]"
            char ckey[80];
            if (c[5].len >= sizeof ckey) continue;
            memcpy(ckey, c[5].bytes, c[5].len);
            ckey[c[5].len] = 0;
            if (comp == NULL || comp_removed(pk, ckey)) comp = &c[5];
            if (comp_removed(pk, ckey)) break;
        }
        if (comp == NULL || pk->folder_searches >= 40) continue;        // sequences 52-91, before LaunchConditions
        char kb[80], cb[80];
        if (comp->len >= sizeof cb) continue;
        memcpy(kb, top->bytes, top->len);           // public_dir: at most 60 bytes
        kb[top->len] = 0;
        memcpy(cb, comp->bytes, comp->len);
        cb[comp->len] = 0;
        const char *key = kdup(k, kb), *ckey = kdup(k, cb);
        char rk[23];
        rp_key_derive('R', kprintf(k, "profile-folder:{}", key, NULL), rk);
        s_(&pk->registry, RP_V(kdup(k, rk))); i_(&pk->registry, 1); s_(&pk->registry, PROVEN_LIT("Software\\[Manufacturer]\\[ProductName]\\Folders"));
        s_(&pk->registry, RP_V(key)); s_(&pk->registry, RP_V(kprintf(k, "[{}]", key, NULL))); s_(&pk->registry, RP_V(ckey));
        const char *found = kprintf(k, "RpFolder_{}", key, NULL);
        s_(&pk->appsearch, RP_V(found)); s_(&pk->appsearch, RP_V(found));
        // type 0: a folder that must exist (a 0.47.0-0.52.0 value of 1 is none); +16 the 64-bit view
        s_(&pk->reglocator, RP_V(found)); i_(&pk->reglocator, 1); s_(&pk->reglocator, PROVEN_LIT("Software\\[Manufacturer]\\[ProductName]\\Folders"));
        s_(&pk->reglocator, RP_V(key)); i_(&pk->reglocator, pk->ir->arch != RP_ARCH_X86 ? 16 : 0);
        const char *act = kprintf(k, "RpKeepDir_{}", key, NULL);
        s_(&pk->customaction, RP_V(act)); i_(&pk->customaction, 51); s_(&pk->customaction, RP_V(key)); s_(&pk->customaction, RP_V(kprintf(k, "[{}]", found, NULL)));
        const char *cnd = kprintf(k, "Installed AND {} AND NOT {}", found, key);
        const int32_t seq = 52 + (int32_t)pk->folder_searches;      // one each (RP1313)
        s_(&pk->iexec, RP_V(act)); s_(&pk->iexec, RP_V(cnd)); i_(&pk->iexec, seq);
        s_(&pk->iui, RP_V(act)); s_(&pk->iui, RP_V(cnd)); i_(&pk->iui, seq);
        pk->any_write = true;
        ++pk->folder_searches;
    }
}

// The folders of the user's profile a component of `ckey` lies in, from `dir_key` up to the known
// folder, each get a RemoveFile row (no file name, at removal: the folder when it is empty), as
// ICE64 wants (RFC-0029). A folder that already has such a row of a component removed with the
// product gets none; one whose rows all belong to kept or conditional components gets another.
static void profile_folders(pkg_t *pk, const char *dir_key, const char *ckey) {
    keep_t *k = pk->k;
    bool removed = comp_removed(pk, ckey);
    for (const dnode_t *n = find_node(pk->dirs, dir_key); n && n->long_name && n->parent; n = find_node(pk->dirs, n->parent)) {
        bool covered = false;
        for (size_t r = 0; r + 5 <= pk->removefile.filled && !covered; r += 5) {
            const rp_msi_cell_t *c = &pk->removefile.cells[r];
            if (c[2].kind != RP_MSI_NULL || c[3].len != strlen(n->key) || memcmp(c[3].bytes, n->key, c[3].len) != 0) continue;
            char owner[73];
            (void)proven_fmt_to(owner, sizeof owner, "{}", proven_arg_cstr_n((const char *)c[1].bytes, (int)c[1].len));
            covered = !removed || comp_removed(pk, owner);
        }
        if (covered) continue;
        char rk[23];
        rp_key_derive('R', kprintf(k, "profile-folder:{}|{}", n->key, ckey), rk);
        s_(&pk->removefile, RP_V(kdup(k, rk))); s_(&pk->removefile, RP_V(ckey)); null_(&pk->removefile);
        s_(&pk->removefile, RP_V(n->key)); i_(&pk->removefile, 2);
    }
}

// Files, components, hashes (in File key order = sequence order)
static const lfile_t *lfile_of(const pkg_t *pk, proven_u8str_view_t id);

// RFC-0031 B9: MsiAssembly (Attributes 0 .NET, 1 Win32; File_Manifest the .NET DLL itself or the
// Win32 manifest; File_Application the program a private one belongs to) and the identity pairs.
static void lower_assemblies(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    for (size_t i = 0; i < pk->nfiles; ++i) {
        const lfile_t *lf = &pk->files[i];
        const rp_ir_file_t *f = lf->f;
        if (f->assembly == RP_ASM_NONE) continue;
        const lfile_t *app = f->assembly_for.ptr ? lfile_of(pk, f->assembly_for) : NULL;
        s_(&pk->assembly, RP_V(lf->comp)); s_(&pk->assembly, f->feature);
        s_(&pk->assembly, RP_V(f->assembly == RP_ASM_WIN32 ? rp_cs(f->manifest) : lf->key));
        s_(&pk->assembly, RP_V(app ? app->key : NULL));
        i_(&pk->assembly, f->assembly == RP_ASM_WIN32 ? 1 : 0);
        for (size_t n = 0; n < 6 && f->asm_names[n][0]; ++n) {
            s_(&pk->assemblyname, RP_V(lf->comp)); s_(&pk->assemblyname, RP_V(f->asm_names[n][0])); s_(&pk->assemblyname, RP_V(f->asm_names[n][1]));
        }
    }
    (void)ir;
}

static void lower_files(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    lfile_t *files = pk->files;
    size_t nfiles = pk->nfiles;
    for (size_t i = 0; i < nfiles; ++i) {
        lfile_t *lf = &files[i];
        char guid[39];
        // In the user's profile: an HKCU key path, and so a GUID of its own (RFC-0029). A GUID the
        // source fixed keeps the file as the key path (RP1320).
        bool profile = lf->f->component_guid.ptr == NULL && dir_in_profile(ir, lf->f->dir);
        if (lf->f->component_guid.ptr) {
            (void)proven_fmt_to(guid, sizeof guid, "{}", proven_arg_cstr(rp_cs(lf->f->component_guid)));
        } else {
            const char *logical = kprintf(k, "{}/{}", rp_cs(lf->f->dir), rp_cs(lf->f->name));
            const char *fields[] = { rp_cs(ir->upgrade_code), "machine", arch_text(ir->arch), logical, profile ? "file-hkcu" : "file", lf->key };
            rp_uuid_derive(comp_ns(pk), fields, 6, guid);
        }
        // A Win32 assembly's manifest is a second file of its DLL's component (RFC-0031 B9).
        if (lf->f->manifest_of.ptr == NULL) {
            s_(&pk->component, RP_V(lf->comp));
            s_(&pk->component, RP_V(kdup(k, guid)));
            s_(&pk->component, RP_V(lf->dir_key));
            // keep: Permanent, left at removal (RFC-0013 A7); a DLL isolated for a program counts its
            // users (SharedDllRefCount, ICE62).
            i_(&pk->component, pk->comp_attr | (lf->f->keep ? 16 : 0) | (profile ? 4 : 0) | (lf->f->isolate_for.ptr ? 8 : 0));
            s_(&pk->component, lf->f->when);                            // RFC-0013 A2
            s_(&pk->component, RP_V(profile ? profile_keypath(pk, lf->comp, lf->dir_key) : lf->key));
            if (profile || dir_in_profile(ir, lf->f->dir)) profile_folders(pk, lf->dir_key, lf->comp);      // ICE64, a fixed GUID too

            s_(&pk->featurecomp, lf->f->feature);
            s_(&pk->featurecomp, RP_V(lf->comp));
        }

        s_(&pk->file, RP_V(lf->key));
        s_(&pk->file, RP_V(lf->comp));
        if (RP_EQ(lf->short_name, lf->f->name)) s_(&pk->file, lf->f->name);
        else s_(&pk->file, RP_V(kprintf(k, "{}|{}", lf->short_name, rp_cs(lf->f->name))));
        i_(&pk->file, (int32_t)lf->size);
        // Versioned files carry their version and language; the others get a hash row.
        rp_pe_info_t pi;
        bool versioned = rp_pe_read(lf->data, lf->size, &pi) == PROVEN_OK && pi.has_version;
        if (versioned) {
            char vtext[32], ltext[8];
            (void)proven_fmt_to(vtext, sizeof vtext, "{}.{}.{}.{}", proven_arg_u32(pi.version[0]), proven_arg_u32(pi.version[1]), proven_arg_u32(pi.version[2]), proven_arg_u32(pi.version[3]));
            (void)proven_fmt_to(ltext, sizeof ltext, "{}", proven_arg_u32(pi.language));
            s_(&pk->file, RP_V(kdup(k, vtext)));
            s_(&pk->file, RP_V(kdup(k, ltext)));
        } else {
            null_(&pk->file);
            null_(&pk->file);
        }
        i_(&pk->file, lf->f->vital ? 512 : 0);
        i_(&pk->file, (int32_t)(i + 1));
        if (versioned) continue;

        uint8_t d[16];
        memcpy(d, lf->md5, sizeof lf->md5);
        s_(&pk->filehash, RP_V(lf->key));
        i_(&pk->filehash, 0);
        for (int p = 0; p < 4; ++p) {
            uint32_t w = (uint32_t)d[4 * p] | ((uint32_t)d[4 * p + 1] << 8) | ((uint32_t)d[4 * p + 2] << 16) |
                         ((uint32_t)d[4 * p + 3] << 24);
            i_(&pk->filehash, (int32_t)w);
        }
    }
}

static int cmp_cstr(const void *a, const void *b) { return strcmp(*(const char *const *)a, *(const char *const *)b); }

// One field of a helper DLL plan (RFC-0001 9.6.1): "<UTF-16 length>:" and the text.
static const char *plan_field(keep_t *k, const char *plan, const char *field) {
    rp_text_result_t u = rp_utf8_to_utf16((const uint8_t *)field, strlen(field), NULL, 0);
    char head[24];
    (void)proven_fmt_to(head, sizeof head, "{}:", proven_arg_u64(u.units));
    return kprintf(k, "{}{}", kprintf(k, "{}{}", plan, head), field);
}

// [registry.*] (RFC-0004): own component per value (key path = the value) unless `with`.
static void lower_registry(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    lfile_t *files = pk->files;
    size_t nfiles = pk->nfiles;
    for (size_t i = 0; i < ir->registry_count; ++i) {
        const rp_ir_registry_t *r = &ir->registries[i];
        const char *ckey = NULL;
        if (r->with_file.ptr) {
            for (size_t j = 0; j < nfiles; ++j) {
                if (RP_EQ(files[j].key, r->with_file)) ckey = files[j].comp;
            }
        } else {
            char comp[23], guid[39];
            const char *ident = kprintf(k, "registry:{}", rp_cs(r->id), NULL);
            rp_key_derive('C', ident, comp);
            static const char *const roots[] = { "HKMU", "HKCR", "HKCU", "HKLM" };  // index root + 1
            const char *logical = kprintf(k, "{}\\{}", roots[r->root + 1], rp_cs(r->key));
            logical = kprintf(k, "{}\\{}", logical, r->name.ptr ? rp_cs(r->name) : "");
            const char *fields[] = { rp_cs(ir->upgrade_code), "machine", r->view32 ? "x86" : arch_text(ir->arch), logical, "registry", rp_cs(r->id)};
            rp_uuid_derive(comp_ns(pk), fields, 6, guid);
            ckey = kdup(k, comp);
            bool keypath = !r->remove && r->type != RP_REG_QWORD;     // a qword has no Registry row
            int32_t attr = (keypath ? 4 : 0) | (ir->arch != RP_ARCH_X86 && !r->view32 ? 256 : 0) | (r->keep ? 16 : 0);
            s_(&pk->component, RP_V(ckey));
            s_(&pk->component, RP_V(kdup(k, guid)));
            s_(&pk->component, PROVEN_LIT("TARGETDIR"));
            i_(&pk->component, attr);
            s_(&pk->component, r->when);
            if (!keypath) null_(&pk->component);
            else s_(&pk->component, r->id);
            s_(&pk->featurecomp, r->feature);
            s_(&pk->featurecomp, RP_V(ckey));
        }
        if (ckey == NULL) {
            pk->reg_bad = true;                     // the IR checked `with`; unreachable
            break;
        }
        const char *key = escape_formatted(k, r->key);
        const char *name = r->name.ptr ? escape_formatted(k, r->name) : NULL;
        if (r->purge) {         // the helper DLL's, at a real removal (RP_PURGE: k, root, view, key, component;
                                // K: every user's too, when the removal is told so - RFC-0030)
            static const char *const proots[] = { "HKMU", "HKCR", "HKCU", "HKLM" };
            const char *fields[] = { r->users_all ? "K" : "k", proots[r->root + 1], r->view32 || ir->arch == RP_ARCH_X86 ? "32" : "64", rp_cs(r->key), ckey };
            for (size_t f = 0; f < sizeof fields / sizeof fields[0]; ++f) pk->pplan = plan_field(k, pk->pplan, fields[f]);
            pk->any_purge = true;
            pk->any_others |= r->users_all;
            continue;
        }
        if (r->remove) {
            s_(&pk->removereg, r->id); i_(&pk->removereg, (int32_t)r->root); s_(&pk->removereg, RP_V(key));
            s_(&pk->removereg, RP_V(name ? name : "-"));  // no name: the whole key
            s_(&pk->removereg, RP_V(ckey));
            pk->any_remove = true;
            continue;
        }
        if (r->type == RP_REG_QWORD) {      // RFC-0001 9.6: the helper DLL writes it (RP_QWORDS plan)
            static const char *const proots[] = { "HKMU", "HKCR", "HKCU", "HKLM" };
            const char *fields[] = { proots[r->root + 1], r->view32 || ir->arch == RP_ARCH_X86 ? "32" : "64", rp_cs(r->key),
                                     r->name.ptr ? rp_cs(r->name) : "", rp_cs(r->value), ckey, r->keep ? "1" : "0" };
            for (size_t f = 0; f < sizeof fields / sizeof fields[0]; ++f) pk->qplan = plan_field(k, pk->qplan, fields[f]);
            pk->any_qword = true;
            continue;
        }
        const char *value = NULL;
        switch (r->type) {
        case RP_REG_QWORD: break;
        case RP_REG_STRING: value = r->value.ptr[0] == '#' ? kprintf(k, "#{}", rp_cs(r->value), NULL) : rp_cs(r->value); break;
        case RP_REG_EXPAND: value = kprintf(k, "#%{}", rp_cs(r->value), NULL); break;
        case RP_REG_DWORD: value = kprintf(k, "#{}", rp_cs(r->value), NULL); break;
        case RP_REG_BINARY: value = kprintf(k, "#x{}", rp_cs(r->value), NULL); break;
        case RP_REG_MULTI:
            value = "[~]";
            for (size_t j = 0; j < r->item_count; ++j) value = kprintf(k, "{}{}[~]", value, r->items[j]);
            break;
        }
        s_(&pk->registry, r->id); i_(&pk->registry, (int32_t)r->root); s_(&pk->registry, RP_V(key)); s_(&pk->registry, RP_V(name));
        s_(&pk->registry, RP_V(value)); s_(&pk->registry, RP_V(ckey));
        pk->any_write = true;
    }
}

// [package] parent (x46): an add-on writes HKLM (per user HKCU, dual HKMU)
// SOFTWARE\rubrapack\Addons\<parent's UpgradeCode>, value <its ProductCode> = <its name>, in a
// component of its own in every feature, so the value is there exactly while the add-on is installed.
// The main product's removal reads it (RpCleanupPrepare, remove-addons = true).
static void lower_addon(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    if (ir->parent.ptr == NULL || ir->module) return;
    char comp[23], guid[39];
    rp_key_derive('C', "addon:parent", comp);
    const char *fields[] = { rp_cs(ir->upgrade_code), "machine", arch_text(ir->arch), rp_cs(ir->parent), "addon", "parent" };
    rp_uuid_derive(comp_ns(pk), fields, 6, guid);
    const char *ckey = kdup(k, comp);
    s_(&pk->component, RP_V(ckey)); s_(&pk->component, RP_V(kdup(k, guid))); s_(&pk->component, PROVEN_LIT("TARGETDIR"));
    i_(&pk->component, 4 | (ir->arch != RP_ARCH_X86 ? 256 : 0)); null_(&pk->component); s_(&pk->component, PROVEN_LIT("RP_AddonParent"));
    for (size_t i = 0; i < ir->feature_count; ++i) {
        s_(&pk->featurecomp, ir->features[i].id); s_(&pk->featurecomp, RP_V(ckey));
    }
    s_(&pk->registry, PROVEN_LIT("RP_AddonParent")); i_(&pk->registry, ir->scope == 0 ? 2 : ir->scope == 1 ? 1 : -1);
    s_(&pk->registry, RP_V(kprintf(k, "SOFTWARE\\rubrapack\\Addons\\{}", rp_cs(ir->parent), NULL)));
    s_(&pk->registry, PROVEN_LIT("[ProductCode]")); s_(&pk->registry, PROVEN_LIT("[ProductName]")); s_(&pk->registry, RP_V(ckey));
    pk->any_write = true;
}

// [shortcut.*] (RFC-0004): in the target file's component; folders made for them are removed
// again at uninstall (RemoveFile, mode 2), from the shortcut's folder up to the known folder.
static void lower_shortcuts(pkg_t *pk) {
    proven_allocator_t alloc = pk->alloc;
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    lfile_t *files = pk->files;
    size_t nfiles = pk->nfiles;
    dirs_t *dirs = pk->dirs;
    for (size_t i = 0; i < ir->shortcut_count; ++i) {
        const rp_ir_shortcut_t *sc = &ir->shortcuts[i];
        const lfile_t *target = NULL;
        for (size_t j = 0; j < nfiles; ++j) {
            if (RP_EQ(files[j].key, sc->target_file)) target = &files[j];
        }
        if (target == NULL) {
            pk->reg_bad = true;
            break;
        }
        const char *sdir = shortcut_dir_key(ir, sc);
        const char *shortn = dirs->sc_short[i];
        s_(&pk->shortcut, sc->id);
        s_(&pk->shortcut, RP_V(sdir));
        s_(&pk->shortcut, RP_V(RP_EQ(shortn, sc->name) ? rp_cs(sc->name) : kprintf(k, "{}|{}", shortn, rp_cs(sc->name))));
        // Every shortcut has a component of its own (RFC-0013 A2 for `when`, RFC-0016 1 for all):
        // Windows' rules (ICE43, ICE57) treat the Start menu and the desktop as per-user places,
        // even in a per-machine package, and want such a component keyed by an HKCU value, not by
        // a program file. It is in the target file's feature, and it names the target by its folder
        // and name rather than [#File], which would tie it to the file's component (ICE69).
        // An advertised shortcut is the exception: Windows creates it only when its component is the
        // target file's own, keyed by that file (CreateShortcuts joins Component.KeyPath = File;
        // x76-vm: otherwise none is made), and ICE43 does not ask advertised shortcuts for HKCU.
        const char *sc_comp = target->comp;
        bool own = !sc->advertise;
        if (own) {
            char comp[23], guid[39], rk[23];
            rp_key_derive('C', kprintf(k, "shortcut:{}", rp_cs(sc->id), NULL), comp);
            rp_key_derive('R', kprintf(k, "shortcut-when:{}", rp_cs(sc->id), NULL), rk);
            const char *fields[] = { rp_cs(ir->upgrade_code), "machine", arch_text(ir->arch), rp_cs(sc->id), "shortcut", rp_cs(sc->id)};
            rp_uuid_derive(comp_ns(pk), fields, 6, guid);
            sc_comp = kdup(k, comp);
            s_(&pk->component, RP_V(sc_comp)); s_(&pk->component, RP_V(kdup(k, guid))); s_(&pk->component, RP_V(sdir));
            i_(&pk->component, 4 | (ir->arch != RP_ARCH_X86 ? 256 : 0));
            if (sc->when.ptr) s_(&pk->component, sc->when); else null_(&pk->component);
            s_(&pk->component, RP_V(kdup(k, rk)));
            s_(&pk->featurecomp, target->f->feature); s_(&pk->featurecomp, RP_V(sc_comp));
            s_(&pk->registry, RP_V(kdup(k, rk))); i_(&pk->registry, 1); s_(&pk->registry, PROVEN_LIT("Software\\[Manufacturer]\\[ProductName]\\Shortcuts"));
            s_(&pk->registry, sc->id); s_(&pk->registry, PROVEN_LIT("1")); s_(&pk->registry, RP_V(sc_comp));
            pk->any_write = true;
        }
        s_(&pk->shortcut, RP_V(sc_comp));
        // Target: an advertised shortcut names the feature (Windows installs it on demand and
        // repairs it when launched, RFC-0031 B8); an ordinary one names the target file's path.
        if (sc->advertise) s_(&pk->shortcut, target->f->feature);
        else s_(&pk->shortcut, RP_V(kprintf(k, "[{}]{}", target->dir_key, escape_formatted(k, target->f->name))));
        s_(&pk->shortcut, sc->args);                                            // formatted (H2)
        s_(&pk->shortcut, sc->description);                                     // Text, not formatted
        const char *sc_icon = pk->icons ? icon_name(alloc, k, &pk->icon, pk->icons, &pk->nicons, rp_cs(sc->icon_source), &pk->icon_err) : NULL;
        null_(&pk->shortcut);                                                   // Hotkey
        if (sc_icon) { s_(&pk->shortcut, RP_V(sc_icon)); i_(&pk->shortcut, 0); } else { null_(&pk->shortcut); null_(&pk->shortcut); }
        null_(&pk->shortcut);                                                   // ShowCmd
        s_(&pk->shortcut, RP_V(dkey(ir, sc->working_dir)));
        for (const dnode_t *n = find_node(dirs, sdir); n && n->long_name && n->parent; n = find_node(dirs, n->parent)) {
            char rk[23];
            rp_key_derive('R', kprintf(k, "shortcut-folder:{}", n->key, NULL), rk);
            bool seen = false;
            for (size_t r = 0; r + 5 <= pk->removefile.filled; r += 5) {
                const rp_msi_cell_t *c0 = &pk->removefile.cells[r];
                seen |= c0->len == strlen(rk) && memcmp(c0->bytes, rk, c0->len) == 0;
            }
            if (seen) continue;
            s_(&pk->removefile, RP_V(kdup(k, rk))); s_(&pk->removefile, RP_V(own && !sc->when.ptr ? sc_comp : target->comp)); null_(&pk->removefile);
            s_(&pk->removefile, RP_V(n->key)); i_(&pk->removefile, 2);
        }
    }
}

// [remove.*] (RFC-0004): own component in that folder (no key path file), one RemoveFile row.
// A [remove] name for RemoveFile.FileName, whose type wants a short (8.3) name, or "short|long"
// (ICE03 otherwise: "*.cache"). The short pattern keeps the wildcards and cuts the rest to 8.3; a
// volume without long names is the only place it would be used.
static const char *remove_name(keep_t *k, const char *name) {
    if (name == NULL) return NULL;
    const char *dot = strrchr(name, '.');
    size_t nb = dot ? (size_t)(dot - name) : strlen(name), ne = dot ? strlen(dot + 1) : 0;
    bool ok = nb >= 1 && nb <= 8 && ne <= 3 && !(dot && ne == 0) && memchr(name, '.', nb) == NULL;
    char sh[13];
    size_t n = 0;
    for (size_t i = 0; name[i]; ++i) {
        unsigned char ch = (unsigned char)name[i];
        bool plain = (ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch && strchr("*?!#$%&'()-@^_`{}~", ch));
        if (name + i == dot) {
            if (ne) { sh[n++] = '.'; }
            continue;
        }
        if (!plain) ok = false;
        size_t at = dot && name + i > dot ? (size_t)(name + i - dot - 1) : i;
        if (at < (dot && name + i > dot ? 3u : 8u)) sh[n++] = plain ? (char)(ch >= 'a' && ch <= 'z' ? ch - 32 : ch) : '_';
    }
    sh[n] = 0;
    if (ok) return name;
    return kprintf(k, "{}|{}", kdup(k, sh[0] && sh[0] != '.' ? sh : "_"), name);
}

static void lower_removes(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    for (size_t i = 0; i < ir->remove_count; ++i) {
        const rp_ir_remove_t *r = &ir->removes[i];
        char comp[23], guid[39];
        rp_key_derive('C', kprintf(k, "remove:{}", rp_cs(r->id), NULL), comp);
        const char *logical = kprintf(k, "{}/{}", rp_cs(r->dir), r->name.ptr ? rp_cs(r->name) : "");
        // A recursive remove of a folder in the user's profile: its component sits at TARGETDIR, as
        // the registry ones, and creates no folder - a component in the profile wants an HKCU key
        // path (ICE38). Elsewhere the folder is made at installation, by the installer, as before;
        // in the profile with an HKCU key path (RFC-0029).
        bool aside = r->recursive && dir_in_profile(ir, r->dir);
        bool profile = !aside && dir_in_profile(ir, r->dir);
        const char *fields[] = { rp_cs(ir->upgrade_code), "machine", arch_text(ir->arch), logical, profile ? "remove-hkcu" : "remove", rp_cs(r->id)};
        rp_uuid_derive(comp_ns(pk), fields, 6, guid);
        const char *ckey = kdup(k, comp);
        s_(&pk->component, RP_V(ckey)); s_(&pk->component, RP_V(kdup(k, guid))); s_(&pk->component, RP_V(aside ? "TARGETDIR" : dkey(ir, r->dir)));
        i_(&pk->component, (ir->arch != RP_ARCH_X86 ? 256 : 0) | (profile ? 4 : 0)); null_(&pk->component);
        if (profile) s_(&pk->component, RP_V(profile_keypath(pk, ckey, dkey(ir, r->dir)))); else null_(&pk->component);
        s_(&pk->featurecomp, r->feature); s_(&pk->featurecomp, RP_V(ckey));
        if (!aside) { s_(&pk->createfolder, RP_V(dkey(ir, r->dir))); s_(&pk->createfolder, RP_V(ckey)); }       // its key path is the folder (ICE18)
        if (profile) profile_folders(pk, dkey(ir, r->dir), ckey);
        // upgrade = false: the removal part is the helper DLL's (RP_REMOVES: Directory key, pattern or
        // "" for the folder itself, component), which skips it when an upgrade removes this version;
        // the RemoveFile row keeps only the installation part.
        int mode = r->mode;
        if (r->recursive) {     // the helper DLL's, at a real removal (RP_PURGE: d, Directory key, "", "", component;
                                // D: every user's same folder too, when the removal is told so - RFC-0030)
            const char *fields[] = { r->users_all ? "D" : "d", dkey(ir, r->dir), "", "", ckey };
            for (size_t f = 0; f < sizeof fields / sizeof fields[0]; ++f) pk->pplan = plan_field(k, pk->pplan, fields[f]);
            pk->any_purge = true;
            pk->any_others |= r->users_all;
            // The folder itself, when it is left empty, also goes the installer's way: a folder of
            // the user's profile has to be in RemoveFile (ICE64). Nothing in it is touched by this.
            s_(&pk->removefile, r->id); s_(&pk->removefile, RP_V(ckey)); null_(&pk->removefile); s_(&pk->removefile, RP_V(dkey(ir, r->dir)));
            i_(&pk->removefile, 2);
            continue;
        }
        if (r->keep_on_upgrade) {
            const char *fields[] = { dkey(ir, r->dir), r->name.ptr ? rp_cs(r->name) : "", ckey };
            for (size_t f = 0; f < sizeof fields / sizeof fields[0]; ++f) pk->rplan = plan_field(k, pk->rplan, fields[f]);
            pk->any_rplan = true;
            mode &= 1;
        }
        if (mode == 0) continue;
        s_(&pk->removefile, r->id); s_(&pk->removefile, RP_V(ckey)); s_(&pk->removefile, RP_V(remove_name(k, rp_cs(r->name)))); s_(&pk->removefile, RP_V(dkey(ir, r->dir)));
        i_(&pk->removefile, mode);
    }
}

// [env.*] (RFC-0004): system variables ('*'), each its own component under TARGETDIR. With '-'
// the engine undoes it at uninstall: a set variable is deleted, appended or prepended text is
// taken out and the rest kept; without '-' (keep) nothing is undone (observed).
static void lower_env(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    for (size_t i = 0; i < ir->env_count; ++i) {
        const rp_ir_env_t *e = &ir->envs[i];
        char comp[23], guid[39];
        rp_key_derive('C', kprintf(k, "env:{}", rp_cs(e->id), NULL), comp);
        const char *fields[] = { rp_cs(ir->upgrade_code), "machine", arch_text(ir->arch), rp_cs(e->name), "env", rp_cs(e->id)};
        rp_uuid_derive(comp_ns(pk), fields, 6, guid);
        const char *ckey = kdup(k, comp);
        s_(&pk->component, RP_V(ckey)); s_(&pk->component, RP_V(kdup(k, guid))); s_(&pk->component, PROVEN_LIT("TARGETDIR"));
        i_(&pk->component, (ir->arch != RP_ARCH_X86 ? 256 : 0) | (e->keep ? 16 : 0)); s_(&pk->component, e->when); null_(&pk->component);
        s_(&pk->featurecomp, e->feature); s_(&pk->featurecomp, RP_V(ckey));
        const char *prefix = ir->scope == 1 ? (!e->keep ? "=-" : "=") : (!e->keep ? "=-*" : "=*");  // no '*': user variable
        const char *value = e->mode == 1 ? kprintf(k, "[~];{}", rp_cs(e->value), NULL)
                          : e->mode == 2 ? kprintf(k, "{};[~]", rp_cs(e->value), NULL)
                                         : rp_cs(e->value);
        s_(&pk->environment, e->id); s_(&pk->environment, RP_V(kprintf(k, "{}{}", prefix, rp_cs(e->name))));
        s_(&pk->environment, RP_V(value)); s_(&pk->environment, RP_V(ckey));
    }
}

// [ini.*] (RFC-0004): one component per entry in the INI file's folder. IniFile rows are undone
// at uninstall by the engine; mode remove is a RemoveIniFile row applied at install.
static void lower_ini(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    dirs_t *dirs = pk->dirs;
    for (size_t i = 0; i < ir->ini_count; ++i) {
        const rp_ir_ini_t *x = &ir->inis[i];
        char comp[23], guid[39];
        rp_key_derive('C', kprintf(k, "ini:{}", rp_cs(x->id), NULL), comp);
        const char *logical = kprintf(k, "{}/{}", rp_cs(x->dir), rp_cs(x->file));
        logical = kprintf(k, "{}[{}]", logical, rp_cs(x->section));
        logical = kprintf(k, "{}{}", logical, rp_cs(x->key));
        bool profile = dir_in_profile(ir, x->dir);                 // RFC-0029: an HKCU key path
        const char *fields[] = { rp_cs(ir->upgrade_code), "machine", arch_text(ir->arch), logical, profile ? "ini-hkcu" : "ini", rp_cs(x->id)};
        rp_uuid_derive(comp_ns(pk), fields, 6, guid);
        const char *ckey = kdup(k, comp);
        s_(&pk->component, RP_V(ckey)); s_(&pk->component, RP_V(kdup(k, guid))); s_(&pk->component, RP_V(dkey(ir, x->dir)));
        i_(&pk->component, (ir->arch != RP_ARCH_X86 ? 256 : 0) | (profile ? 4 : 0)); s_(&pk->component, x->when);
        if (profile) s_(&pk->component, RP_V(profile_keypath(pk, ckey, dkey(ir, x->dir)))); else null_(&pk->component);
        s_(&pk->featurecomp, x->feature); s_(&pk->featurecomp, RP_V(ckey));
        s_(&pk->createfolder, RP_V(dkey(ir, x->dir))); s_(&pk->createfolder, RP_V(ckey));     // its key path is the folder (ICE18)
        if (profile) profile_folders(pk, dkey(ir, x->dir), ckey);
        const char *shortn = dirs->ini_short[i];
        const char *fname = shortn && !RP_EQ(shortn, x->file) ? kprintf(k, "{}|{}", shortn, rp_cs(x->file)) : rp_cs(x->file);
        rows_t *t = x->mode == 2 ? &pk->removeini : &pk->inifile;
        s_(t, x->id); s_(t, RP_V(fname)); s_(t, RP_V(dkey(ir, x->dir)));
        s_(t, RP_V(escape_formatted(k, x->section))); s_(t, RP_V(escape_formatted(k, x->key)));
        s_(t, x->value);                                            // formatted (H2); NULL for remove
        i_(t, x->mode == 0 ? 0 : x->mode == 1 ? 3 : 2);             // addLine, addTag, removeLine
        s_(t, RP_V(ckey));
    }
}

// [service.*] (RFC-0004): in the exe's component. Stopped before files change at install and at
// removal, deleted at removal, optionally started after installation; waits for each step.
static void lower_services(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    lfile_t *files = pk->files;
    size_t nfiles = pk->nfiles;
    for (size_t i = 0; i < ir->service_count; ++i) {
        const rp_ir_service_t *x = &ir->services[i];
        const lfile_t *exe = NULL;
        for (size_t j = 0; j < nfiles; ++j) {
            if (RP_EQ(files[j].key, x->file)) exe = &files[j];
        }
        if (exe == NULL) {
            pk->reg_bad = true;
            break;
        }
        static const char *const accounts[] = { NULL, "NT AUTHORITY\\LocalService", "NT AUTHORITY\\NetworkService" };
        const char *name = escape_formatted(k, x->name);
        s_(&pk->svcinstall, x->id); s_(&pk->svcinstall, RP_V(name));
        s_(&pk->svcinstall, RP_V(x->display_name.ptr ? escape_formatted(k, x->display_name) : NULL));
        i_(&pk->svcinstall, 0x10); i_(&pk->svcinstall, x->start); i_(&pk->svcinstall, 1);    // own process, normal errors
        null_(&pk->svcinstall); null_(&pk->svcinstall);
        s_(&pk->svcinstall, RP_V(accounts[x->account])); null_(&pk->svcinstall);
        s_(&pk->svcinstall, x->args); s_(&pk->svcinstall, RP_V(exe->comp));
        s_(&pk->svcinstall, RP_V(x->description.ptr ? escape_formatted(k, x->description) : NULL));   // formatted (observed)
        int event = 0x2 | 0x20 | 0x80 | (x->start_on_install ? 0x1 : 0);         // stop (both), delete (remove), start
        s_(&pk->svccontrol, x->id); s_(&pk->svccontrol, RP_V(name)); i_(&pk->svccontrol, event); null_(&pk->svccontrol);
        i_(&pk->svccontrol, 1); s_(&pk->svccontrol, RP_V(exe->comp));
    }
}

// The helper DLL for qword values (RFC-0001 9.6): Binary "RpCa" with the part for this
// architecture, the plan in RP_QWORDS, and prepare (immediate) -> rollback twin -> apply.
// RFC-0012 V6: the dirs with guard = true, as Directory keys.
// The languages a package carries its helper texts in: English, the built-in packs, and the
// dialogs' own. Each once, English first.
static size_t text_langs(const rp_ir_t *ir, const char *codes[RP_UI_LANG_MAX + 64]) {
    size_t n = 0;
    codes[n++] = "en";
    for (size_t i = 0; i < rp_lang_embedded_count && n < RP_UI_LANG_MAX + 64; ++i) codes[n++] = rp_lang_embedded[i].code;
    for (size_t u = 0; u < ir->ui_lang_count && n < RP_UI_LANG_MAX + 64; ++u) {
        bool have = false;
        for (size_t j = 0; j < n; ++j) have |= strcmp(codes[j], ir->ui_langs[u].code) == 0;
        if (!have) codes[n++] = ir->ui_langs[u].code;
    }
    return n;
}

// The language code of the package's own language ([package] language, a LANGID): a dialog
// language or a built-in pack that names it, else English.
static const char *package_lang(const rp_ir_t *ir) {
    for (size_t u = 0; u < ir->ui_lang_count; ++u) {
        for (size_t j = 0; j < ir->ui_langs[u].langid_count; ++j) {
            if (ir->ui_langs[u].langids[j] == ir->language) return ir->ui_langs[u].code;
        }
    }
    for (size_t i = 0; i < rp_lang_embedded_count; ++i) {
        const rp_langpack_t *p = rp_langpack_get(rp_lang_embedded[i].code, NULL);
        for (size_t j = 0; p && j < p->langid_count; ++j) {
            if (p->langids[j] == ir->language) return p->code;
        }
    }
    return "en";
}

// The installation stops where the helper DLL cannot run and the package needs it (guard = true,
// REG_QWORD values): with a message of its own, in the dialogs' language as the refusals are (type 19,
// no DLL), instead of Windows Installer's 1723. A first installation or an upgrade (NOT Installed);
// past RP_UI_LANG_ACTIONS the texts would be the helper's, so English then.
static void dll_refusal(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    const char *found = "NOT RpDll AND NOT Installed", *base = rp_ui_text_builtin("DllBlocked", package_lang(ir));
    bool multi = ir->ui && ir->ui_lang_count > 1 && ir->ui_lang_count <= RP_UI_LANG_ACTIONS;
    const char *others = "";
    int seq = 90;
    for (size_t li = 0; multi && li < ir->ui_lang_count; ++li) {
        const char *code = ir->ui_langs[li].code, *text = rp_ui_text_for(ir, "DllBlocked", li);
        if (text == NULL || strcmp(text, base) == 0) continue;
        const char *act = kprintf(k, "RP_DllBlocked_{}", code, NULL), *is = kprintf(k, "RPLANGUAGE = \"{}\"", code, NULL);
        const char *c = kprintf(k, "{} AND {}", found, is);
        s_(&pk->customaction, RP_V(act)); i_(&pk->customaction, 19); null_(&pk->customaction); s_(&pk->customaction, RP_V(text));
        s_(&pk->iexec, RP_V(act)); s_(&pk->iexec, RP_V(c)); i_(&pk->iexec, seq);
        s_(&pk->iui, RP_V(act)); s_(&pk->iui, RP_V(c)); i_(&pk->iui, seq);
        ++seq;
        others = *others ? kprintf(k, "{} OR {}", others, is) : is;
    }
    const char *c = *others ? kprintf(k, "{} AND NOT ({})", found, others) : found;
    s_(&pk->customaction, PROVEN_LIT("RP_DllBlocked")); i_(&pk->customaction, 19); null_(&pk->customaction); s_(&pk->customaction, RP_V(base));
    s_(&pk->iexec, PROVEN_LIT("RP_DllBlocked")); s_(&pk->iexec, RP_V(c)); i_(&pk->iexec, 97);
    s_(&pk->iui, PROVEN_LIT("RP_DllBlocked")); s_(&pk->iui, RP_V(c)); i_(&pk->iui, 97);
}

// A row of RpMsg: the helper's text `id` in language `lang`.
static void msg_(pkg_t *pk, const char *lang, const char *id, proven_u8str_view_t text) {
    s_(&pk->rpmsg, RP_V(lang)); s_(&pk->rpmsg, RP_V(id)); s_(&pk->rpmsg, text);
}

static void lower_helper_actions(pkg_t *pk) {
    const char *langs[RP_UI_LANG_MAX + 64];
    size_t nlangs = text_langs(pk->ir, langs);
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    rp_srcdiags_t *diags = pk->diags;
    const char *guard = NULL;
    for (size_t i = 0; i < ir->dir_count; ++i) {
        if (ir->dirs[i].guard) guard = guard ? kprintf(k, "{};{}", guard, dkey(ir, ir->dirs[i].id)) : dkey(ir, ir->dirs[i].id);
    }
    // The last pages' Save log button (RFC-0020): Windows Installer keeps a log of every run
    // (MsiLogging, unless /l names one), and RpSaveLog copies it where the user says.
    bool save_log = ir->ui_save_log && ir->ui != RP_UI_NONE;
    const unsigned char *part = ir->arch == RP_ARCH_X64 ? rp_ca_x64 : ir->arch == RP_ARCH_X86 ? rp_ca_x86 : rp_ca_arm64;
    size_t part_len = ir->arch == RP_ARCH_X64 ? rp_ca_x64_len : ir->arch == RP_ARCH_X86 ? rp_ca_x86_len : rp_ca_arm64_len;
    // RFC-0026: every package registers a cleanup task when it leaves something for the next
    // restart, unless cleanup = false (or this rubrapack has no helper DLL, which only it needs).
    bool cleanup = !ir->no_cleanup && !ir->module && part_len > 0;
    bool preflight = !ir->no_preflight && !ir->module && part_len > 0;
    // [menu.*] for the Windows 11 menu: the identity package is registered by the helper DLL (the
    // model has its two files once the build command made them).
    bool menu = false;
    for (size_t i = 0; i < ir->file_count; ++i) menu |= ir->menu_package && RP_EQ(ir->files[i].id, "RpMenuPkg");
    menu = menu && part_len > 0;
    pk->menu = menu;
    // A package without dialogs: the helper DLL asks an installed product's user what to do
    // (RpMaintain); the dialog sets have RpMaintenanceDlg.
    bool maintain = ir->ui == RP_UI_NONE && !ir->module && part_len > 0;
    // RFC-0003 6 / RFC-0031 B31: with [action]s, a rollback action that runs last in a rollback
    // looks at the end state and writes the double-failure report when it is not what was there.
    bool report = false;
    for (size_t i = 0; i < ir->action_count; ++i) report |= ir->actions[i].kind == RP_ACT_PAIR;
    report = report && !ir->module && part_len > 0;
    pk->report = report;
    // RP_LANGS: which language a user's LANGID means ("1042=ko;1041=ja"), for a run in which no
    // dialog chose one - the helper's messages then follow the user's language. The first match
    // wins, so the dialogs' own languages come before the other built-in packs.
    if ((preflight || maintain || report) && nlangs > 1) {
        const char *map = "";
        for (size_t i = 0; i < 2 * (nlangs - 1); ++i) {        // two passes over langs[1..]
            size_t pass = i / (nlangs - 1), b = 1 + i % (nlangs - 1);
            const rp_langpack_t *p = rp_langpack_get(langs[b], NULL);
            const uint16_t *own = NULL;
            size_t nown = 0;
            for (size_t u = 0; u < ir->ui_lang_count; ++u) {
                if (strcmp(ir->ui_langs[u].code, langs[b]) == 0) { own = ir->ui_langs[u].langids; nown = ir->ui_langs[u].langid_count; }
            }
            if ((own != NULL) != (pass == 0)) continue;
            for (size_t j = 0; j < (own ? nown : p ? p->langid_count : 0); ++j) {
                char num[16];
                (void)proven_fmt_to(num, sizeof num, "{}", proven_arg_u32(own ? (unsigned)own[j] : p->langids[j]));
                map = kprintf(k, "{}{}", map, kprintf(k, "{}={};", kdup(k, num), langs[b]));
            }
        }
        if (*map) { s_(&pk->property, PROVEN_LIT("RP_LANGS")); s_(&pk->property, RP_V(map)); }
    }
    // [ui] details: the progress page's box, filled by the helper DLL from the log as it grows.
    bool details = ir->ui_details && ir->ui != RP_UI_NONE && !ir->module && part_len > 0;
    pk->details = details;
    // The ready page's list of the features to install, put there by the helper's RpReadySummary.
    bool ready = rp_ui_ready_features(ir) && !ir->module && part_len > 0;
    pk->ready = ready;
    bool browse = rp_ui_browse_folder(ir) && !ir->module && part_len > 0;      // RFC-0033
    pk->browse = browse;
    // RFC-0028: past RP_UI_LANG_ACTIONS the dialogs' texts are put in place by RpLangApply (ui.c).
    bool lang_table = ir->ui != RP_UI_NONE && ir->ui_lang_count > RP_UI_LANG_ACTIONS;
    if (pk->any_qword || pk->any_rplan || pk->any_purge || guard || save_log || cleanup || preflight || menu || maintain || details || ready || browse || lang_table || report) {
        if (part_len == 0) {
            rp_srcdiag_add(diags, ((rp_pos_t){ 1, 1 }), "RP1901", false,
                           "{} needs resources/bin/rubrapack_ca-{}.dll, which this rubrapack was built without",
                           proven_arg_cstr(pk->any_qword ? "type = \"qword\"" : pk->any_rplan ? "upgrade = false" : pk->any_purge ? "recursive = true" : guard ? "guard = true"
                           : lang_table ? "[ui] languages past seven" : "[ui] save-log"),
                           proven_arg_cstr(arch_text(ir->arch)));
            pk->reg_bad = true;
        }
        s_(&pk->binary, PROVEN_LIT("RpCa")); b_(&pk->binary, part, part_len);
        if (!ir->module) {      // can the DLL run here (a policy may block it)? gate_helper's RpDll
            s_(&pk->customaction, PROVEN_LIT("RP_Probe")); i_(&pk->customaction, 1 | 0x40); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpProbe"));
            s_(&pk->iexec, PROVEN_LIT("RP_Probe")); null_(&pk->iexec); i_(&pk->iexec, 2);
            s_(&pk->iui, PROVEN_LIT("RP_Probe")); null_(&pk->iui); i_(&pk->iui, 2);
            if (ir->ui != RP_UI_NONE) { s_(&pk->aui, PROVEN_LIT("RP_Probe")); null_(&pk->aui); i_(&pk->aui, 2); }   // its exit pages save the log too
            if (pk->any_qword || guard) dll_refusal(pk);
        }
    }
    // RFC-0013 A5: the finished page's program, started by the setup's own (non-elevated) client,
    // without waiting: type 34 (an exe in a folder) + 0xC0 (asynchronous, no wait).
    if (ir->ui_launch_file.ptr && ir->ui != RP_UI_NONE) {
        const rp_ir_file_t *lf = NULL;
        for (size_t i = 0; i < ir->file_count; ++i) {
            if (RP_EQ(ir->files[i].id, ir->ui_launch_file)) lf = &ir->files[i];
        }
        if (lf) {
            s_(&pk->customaction, PROVEN_LIT("RP_Launch")); i_(&pk->customaction, 34 | 0xC0); s_(&pk->customaction, RP_V(dkey(ir, lf->dir)));
            s_(&pk->customaction, RP_V(ir->ui_launch_args.ptr ? kprintf(k, "\"[#{}]\" {}", rp_cs(lf->id), rp_cs(ir->ui_launch_args)) : kprintf(k, "\"[#{}]\"", rp_cs(lf->id), NULL)));
        }
    }
    // The install folder page's question about a folder that holds something (ui.c, RpDirWarnDlg):
    // RP_DirCheck reads the folder the property named in RP_DIRCHECK holds.
    if (pk->any_purge && ir->ui >= RP_UI_INSTALLDIR && rp_ui_wipes_dir(ir, ir->ui_install_dir.ptr ? rp_cs(ir->ui_install_dir) : "INSTALLDIR")) {
        s_(&pk->property, PROVEN_LIT("RP_DIRCHECK")); s_(&pk->property, RP_V(dkey(ir, ir->ui_install_dir.ptr ? ir->ui_install_dir : PROVEN_LIT("INSTALLDIR"))));
        s_(&pk->customaction, PROVEN_LIT("RP_DirCheck")); i_(&pk->customaction, 1); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpDirCheck"));
    }
    if (details) {      // "!": each line is written at once, so the box follows the installation
        s_(&pk->property, PROVEN_LIT("MsiLogging")); s_(&pk->property, PROVEN_LIT("voicewarmup!"));
        s_(&pk->customaction, PROVEN_LIT("RP_Details")); i_(&pk->customaction, 1 | 0x80); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpDetails"));
        s_(&pk->customaction, PROVEN_LIT("RP_DetailsDone")); i_(&pk->customaction, 1); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpDetailsDone"));
    }
    if (save_log) {
        if (!details) { s_(&pk->property, PROVEN_LIT("MsiLogging")); s_(&pk->property, PROVEN_LIT("voicewarmup")); }
        size_t nl = ir->ui_lang_count ? ir->ui_lang_count : 1;
        for (size_t li = 0; li < nl; ++li) {
            msg_(pk, ir->ui_lang_count ? ir->ui_langs[li].code : "en", "SaveLogFail", RP_V(rp_ui_text_for(ir, "SaveLogFail", li)));
        }
        s_(&pk->customaction, PROVEN_LIT("RP_SaveLog")); i_(&pk->customaction, 1); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpSaveLog"));
    }
    // The guard (immediate, first installation only, before any file is placed): its message in
    // each language of the dialogs, picked by RPLANGUAGE (English without dialogs).
    if (guard) {
        s_(&pk->property, PROVEN_LIT("RP_GUARD")); s_(&pk->property, RP_V(guard));
        size_t nl = ir->ui_lang_count ? ir->ui_lang_count : 1;
        for (size_t li = 0; li < nl; ++li) {
            msg_(pk, ir->ui_lang_count ? ir->ui_langs[li].code : "en", "Guard", RP_V(rp_ui_text_for(ir, "DirGuardText", li)));
        }
        s_(&pk->customaction, PROVEN_LIT("RP_GuardDirs")); i_(&pk->customaction, 1); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpGuardDirs"));
        s_(&pk->iexec, PROVEN_LIT("RP_GuardDirs")); s_(&pk->iexec, PROVEN_LIT("NOT Installed")); i_(&pk->iexec, 1010);
    }
    // [menu.*] with text-xx: the classic menu's text is one registry value, so it is the text of the
    // installation's language - RpMenuT_<ID>, set here (English first, then the chosen language:
    // RPLANGUAGE, else the user's display language) and named by the MUIVerb value.
    for (size_t m = 0; m < ir->menu_count; ++m) {
        const rp_ir_menu_t *x = &ir->menus[m];
        if (x->text_by_lang_count == 0) continue;
        const char *prop = kprintf(k, "RpMenuT_{}", rp_cs(x->id), NULL);
        for (size_t w = 0; w <= x->text_by_lang_count; ++w) {
            const char *code = w ? rp_cs(x->text_by_lang[w - 1].lang) : "en";
            const char *text = rp_cs(w ? x->text_by_lang[w - 1].text : x->text);
            if (text == NULL) text = rp_cs(x->text_by_lang[0].text);       // no English text: the first language's
            if (w && strcmp(code, "en") == 0) continue;
            // As a Formatted text that stays as written.
            rp_buf_t lit = rp_buf_new(k->alloc, 1u << 16);
            for (const char *p = text; *p; ++p) {
                if (*p == '[' || *p == ']') {
                    rp_buf_puts(&lit, "[\\");
                    rp_buf_byte(&lit, (uint8_t)*p);
                    rp_buf_byte(&lit, ']');
                } else {
                    rp_buf_byte(&lit, (uint8_t)*p);
                }
            }
            rp_buf_byte(&lit, 0);
            const char *cond = NULL;
            if (w) {
                cond = kprintf(k, "RPLANGUAGE = \"{}\"", code, NULL);
                for (size_t li = 1; li < ir->ui_lang_count; ++li) {
                    const rp_ir_ui_lang_t *L = &ir->ui_langs[li];
                    if (strcmp(L->code, code) != 0) continue;
                    for (size_t j = 0; j < L->langid_count; ++j) {
                        char id[16];
                        (void)proven_fmt_to(id, sizeof id, "{}", proven_arg_u32((unsigned)L->langids[j]));
                        cond = kprintf(k, "{} OR (NOT RPLANGUAGE AND UserLanguageID = {})", cond, id);
                    }
                }
            }
            const char *action = kprintf(k, "RpMenuT_{}_{}", rp_cs(x->id), code);
            s_(&pk->customaction, RP_V(action)); i_(&pk->customaction, 51); s_(&pk->customaction, RP_V(prop));
            s_(&pk->customaction, RP_V(lit.err == PROVEN_OK ? kprintf(k, "{}", (const char *)lit.data, NULL) : text));
            s_(&pk->iexec, RP_V(action)); s_(&pk->iexec, RP_V(cond)); i_(&pk->iexec, w ? 1013 : 1012);
            rp_buf_free(&lit);
        }
    }
    // The identity package (rp_appx.h): registered after the files and registry values are there,
    // removed before they go; each with its opposite as the rollback. The actions get
    // "<file>|RPM1|scope|u or s|full name|family name|<classic verb keys>": the file's path formatted
    // by a type-51 action, the rest from the property RpMenuData (a Target holds 255 characters).
    if (menu) {
        static const char *const arch[] = { "x64", "arm64", "x86" };
        char name[160], pub[8400], id[14], version[32];
        unsigned v[4] = { 0 };
        for (size_t i = 0; i < ir->version_count && i < 4; ++i) v[i] = ir->version_parts[i];
        (void)proven_fmt_to(version, sizeof version, "{}.{}.{}.{}", proven_arg_u32(v[0]), proven_arg_u32(v[1]), proven_arg_u32(v[2]), proven_arg_u32(v[3]));
        rp_msix_sparse_identity(ir, rp_cs(ir->menu_publisher), name, pub);
        rp_msix_publisher_id(pub, id);
        const char *full = kprintf(k, "{}_{}", name, kprintf(k, "{}_{}", version, kprintf(k, "{}__{}", arch[ir->arch], id)));
        const char *family = kprintf(k, "{}_{}", name, id);
        const char *data = kprintf(k, "RPM1|{}|{}", ir->scope == 0 ? "m" : "u",
                                   kprintf(k, "{}|{}", ir->menu_publisher.ptr ? "s" : "u", kprintf(k, "{}|{}", full, family)));
        // Then the classic verbs of the same items (their keys below Software\Classes): where the
        // package is registered Windows shows its items in the classic menu too, so the registry
        // verbs are switched off there (LegacyDisable) - or each item would be there twice.
        for (size_t m = 0; m < ir->menu_count; ++m) {
            const rp_ir_menu_t *x = &ir->menus[m];
            if (x->parent.ptr || !x->windows11) continue;
            const char *prefix = kprintf(k, "{}.Verb", rp_cs(x->id), NULL);
            for (size_t r = 0; r < ir->registry_count; ++r) {
                const rp_ir_registry_t *g = &ir->registries[r];
                if (g->root != RP_ROOT_HKCR || g->name.ptr == NULL || !RP_EQ(g->name, "MUIVerb")) continue;
                if (strncmp(rp_cs(g->id), prefix, strlen(prefix)) != 0) continue;
                data = kprintf(k, "{}|{}", data, rp_cs(g->key));
            }
        }
        s_(&pk->property, PROVEN_LIT("RpMenuData")); s_(&pk->property, RP_V(data));
        const int noimp = ir->scope == 0 ? 0x800 : 0;
        static const struct { const char *action, *entry; int type; } acts[] = {
            { "RP_MenuRegisterRollback", "RpMenuRemove", 0x100 }, { "RP_MenuRegister", "RpMenuRegister", 0 },
            { "RP_MenuRemoveRollback", "RpMenuRegister", 0x100 }, { "RP_MenuRemove", "RpMenuRemove", 0 } };
        for (size_t i = 0; i < 4; ++i) {
            const char *set = kprintf(k, "RP_MenuData{}", i == 0 ? "1" : i == 1 ? "2" : i == 2 ? "3" : "4", NULL);
            s_(&pk->customaction, RP_V(set)); i_(&pk->customaction, 51); s_(&pk->customaction, RP_V(acts[i].action)); s_(&pk->customaction, PROVEN_LIT("[#RpMenuPkg]|[RpMenuData]"));
            s_(&pk->customaction, RP_V(acts[i].action)); i_(&pk->customaction, 1 | 0x40 | 0x400 | acts[i].type | noimp);
            s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, RP_V(acts[i].entry));
        }
    }
    if (pk->any_qword) {
        s_(&pk->property, PROVEN_LIT("RP_QWORDS")); s_(&pk->property, RP_V(pk->qplan));
        const int noimp = ir->scope == 0 ? 0x800 : 0;
        s_(&pk->customaction, PROVEN_LIT("RP_QwordPrepare")); i_(&pk->customaction, 1); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpQwordPrepare"));
        s_(&pk->customaction, PROVEN_LIT("RP_QwordApplyRollback")); i_(&pk->customaction, 1 | 0x100 | 0x400 | noimp | 0x40);
        s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpQwordRollback"));
        s_(&pk->customaction, PROVEN_LIT("RP_QwordApply")); i_(&pk->customaction, 1 | 0x400 | noimp); s_(&pk->customaction, PROVEN_LIT("RpCa"));
        s_(&pk->customaction, PROVEN_LIT("RpQwordApply"));
        if (ir->scope == 2) {           // a dual package for all users writes HKLM: its twins as SYSTEM
            s_(&pk->customaction, PROVEN_LIT("RP_QwordApplyRollbackM")); i_(&pk->customaction, 1 | 0x100 | 0x400 | 0x800 | 0x40);
            s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpQwordRollback"));
            s_(&pk->customaction, PROVEN_LIT("RP_QwordApplyM")); i_(&pk->customaction, 1 | 0x400 | 0x800); s_(&pk->customaction, PROVEN_LIT("RpCa"));
            s_(&pk->customaction, PROVEN_LIT("RpQwordApply"));
        }
    }
    // DECISIONS 2026-10-06: RpPreflight before InstallValidate - the programs using the product's
    // files (asked about, or RPCLOSE), the folders and the older versions' cached packages. Its texts
    // in English, Korean and the dialogs' languages.
    if (preflight) {
        const char *dirs = "";
        const char **keys = rp_mem_alloc(pk->alloc, ir->dir_count + ir->folder_count + 1, sizeof *keys);
        size_t nkeys = 0;
        for (size_t i = 0; keys && i < ir->dir_count; ++i) {
            if (ir->dirs[i].part_count) keys[nkeys++] = dkey(ir, ir->dirs[i].id);
        }
        // A [folder.*] is the product's own too, not "not installed with it" (x67).
        for (size_t i = 0; keys && i < ir->folder_count; ++i) keys[nkeys++] = rp_cs(ir->folders[i].id);
        if (nkeys) rp_sort(keys, nkeys, sizeof *keys, cmp_cstr);
        for (size_t i = 0; i < nkeys; ++i) dirs = *dirs ? kprintf(k, "{};{}", dirs, keys[i]) : keys[i];
        if (keys) rp_mem_free(pk->alloc, keys);
        if (*dirs) { s_(&pk->property, PROVEN_LIT("RP_PREFLIGHT_DIRS")); s_(&pk->property, RP_V(dirs)); }
        // The files a dllhost.exe may hold without anyone being asked (surrogate-host), by File key.
        const char *hosts = "";
        for (size_t i = 0; i < pk->nfiles; ++i) {
            if (pk->files[i].f->surrogate_host) hosts = *hosts ? kprintf(k, "{};{}", hosts, pk->files[i].key) : pk->files[i].key;
        }
        if (*hosts) { s_(&pk->property, PROVEN_LIT("RP_PREFLIGHT_HOSTS")); s_(&pk->property, RP_V(hosts)); }
        static const char *const modes[] = { "ask", "always", "never" };
        s_(&pk->property, PROVEN_LIT("RP_PREFLIGHT_CLOSE")); s_(&pk->property, RP_V(modes[ir->close_programs]));
        // DECISIONS 2026-10-14: at a real removal, what is in these folders but was not installed
        // with the product - asked about, or RPEXTRA; "delete" goes the purge's way (RP_PURGE).
        if (*dirs && ir->extra_files != 1) {
            s_(&pk->property, PROVEN_LIT("RP_PREFLIGHT_EXTRA")); s_(&pk->property, RP_V(ir->extra_files == 2 ? "delete" : "ask"));
            pk->extra = true;
        }
        // RFC-0030: "Users" asks whether the other users' settings and data go too.
        bool others = pk->any_others;
        static const char *const ids[] = { "Ask", "Silent", "Folder", "Cache", "Extra", "ExtraSilent", "Users" };
        for (size_t t = 0; t < sizeof ids / sizeof ids[0]; ++t) {
            if (strcmp(ids[t], "Users") == 0 && !others) continue;
            const char *id = kprintf(k, "Preflight{}", ids[t], NULL);
            for (size_t b = 0; b < nlangs; ++b) {       // English, the built-in packs, the dialogs' languages
                msg_(pk, langs[b], ids[t], RP_V(rp_ui_text_lang(ir, id, langs[b])));
            }
        }
        // The buttons of the helper's own window for these messages (rp_ask.h; owner 2026-11-13).
        static const char *const btns[][2] = { { "BtnYes", "Yes" }, { "BtnNo", "No" }, { "BtnCancel", "Cancel" }, { "BtnOK", "OK" } };
        for (size_t t = 0; t < sizeof btns / sizeof btns[0]; ++t) {
            for (size_t b = 0; b < nlangs; ++b) {
                msg_(pk, langs[b], btns[t][0], RP_V(rp_ui_text_lang(ir, btns[t][1], langs[b])));
            }
        }
        // [other-copy.*]: "kind|action|ID|what" for each, kind m (an MSIX family for the installing
        // user) or u (another MSI's upgrade code), action w(arn) or r(efuse); the texts it needs.
        const char *other = "";
        bool used[4] = { false };
        for (size_t o = 0; o < ir->other_count; ++o) {
            const rp_ir_other_t *x = &ir->others[o];
            const char *what = rp_cs(x->upgrade_code);
            if (x->msix.ptr) {
                char id[14];
                rp_msix_publisher_id(rp_cs(x->publisher), id);
                what = kprintf(k, "{}_{}", rp_cs(x->msix), id);
            }
            const char *one = kprintf(k, "{}|{}", x->msix.ptr ? "m" : "u", kprintf(k, "{}|{}", x->refuse ? "r" : "w", kprintf(k, "{}|{}", rp_cs(x->id), what)));
            other = *other ? kprintf(k, "{};{}", other, one) : one;
            if (x->message.ptr == NULL) used[(x->msix.ptr ? 0 : 2) + (x->refuse ? 1 : 0)] = true;     // else the author's (in English too)
            if (x->message.ptr) {
                msg_(pk, "en", kprintf(k, "Other_{}", rp_cs(x->id), NULL), x->message);
            }
            for (size_t w = 0; w < x->message_by_lang_count; ++w) {
                if (x->message.ptr && RP_EQ(x->message_by_lang[w].lang, "en")) continue;
                msg_(pk, rp_cs(x->message_by_lang[w].lang), kprintf(k, "Other_{}", rp_cs(x->id), NULL), x->message_by_lang[w].text);
            }
        }
        if (*other) {
            s_(&pk->property, PROVEN_LIT("RP_OTHER")); s_(&pk->property, RP_V(other));
            static const char *const oids[] = { "OtherStore", "OtherStoreRefuse", "OtherMsi", "OtherMsiRefuse" };
            for (size_t t = 0; t < 4; ++t) {
                if (!used[t]) continue;
                const char *id = kprintf(k, "Preflight{}", oids[t], NULL);
                for (size_t b = 0; b < nlangs; ++b) {
                    msg_(pk, langs[b], oids[t], RP_V(rp_ui_text_lang(ir, id, langs[b])));
                }
            }
        }
        s_(&pk->customaction, PROVEN_LIT("RP_Preflight")); i_(&pk->customaction, 1); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpPreflight"));
        pk->preflight = true;
    }
    if (report) {
        // RP_REPORT: a line per [action] with check - its program's file key, a tab, the check's
        // arguments (formatted by RpReportPrepare).
        const char *checks = "";
        for (size_t i = 0; i < ir->action_count; ++i) {
            const rp_ir_action_t *a = &ir->actions[i];
            if (a->kind != RP_ACT_PAIR || a->check_args.ptr == NULL || a->run_file.ptr == NULL) continue;
            checks = kprintf(k, "{}{}", checks, kprintf(k, "{}\t{}\n", rp_cs(a->run_file), rp_cs(a->check_args)));     // the File key is the ID
        }
        if (*checks) { s_(&pk->property, PROVEN_LIT("RP_REPORT")); s_(&pk->property, RP_V(checks)); }
        static const char *const rids[] = { "ReportInstall", "ReportUpgrade", "ReportRemove", "ReportRepair" };
        for (size_t t = 0; t < sizeof rids / sizeof rids[0]; ++t) {
            for (size_t b = 0; b < nlangs; ++b) {
                msg_(pk, langs[b], rids[t], RP_V(rp_ui_text_lang(ir, rids[t], langs[b])));
            }
        }
        s_(&pk->customaction, PROVEN_LIT("RP_ReportPrepare")); i_(&pk->customaction, 1); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpReportPrepare"));
        s_(&pk->customaction, PROVEN_LIT("RP_Report")); i_(&pk->customaction, 1 | 0x40 | 0x100 | 0x400); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpReport"));
    }
    if (maintain) {
        static const char *const ids[] = { "MaintTitle", "MaintText", "Repair", "Remove", "Cancel" };
        for (size_t t = 0; t < sizeof ids / sizeof ids[0]; ++t) {
            for (size_t b = 0; b < nlangs; ++b) {
                msg_(pk, langs[b], ids[t], RP_V(rp_ui_text_lang(ir, ids[t], langs[b])));
            }
        }
        for (size_t b = 0; b < nlangs; ++b) {   // the second question before a removal
            msg_(pk, langs[b], "RemoveAsk", RP_V(rp_ui_text_lang(ir, rp_ui_wipes(ir) ? "RemoveAskAll" : "RemoveAsk", langs[b])));
        }
        s_(&pk->customaction, PROVEN_LIT("RP_Maintain")); i_(&pk->customaction, 1); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpMaintain"));
        pk->maintain = true;
    }
    // RFC-0026: the package's folders and scope for the commit action, which registers the cleanup
    // task only when the installation left something queued for the next restart.
    if (cleanup) {
        const char *dirs = "";
        // Only folders the package makes below a standard one: a [dir] that is the standard folder
        // itself (the Desktop, the Start menu) is never the cleanup task's to remove.
        // Sorted, so a source written back by `new --from` builds the same bytes.
        const char **keys = rp_mem_alloc(pk->alloc, ir->dir_count + 1, sizeof *keys);
        size_t nkeys = 0;
        for (size_t i = 0; keys && i < ir->dir_count; ++i) {
            if (ir->dirs[i].part_count) keys[nkeys++] = dkey(ir, ir->dirs[i].id);
        }
        if (nkeys) rp_sort(keys, nkeys, sizeof *keys, cmp_cstr);
        for (size_t i = 0; i < nkeys; ++i) dirs = *dirs ? kprintf(k, "{};{}", dirs, keys[i]) : keys[i];
        if (keys) rp_mem_free(pk->alloc, keys);
        s_(&pk->property, PROVEN_LIT("RP_CLEANUP_DIRS")); s_(&pk->property, RP_V(*dirs ? dirs : "TARGETDIR"));
        // A dual package: "dual", which the prepare reads as machine when ALLUSERS=1 (review 2026-11-12).
        s_(&pk->property, PROVEN_LIT("RP_CLEANUP_SCOPE")); s_(&pk->property, RP_V(ir->scope == 0 ? "machine" : ir->scope == 2 ? "dual" : "user"));
        if (ir->remove_addons) { s_(&pk->property, PROVEN_LIT("RP_REMOVE_ADDONS")); s_(&pk->property, PROVEN_LIT("1")); }   // x46
        const int noimp = ir->scope == 0 ? 0x800 : 0;
        s_(&pk->customaction, PROVEN_LIT("RP_CleanupPrepare")); i_(&pk->customaction, 1 | 0x40); s_(&pk->customaction, PROVEN_LIT("RpCa"));
        s_(&pk->customaction, PROVEN_LIT("RpCleanupPrepare"));
        s_(&pk->customaction, PROVEN_LIT("RP_CleanupRegister")); i_(&pk->customaction, 1 | 0x40 | 0x200 | 0x400 | noimp); s_(&pk->customaction, PROVEN_LIT("RpCa"));
        s_(&pk->customaction, PROVEN_LIT("RpCleanupRegister"));
        if (ir->scope == 2) {           // its twin as SYSTEM, for an installation for all users (ALLUSERS=1)
            s_(&pk->customaction, PROVEN_LIT("RP_CleanupRegisterM")); i_(&pk->customaction, 1 | 0x40 | 0x200 | 0x400 | 0x800); s_(&pk->customaction, PROVEN_LIT("RpCa"));
            s_(&pk->customaction, PROVEN_LIT("RpCleanupRegister"));
        }
        pk->cleanup = true;
        // x41: take back the deletions an earlier removal queued for the paths this package installs
        // (per machine: the list is in HKLM; a dual package installed for all users the same, as SYSTEM).
        if (ir->scope == 0 || ir->scope == 2) {
            const int sys = 0x800;
            s_(&pk->customaction, PROVEN_LIT("RP_RescuePrepare")); i_(&pk->customaction, 1 | 0x40); s_(&pk->customaction, PROVEN_LIT("RpCa"));
            s_(&pk->customaction, PROVEN_LIT("RpRescuePrepare"));
            s_(&pk->customaction, PROVEN_LIT("RP_RescueApplyRollback")); i_(&pk->customaction, 1 | 0x40 | 0x100 | 0x400 | sys);
            s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpRescueRollback"));
            s_(&pk->customaction, PROVEN_LIT("RP_RescueApply")); i_(&pk->customaction, 1 | 0x40 | 0x400 | sys); s_(&pk->customaction, PROVEN_LIT("RpCa"));
            s_(&pk->customaction, PROVEN_LIT("RpRescueApply"));
        }
    }
    // [remove] upgrade = false: prepare (immediate; nothing when UPGRADINGPRODUCTCODE is set) ->
    // rollback twin -> apply (moves the files to a backup folder) -> commit (deletes the backup).
    if (pk->any_rplan) {
        s_(&pk->property, PROVEN_LIT("RP_REMOVES")); s_(&pk->property, RP_V(kprintf(k, "{}{}", pk->rplan, NULL)));
        s_(&pk->property, PROVEN_LIT("RP_REMOVES_ROOT")); s_(&pk->property, RP_V(ir->scope == 0 ? "volume" : ir->scope == 2 ? "dual" : "temp"));
        const int noimp = ir->scope == 0 ? 0x800 : 0;
        s_(&pk->customaction, PROVEN_LIT("RP_RemovePrepare")); i_(&pk->customaction, 1); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpRemovePrepare"));
        s_(&pk->customaction, PROVEN_LIT("RP_RemoveApplyRollback")); i_(&pk->customaction, 1 | 0x40 | 0x100 | 0x400 | noimp);
        s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpRemoveRollback"));
        s_(&pk->customaction, PROVEN_LIT("RP_RemoveApply")); i_(&pk->customaction, 1 | 0x40 | 0x400 | noimp); s_(&pk->customaction, PROVEN_LIT("RpCa"));
        s_(&pk->customaction, PROVEN_LIT("RpRemoveApply"));
        s_(&pk->customaction, PROVEN_LIT("RP_RemoveCommit")); i_(&pk->customaction, 1 | 0x40 | 0x200 | 0x400 | noimp); s_(&pk->customaction, PROVEN_LIT("RpCa"));
        s_(&pk->customaction, PROVEN_LIT("RpRemoveCommit"));
        if (ir->scope == 2) {           // the twins as SYSTEM, for an installation for all users (ALLUSERS=1)
            s_(&pk->customaction, PROVEN_LIT("RP_RemoveApplyRollbackM")); i_(&pk->customaction, 1 | 0x40 | 0x100 | 0x400 | 0x800);
            s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpRemoveRollback"));
            s_(&pk->customaction, PROVEN_LIT("RP_RemoveApplyM")); i_(&pk->customaction, 1 | 0x40 | 0x400 | 0x800); s_(&pk->customaction, PROVEN_LIT("RpCa"));
            s_(&pk->customaction, PROVEN_LIT("RpRemoveApply"));
            s_(&pk->customaction, PROVEN_LIT("RP_RemoveCommitM")); i_(&pk->customaction, 1 | 0x40 | 0x200 | 0x400 | 0x800); s_(&pk->customaction, PROVEN_LIT("RpCa"));
            s_(&pk->customaction, PROVEN_LIT("RpRemoveCommit"));
        }
    }
    // [remove] recursive, [registry] on = "uninstall": prepare (immediate; nothing when
    // UPGRADINGPRODUCTCODE is set) -> two commit actions, so a removal that fails has touched
    // nothing: one as the user (the user's profile and HKCU), one - per machine - as SYSTEM. The
    // preflight adds the folders whose extra files the user chose to delete (extra-files).
    if (pk->any_purge || pk->extra) {
        s_(&pk->property, PROVEN_LIT("RP_PURGE")); s_(&pk->property, RP_V(kprintf(k, "{}{}", pk->pplan, NULL)));
        // A dual package installed for all users (ALLUSERS=1) wipes its machine part as SYSTEM too (RFC-0031 L4).
        if (ir->scope != 1) { s_(&pk->property, PROVEN_LIT("RP_PURGE_SPLIT")); s_(&pk->property, PROVEN_LIT("1")); }
        s_(&pk->customaction, PROVEN_LIT("RP_PurgePrepare")); i_(&pk->customaction, 1 | 0x40); s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, PROVEN_LIT("RpPurgePrepare"));
        s_(&pk->customaction, PROVEN_LIT("RP_PurgeUser")); i_(&pk->customaction, 1 | 0x40 | 0x200 | 0x400); s_(&pk->customaction, PROVEN_LIT("RpCa"));
        s_(&pk->customaction, PROVEN_LIT("RpPurge"));
        if (ir->scope != 1) {
            s_(&pk->customaction, PROVEN_LIT("RP_PurgeMachine")); i_(&pk->customaction, 1 | 0x40 | 0x200 | 0x400 | 0x800); s_(&pk->customaction, PROVEN_LIT("RpCa"));
            s_(&pk->customaction, PROVEN_LIT("RpPurge"));
        }
        // RFC-0030: the other users' profiles and HKCU, as SYSTEM, when the removal was told so
        // (the preflight's question, or RPPURGEUSERS=all).
        if (pk->any_others) {
            s_(&pk->customaction, PROVEN_LIT("RP_PurgeOthers")); i_(&pk->customaction, 1 | 0x40 | 0x200 | 0x400 | 0x800); s_(&pk->customaction, PROVEN_LIT("RpCa"));
            s_(&pk->customaction, PROVEN_LIT("RpPurgeOthers"));
        }
    }
    // RFC-0031 L2: with rollback disabled (policy, or a DisableRollback action) Windows Installer runs
    // no commit action. Each of rubrapack's own commit actions (RpCa, RpCleanupRegister/RpPurge/...)
    // has a twin "<name>NR", deferred without the commit flag, run only when RollbackDisabled is set
    // (sequence 6592.., added in lower_sequences); set_data gives it the same CustomActionData. An
    // author's commit action is not twinned - it is skipped when rollback is off, as Windows does.
    const int noimp = ir->scope == 0 ? 0x800 : 0;
    struct { const char *name, *entry; bool have; int type; } commits[] = {
        { "RP_CleanupRegister", "RpCleanupRegister", pk->cleanup, 1 | 0x40 | 0x400 | noimp },
        { "RP_RemoveCommit", "RpRemoveCommit", pk->any_rplan, 1 | 0x40 | 0x400 | noimp },
        { "RP_CleanupRegisterM", "RpCleanupRegister", pk->cleanup && ir->scope == 2, 1 | 0x40 | 0x400 | 0x800 },
        { "RP_RemoveCommitM", "RpRemoveCommit", pk->any_rplan && ir->scope == 2, 1 | 0x40 | 0x400 | 0x800 },
        { "RP_PurgeUser", "RpPurge", pk->any_purge || pk->extra, 1 | 0x40 | 0x400 },
        { "RP_PurgeMachine", "RpPurge", (pk->any_purge || pk->extra) && ir->scope != 1, 1 | 0x40 | 0x400 | 0x800 },
        { "RP_PurgeOthers", "RpPurgeOthers", pk->any_others, 1 | 0x40 | 0x400 | 0x800 },
    };
    for (size_t i = 0; i < sizeof commits / sizeof commits[0]; ++i) {
        if (!commits[i].have) continue;
        s_(&pk->customaction, RP_V(kprintf(k, "{}NR", commits[i].name, NULL))); i_(&pk->customaction, commits[i].type);
        s_(&pk->customaction, PROVEN_LIT("RpCa")); s_(&pk->customaction, RP_V(commits[i].entry));
    }
}

// [permission.*] (RFC-0004): MsiLockPermissionsEx on a File, a Registry row, or a CreateFolder row
// (a folder gets its own component that creates it). Applied by InstallFiles, WriteRegistryValues,
// CreateFolders.
static void lower_permissions(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    for (size_t i = 0; i < ir->permission_count; ++i) {
        const rp_ir_permission_t *x = &ir->permissions[i];
        static const char *const tables[] = { "CreateFolder", "File", "Registry" };
        const char *lock = rp_cs(x->target);
        if (x->kind == 0) {
            char comp[23], guid[39];
            rp_key_derive('C', kprintf(k, "permission:{}", rp_cs(x->id), NULL), comp);
            const char *fields[] = { rp_cs(ir->upgrade_code), "machine", arch_text(ir->arch), rp_cs(x->target), "permission", rp_cs(x->id)};
            rp_uuid_derive(comp_ns(pk), fields, 6, guid);
            const char *ckey = kdup(k, comp);
            lock = dkey(ir, x->target);
            s_(&pk->component, RP_V(ckey)); s_(&pk->component, RP_V(kdup(k, guid))); s_(&pk->component, RP_V(lock));
            i_(&pk->component, ir->arch != RP_ARCH_X86 ? 256 : 0); null_(&pk->component); null_(&pk->component);
            s_(&pk->featurecomp, x->feature); s_(&pk->featurecomp, RP_V(ckey));
            s_(&pk->createfolder, RP_V(lock)); s_(&pk->createfolder, RP_V(ckey));
        }
        s_(&pk->lockperm, x->id); s_(&pk->lockperm, RP_V(lock)); s_(&pk->lockperm, RP_V(tables[x->kind])); s_(&pk->lockperm, x->sddl); null_(&pk->lockperm);
    }
}

// [font.*] (RFC-0004): the file is already in FontsFolder; the Font row registers it.
static void lower_fonts(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    for (size_t i = 0; i < ir->font_count; ++i) {
        s_(&pk->font, ir->fonts[i].file); s_(&pk->font, ir->fonts[i].title);
    }
}

// [require.*] and [search.*] (RFC-0004).
// Launch conditions only guard a first installation: repair and removal must never be blocked
// (the engine even deletes MSIINSTALLPERUSER once a per-user product is installed - observed).
static void lower_searches(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    for (size_t i = 0; i < ir->require_count; ++i) {
        s_(&pk->launch, RP_V(kprintf(k, "Installed OR ({})", rp_cs(ir->requires[i].condition), NULL))); s_(&pk->launch, ir->requires[i].message);
    }
    if (ir->scope == 1) {           // a per-user package stays per user
        s_(&pk->launch, PROVEN_LIT("Installed OR MSIINSTALLPERUSER = 1"));
        s_(&pk->launch, RP_V(rp_ui_text_builtin("PerUserOnly", package_lang(ir))));
    }
    for (size_t i = 0; i < ir->search_count; ++i) {
        const rp_ir_search_t *x = &ir->searches[i];
        // A search that fills a dir (RFC-0012 V5) lands in RpFound_<ID>; a type-51 action right
        // after AppSearch copies it to the dir only when the dir is still unset, so a value given on
        // the command line wins.
        const char *found = x->fills_dir ? kprintf(k, "RpFound_{}", rp_cs(x->id), NULL) : rp_cs(x->property);
        s_(&pk->appsearch, RP_V(found)); s_(&pk->appsearch, x->id);
        if (x->fills_dir) {
            const char *act = kprintf(k, "RpFill_{}", rp_cs(x->id), NULL);
            s_(&pk->customaction, RP_V(act)); i_(&pk->customaction, 51); s_(&pk->customaction, x->property); s_(&pk->customaction, RP_V(kprintf(k, "[{}]", found, NULL)));
            const char *cnd = kprintf(k, "{} AND NOT {}", found, rp_cs(x->property));
            s_(&pk->iexec, RP_V(act)); s_(&pk->iexec, RP_V(cnd)); i_(&pk->iexec, 51);
            s_(&pk->iui, RP_V(act)); s_(&pk->iui, RP_V(cnd)); i_(&pk->iui, 51);
        }
        switch (x->kind) {
        case RP_SEARCH_REGISTRY:    // type 2 = the raw value, 0 = a folder that must exist; +16 = the 64-bit view
            s_(&pk->reglocator, x->id); i_(&pk->reglocator, (int32_t)x->root); s_(&pk->reglocator, RP_V(escape_formatted(k, x->key)));
            s_(&pk->reglocator, RP_V(x->name.ptr ? escape_formatted(k, x->name) : NULL));
            i_(&pk->reglocator, (x->fills_dir ? 0 : 2) | (x->view32 ? 0 : 16));
            break;
        case RP_SEARCH_FILE:
        case RP_SEARCH_DIR: {
            const char *std = standard_folder(rp_cs(x->base), ir->arch);
            const char *path = x->path.ptr ? kprintf(k, "[{}]{}", std, rp_cs(x->path)) : kprintf(k, "[{}]", std, NULL);
            s_(&pk->drlocator, x->id); null_(&pk->drlocator); s_(&pk->drlocator, RP_V(path)); i_(&pk->drlocator, 0);
            if (x->kind == RP_SEARCH_FILE) {
                s_(&pk->signature, x->id); s_(&pk->signature, x->file_name); s_(&pk->signature, x->min_version);
                for (int n = 0; n < 6; ++n) null_(&pk->signature);
            }
            break;
        }
        case RP_SEARCH_COMPONENT:   // type 1 = the full path of the component's key file
            s_(&pk->complocator, x->id); s_(&pk->complocator, x->component_guid); i_(&pk->complocator, 1);
            break;
        }
    }
}

// [copy.*] (RFC-0004): DuplicateFile in the source file's component.
static void lower_copies(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    lfile_t *files = pk->files;
    size_t nfiles = pk->nfiles;
    dirs_t *dirs = pk->dirs;
    for (size_t i = 0; i < ir->copy_count; ++i) {
        const rp_ir_copy_t *cp = &ir->copies[i];
        const lfile_t *src = NULL;
        for (size_t j = 0; j < nfiles; ++j) {
            if (RP_EQ(files[j].key, cp->source_file)) src = &files[j];
        }
        if (src == NULL) {
            pk->reg_bad = true;
            break;
        }
        const char *longn = rp_cs(cp->name.ptr ? cp->name : src->f->name);
        const char *shortn = dirs->cp_short[i];
        s_(&pk->duplicate, cp->id); s_(&pk->duplicate, RP_V(src->comp)); s_(&pk->duplicate, RP_V(src->key));
        s_(&pk->duplicate, RP_V(strcmp(shortn, longn) == 0 ? longn : kprintf(k, "{}|{}", shortn, longn)));
        s_(&pk->duplicate, RP_V(dkey(ir, cp->dir)));
        if (dir_in_profile(ir, cp->dir)) profile_folders(pk, dkey(ir, cp->dir), src->comp);       // ICE64 (RFC-0029)
    }
}

// RFC-0031 wave 1: MoveFile, the ODBC tables, PublishComponent, IsolatedComponent.
static const lfile_t *lfile_of(const pkg_t *pk, proven_u8str_view_t id) {
    for (size_t j = 0; id.ptr && j < pk->nfiles; ++j) {
        if (RP_EQ(pk->files[j].key, id)) return &pk->files[j];
    }
    return NULL;
}

// "SHORT|long" for a name that is not 8.3 already (MoveFile.DestName is a Filename).
static const char *move_name(keep_t *k, const char *name) {
    const char *dot = strrchr(name, '.');
    size_t base = dot ? (size_t)(dot - name) : strlen(name), ext = dot ? strlen(dot + 1) : 0;
    bool plain = base >= 1 && base <= 8 && ext <= 3;
    for (const char *p = name; plain && *p; ++p) plain = (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || (p == dot);
    if (plain) return name;
    char sh[16];
    size_t n = 0;
    for (const char *p = name; *p && p != dot && n < 6; ++p) {
        char ch = *p >= 'a' && *p <= 'z' ? (char)(*p - 32) : *p;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_') sh[n++] = ch;
    }
    if (n == 0) sh[n++] = 'F';
    sh[n++] = '~';
    sh[n++] = '1';
    if (dot) {
        sh[n++] = '.';
        for (const char *p = dot + 1, *e = dot + 4; *p && p < e; ++p) {
            char ch = *p >= 'a' && *p <= 'z' ? (char)(*p - 32) : *p;
            if ((ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_') sh[n++] = ch;
        }
        if (sh[n - 1] == '.') --n;
    }
    sh[n] = 0;
    return kprintf(k, "{}|{}", sh, name);
}

// One ODBCAttribute / ODBCSourceAttribute row from "Key=Value" (the IR checked the '=').
static void odbc_attr(keep_t *k, rows_t *t, const char *owner, const char *kv) {
    const char *eq = strchr(kv, '=');
    char key[256];
    size_t n = eq ? (size_t)(eq - kv) : strlen(kv);
    if (n >= sizeof key) n = sizeof key - 1;
    memcpy(key, kv, n);
    key[n] = 0;
    s_(t, RP_V(owner)); s_(t, RP_V(kdup(k, key))); s_(t, RP_V(eq ? eq + 1 : NULL));
}

static void lower_more(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    for (size_t i = 0; i < ir->move_count; ++i) {
        const rp_ir_move_t *x = &ir->moves[i];
        const char *comp = NULL;
        if (x->with_file.ptr) {
            const lfile_t *f = lfile_of(pk, x->with_file);
            comp = f ? f->comp : NULL;
        } else {
            // A component of its own in the destination folder (the folder its key path, ICE18).
            char ckey[23], guid[39];
            rp_key_derive('C', kprintf(k, "move.{}", rp_cs(x->id), NULL), ckey);
            const char *fields[] = { rp_cs(ir->upgrade_code), "machine", arch_text(ir->arch), rp_cs(x->to_dir), "move", rp_cs(x->id)};
            rp_uuid_derive(comp_ns(pk), fields, 6, guid);
            comp = kdup(k, ckey);
            s_(&pk->component, RP_V(comp)); s_(&pk->component, RP_V(kdup(k, guid))); s_(&pk->component, RP_V(dkey(ir, x->to_dir)));
            i_(&pk->component, pk->comp_attr); null_(&pk->component); null_(&pk->component);
            s_(&pk->featurecomp, x->feature); s_(&pk->featurecomp, RP_V(comp));
            s_(&pk->createfolder, RP_V(dkey(ir, x->to_dir))); s_(&pk->createfolder, RP_V(comp));
        }
        if (comp == NULL) {
            pk->reg_bad = true;
            continue;
        }
        const char *from = x->from_prop.ptr ? rp_cs(x->from_prop) : dkey(ir, x->from_dir);
        s_(&pk->movefile, x->id); s_(&pk->movefile, RP_V(comp)); s_(&pk->movefile, x->name);
        s_(&pk->movefile, RP_V(x->new_name.ptr ? move_name(k, rp_cs(x->new_name)) : NULL));
        s_(&pk->movefile, RP_V(from)); s_(&pk->movefile, RP_V(dkey(ir, x->to_dir))); i_(&pk->movefile, x->copy ? 0 : 1);
    }
    for (size_t i = 0; i < ir->odbc_driver_count; ++i) {
        const rp_ir_odbc_driver_t *x = &ir->odbc_drivers[i];
        const lfile_t *f = lfile_of(pk, x->file), *setup = x->setup.ptr ? lfile_of(pk, x->setup) : NULL;
        if (f == NULL || (x->setup.ptr && setup == NULL)) {
            pk->reg_bad = true;
            continue;
        }
        s_(&pk->odbcdriver, x->id); s_(&pk->odbcdriver, RP_V(f->comp)); s_(&pk->odbcdriver, x->description);
        s_(&pk->odbcdriver, RP_V(f->key)); s_(&pk->odbcdriver, RP_V(setup ? setup->key : NULL));
        for (size_t a = 0; a < x->attribute_count; ++a) odbc_attr(k, &pk->odbcattr, rp_cs(x->id), x->attributes[a]);
    }
    for (size_t i = 0; i < ir->odbc_source_count; ++i) {
        const rp_ir_odbc_source_t *x = &ir->odbc_sources[i];
        const char *comp = NULL, *dname = rp_cs(x->driver_name);
        for (size_t j = 0; x->driver.ptr && j < ir->odbc_driver_count; ++j) {
            if (!RP_EQ(ir->odbc_drivers[j].id, x->driver)) continue;
            const lfile_t *f = lfile_of(pk, ir->odbc_drivers[j].file);
            comp = f ? f->comp : NULL;
            dname = rp_cs(ir->odbc_drivers[j].description);
        }
        if (x->with_file.ptr) {
            const lfile_t *f = lfile_of(pk, x->with_file);
            comp = f ? f->comp : NULL;
        }
        if (comp == NULL || dname == NULL) {
            pk->reg_bad = true;
            continue;
        }
        s_(&pk->odbcsource, x->id); s_(&pk->odbcsource, RP_V(comp)); s_(&pk->odbcsource, x->name);
        s_(&pk->odbcsource, RP_V(dname)); i_(&pk->odbcsource, x->user ? 1 : 0);
        for (size_t a = 0; a < x->attribute_count; ++a) odbc_attr(k, &pk->odbcsattr, rp_cs(x->id), x->attributes[a]);
    }
    for (size_t i = 0; i < ir->publish_count; ++i) {
        const rp_ir_publish_t *x = &ir->publishes[i];
        const lfile_t *f = lfile_of(pk, x->file);
        if (f == NULL) {
            pk->reg_bad = true;
            continue;
        }
        s_(&pk->publish, x->category); s_(&pk->publish, x->qualifier); s_(&pk->publish, RP_V(f->comp));
        s_(&pk->publish, x->data); s_(&pk->publish, f->f->feature);
    }
    for (size_t i = 0; i < ir->file_count; ++i) {
        const rp_ir_file_t *f = &ir->files[i];
        if (f->isolate_for.ptr == NULL) continue;
        const lfile_t *dll = lfile_of(pk, f->id), *app = lfile_of(pk, f->isolate_for);
        if (dll == NULL || app == NULL) {
            pk->reg_bad = true;
            continue;
        }
        s_(&pk->isolated, RP_V(dll->comp)); s_(&pk->isolated, RP_V(app->comp));
    }
}

// Folders: CreateFolder, one component each, the folder itself as the key path.
static void lower_folders(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    for (size_t i = 0; i < ir->folder_count; ++i) {
        const rp_ir_folder_t *f = &ir->folders[i];
        char comp[23], guid[39];
        rp_key_derive('C', rp_cs(f->id), comp);
        const char *logical = kprintf(k, "{}/{}", rp_cs(f->dir), rp_cs(f->name));
        bool profile = dir_in_profile(ir, f->dir);                 // RFC-0029: an HKCU key path
        const char *fields[] = { rp_cs(ir->upgrade_code), "machine", arch_text(ir->arch), logical, profile ? "folder-hkcu" : "folder", rp_cs(f->id)};
        rp_uuid_derive(comp_ns(pk), fields, 6, guid);
        const char *ckey = kdup(k, comp);
        s_(&pk->component, RP_V(ckey));
        s_(&pk->component, RP_V(kdup(k, guid)));
        s_(&pk->component, f->id);
        i_(&pk->component, pk->comp_attr | (f->keep ? 16 : 0) | (profile ? 4 : 0));
        null_(&pk->component);
        if (profile) s_(&pk->component, RP_V(profile_keypath(pk, ckey, rp_cs(f->id)))); else null_(&pk->component);
        s_(&pk->featurecomp, f->feature);
        s_(&pk->featurecomp, RP_V(ckey));
        s_(&pk->createfolder, f->id);
        s_(&pk->createfolder, RP_V(ckey));
        if (profile) profile_folders(pk, rp_cs(f->id), ckey);
    }
}

// Media and the cabinets: files in sequence order, a new cabinet when the next file would pass
// cab-max-size (a file larger than that gets a cabinet of its own). One Media row per cabinet.
static proven_err_t lower_cabinets(pkg_t *pk, const char *cab_stem, const rp_limits_t *limits, size_t jobs) {
    proven_allocator_t alloc = pk->alloc;
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    lfile_t *files = pk->files;
    size_t nfiles = pk->nfiles;
    rp_srcdiags_t *diags = pk->diags;
    proven_err_t err = pk->reg_bad ? PROVEN_ERR_INVALID_ARG : pk->icon_err;
    pk->group_end = rp_mem_alloc(alloc, nfiles + 1, sizeof *pk->group_end);
    pk->streams = rp_mem_alloc(alloc, nfiles + 1, sizeof *pk->streams);
    pk->ext = ir->cab_external ? rp_mem_alloc(alloc, nfiles + 1, sizeof *pk->ext) : NULL;
    if (pk->group_end == NULL || pk->streams == NULL || (ir->cab_external && pk->ext == NULL)) err = PROVEN_ERR_NOMEM;
    // External cabinets without cab-max-size are split before 2 GiB each (RFC-0013 E4).
    uint64_t cab_max = ir->cab_max ? ir->cab_max : ir->cab_external ? (2ull << 30) - (64ull << 20) : 0;
    for (size_t i = 0, used = 0; err == PROVEN_OK && i < nfiles; ++i) {
        if (cab_max && used > 0 && used + files[i].size > cab_max) {
            pk->group_end[pk->ngroups++] = i;
            used = 0;
        }
        used += files[i].size;
    }
    if (err == PROVEN_OK && nfiles) pk->group_end[pk->ngroups++] = nfiles;
    if (nfiles == 0) {
        i_(&pk->media, 1); i_(&pk->media, 0); null_(&pk->media); null_(&pk->media); null_(&pk->media); null_(&pk->media);
    }
    uint64_t embedded = 0;
    for (size_t g = 0, start = 0; err == PROVEN_OK && g < pk->ngroups; start = pk->group_end[g++]) {
        char num[24];
        (void)proven_fmt_to(num, sizeof num, "{}", proven_arg_u64(g + 1));
        const char *name = !ir->cab_external ? kprintf(k, "cab{}.cab", num, NULL)
                           : pk->ngroups == 1    ? kprintf(k, "{}.cab", cab_stem, NULL)
                                             : kprintf(k, "{}-{}.cab", cab_stem, num);
        i_(&pk->media, (int32_t)(g + 1)); i_(&pk->media, (int32_t)pk->group_end[g]); null_(&pk->media);
        s_(&pk->media, RP_V(ir->cab_external ? name : kprintf(k, "#{}", name, NULL))); null_(&pk->media); null_(&pk->media);
        size_t n = pk->group_end[g] - start;
        rp_cab_file_t *cf = rp_mem_alloc(alloc, n, sizeof *cf);
        uint8_t *cab = NULL;
        size_t cab_len = 0;
        if (cf == NULL) {
            err = PROVEN_ERR_NOMEM;
            break;
        }
        for (size_t i = 0; i < n; ++i) cf[i] = (rp_cab_file_t){ files[start + i].key, files[start + i].data, files[start + i].size };
        err = rp_cab_write_ex(alloc, cf, n, ir->compress, jobs ? jobs : rp_pal_cpu_count(), limits, &cab, &cab_len);
        rp_mem_free(alloc, cf);
        if (err != PROVEN_OK) break;
        if (pk->signer) {
            // RFC-0031 B13: signed in place, and named in MsiDigitalSignature with its signature's
            // value. A signer without `sign` (an instance's variant, only compared) takes the values
            // the package's own build kept.
            rp_cab_signer_t *sg = pk->signer;
            uint8_t *prep = NULL, *sgn = NULL;
            size_t pl = 0, sl = 0;
            const char *why = NULL;
            if (g >= RP_CAB_SIGNED_MAX) {
                rp_srcdiag_add(diags, ((rp_pos_t){ 1, 1 }), "RP1516", false, "--key signs at most {} external cabinets; raise cab-max-size", proven_arg_i32(RP_CAB_SIGNED_MAX));
                err = PROVEN_ERR_OUT_OF_BOUNDS;
            }
            if (err == PROVEN_OK) err = rp_cab_prepare(alloc, cab, cab_len, &prep, &pl, &why);
            if (err == PROVEN_OK && sg->sign) err = sg->sign(sg->ctx, prep, pl, &sgn, &sl);
            if (err == PROVEN_OK && sg->sign) {
                rp_authenticode_check_t r;
                rp_cab_verify(sgn, sl, &r, &why);
                uint8_t *h = r.signature_ok && r.sig.n ? rp_mem_alloc(alloc, r.sig.n, 1) : NULL;
                if (h == NULL) err = r.signature_ok ? PROVEN_ERR_NOMEM : PROVEN_ERR_INVALID_STATE;
                else memcpy(h, r.sig.p, r.sig.n);
                rp_mem_free(alloc, sg->hash[g]);
                sg->hash[g] = h;
                sg->hash_len[g] = h ? r.sig.n : 0;
            } else if (err == PROVEN_OK && sg->hash[g] == NULL) {
                err = PROVEN_ERR_INVALID_STATE;
            }
            rp_mem_free(alloc, cab);
            if (sgn) {
                rp_mem_free(alloc, prep);
                cab = sgn;
                cab_len = sl;
            } else {
                cab = prep;
                cab_len = pl;
            }
            if (err != PROVEN_OK) {
                rp_mem_free(alloc, cab);
                break;
            }
            s_(&pk->digsig, PROVEN_LIT("Media")); s_(&pk->digsig, RP_V(kprintf(k, "{}", num, NULL))); s_(&pk->digsig, PROVEN_LIT("RpCabSigner"));
            b_(&pk->digsig, sg->hash[g], sg->hash_len[g]);
            if (g == 0) { s_(&pk->digcert, PROVEN_LIT("RpCabSigner")); b_(&pk->digcert, sg->cert, sg->cert_len); }
        }
        if (ir->cab_external) {
            size_t nl = strlen(name) + 1;
            char *copy = rp_mem_alloc(alloc, nl, 1);
            if (copy == NULL) {
                rp_mem_free(alloc, cab);
                err = PROVEN_ERR_NOMEM;
                break;
            }
            memcpy(copy, name, nl);
            pk->ext[pk->nstreams++] = (rp_build_file_t){ copy, cab, cab_len };
        } else {
            pk->streams[pk->nstreams++] = (rp_msi_wstream_t){ name, cab, cab_len };
            embedded += cab_len;
        }
    }
    // Windows Installer does not open a package of 2 GiB or more (RFC-0013 E4).
    if (err == PROVEN_OK && embedded >= (2ull << 30) - (16ull << 20)) {
        rp_srcdiag_add(diags, ((rp_pos_t){ 1, 1 }), "RP1516", false,
                       "the embedded cabinets make the package 2 GiB or more, which Windows Installer cannot open; use cab = \"external\"");
        err = PROVEN_ERR_OUT_OF_BOUNDS;
    }
    return err;
}

// A refusal's error action (type 19) in the dialogs' language - an older package over a newer one
// spoke the package's language whatever the dialogs' was (x62). An author's text stays one action.
// Past RP_UI_LANG_ACTIONS the text is RpT_<id>, which RpLangApply sets at 19 (ui.c, which registers it); with fewer
// languages each whose text differs gets an action of its own on RPLANGUAGE (settled at 19 in both
// sequences), numbered from `first`, and the package's own text takes the rest (*cond).
static void refusal(pkg_t *pk, const char *name, const char *id, const char *custom, const char *suffix, const char *found, int first,
                    const char **cond) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    *cond = found;
    const char *base = custom ? escape_formatted(k, RP_V(custom)) : rp_ui_text_builtin(id, package_lang(ir));
    bool multi = ir->ui && ir->ui_lang_count > 1, table = multi && ir->ui_lang_count > RP_UI_LANG_ACTIONS;    // as ui.c, built later
    if (custom == NULL && table) base = kprintf(k, "[RpT_{}]", id, NULL);
    s_(&pk->customaction, RP_V(name)); i_(&pk->customaction, 19); null_(&pk->customaction); s_(&pk->customaction, RP_V(kprintf(k, "{}{}", base, suffix)));
    if (custom || !multi || table) return;
    const char *others = "";
    int seq = first;
    for (size_t li = 0; li < ir->ui_lang_count && li < RP_UI_LANG_ACTIONS; ++li) {
        const char *code = ir->ui_langs[li].code, *text = rp_ui_text_for(ir, id, li);
        if (text == NULL || strcmp(text, base) == 0) continue;
        const char *act = kprintf(k, "{}_{}", name, code);
        const char *is = kprintf(k, "RPLANGUAGE = \"{}\"", code, NULL);
        s_(&pk->customaction, RP_V(act)); i_(&pk->customaction, 19); null_(&pk->customaction); s_(&pk->customaction, RP_V(kprintf(k, "{}{}", text, suffix)));
        const char *c = kprintf(k, "{} AND {}", found, is);
        s_(&pk->iexec, RP_V(act)); s_(&pk->iexec, RP_V(c)); i_(&pk->iexec, seq);
        s_(&pk->iui, RP_V(act)); s_(&pk->iui, RP_V(c)); i_(&pk->iui, seq);
        ++seq;
        others = *others ? kprintf(k, "{} OR {}", others, is) : is;
    }
    if (*others) *cond = kprintf(k, "{} AND NOT ({})", found, others);
}

// Upgrade: detect same-or-newer (refused below), remove older (RFC-0001 9.5)
static void lower_upgrade(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    const char *uc = upgrade_code_of(pk);
    s_(&pk->upgrade, RP_V(uc)); s_(&pk->upgrade, ir->version); null_(&pk->upgrade); null_(&pk->upgrade);
    i_(&pk->upgrade, 0x002 | 0x100); null_(&pk->upgrade); s_(&pk->upgrade, PROVEN_LIT("RP_NEWER_FOUND"));
    s_(&pk->upgrade, RP_V(uc)); null_(&pk->upgrade); s_(&pk->upgrade, ir->version); null_(&pk->upgrade);
    i_(&pk->upgrade, 0x001); null_(&pk->upgrade); s_(&pk->upgrade, PROVEN_LIT("RP_OLDER_FOUND"));
    if (ir->refuse_below.ptr) {         // detect only (0x002), below the given version (max exclusive)
        s_(&pk->upgrade, RP_V(uc)); null_(&pk->upgrade); s_(&pk->upgrade, ir->refuse_below); null_(&pk->upgrade);
        i_(&pk->upgrade, 0x002); null_(&pk->upgrade); s_(&pk->upgrade, PROVEN_LIT("RP_REFUSED_OLD"));
    }
    // x47: [package] replaces - every version (0.0.0 and up) of those products is removed by
    // RemoveExistingProducts in this installation, as an older version of this one is.
    for (size_t i = 0; i < ir->replace_count; ++i) {
        s_(&pk->upgrade, RP_V(ir->replaces[i])); s_(&pk->upgrade, PROVEN_LIT("0.0.0")); null_(&pk->upgrade); null_(&pk->upgrade);
        char n[40];
        (void)proven_fmt_to(n, sizeof n, "RP_REPLACED_{}", proven_arg_u32((unsigned)(i & 15)));
        i_(&pk->upgrade, 0x100); null_(&pk->upgrade); s_(&pk->upgrade, RP_V(kdup(k, n)));
    }

    refusal(pk, "RP_RefuseDowngrade", "NewerInstalled", rp_cs(ir->downgrade_message), "", "RP_NEWER_FOUND", 32, &pk->newer_cond);
    // RFC-0003 section 9 (T1): an old version that must be removed by hand first. The removal command
    // names the found product ([RP_REFUSED_OLD]) and keeps Restart Manager off for that removal.
    if (ir->refuse_below.ptr) {
        refusal(pk, "RP_RefuseOld", "OlderRefused", rp_cs(ir->refuse_message), " msiexec /x [RP_REFUSED_OLD] /qn MSIRESTARTMANAGERCONTROL=Disable",
                "RP_REFUSED_OLD", 40, &pk->older_cond);
    }
}

// The install, UI, administrative and advertisement sequences, with the [action.*] do/undo pairs.
// A DLL of the Binary table (RFC-0031 B6): the file read and kept as its stream. reg_bad on failure.
static void add_binary(pkg_t *pk, const char *name, const char *source) {
    uint8_t *data = NULL;
    size_t len = 0;
    if (source == NULL || rp_pal_read_file(pk->alloc, source, 1u << 24, &data, &len) != PROVEN_OK) {
        pk->reg_bad = true;
        return;
    }
    s_(&pk->binary, RP_V(name)); b_(&pk->binary, data, len);
    if (pk->act_bin_count < 64) pk->act_bin[pk->act_bin_count++] = data;   // freed at the end
    else rp_mem_free(pk->alloc, data);
}

// RFC-0031 B11: the author's embedded UI handler (MsiEmbeddedUI). Its DLL is carried in the Data
// column (a stream, not an installed file); Windows extracts it and calls InitializeEmbeddedUI /
// EmbeddedUIHandler / ShutdownEmbeddedUI for the interactive UI (bypassed at /qn and inside a chain
// whose setup.exe attaches its own external UI). MessageFilter is the standard set of messages a
// full UI handles (FatalExit..ShowDialog, RMFilesInUse, InstallStart, InstallEnd).
static void lower_embedded_ui(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    if (ir->ui_embedded_source.ptr == NULL) return;
    uint8_t *data = NULL;
    size_t len = 0;
    if (rp_pal_read_file(pk->alloc, rp_cs(ir->ui_embedded_source), 1u << 24, &data, &len) != PROVEN_OK) {
        pk->reg_bad = true;
        return;
    }
    s_(&pk->embeddedui, PROVEN_LIT("RpEmbeddedUI"));
    s_(&pk->embeddedui, PROVEN_LIT("embedui.dll"));             // the name Windows extracts it under (8.3-safe)
    i_(&pk->embeddedui, 1);                         // Attributes: msidbEmbeddedUI - this is the UI
    i_(&pk->embeddedui, 0x0E00FFFF);               // MessageFilter: FatalExit..ShowDialog + RMFilesInUse/InstallStart/InstallEnd
    b_(&pk->embeddedui, data, len);
    if (pk->act_bin_count < 64) pk->act_bin[pk->act_bin_count++] = data;   // freed at the end
    else rp_mem_free(pk->alloc, data);
}

// The sequence number of a standard action (MS Learn "Suggested InstallExecuteSequence"), for
// before/after; 0 when the name is not one rubrapack places.
static int32_t standard_sequence(const char *name) {
    static const struct { const char *name; int32_t seq; } std[] = {
        { "InstallInitialize", 1500 }, { "ProcessComponents", 1600 }, { "UnpublishComponents", 1700 },
        { "RemoveFiles", 3500 }, { "InstallFiles", 4000 }, { "DuplicateFiles", 4210 }, { "MoveFiles", 3800 },
        { "WriteRegistryValues", 5000 }, { "RegisterProduct", 6100 }, { "PublishComponents", 6500 },
        { "InstallServices", 5800 }, { "StartServices", 5900 }, { "InstallODBC", 5400 }, { "RegisterFonts", 5300 },
        { "InstallFinalize", 6600 },
    };
    for (size_t i = 0; i < sizeof std / sizeof std[0]; ++i) {
        if (strcmp(std[i].name, name) == 0) return std[i].seq;
    }
    return 0;
}

// RFC-0031 B5/B6: one custom action as written - an installed exe, an installed DLL's function, or
// a DLL in the Binary table - in the chosen phase, placed before/after a standard action or at a
// sequence number.
static void lower_single_action(pkg_t *pk, const rp_ir_action_t *a) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    int type, src_kind;         // CustomAction Type bits; Source: 1 Directory/property, 2 File, 3 Component, 6 Binary
    const char *source = NULL, *target = NULL;
    if (a->kind == RP_ACT_EXE) {
        const lfile_t *f = lfile_of(pk, a->run_file);
        if (f == NULL) { pk->reg_bad = true; return; }
        type = a->phase == RP_PHASE_IMMEDIATE ? 18 : 18 | 0x400;        // an installed exe (Source: File) + its arguments
        src_kind = 2;
        source = f->key;
        target = a->args.ptr ? rp_cs(a->args) : "";
    } else if (a->kind == RP_ACT_DLL) {
        const lfile_t *f = lfile_of(pk, a->dll_file);
        if (f == NULL) { pk->reg_bad = true; return; }
        type = a->phase == RP_PHASE_IMMEDIATE ? 17 : 17 | 0x400;        // a DLL installed with the product
        src_kind = 2;
        source = f->key;
        target = rp_cs(a->entry);
    } else {                    // a DLL in the Binary table
        char bkey[40];
        rp_key_derive('B', rp_cs(a->id), bkey);
        add_binary(pk, kdup(k, bkey), rp_cs(a->binary_source));
        type = a->phase == RP_PHASE_IMMEDIATE ? 1 : 1 | 0x400;
        src_kind = 6;
        source = kdup(k, bkey);
        target = rp_cs(a->entry);
    }
    (void)src_kind;
    bool deferred = a->phase != RP_PHASE_IMMEDIATE;
    if (a->phase == RP_PHASE_COMMIT) type |= 0x200;
    if (a->phase == RP_PHASE_ROLLBACK) type |= 0x100;
    // Who it runs as (a deferred action only): the package default, or as asked.
    if (deferred) {
        bool as_system = a->as_user == 1 ? false : a->as_user == 0 ? ir->scope == 0 : ir->scope == 0;
        if (as_system) type |= 0x800;          // no impersonation: the SYSTEM account (per-machine only)
    }
    if (a->ignore_exit) type |= 0x40;
    const char *name = kprintf(k, "RP_Act_{}", rp_cs(a->id), NULL);
    s_(&pk->customaction, RP_V(name)); i_(&pk->customaction, type); s_(&pk->customaction, RP_V(source)); s_(&pk->customaction, RP_V(target ? target : ""));
    // A deferred action's data: CustomActionData is set by an immediate action just before it.
    if (deferred && a->data.ptr) {
        const char *setter = kprintf(k, "RP_ActData_{}", rp_cs(a->id), NULL);
        s_(&pk->customaction, RP_V(setter)); i_(&pk->customaction, 51); s_(&pk->customaction, RP_V(name)); s_(&pk->customaction, a->data);
    }
    // Placement in the execute sequence. before/after give the named action's number +/- 1; a bare
    // sequence number is used as given; the default is just before InstallFinalize for a deferred
    // action; an immediate one runs just before InstallInitialize, or - when it runs a file of the
    // package, which a first installation has only once InstallFinalize ran the script (x75-vm:
    // error 1721) - just after InstallFinalize.
    bool own_file = a->kind == RP_ACT_EXE || a->kind == RP_ACT_DLL;
    // A file of the package is not there to run while the package is removed: without a `when` of
    // the author's such an action is left out of a removal (x75-vm: error 1721 after InstallFinalize).
    const char *when = a->when.ptr ? rp_cs(a->when) : own_file ? "NOT REMOVE~=\"ALL\"" : NULL;
    int32_t seq = a->sequence;
    if (seq == 0 && (a->before.ptr || a->after.ptr)) {
        int32_t base = standard_sequence(rp_cs(a->before.ptr ? a->before : a->after));
        seq = base == 0 ? 0 : base + (a->after.ptr ? 1 : -1);
    }
    if (seq == 0) {
        // A default that does not collide across the package's own actions: each gets its own slot by
        // its index (rollback and immediate just after InstallInitialize, the rest late, past the
        // commits' NR twins at 6592..6596). lower_sequences still errors if two ever land together.
        size_t idx = 0;
        for (size_t j = 0; j < ir->action_count; ++j) if (&ir->actions[j] == a) idx = j;
        seq = a->phase == RP_PHASE_ROLLBACK ? 1502 + (int32_t)idx
            : a->phase == RP_PHASE_IMMEDIATE ? (own_file ? 6601 + (int32_t)idx : 1496 - (int32_t)idx)
            : 6597 + (int32_t)idx;
    } else if (!deferred && own_file && seq < 6600 && !(a->when.ptr && strstr(rp_cs(a->when), "Installed"))) {
        rp_srcdiag_add(pk->diags, a->pos, "RP1313", true,
                       "[action.{}] runs a file of this package before InstallFinalize, where a first installation does not have it yet "
                       "(Windows Installer error 1721 or 1723): place it after InstallFinalize, or make it deferred",
                       proven_arg_cstr(rp_cs(a->id)));
    }
    if (deferred && a->data.ptr) { s_(&pk->iexec, RP_V(kprintf(k, "RP_ActData_{}", rp_cs(a->id), NULL))); s_(&pk->iexec, RP_V(when)); i_(&pk->iexec, seq - 1); }
    s_(&pk->iexec, RP_V(name)); s_(&pk->iexec, RP_V(when)); i_(&pk->iexec, seq);
}

static proven_err_t lower_sequences(pkg_t *pk) {
    const rp_ir_t *ir = pk->ir;
    keep_t *k = pk->k;
    lfile_t *files = pk->files;
    size_t nfiles = pk->nfiles;
    rp_srcdiags_t *diags = pk->diags;
    proven_err_t err = PROVEN_OK;
    static const struct { const char *action; const char *cond; int seq; } exec[] = {
        { "FindRelatedProducts", NULL, 25 }, { "RP_RefuseDowngrade", "RP_NEWER_FOUND", 30 },
        { "CostInitialize", NULL, 800 }, { "FileCost", NULL, 900 }, { "CostFinalize", NULL, 1000 },
        { "MigrateFeatureStates", NULL, 1200 }, { "InstallValidate", NULL, 1400 },
        { "InstallInitialize", NULL, 1500 }, { "RemoveExistingProducts", NULL, 1501 },
        { "ProcessComponents", NULL, 1600 }, { "UnpublishFeatures", NULL, 1800 }, { "RemoveFiles", NULL, 3500 },
        { "RemoveFolders", NULL, 3600 }, { "CreateFolders", NULL, 3700 }, { "InstallFiles", NULL, 4000 },
        { "RegisterUser", NULL, 6000 }, { "RegisterProduct", NULL, 6100 }, { "PublishFeatures", NULL, 6300 },
        { "PublishProduct", NULL, 6400 }, { "InstallFinalize", NULL, 6600 },
    };
    // [action.*] do/undo pairs (RFC-0003 2). Nothing that writes script may sit between
    // InstallInitialize and RemoveExistingProducts (error 2613 on the VM, lint RP2019).
    size_t na = ir->action_count;
    for (size_t i = 0; i < sizeof exec / sizeof exec[0]; ++i) {
        const char *cond = exec[i].seq == 30 && pk->newer_cond ? pk->newer_cond : exec[i].cond;
        s_(&pk->iexec, RP_V(exec[i].action)); s_(&pk->iexec, RP_V(cond)); i_(&pk->iexec, exec[i].seq);
    }
    if (ir->font_count) {           // MS Learn "Suggested InstallExecuteSequence"
        s_(&pk->iexec, PROVEN_LIT("UnregisterFonts")); null_(&pk->iexec); i_(&pk->iexec, 2500);
        s_(&pk->iexec, PROVEN_LIT("RegisterFonts")); null_(&pk->iexec); i_(&pk->iexec, 5300);
    }
    if (ir->service_count) {        // MS Learn "Suggested InstallExecuteSequence"
        s_(&pk->iexec, PROVEN_LIT("StopServices")); null_(&pk->iexec); i_(&pk->iexec, 1900);
        s_(&pk->iexec, PROVEN_LIT("DeleteServices")); null_(&pk->iexec); i_(&pk->iexec, 2000);
        s_(&pk->iexec, PROVEN_LIT("InstallServices")); null_(&pk->iexec); i_(&pk->iexec, 5800);
        s_(&pk->iexec, PROVEN_LIT("StartServices")); null_(&pk->iexec); i_(&pk->iexec, 5900);
    }
    if (ir->search_count || pk->folder_searches) {      // before the launch conditions, which may test the results
        s_(&pk->iexec, PROVEN_LIT("AppSearch")); null_(&pk->iexec); i_(&pk->iexec, 50);
        s_(&pk->iui, PROVEN_LIT("AppSearch")); null_(&pk->iui); i_(&pk->iui, 50);
    }
    if (ir->require_count || ir->scope == 1) {
        s_(&pk->iexec, PROVEN_LIT("LaunchConditions")); null_(&pk->iexec); i_(&pk->iexec, 100);
        s_(&pk->iui, PROVEN_LIT("LaunchConditions")); null_(&pk->iui); i_(&pk->iui, 100);
    }
    if (ir->ini_count) {            // MS Learn "Suggested InstallExecuteSequence"
        s_(&pk->iexec, PROVEN_LIT("RemoveIniValues")); null_(&pk->iexec); i_(&pk->iexec, 3320);
        s_(&pk->iexec, PROVEN_LIT("WriteIniValues")); null_(&pk->iexec); i_(&pk->iexec, 5100);
    }
    if (ir->env_count) {            // MS Learn "Suggested InstallExecuteSequence"
        s_(&pk->iexec, PROVEN_LIT("RemoveEnvironmentStrings")); null_(&pk->iexec); i_(&pk->iexec, 3310);
        s_(&pk->iexec, PROVEN_LIT("WriteEnvironmentStrings")); null_(&pk->iexec); i_(&pk->iexec, 5200);
    }
    if (ir->copy_count) {           // MS Learn "Suggested InstallExecuteSequence" (3400 is used by our Undo pairs)
        s_(&pk->iexec, PROVEN_LIT("RemoveDuplicateFiles")); null_(&pk->iexec); i_(&pk->iexec, 3300);
        s_(&pk->iexec, PROVEN_LIT("DuplicateFiles")); null_(&pk->iexec); i_(&pk->iexec, 4210);
    }
    if (ir->shortcut_count) {       // MS Learn "Suggested InstallExecuteSequence"
        s_(&pk->iexec, PROVEN_LIT("RemoveShortcuts")); null_(&pk->iexec); i_(&pk->iexec, 3200);
        s_(&pk->iexec, PROVEN_LIT("CreateShortcuts")); null_(&pk->iexec); i_(&pk->iexec, 4500);
    }
    // RFC-0031 wave 1: the standard actions of the tables written (MS Learn "Suggested InstallExecuteSequence").
    if (pk->movefile.filled) { s_(&pk->iexec, PROVEN_LIT("MoveFiles")); null_(&pk->iexec); i_(&pk->iexec, 3800); }
    if (pk->odbcdriver.filled || pk->odbcsource.filled) {
        s_(&pk->iexec, PROVEN_LIT("SetODBCFolders")); null_(&pk->iexec); i_(&pk->iexec, 1100);
        s_(&pk->iexec, PROVEN_LIT("RemoveODBC")); null_(&pk->iexec); i_(&pk->iexec, 2400);
        s_(&pk->iexec, PROVEN_LIT("InstallODBC")); null_(&pk->iexec); i_(&pk->iexec, 5400);
    }
    if (pk->publish.filled) {
        s_(&pk->iexec, PROVEN_LIT("UnpublishComponents")); null_(&pk->iexec); i_(&pk->iexec, 1700);
        s_(&pk->iexec, PROVEN_LIT("PublishComponents")); null_(&pk->iexec); i_(&pk->iexec, 6500);
    }
    if (pk->assembly.filled) {          // RFC-0031 B9 (the standard actions' suggested numbers)
        s_(&pk->iexec, PROVEN_LIT("MsiUnpublishAssemblies")); null_(&pk->iexec); i_(&pk->iexec, 1750);
        s_(&pk->iexec, PROVEN_LIT("MsiPublishAssemblies")); null_(&pk->iexec); i_(&pk->iexec, 6250);
    }
    if (pk->isolated.filled) {
        s_(&pk->iexec, PROVEN_LIT("IsolateComponents")); null_(&pk->iexec); i_(&pk->iexec, 950);
        s_(&pk->iui, PROVEN_LIT("IsolateComponents")); null_(&pk->iui); i_(&pk->iui, 950);
    }
    if (pk->report) {                   // RFC-0003 6: right after InstallInitialize, so it runs last in a rollback
        s_(&pk->iexec, PROVEN_LIT("RP_ReportPrepare")); null_(&pk->iexec); i_(&pk->iexec, 1495);
        s_(&pk->iexec, PROVEN_LIT("RP_Report")); null_(&pk->iexec); i_(&pk->iexec, 1502);
    }
    if (pk->preflight) {                // before InstallValidate (1400): nothing has been touched yet
        s_(&pk->iexec, PROVEN_LIT("RP_Preflight")); null_(&pk->iexec); i_(&pk->iexec, 1390);
    }
    // A dual package (review 2026-11-12): each deferred action twice, as the user (NOT ALLUSERS=1)
    // and as SYSTEM ("...M", ALLUSERS=1) - impersonated, an installation for all users under UAC
    // would work with the user's filtered token - so its rows have numbers of their own; machine
    // and user packages keep theirs.
    const bool dual = ir->scope == 2;
    const char *as_user = dual ? "NOT (ALLUSERS=1)" : NULL, *as_sys = "ALLUSERS=1";
    if (pk->cleanup) {                  // RFC-0026: last in the script; the commit runs at InstallFinalize
        s_(&pk->iexec, PROVEN_LIT("RP_CleanupPrepare")); null_(&pk->iexec); i_(&pk->iexec, dual ? 6584 : 6590);
        s_(&pk->iexec, PROVEN_LIT("RP_CleanupRegister")); s_(&pk->iexec, RP_V(as_user)); i_(&pk->iexec, dual ? 6585 : 6591);
        if (dual) { s_(&pk->iexec, PROVEN_LIT("RP_CleanupRegisterM")); s_(&pk->iexec, RP_V(as_sys)); i_(&pk->iexec, 6586); }
        if (ir->scope == 0 || dual) {   // after InstallFiles (4000), before DuplicateFiles (4210)
            const char *c = dual ? as_sys : NULL;
            s_(&pk->iexec, PROVEN_LIT("RP_RescuePrepare")); s_(&pk->iexec, RP_V(c)); i_(&pk->iexec, 4190);
            s_(&pk->iexec, PROVEN_LIT("RP_RescueApplyRollback")); s_(&pk->iexec, RP_V(c)); i_(&pk->iexec, 4191);
            s_(&pk->iexec, PROVEN_LIT("RP_RescueApply")); s_(&pk->iexec, RP_V(c)); i_(&pk->iexec, 4192);
        }
    }
    if (pk->any_rplan) {                // after the Undo actions (3401...), before RemoveFiles (3500)
        const int at = dual ? 3483 : 3490;
        s_(&pk->iexec, PROVEN_LIT("RP_RemovePrepare")); null_(&pk->iexec); i_(&pk->iexec, at);
        s_(&pk->iexec, PROVEN_LIT("RP_RemoveApplyRollback")); s_(&pk->iexec, RP_V(as_user)); i_(&pk->iexec, at + 1);
        s_(&pk->iexec, PROVEN_LIT("RP_RemoveApply")); s_(&pk->iexec, RP_V(as_user)); i_(&pk->iexec, at + 2);
        s_(&pk->iexec, PROVEN_LIT("RP_RemoveCommit")); s_(&pk->iexec, RP_V(as_user)); i_(&pk->iexec, at + 3);
        if (dual) {
            s_(&pk->iexec, PROVEN_LIT("RP_RemoveApplyRollbackM")); s_(&pk->iexec, RP_V(as_sys)); i_(&pk->iexec, 3487);
            s_(&pk->iexec, PROVEN_LIT("RP_RemoveApplyM")); s_(&pk->iexec, RP_V(as_sys)); i_(&pk->iexec, 3488);
            s_(&pk->iexec, PROVEN_LIT("RP_RemoveCommitM")); s_(&pk->iexec, RP_V(as_sys)); i_(&pk->iexec, 3489);
        }
    }
    if (pk->any_purge || pk->extra) {   // with them; the commits run at InstallFinalize, after RemoveFolders
        s_(&pk->iexec, PROVEN_LIT("RP_PurgePrepare")); null_(&pk->iexec); i_(&pk->iexec, 3494);
        s_(&pk->iexec, PROVEN_LIT("RP_PurgeUser")); null_(&pk->iexec); i_(&pk->iexec, 3495);
        if (ir->scope == 0) { s_(&pk->iexec, PROVEN_LIT("RP_PurgeMachine")); null_(&pk->iexec); i_(&pk->iexec, 3496); }
        else if (ir->scope == 2) { s_(&pk->iexec, PROVEN_LIT("RP_PurgeMachine")); s_(&pk->iexec, PROVEN_LIT("ALLUSERS=1")); i_(&pk->iexec, 3496); }
        if (pk->any_others) { s_(&pk->iexec, PROVEN_LIT("RP_PurgeOthers")); null_(&pk->iexec); i_(&pk->iexec, 3497); }
    }
    {                                   // RFC-0031 L2: the commit actions' twins, when rollback is disabled
        static const char *const commits[] = { "RP_CleanupRegister", "RP_RemoveCommit", "RP_PurgeUser", "RP_PurgeMachine", "RP_PurgeOthers" };
        const bool have[] = { pk->cleanup, pk->any_rplan, pk->any_purge || pk->extra, (pk->any_purge || pk->extra) && ir->scope != 1, pk->any_others };
        for (int i = 0; i < 5; ++i) {
            if (!have[i]) continue;
            const char *cond = i == 3 && ir->scope == 2                ? "RollbackDisabled AND ALLUSERS=1"
                             : (i == 0 || i == 1) && ir->scope == 2 ? "RollbackDisabled AND NOT (ALLUSERS=1)"
                                                                    : "RollbackDisabled";
            s_(&pk->iexec, RP_V(kprintf(k, "{}NR", commits[i], NULL))); s_(&pk->iexec, RP_V(cond)); i_(&pk->iexec, 6592 + i);
        }
        if (ir->scope == 2) {           // the SYSTEM twins' twins (dual)
            if (pk->any_rplan) { s_(&pk->iexec, PROVEN_LIT("RP_RemoveCommitMNR")); s_(&pk->iexec, PROVEN_LIT("RollbackDisabled AND ALLUSERS=1")); i_(&pk->iexec, 6587); }
            if (pk->cleanup) { s_(&pk->iexec, PROVEN_LIT("RP_CleanupRegisterMNR")); s_(&pk->iexec, PROVEN_LIT("RollbackDisabled AND ALLUSERS=1")); i_(&pk->iexec, 6588); }
        }
    }
    if (pk->menu) {
        for (int i = 1; i <= 4; ++i) {
            char set[32];
            (void)proven_fmt_to(set, sizeof set, "RP_MenuData{}", proven_arg_i32(i));
            s_(&pk->iexec, RP_V(kdup(k, set))); null_(&pk->iexec); i_(&pk->iexec, 1013 + i);       // 1014..1017: each its own (ICE82)
        }
        s_(&pk->iexec, PROVEN_LIT("RP_MenuRemoveRollback")); s_(&pk->iexec, PROVEN_LIT("REMOVE = \"ALL\"")); i_(&pk->iexec, 3479);
        s_(&pk->iexec, PROVEN_LIT("RP_MenuRemove")); s_(&pk->iexec, PROVEN_LIT("REMOVE = \"ALL\"")); i_(&pk->iexec, 3480);
        s_(&pk->iexec, PROVEN_LIT("RP_MenuRegisterRollback")); s_(&pk->iexec, PROVEN_LIT("NOT Installed")); i_(&pk->iexec, 5899);
        s_(&pk->iexec, PROVEN_LIT("RP_MenuRegister")); s_(&pk->iexec, PROVEN_LIT("NOT (REMOVE = \"ALL\")")); i_(&pk->iexec, 5900);
    }
    if (pk->any_qword) {                // after WriteRegistryValues; the prepare step reads component states
        s_(&pk->iexec, PROVEN_LIT("RP_QwordPrepare")); null_(&pk->iexec); i_(&pk->iexec, 5010);
        s_(&pk->iexec, PROVEN_LIT("RP_QwordApplyRollback")); s_(&pk->iexec, RP_V(as_user)); i_(&pk->iexec, 5011);
        s_(&pk->iexec, PROVEN_LIT("RP_QwordApply")); s_(&pk->iexec, RP_V(as_user)); i_(&pk->iexec, 5012);
        if (dual) {
            s_(&pk->iexec, PROVEN_LIT("RP_QwordApplyRollbackM")); s_(&pk->iexec, RP_V(as_sys)); i_(&pk->iexec, 5013);
            s_(&pk->iexec, PROVEN_LIT("RP_QwordApplyM")); s_(&pk->iexec, RP_V(as_sys)); i_(&pk->iexec, 5014);
        }
    }
    if (pk->any_write || pk->any_remove) {  // MS Learn "Suggested InstallExecuteSequence"
        s_(&pk->iexec, PROVEN_LIT("RemoveRegistryValues")); null_(&pk->iexec); i_(&pk->iexec, 2600);
        s_(&pk->iexec, PROVEN_LIT("WriteRegistryValues")); null_(&pk->iexec); i_(&pk->iexec, 5000);
    }
    if (ir->refuse_below.ptr) {
        s_(&pk->iexec, PROVEN_LIT("RP_RefuseOld")); s_(&pk->iexec, RP_V(pk->older_cond)); i_(&pk->iexec, 31);
        s_(&pk->iui, PROVEN_LIT("RP_RefuseOld")); s_(&pk->iui, RP_V(pk->older_cond)); i_(&pk->iui, 31);
    }
    for (size_t i = 0; i < na; ++i) {
        const rp_ir_action_t *a = &ir->actions[i];
        if (a->kind != RP_ACT_PAIR) {           // RFC-0031 B5/B6: a single action as written
            lower_single_action(pk, a);
            continue;
        }
        const lfile_t *run = NULL;
        for (size_t j = 0; j < nfiles; ++j) {
            if (RP_EQ(files[j].key, a->run_file)) run = &files[j];
        }
        if (run == NULL) {
            err = PROVEN_ERR_INVALID_ARG;       // the IR checked it; unreachable
            break;
        }
        const char *do_args = escape_formatted(k, a->do_args), *undo_args = escape_formatted(k, a->undo_args);
        if (do_args == NULL || undo_args == NULL) break;
        size_t longest = strlen(do_args) > strlen(undo_args) ? strlen(do_args) : strlen(undo_args);
        if (longest > 255) {
            rp_srcdiag_add(diags, a->pos, "RP1313", false, "do/undo arguments are longer than 255 characters");
            err = PROVEN_ERR_INVALID_FORMAT;
            break;
        }
        // $C: what this installation does to the exe's component; ?C: its state before.
        const char *install = kprintf(k, "${}>2", run->comp, NULL);
        const char *fresh = kprintf(k, "${}>2 AND ?{}<>3", run->comp, run->comp);
        const char *again = kprintf(k, "${}>2 AND ?{}=3", run->comp, run->comp);
        const char *remove = kprintf(k, "${}=2 AND ?{}=3", run->comp, run->comp);
        // Per machine the pair runs elevated (not impersonated); per user, as the user.
        const int noimp = ir->scope == 0 ? 0x800 : 0;
        const int FORWARD = 18 | 0x400 | noimp, ROLLBACK = 18 | 0x100 | 0x400 | noimp | 0x40;
        struct { const char *suffix; int type; const char *args; const char *cond; int seq; } rows[] = {
            { "UndoRollback", ROLLBACK, do_args, remove, 3400 + 2 * (int)(na - 1 - i) },
            { "Undo", FORWARD, undo_args, remove, 3401 + 2 * (int)(na - 1 - i) },
            { "DoRollback", ROLLBACK, undo_args, fresh, 4001 + 3 * (int)i },
            { "RedoRollback", ROLLBACK, do_args, again, 4002 + 3 * (int)i },
            { "Do", FORWARD, do_args, install, 4003 + 3 * (int)i },
        };
        for (size_t r = 0; r < sizeof rows / sizeof rows[0]; ++r) {
            const char *name = kprintf(k, "RP_{}_{}", rp_cs(a->id), rows[r].suffix);
            s_(&pk->customaction, RP_V(name)); i_(&pk->customaction, rows[r].type); s_(&pk->customaction, RP_V(run->key));
            s_(&pk->customaction, RP_V(rows[r].args));
            s_(&pk->iexec, RP_V(name)); s_(&pk->iexec, RP_V(rows[r].cond)); i_(&pk->iexec, rows[r].seq);
        }
    }
    static const struct { const char *action; const char *cond; int seq; } ui_rows[] = {
        { "FindRelatedProducts", NULL, 25 }, { "RP_RefuseDowngrade", "RP_NEWER_FOUND", 30 },
        { "CostInitialize", NULL, 800 }, { "FileCost", NULL, 900 }, { "CostFinalize", NULL, 1000 },
        { "MigrateFeatureStates", NULL, 1200 }, { "ExecuteAction", NULL, 1300 },
    };
    for (size_t i = 0; i < sizeof ui_rows / sizeof ui_rows[0]; ++i) {
        const char *cond = ui_rows[i].seq == 30 && pk->newer_cond ? pk->newer_cond : ui_rows[i].cond;
        s_(&pk->iui, RP_V(ui_rows[i].action)); s_(&pk->iui, RP_V(cond)); i_(&pk->iui, ui_rows[i].seq);
    }
    if (pk->details) {                  // with the progress page up (1280), around ExecuteAction (1300)
        s_(&pk->iui, PROVEN_LIT("RP_Details")); null_(&pk->iui); i_(&pk->iui, 1290);
        s_(&pk->iui, PROVEN_LIT("RP_DetailsDone")); null_(&pk->iui); i_(&pk->iui, 1301);
    }
    if (pk->maintain) {                 // where the dialog sets show RpMaintenanceDlg; full UI only
        s_(&pk->iui, PROVEN_LIT("RP_Maintain")); s_(&pk->iui, PROVEN_LIT("Installed AND NOT RESUME AND NOT Preselected AND NOT PATCH AND UILevel = 5")); i_(&pk->iui, 1240);
    }
    // Administrative installation (msiexec /a: an uncompressed network image) and advertisement
    // (msiexec /jm), from MS Learn "Suggested AdminExecuteSequence / AdvtExecuteSequence" (RFC-0001
    // 9.1, P3). None of the package's own actions run there.
    static const struct { const char *action; int seq; } admin_exec[] = {
        { "CostInitialize", 800 }, { "FileCost", 900 }, { "CostFinalize", 1000 }, { "InstallValidate", 1400 },
        { "InstallInitialize", 1500 }, { "InstallAdminPackage", 3900 }, { "InstallFiles", 4000 }, { "InstallFinalize", 6600 },
    };
    for (size_t i = 0; i < sizeof admin_exec / sizeof admin_exec[0]; ++i) {
        s_(&pk->aexec, RP_V(admin_exec[i].action)); null_(&pk->aexec); i_(&pk->aexec, admin_exec[i].seq);
    }
    static const struct { const char *action; int seq; } admin_ui[] = {
        { "CostInitialize", 800 }, { "FileCost", 900 }, { "CostFinalize", 1000 }, { "ExecuteAction", 1300 },
    };
    for (size_t i = 0; i < sizeof admin_ui / sizeof admin_ui[0]; ++i) {
        s_(&pk->aui, RP_V(admin_ui[i].action)); null_(&pk->aui); i_(&pk->aui, admin_ui[i].seq);
    }
    static const struct { const char *action; int seq; } advt_exec[] = {
        { "CostInitialize", 800 }, { "CostFinalize", 1000 }, { "InstallValidate", 1400 }, { "InstallInitialize", 1500 },
        { "PublishFeatures", 6300 }, { "PublishProduct", 6400 }, { "InstallFinalize", 6600 },
    };
    if (pk->assembly.filled) { s_(&pk->advt, PROVEN_LIT("MsiPublishAssemblies")); null_(&pk->advt); i_(&pk->advt, 6250); }
    for (size_t i = 0; i < sizeof advt_exec / sizeof advt_exec[0]; ++i) {
        s_(&pk->advt, RP_V(advt_exec[i].action)); null_(&pk->advt); i_(&pk->advt, advt_exec[i].seq);
    }
    // RFC-0031 B5: no two execute-sequence rows share a number (an author's [action] sequence that
    // lands on rubrapack's own), and a deferred run/dll action is not sequenced before the files are
    // installed. The rows are Action, Condition, Sequence.
    const rows_t *seqs[] = { &pk->iexec, &pk->iui };
    for (size_t t = 0; t < 2 && err == PROVEN_OK; ++t) {
        const rows_t *q = seqs[t];
        for (size_t a = 0; a + 3 <= q->filled; a += 3) {
            if (q->cells[a + 2].kind != RP_MSI_INT) continue;
            for (size_t b = a + 3; b + 3 <= q->filled; b += 3) {
                if (q->cells[b + 2].kind == RP_MSI_INT && q->cells[b + 2].i == q->cells[a + 2].i) {
                    rp_srcdiag_add(pk->diags, ((rp_pos_t){ 1, 1 }), "RP1313", false,
                                   "two actions share sequence {} ({} and {}); give an [action] a different sequence, before or after",
                                   proven_arg_i32((int)q->cells[a + 2].i), proven_arg_cstr_n((const char *)q->cells[a].bytes, (size_t)((int)q->cells[a].len)),
                                   proven_arg_cstr_n((const char *)q->cells[b].bytes, (size_t)((int)q->cells[b].len)));
                    err = PROVEN_ERR_INVALID_FORMAT;
                }
            }
        }
    }
    return err;
}

// Dialog sets (RFC-0005): the tables come from ui.c; its Property, InstallUISequence and Binary
// rows join ours.
static proven_err_t lower_dialogs(pkg_t *pk) {
    proven_allocator_t alloc = pk->alloc;
    const rp_ir_t *ir = pk->ir;
    size_t lic_len = 0, rtf_len = 0, banner_len = 0;
    size_t lang_rtf_len[RP_UI_LANG_MAX] = { 0 };
    if (ir->ui == RP_UI_NONE) return PROVEN_OK;
    proven_err_t err = PROVEN_OK;
    if (ir->license_source.ptr) {
        err = rp_pal_read_file(alloc, rp_cs(ir->license_source), 1u << 22, &pk->lic, &lic_len);
        if (err == PROVEN_OK) {
            size_t n = ir->license_source.size;
            bool is_rtf = n > 4 && (ir->license_source.ptr[n - 1] | 32) == 'f' && (ir->license_source.ptr[n - 2] | 32) == 't' &&
                          (ir->license_source.ptr[n - 3] | 32) == 'r' && ir->license_source.ptr[n - 4] == '.';
            if (is_rtf) {
                pk->rtf = pk->lic;
                rtf_len = lic_len;
                pk->lic = NULL;
            } else {
                const char *face = has_hangul(pk->lic, lic_len) ? "Malgun Gothic" : rtf_face(ir->ui_lang_count ? rp_cs(ir->ui_langs[0].font) : NULL, "en");
                err = rp_ui_text_to_rtf(alloc, pk->lic, lic_len, face, &pk->rtf, &rtf_len);
            }
        }
    }
    // RFC-0012: [ui] license-xx, each converted as the common one is.
    for (size_t li = 0; err == PROVEN_OK && li < ir->ui_lang_count && li < RP_UI_LANG_MAX; ++li) {
        const char *srcf = rp_cs(ir->ui_langs[li].license_source);
        if (srcf == NULL) continue;
        uint8_t *raw = NULL;
        size_t raw_len = 0;
        err = rp_pal_read_file(alloc, srcf, 1u << 22, &raw, &raw_len);
        if (err != PROVEN_OK) break;
        if (ends_with_rtf(srcf)) {
            pk->lang_rtf[li] = raw;
            lang_rtf_len[li] = raw_len;
        } else {
            err = rp_ui_text_to_rtf(alloc, raw, raw_len, rtf_face(rp_cs(ir->ui_langs[li].font), ir->ui_langs[li].code), &pk->lang_rtf[li], &lang_rtf_len[li]);
            rp_mem_free(alloc, raw);
        }
    }
    if (err == PROVEN_OK && ir->banner_source.ptr) err = rp_pal_read_file(alloc, rp_cs(ir->banner_source), 1u << 22, &pk->banner, &banner_len);
    // RFC-0031 B10: read each bitmap dialog-control's .bmp into memory for the Binary table. The
    // bytes stay in pk->ctl_imgs (freed with the package), as the UI tables keep a pointer to them.
    for (size_t k = 0; err == PROVEN_OK && k < ir->dialog_control_count; ++k)
        pk->nctl_img += ir->dialog_controls[k].image_source.ptr != NULL;
    if (err == PROVEN_OK && pk->nctl_img) {
        pk->ctl_imgs = rp_mem_alloc(alloc, pk->nctl_img, sizeof *pk->ctl_imgs);
        if (pk->ctl_imgs == NULL) err = PROVEN_ERR_NOMEM;
        for (size_t k = 0, gi = 0; err == PROVEN_OK && k < ir->dialog_control_count; ++k) {
            const rp_ir_dialog_control_t *x = &ir->dialog_controls[k];
            if (x->image_source.ptr == NULL) continue;
            uint8_t *data = NULL;
            size_t dlen = 0;
            err = rp_pal_read_file(alloc, rp_cs(x->image_source), 1u << 22, &data, &dlen);
            pk->ctl_imgs[gi++] = (rp_ui_control_image_t){ rp_cs(x->id), data, dlen };
        }
    }
    // RFC-0031 B10: the same for [billboard.*] pictures.
    pk->nbb_img = ir->billboard_count;
    if (err == PROVEN_OK && pk->nbb_img) {
        pk->bb_imgs = rp_mem_alloc(alloc, pk->nbb_img, sizeof *pk->bb_imgs);
        if (pk->bb_imgs == NULL) err = PROVEN_ERR_NOMEM;
        for (size_t k = 0; err == PROVEN_OK && k < ir->billboard_count; ++k) {
            const rp_ir_billboard_t *bb = &ir->billboards[k];
            uint8_t *data = NULL;
            size_t dlen = 0;
            if (bb->image_source.ptr) err = rp_pal_read_file(alloc, rp_cs(bb->image_source), 1u << 22, &data, &dlen);
            pk->bb_imgs[k] = (rp_ui_control_image_t){ rp_cs(bb->id), data, dlen };
        }
    }
    if (err == PROVEN_OK) {
        rp_ui_input_t in = { dkey(ir, RP_V(ir->ui_install_dir.ptr ? rp_cs(ir->ui_install_dir) : "INSTALLDIR")), pk->rtf, rtf_len, pk->banner, banner_len,
                             { 0 }, { 0 }, pk->details, pk->any_purge, pk->ctl_imgs, pk->nctl_img, pk->bb_imgs, pk->nbb_img, pk->ready, pk->browse };
        for (size_t li = 0; li < RP_UI_LANG_MAX; ++li) {
            in.license_rtf_by_lang[li] = pk->lang_rtf[li];
            in.license_len_by_lang[li] = lang_rtf_len[li];
        }
        err = rp_ui_build(alloc, ir, &in, &pk->ui);
        if (err == PROVEN_ERR_INVALID_STATE)    // ui.c's own check of its tab orders: our bug, not the input's
            rp_diag_error(RP_DIAG_INTERNAL, "internal error: a built-in dialog has a broken tab order; please report it");
    }
    for (size_t i = 0; pk->ui && i < pk->ui->prop_count; ++i) {
        if (pk->ui->props[i].value) { s_(&pk->property, RP_V(pk->ui->props[i].name)); s_(&pk->property, RP_V(pk->ui->props[i].value)); }
    }
    for (size_t i = 0; pk->ui && i < pk->ui->seq_count; ++i) {
        s_(&pk->iui, RP_V(pk->ui->seqs[i].action)); s_(&pk->iui, RP_V(pk->ui->seqs[i].condition)); i_(&pk->iui, pk->ui->seqs[i].sequence);
        if (pk->ui->seqs[i].exec) {
            s_(&pk->iexec, RP_V(pk->ui->seqs[i].action)); s_(&pk->iexec, RP_V(pk->ui->seqs[i].condition)); i_(&pk->iexec, pk->ui->seqs[i].sequence);
        }
        // The finished, cancelled and failed pages end an administrative installation too (ICE20).
        if (pk->ui->seqs[i].sequence < 0) {
            s_(&pk->aui, RP_V(pk->ui->seqs[i].action)); s_(&pk->aui, RP_V(pk->ui->seqs[i].condition)); i_(&pk->aui, pk->ui->seqs[i].sequence);
        }
    }
    for (size_t i = 0; pk->ui && i < pk->ui->ca_count; ++i) {       // RFC-0012: set-property actions; RFC-0028: RpLangApply
        s_(&pk->customaction, RP_V(pk->ui->cas[i].action)); i_(&pk->customaction, pk->ui->cas[i].type); s_(&pk->customaction, RP_V(pk->ui->cas[i].source));
        s_(&pk->customaction, RP_V(pk->ui->cas[i].target));
    }
    for (size_t t = 0; pk->ui && t < pk->ui->table_count; ++t) {      // ui's Binary rows into ours
        const rp_msi_wtable_t *wt = &pk->ui->tables[t];
        if (strcmp(wt->name, "Binary") != 0) continue;
        for (size_t r = 0; r < wt->row_count; ++r) {
            const rp_msi_cell_t *c0 = &wt->cells[r * 2], *c1 = &wt->cells[r * 2 + 1];
            s_(&pk->binary, RP_V((const char *)c0->bytes));          // a NUL-terminated literal in ui.c
            b_(&pk->binary, c1->bytes, c1->len);
        }
    }
    return err;
}

// Where a policy blocks the helper DLL (AppLocker, WDAC) the package still installs and removes: each
// sequence row of a helper action asks for RpDll, which RP_Probe sets. Three kinds of row differ: the
// probe; the folder guard, which always runs - an installation it cannot check stops; the 64-bit values,
// without which an installation would be wrong, so only a whole removal goes on without them.
static void gate_helper(pkg_t *pk) {
    keep_t *k = pk->k;
    if (pk->ir->module) return;
    rows_t *seqs[] = { &pk->iexec, &pk->iui };
    for (size_t t = 0; t < 2; ++t) {
        rows_t *q = seqs[t];
        for (size_t r = 0; r + 3 <= q->filled; r += 3) {
            const rp_msi_cell_t *name = &q->cells[r];
            bool helper = false;
            for (size_t a = 0; a + 4 <= pk->customaction.filled && !helper; a += 4) {
                const rp_msi_cell_t *c = &pk->customaction.cells[a];
                helper = c[0].len == name->len && memcmp(c[0].bytes, name->bytes, name->len) == 0 && (c[1].i & 0x3F) == 1 &&
                         c[2].len == 4 && memcmp(c[2].bytes, "RpCa", 4) == 0;
            }
            const char *n = helper ? kprintf(k, "{}", (const char *)name->bytes, NULL) : NULL;
            if (n == NULL || strcmp(n, "RP_Probe") == 0 || strcmp(n, "RP_GuardDirs") == 0) continue;
            const char *need = strncmp(n, "RP_Qword", 8) == 0 ? "(RpDll OR REMOVE <> \"ALL\")" : "RpDll";
            rp_msi_cell_t *c = &q->cells[r + 1];
            const char *cond = c->kind == RP_MSI_STR ? kprintf(k, "{} AND ({})", need, (const char *)c->bytes) : need;
            if (cond) *c = (rp_msi_cell_t){ .kind = RP_MSI_STR, .bytes = (const uint8_t *)cond, .len = strlen(cond) };
        }
    }
}

static proven_err_t write_package(proven_allocator_t alloc, const rp_ir_t *ir, keep_t *k, lfile_t *files, size_t nfiles,
                                  dirs_t *dirs, const char *product_code, const char *package_code,
                                  const rp_limits_t *limits, uint8_t **out, size_t *len, rp_srcdiags_t *diags,
                                  const char *cab_stem, rp_build_file_t **xcabs, size_t *nxcabs, size_t jobs,
                                  const rp_out_sink_t *sink, int instance, rp_cab_signer_t *signer) {
    pkg_t pkg = { .alloc = alloc, .ir = ir, .k = k, .files = files, .nfiles = nfiles, .dirs = dirs, .diags = diags,
                  .comp_attr = ir->arch == RP_ARCH_X86 ? 0 : 256, .qplan = "RPQ1", .rplan = "RPR1", .pplan = "RPP1",
                  .instance = instance, .signer = ir->cab_external ? signer : NULL };
    pkg_t *pk = &pkg;
    rows_init(&pk->property, alloc, "Property", property_cols, 2);
    rows_init(&pk->directory, alloc, "Directory", directory_cols, 3);
    rows_init(&pk->component, alloc, "Component", component_cols, 6);
    rows_init(&pk->feature, alloc, "Feature", feature_cols, 8);
    rows_init(&pk->featurecomp, alloc, "FeatureComponents", featurecomp_cols, 2);
    rows_init(&pk->file, alloc, "File", file_cols, 8);
    rows_init(&pk->filehash, alloc, "MsiFileHash", filehash_cols, 6);
    rows_init(&pk->media, alloc, "Media", media_cols, 6);
    rows_init(&pk->upgrade, alloc, "Upgrade", upgrade_cols, 7);
    rows_init(&pk->customaction, alloc, "CustomAction", customaction_cols, 4);
    rows_init(&pk->iexec, alloc, "InstallExecuteSequence", sequence_cols, 3);
    rows_init(&pk->iui, alloc, "InstallUISequence", sequence_cols, 3);
    rows_init(&pk->aexec, alloc, "AdminExecuteSequence", sequence_cols, 3);
    rows_init(&pk->aui, alloc, "AdminUISequence", sequence_cols, 3);
    rows_init(&pk->advt, alloc, "AdvtExecuteSequence", sequence_cols, 3);
    rows_init(&pk->createfolder, alloc, "CreateFolder", createfolder_cols, 2);
    rows_init(&pk->registry, alloc, "Registry", registry_cols, 6);
    rows_init(&pk->removereg, alloc, "RemoveRegistry", removereg_cols, 5);
    rows_init(&pk->shortcut, alloc, "Shortcut", shortcut_cols, 12);
    rows_init(&pk->removefile, alloc, "RemoveFile", removefile_cols, 5);
    rows_init(&pk->duplicate, alloc, "DuplicateFile", duplicate_cols, 5);
    rows_init(&pk->environment, alloc, "Environment", environment_cols, 4);
    rows_init(&pk->inifile, alloc, "IniFile", inifile_cols, 8);
    rows_init(&pk->removeini, alloc, "RemoveIniFile", removeini_cols, 8);
    rows_init(&pk->launch, alloc, "LaunchCondition", launch_cols, 2);
    rows_init(&pk->appsearch, alloc, "AppSearch", appsearch_cols, 2);
    rows_init(&pk->reglocator, alloc, "RegLocator", reglocator_cols, 5);
    rows_init(&pk->drlocator, alloc, "DrLocator", drlocator_cols, 4);
    rows_init(&pk->signature, alloc, "Signature", signature_cols, 9);
    rows_init(&pk->complocator, alloc, "CompLocator", complocator_cols, 3);
    rows_init(&pk->svcinstall, alloc, "ServiceInstall", svcinstall_cols, 13);
    rows_init(&pk->svccontrol, alloc, "ServiceControl", svccontrol_cols, 6);
    rows_init(&pk->font, alloc, "Font", font_cols, 2);
    rows_init(&pk->lockperm, alloc, "MsiLockPermissionsEx", lockperm_cols, 5);
    rows_init(&pk->binary, alloc, "Binary", binary_cols, 2);
    rows_init(&pk->icon, alloc, "Icon", icon_cols, 2);
    rows_init(&pk->condition, alloc, "Condition", condition_cols, 3);
    rows_init(&pk->movefile, alloc, "MoveFile", movefile_cols, 7);
    rows_init(&pk->odbcdriver, alloc, "ODBCDriver", odbcdriver_cols, 5);
    rows_init(&pk->odbcattr, alloc, "ODBCAttribute", odbcattr_cols, 3);
    rows_init(&pk->odbcsource, alloc, "ODBCDataSource", odbcsource_cols, 5);
    rows_init(&pk->odbcsattr, alloc, "ODBCSourceAttribute", odbcsattr_cols, 3);
    rows_init(&pk->publish, alloc, "PublishComponent", publish_cols, 5);
    rows_init(&pk->isolated, alloc, "IsolatedComponent", isolated_cols, 2);
    rows_init(&pk->embeddedui, alloc, "MsiEmbeddedUI", embeddedui_cols, 5);
    rows_init(&pk->digsig, alloc, "MsiDigitalSignature", digsig_cols, 4);
    rows_init(&pk->assembly, alloc, "MsiAssembly", assembly_cols, 5);
    rows_init(&pk->assemblyname, alloc, "MsiAssemblyName", assemblyname_cols, 3);
    rows_init(&pk->digcert, alloc, "MsiDigitalCertificate", digcert_cols, 2);
    rows_init(&pk->rpmsg, alloc, "RpMsg", rpmsg_cols, 3);
    // The P3 tables are written only when they have rows, so packages without them stay as they were.
    rows_t *all[] = { &pk->property, &pk->directory, &pk->component, &pk->feature, &pk->featurecomp, &pk->file,
                      &pk->filehash, &pk->media, &pk->upgrade, &pk->customaction, &pk->iexec, &pk->iui, &pk->createfolder,
                      &pk->aexec, &pk->aui, &pk->advt, &pk->registry, &pk->removereg, &pk->shortcut, &pk->removefile,
                      &pk->duplicate, &pk->environment, &pk->inifile, &pk->removeini, &pk->launch, &pk->appsearch,
                      &pk->reglocator, &pk->drlocator, &pk->signature, &pk->complocator, &pk->svcinstall, &pk->svccontrol,
                      &pk->font, &pk->lockperm, &pk->binary, &pk->icon, &pk->condition, &pk->movefile, &pk->odbcdriver,
                      &pk->odbcattr, &pk->odbcsource, &pk->odbcsattr, &pk->publish, &pk->isolated, &pk->embeddedui,
                      &pk->digsig, &pk->digcert, &pk->assembly, &pk->assemblyname, &pk->rpmsg };
    const size_t always = 16;

    lower_properties(pk, product_code);
    lower_directories(pk);
    lower_features(pk);
    lower_files(pk);
    lower_assemblies(pk);
    lower_registry(pk);
    lower_addon(pk);
    lower_shortcuts(pk);
    lower_removes(pk);
    lower_env(pk);
    lower_ini(pk);
    lower_services(pk);
    lower_helper_actions(pk);
    lower_permissions(pk);
    lower_more(pk);
    lower_embedded_ui(pk);
    lower_fonts(pk);
    lower_searches(pk);
    lower_copies(pk);
    lower_folders(pk);
    lower_profile_dirs(pk);
    proven_err_t err = ir->module ? PROVEN_OK : lower_cabinets(pk, cab_stem, limits, jobs);     // a module writes its own (rp_msm_write)
    lower_upgrade(pk);
    proven_err_t seq_err = lower_sequences(pk);
    if (seq_err != PROVEN_OK) err = seq_err;
    if (err == PROVEN_OK) err = lower_dialogs(pk);
    gate_helper(pk);

    // Summary information: ASCII strings only, no code page (DECISIONS P1a/P1b).
    const char *subject = ir->summary_name.ptr ? rp_cs(ir->summary_name) : rp_is_ascii(rp_cs(ir->name)) ? rp_cs(ir->name) : "rubrapack package";
    const char *author = rp_is_ascii(rp_cs(ir->manufacturer)) ? rp_cs(ir->manufacturer) : "rubrapack";
    char tmpl[32];
    (void)proven_fmt_to(tmpl, sizeof tmpl, "{};{}", proven_arg_cstr(ir->arch == RP_ARCH_X64 ? "x64" : ir->arch == RP_ARCH_ARM64 ? "Arm64" : "Intel"), proven_arg_u32(ir->language));
    rp_suminfo_t si = { .count = 0 };
    const char *app = "rubrapack " RUBRAPACK_VERSION_STRING;
    struct { uint32_t pid; const char *s; int32_t i; } props[] = {
        { 2, "Installation Database", 0 }, { 3, subject, 0 }, { 4, author, 0 }, { 5, "Installer", 0 },
        { 7, tmpl, 0 }, { 9, package_code, 0 }, { 14, NULL, ir->arch == RP_ARCH_ARM64 || ir->permission_count ? 500 : 200 },
        { 15, NULL, ir->scope ? 2 | 8 : 2 }, { 18, app, 0 },
    };
    for (size_t i = 0; i < sizeof props / sizeof props[0]; ++i) {
        rp_suminfo_prop_t *p = &si.props[si.count++];
        p->pid = props[i].pid;
        if (props[i].s) {
            p->type = RP_VT_LPSTR;
            p->str = (const uint8_t *)props[i].s;
            p->str_len = strlen(props[i].s);
        } else {
            p->type = RP_VT_I4;
            p->i = props[i].i;
        }
    }
    uint8_t *summary = NULL;
    size_t summary_len = 0;
    if (err == PROVEN_OK) err = rp_suminfo_write(&si, false, alloc, &summary, &summary_len);

    bool nomem = k->nomem;
    for (size_t i = 0; i < sizeof all / sizeof all[0]; ++i) {
        rows_finish(all[i]);
        nomem |= all[i]->nomem;
    }
    if (err == PROVEN_OK && nomem) err = PROVEN_ERR_NOMEM;
    if (err == PROVEN_OK && ir->module) {         // a merge module (RFC-0017)
        rp_msi_wtable_t tables[sizeof all / sizeof all[0]];
        size_t nt = 0;
        for (size_t i = 0; i < sizeof all / sizeof all[0]; ++i) tables[nt++] = all[i]->t;
        rp_cab_file_t *cf = pk->nfiles ? rp_mem_alloc(alloc, pk->nfiles, sizeof *cf) : NULL;
        if (pk->nfiles && cf == NULL) err = PROVEN_ERR_NOMEM;
        for (size_t i = 0; err == PROVEN_OK && i < pk->nfiles; ++i) cf[i] = (rp_cab_file_t){ pk->files[i].key, pk->files[i].data, pk->files[i].size };
        const char *why = NULL;
        if (err == PROVEN_OK) {
            err = rp_msm_write(alloc, ir, tables, nt, cf, pk->nfiles, jobs ? jobs : rp_pal_cpu_count(), limits, sink, out, len, &why);
            if (err != PROVEN_OK && err != PROVEN_ERR_NOMEM) {
                rp_srcdiag_add(diags, ((rp_pos_t){ 1, 1 }), "RP1518", false, "the merge module {}", proven_arg_cstr(why ? why : "cannot be written"));
                err = PROVEN_ERR_INVALID_FORMAT;
            }
        }
        rp_mem_free(alloc, cf);
    } else if (err == PROVEN_OK) {
        enum { MERGED_TABLES = 64 };     // tables merge modules may add (RFC-0016 3)
        rp_msi_wtable_t tables[sizeof all / sizeof all[0] + 9 + MERGED_TABLES];   // + ui tables + _Validation
        size_t nt = 0;
        for (size_t i = 0; i < sizeof all / sizeof all[0]; ++i) {
            // AppSearch looks every locator up in Signature, which must then exist even when empty
            // (error 2228 otherwise: RFC-0012 V5 on the VM for a folder; x69 for a registry value,
            // whose package then failed to install).
            bool need = all[i] == &pk->signature && (pk->ir->search_count || pk->folder_searches);
            if (i < always || all[i]->t.row_count > 0 || need) tables[nt++] = all[i]->t;
        }
        for (size_t t = 0; pk->ui && t < pk->ui->table_count; ++t) {
            if (strcmp(pk->ui->tables[t].name, "Binary") != 0) tables[nt++] = pk->ui->tables[t];
        }
        // Merge modules (RFC-0016 3): their rows join the tables, their cabinets become streams.
        rp_msi_module_t *mods = ir->merge_count ? rp_mem_alloc(alloc, ir->merge_count, sizeof *mods) : NULL;
        rp_msi_wstream_t *streams = pk->streams;
        size_t nstreams = ir->cab_external ? 0 : pk->nstreams;
        const rp_msi_wtable_t *extra[64];
        size_t nextra = 0;
        if (ir->merge_count && mods == NULL) err = PROVEN_ERR_NOMEM;
        if (err == PROVEN_OK && ir->merge_count) {
            streams = rp_mem_alloc(alloc, nstreams + ir->merge_count, sizeof *streams);
            if (streams == NULL) err = PROVEN_ERR_NOMEM;
            else if (nstreams) memcpy(streams, pk->streams, nstreams * sizeof *streams);
        }
        size_t nmods = 0;
        for (size_t k = 0; err == PROVEN_OK && k < ir->merge_count; ++k) {
            const rp_ir_merge_t *x = &ir->merges[k];
            const char *why = NULL;
            err = rp_msi_module_open(alloc, rp_cs(x->source), &mods[k], &why);
            nmods = k + 1;
            rp_msi_wstream_t cab = { 0 };
            if (err == PROVEN_OK) err = rp_msi_module_configure(&mods[k], (const char *const *)x->config, x->config_count, rp_cs(x->feature), &why);
            if (err == PROVEN_OK) {
                err = rp_msi_module_merge(&mods[k], tables, &nt, sizeof tables / sizeof tables[0] - 1, dkey(ir, x->dir), rp_cs(x->feature),
                                          (unsigned)k + 1, &cab, &why);
            }
            if (err != PROVEN_OK) {
                rp_srcdiag_add(diags, x->pos, "RP1517", false, "[merge.{}]: '{}' {}", proven_arg_cstr(rp_cs(x->id)), proven_arg_cstr(x->shown.ptr ? rp_cs(x->shown) : ""),
                               proven_arg_cstr(why ? why : "cannot be merged"));
                err = PROVEN_ERR_INVALID_FORMAT;
                break;
            }
            if (cab.name) streams[nstreams++] = cab;
            const rp_msi_wtable_t *v = rp_msi_module_validation(&mods[k]);
            if (v && nextra < sizeof extra / sizeof extra[0]) extra[nextra++] = v;
        }
        const char *missing = NULL;
        if (err == PROVEN_OK) err = rp_msi_validation(alloc, tables, nt, extra, nextra, &tables[nt], &missing);
        if (err == PROVEN_ERR_NOT_FOUND) {
            rp_srcdiag_add(diags, ((rp_pos_t){ 1, 1 }), "RP2020", false, "internal: no _Validation rule for a column of {}", proven_arg_cstr(missing));
        }
        if (err == PROVEN_OK) {
            rp_msi_wdb_t db = { 65001, tables, nt + 1, summary, summary_len, streams, nstreams };
            err = rp_msi_lint(alloc, &db, diags);     // RFC-0001 7.1: build always checks what it writes
            if (err == PROVEN_OK) err = rp_msi_write_to(alloc, &db, 12, limits, sink, out, len);
            rp_mem_free(alloc, (void *)tables[nt].cells);
        }
        for (size_t k = 0; k < nmods; ++k) rp_msi_module_close(&mods[k]);
        rp_mem_free(alloc, mods);
        if (streams != pk->streams) rp_mem_free(alloc, streams);
    }
    for (size_t i = 0; i < sizeof all / sizeof all[0]; ++i) rp_mem_free(alloc, all[i]->cells);
    if (!ir->cab_external) {
        for (size_t i = 0; i < pk->nstreams; ++i) rp_mem_free(alloc, (void *)pk->streams[i].data);
    }
    rp_mem_free(alloc, pk->streams);
    rp_mem_free(alloc, pk->group_end);
    rp_ui_free(alloc, pk->ui);
    rp_mem_free(alloc, pk->lic);
    rp_mem_free(alloc, pk->rtf);
    rp_mem_free(alloc, pk->banner);
    for (size_t g = 0; g < pk->nctl_img; ++g) rp_mem_free(alloc, (uint8_t *)pk->ctl_imgs[g].bmp);
    rp_mem_free(alloc, pk->ctl_imgs);
    for (size_t g = 0; g < pk->nbb_img; ++g) rp_mem_free(alloc, (uint8_t *)pk->bb_imgs[g].bmp);
    rp_mem_free(alloc, pk->bb_imgs);
    for (size_t i = 0; i < pk->act_bin_count; ++i) rp_mem_free(alloc, pk->act_bin[i]);
    for (size_t i = 0; pk->icons && i < pk->nicons; ++i) rp_mem_free(alloc, pk->icons[i].data);
    rp_mem_free(alloc, pk->icons);
    for (size_t li = 0; li < RP_UI_LANG_MAX; ++li) rp_mem_free(alloc, pk->lang_rtf[li]);
    rp_mem_free(alloc, summary);
    if (ir->cab_external) {
        if (err == PROVEN_OK) {
            *xcabs = pk->ext;
            *nxcabs = pk->nstreams;
        } else {
            rp_build_files_free(alloc, pk->ext, pk->nstreams);
        }
    }
    return err;
}

// RFC-0031 B12: embed N-1 instance transforms into the base package. Each variant differs only in
// ProductCode, ProductName, the component GUIDs and the top folder (write_package with instance K);
// rp_mst_write diffs it against the base, and the transform goes in as an "InstanceK" substorage.
// Install an instance with: msiexec /i pkg.msi MSINEWINSTANCE=1 TRANSFORMS=:InstanceK
typedef struct { rp_cfb_t cfb; rp_msi_t msi; rp_msi_view_t view; uint8_t *sum; int step; } loaded_t;

static proven_err_t load_pkg(proven_allocator_t alloc, const uint8_t *data, size_t len, const rp_limits_t *limits, loaded_t *l) {
    static const uint16_t sumn[] = { 5, 'S', 'u', 'm', 'm', 'a', 'r', 'y', 'I', 'n', 'f', 'o', 'r', 'm', 'a', 't', 'i', 'o', 'n' };
    *l = (loaded_t){ 0 };
    const char *why = NULL;
    proven_err_t err = rp_cfb_open(&l->cfb, alloc, data, len, limits, &why);
    if (err != PROVEN_OK) return err;
    l->step = 1;
    err = rp_msi_open(&l->msi, alloc, &l->cfb, limits, &why);
    if (err != PROVEN_OK) return err;
    l->step = 2;
    uint32_t id;
    size_t slen = 0;
    if (rp_cfb_find(&l->cfb, 0, sumn, sizeof sumn / sizeof sumn[0], &id) == PROVEN_OK) {
        slen = (size_t)l->cfb.entries[id].size;
        l->sum = rp_mem_alloc(alloc, slen + 1, 1);
        if (l->sum == NULL) return PROVEN_ERR_NOMEM;
        if ((err = rp_cfb_read(&l->cfb, id, l->sum, slen)) != PROVEN_OK) return err;
    }
    if ((err = rp_msi_view(&l->msi, l->sum, slen, &l->view)) != PROVEN_OK) return err;
    l->step = 3;
    return PROVEN_OK;
}

static void free_pkg(proven_allocator_t alloc, loaded_t *l) {
    if (l->step >= 3) rp_msi_view_free(&l->msi, &l->view);
    if (l->step >= 2) rp_msi_close(&l->msi);
    if (l->step >= 1) rp_cfb_close(&l->cfb);
    rp_mem_free(alloc, l->sum);
    *l = (loaded_t){ 0 };
}

// Appends the root streams of `cfb` to list (under `parent`: 0 = root), tracking each buffer in bufs.
static proven_err_t copy_streams(proven_allocator_t alloc, const rp_cfb_t *cfb, size_t parent,
                                 rp_cfb_stream_t *list, size_t *count, size_t cap, uint8_t **bufs, size_t *nbuf, size_t bufcap) {
    uint32_t ids[512];
    size_t n = 0;
    proven_err_t err = rp_cfb_children(cfb, 0, ids, sizeof ids / sizeof ids[0], &n);
    for (size_t i = 0; err == PROVEN_OK && i < n; ++i) {
        const rp_cfb_entry_t *e = &cfb->entries[ids[i]];
        if (e->type != 2) continue;     // streams only (the root has no substorages in an MSI)
        if (*count == cap || *nbuf + 2 > bufcap) return PROVEN_ERR_OUT_OF_BOUNDS;
        uint8_t *data = rp_mem_alloc(alloc, (size_t)e->size ? (size_t)e->size : 1, 1);
        uint16_t *nm = rp_mem_alloc(alloc, (size_t)e->name_len + 1, sizeof *nm);      // copy: the source cfb may be closed before the write
        if (data == NULL || nm == NULL) { rp_mem_free(alloc, data); rp_mem_free(alloc, nm); return PROVEN_ERR_NOMEM; }
        if ((err = rp_cfb_read(cfb, ids[i], data, (size_t)e->size)) != PROVEN_OK) { rp_mem_free(alloc, data); rp_mem_free(alloc, nm); return err; }
        for (uint32_t c = 0; c < e->name_len; ++c) nm[c] = e->name[c];
        bufs[(*nbuf)++] = data;
        bufs[(*nbuf)++] = (uint8_t *)nm;
        list[(*count)++] = (rp_cfb_stream_t){ .name = nm, .name_len = e->name_len, .data = data, .size = (size_t)e->size, .parent = parent };
    }
    return err;
}

static proven_err_t embed_instances(proven_allocator_t alloc, const rp_ir_t *ir, keep_t *k, lfile_t *files, size_t nfiles,
                                    dirs_t *dirs, const char *package_code, const rp_limits_t *limits, const char *stem,
                                    size_t jobs, const uint8_t *base_bytes, size_t base_len, uint8_t **newout, size_t *newlen,
                                    const rp_cab_signer_t *signer) {
    // The variants are only compared with the base: their cabinets are not signed, but they get the
    // same MsiDigitalSignature rows (the package's own build kept the values).
    rp_cab_signer_t rows_only = signer ? *signer : (rp_cab_signer_t){ 0 };
    rows_only.sign = NULL;
    enum { CAP = 2048, BUFCAP = 2 * CAP };
    rp_cfb_stream_t *list = rp_mem_alloc(alloc, CAP, sizeof *list);
    uint8_t **bufs = rp_mem_alloc(alloc, BUFCAP, sizeof *bufs);
    uint16_t (*names)[32] = rp_mem_alloc(alloc, (size_t)ir->instances, sizeof *names);
    loaded_t base = { 0 };
    size_t count = 0, nbuf = 0;
    proven_err_t err = (list && bufs && names) ? load_pkg(alloc, base_bytes, base_len, limits, &base) : PROVEN_ERR_NOMEM;
    if (err == PROVEN_OK) err = copy_streams(alloc, &base.cfb, 0, list, &count, CAP, bufs, &nbuf, BUFCAP);
    char v3[24];
    (void)proven_fmt_to(v3, sizeof v3, "{}.{}.{}", proven_arg_u32(ir->version_parts[0]), proven_arg_u32(ir->version_parts[1]), proven_arg_u32(ir->version_parts[2]));
    for (int K = 1; err == PROVEN_OK && K < ir->instances; ++K) {
        char pcode[39], iK[16];
        (void)proven_fmt_to(iK, sizeof iK, "i{}", proven_arg_i32(K));
        const char *fields[] = { rp_cs(ir->upgrade_code), arch_text(ir->arch), "machine", v3, iK };
        rp_uuid_derive("rubrapack.product", fields, 5, pcode);
        uint8_t *vb = NULL, *mst = NULL;
        size_t vl = 0, ml = 0;
        rp_build_file_t *vc = NULL;
        size_t nvc = 0;
        rp_srcdiags_t dd = { 0 };
        err = write_package(alloc, ir, k, files, nfiles, dirs, pcode, package_code, limits, &vb, &vl, &dd, stem, &vc, &nvc, jobs, NULL, K,
                            signer ? &rows_only : NULL);
        rp_build_files_free(alloc, vc, nvc);
        loaded_t var = { 0 };
        rp_cfb_t mcfb = { 0 };
        int mopen = 0;
        if (err == PROVEN_OK) err = load_pkg(alloc, vb, vl, limits, &var);
        if (err == PROVEN_OK) {
            rp_mst_side_t sb = { &base.view.db, &base.cfb }, st = { &var.view.db, &var.cfb };
            rp_mst_opts_t opts = { .summary_flags = 0 };    // an instance transform changes ProductCode; no validation (VM-tunable)
            const char *why = NULL;
            char tbl[64];
            err = rp_mst_write(alloc, &sb, &st, &opts, limits, &mst, &ml, &why, tbl, sizeof tbl);
        }
        if (err == PROVEN_OK) {
            const char *why = NULL;
            err = rp_cfb_open(&mcfb, alloc, mst, ml, limits, &why);
            if (err == PROVEN_OK) mopen = 1;
        }
        if (err == PROVEN_OK) {
            char nm[24];
            int nn = rp_fmt_n(proven_fmt_to(nm, sizeof nm, "Instance{}", proven_arg_i32(K)));      // the substorage; install with TRANSFORMS=:InstanceK
            uint16_t *w = names[K - 1];
            for (int c = 0; c < nn; ++c) w[c] = (uint16_t)nm[c];
            if (count == CAP) err = PROVEN_ERR_OUT_OF_BOUNDS;
            else {
                size_t sidx = count;
                // A transform's storage carries the transform class, as msi.dll and the patches have it.
                static const uint8_t mst_clsid[16] = { 0x82, 0x10, 0x0C, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46 };
                list[count++] = (rp_cfb_stream_t){ .name = w, .name_len = (size_t)nn, .storage = true, .clsid = mst_clsid };
                err = copy_streams(alloc, &mcfb, sidx + 1, list, &count, CAP, bufs, &nbuf, BUFCAP);
            }
        }
        if (mopen) rp_cfb_close(&mcfb);
        rp_mem_free(alloc, mst);
        free_pkg(alloc, &var);
        rp_mem_free(alloc, vb);
    }
    if (err == PROVEN_OK) {
        const uint8_t *clsid = base.step >= 1 ? base.cfb.entries[0].clsid : NULL;
        err = rp_cfb_write(alloc, 12, clsid, list, count, limits, newout, newlen);
    }
    for (size_t i = 0; i < nbuf; ++i) rp_mem_free(alloc, bufs[i]);
    rp_mem_free(alloc, bufs);
    rp_mem_free(alloc, list);
    rp_mem_free(alloc, names);
    free_pkg(alloc, &base);
    return err;
}

proven_err_t rp_msi_from_ir(proven_allocator_t alloc, const rp_ir_t *ir, const rp_build_options_t *opt,
                            const rp_limits_t *limits, uint8_t **out, size_t *len,
                            rp_build_file_t **cabs, size_t *cab_count, rp_srcdiags_t *diags) {
    if (ir == NULL || opt == NULL || limits == NULL || out == NULL || len == NULL || cabs == NULL || cab_count == NULL ||
        diags == NULL) {
        return PROVEN_ERR_INVALID_ARG;
    }
    *cabs = NULL;
    *cab_count = 0;
    bool done = false;              // the reproducible build's first pass was the package
    // Tests make several cabinet folders from a small package (RFC-0013 E4).
    char *fb = rp_pal_getenv(alloc, "RP_TEST_CAB_FOLDER_BLOCKS");
    if (fb) {
        int64_t v = rp_int_or_zero(fb);
        if (v > 0 && v <= 0xFFFF) rp_cab_folder_blocks = (size_t)v;
        rp_mem_free(alloc, fb);
    }
    const char *stem = opt->cab_stem ? opt->cab_stem : "cab";
    keep_t k = { .alloc = alloc };
    dirs_t dirs = { .k = &k, .ir = ir };
    // RFC-0031 B12: with instances the base is built to the heap (sink NULL) so the transforms can be
    // embedded; the combined package is copied into the sink (the output file) at the end.
    const rp_out_sink_t *bsink = ir->instances > 1 ? NULL : opt->sink;
    lfile_t *files = rp_mem_alloc(alloc, ir->file_count, sizeof *files);
    proven_err_t err = files ? PROVEN_OK : PROVEN_ERR_NOMEM;
    if (files) memset(files, 0, ir->file_count * sizeof *files);

    // Directory nodes: TARGETDIR, the standard folders used, then each IR dir's path; a node's
    // key is the dir ID for a dir's own folder and D_<hash of its logical path> in between.
    add_node(&dirs, "TARGETDIR", NULL, "TARGETDIR", NULL);
    char **final_logical = rp_mem_alloc(alloc, ir->dir_count, sizeof *final_logical);
    if (final_logical == NULL) err = PROVEN_ERR_NOMEM;
    for (size_t i = 0; err == PROVEN_OK && i < ir->dir_count; ++i) final_logical[i] = ir_dir_logical(&dirs, &ir->dirs[i], 0);
    // The dirs by their folder's logical path, to find which dir a folder on the way is.
    keyat_t *by_logical = err == PROVEN_OK ? rp_mem_alloc(alloc, ir->dir_count ? ir->dir_count : 1, sizeof *by_logical) : NULL;
    size_t nlogical = 0;
    if (err == PROVEN_OK && by_logical == NULL) err = PROVEN_ERR_NOMEM;
    for (size_t i = 0; err == PROVEN_OK && i < ir->dir_count; ++i) {
        if (final_logical[i]) by_logical[nlogical++] = (keyat_t){ final_logical[i], i };
    }
    if (err == PROVEN_OK) rp_sort(by_logical, nlogical, sizeof *by_logical, cmp_keyat);
    for (size_t i = 0; err == PROVEN_OK && i < ir->dir_count; ++i) {
        const rp_ir_dir_t *d = &ir->dirs[i];
        if (final_logical[i] == NULL) {
            err = PROVEN_ERR_INVALID_ARG;
            break;
        }
        // Walk from the standard folder down, creating nodes that do not exist yet.
        char *first = kdup(&k, final_logical[i]);
        if (first == NULL) break;
        char *slash = strchr(first, '/');
        if (slash) *slash = '\0';
        if (find_node(&dirs, first) == NULL) add_node(&dirs, first, "TARGETDIR", first, NULL);
        const char *parent = first;
        const char *p = final_logical[i] + strlen(first);
        while (*p == '/') {
            const char *next = strchr(p + 1, '/');
            size_t upto = next ? (size_t)(next - final_logical[i]) : strlen(final_logical[i]);
            char *logical = keep(&k, rp_mem_alloc(alloc, upto + 1, 1));
            if (logical == NULL) break;
            memcpy(logical, final_logical[i], upto);
            logical[upto] = '\0';
            const char *name_start = p + 1;
            size_t name_len = next ? (size_t)(next - name_start) : strlen(name_start);
            char *name = keep(&k, rp_mem_alloc(alloc, name_len + 1, 1));
            if (name == NULL) break;
            memcpy(name, name_start, name_len);
            name[name_len] = '\0';
            // Is this logical folder some dir's own folder?
            size_t at = last_with(by_logical, nlogical, logical);       // the last such dir
            const char *key = at == SIZE_MAX ? NULL : rp_cs(ir->dirs[at].id);
            char derived[23];
            if (key == NULL) {
                rp_key_derive('D', logical, derived);
                key = derived;
            }
            if (find_node(&dirs, key) == NULL) add_node(&dirs, kdup(&k, key), (char *)parent, logical, name);
            if (find_node(&dirs, key) && find_node(&dirs, key)->pos.line == 0) find_node(&dirs, key)->pos = d->pos;
            parent = find_node(&dirs, key) ? find_node(&dirs, key)->key : parent;
            p = next ? next : p + strlen(p);
        }
    }

    rp_mem_free(alloc, by_logical);

    // Folders to create are directory nodes below their dir.
    for (size_t i = 0; err == PROVEN_OK && i < ir->folder_count; ++i) {
        const rp_ir_folder_t *f = &ir->folders[i];
        const char *parent_logical = NULL;
        for (size_t j = 0; j < ir->dir_count; ++j) {
            if (RP_EQ(ir->dirs[j].id, f->dir)) parent_logical = final_logical[j];
        }
        if (parent_logical == NULL) {
            err = PROVEN_ERR_INVALID_ARG;
            break;
        }
        add_node(&dirs, kdup(&k, rp_cs(f->id)), kdup(&k, dkey(ir, f->dir)), kprintf(&k, "{}/{}", parent_logical, rp_cs(f->name)), kdup(&k, rp_cs(f->name)));
        if (find_node(&dirs, rp_cs(f->id))) find_node(&dirs, rp_cs(f->id))->pos = f->pos;
    }

    // Files: keys, components, contents.
    for (size_t i = 0; err == PROVEN_OK && i < ir->file_count; ++i) {
        const rp_ir_file_t *f = &ir->files[i];
        lfile_t *lf = &files[i];
        lf->f = f;
        lf->key = kdup(&k, rp_cs(f->id));
        char comp[23];
        rp_key_derive('C', rp_cs(f->manifest_of.ptr ? f->manifest_of : f->id), comp);      // a Win32 manifest joins its DLL's (B9)
        lf->comp = kdup(&k, comp);
        lf->dir_key = kdup(&k, dkey(ir, f->dir));
        size_t n = f->data_len;
        if (f->data) {
            lf->data = f->data;             // made by rubrapack (a shared Win32 assembly's catalog)
        } else if (rp_pal_map_file(alloc, rp_cs(f->source_path), limits->max_output, &lf->data, &n, &lf->map) != PROVEN_OK) {
            rp_srcdiag_add(diags, f->pos, "RP1509", false, "cannot read source file '{}'", proven_arg_cstr(rp_cs(f->source)));
            err = PROVEN_ERR_IO;
            break;
        }
        lf->size = n;
        proven_md5((proven_mem_view_t){ (const proven_byte_t *)lf->data, n }, lf->md5);
        // One snapshot (RFC-0001 14.2): the bytes read here are hashed, versioned and packed; the
        // model's earlier look (size, PE machine) must describe the same file.
        rp_pe_info_t snap;
        uint16_t machine = rp_pe_read(lf->data, n, &snap) == PROVEN_OK && snap.is_pe ? snap.machine : 0;
        if ((uint64_t)n != f->size || machine != f->pe_machine) {
            rp_srcdiag_add(diags, f->pos, "RP1515", false, "source file '{}' changed while the package was being built", proven_arg_cstr(rp_cs(f->source)));
            err = PROVEN_ERR_IO;
            break;
        }
        if (n > INT32_MAX) {
            rp_srcdiag_add(diags, f->pos, "RP1509", false, "source file '{}' is larger than 2 GiB", proven_arg_cstr(rp_cs(f->source)));
            err = PROVEN_ERR_OUT_OF_BOUNDS;
        }
    }
    // Sequence order = File key byte order.
    if (err == PROVEN_OK && ir->file_count > 1) err = sort_by_key(alloc, files, ir->file_count);

    // Shortcuts into a known folder need that folder's Directory row.
    dirs.sc_short = rp_mem_alloc(alloc, ir->shortcut_count + 1, sizeof *dirs.sc_short);
    dirs.cp_short = rp_mem_alloc(alloc, ir->copy_count + 1, sizeof *dirs.cp_short);
    dirs.ini_short = rp_mem_alloc(alloc, ir->ini_count + 1, sizeof *dirs.ini_short);
    if (dirs.sc_short == NULL || dirs.cp_short == NULL || dirs.ini_short == NULL) err = PROVEN_ERR_NOMEM;
    for (size_t i = 0; err == PROVEN_OK && i < ir->ini_count; ++i) dirs.ini_short[i] = NULL;
    for (size_t i = 0; err == PROVEN_OK && i < ir->copy_count; ++i) dirs.cp_short[i] = NULL;
    for (size_t i = 0; err == PROVEN_OK && i < ir->shortcut_count; ++i) {
        dirs.sc_short[i] = NULL;
        const char *key = shortcut_dir_key(ir, &ir->shortcuts[i]);
        if (find_node(&dirs, key) == NULL) add_node(&dirs, kdup(&k, key), "TARGETDIR", kdup(&k, key), NULL);
    }

    // Short names per folder: its sub folders, its files and its shortcuts share one namespace.
    // The sub folders and the files are found through lists sorted by their folder (then place).
    keyat_t *sub_by = rp_mem_alloc(alloc, dirs.count ? dirs.count : 1, sizeof *sub_by);
    keyat_t *file_by = rp_mem_alloc(alloc, ir->file_count ? ir->file_count : 1, sizeof *file_by);
    size_t nsub = 0;
    if (err == PROVEN_OK && (sub_by == NULL || file_by == NULL)) err = PROVEN_ERR_NOMEM;
    if (err == PROVEN_OK) {
        for (size_t j = 0; j < dirs.count; ++j) {
            if (dirs.v[j].parent && dirs.v[j].long_name) sub_by[nsub++] = (keyat_t){ dirs.v[j].parent, j };
        }
        for (size_t j = 0; j < ir->file_count; ++j) file_by[j] = (keyat_t){ files[j].dir_key, j };
        rp_sort(sub_by, nsub, sizeof *sub_by, cmp_keyat);
        rp_sort(file_by, ir->file_count, sizeof *file_by, cmp_keyat);
    }
    for (size_t i = 0; err == PROVEN_OK && i < dirs.count; ++i) {
        const char *folder = dirs.v[i].key;
        size_t sub0 = first_with(sub_by, nsub, folder), sub1 = sub0, file0 = first_with(file_by, ir->file_count, folder), file1 = file0;
        while (sub1 < nsub && strcmp(sub_by[sub1].key, folder) == 0) ++sub1;
        while (file1 < ir->file_count && strcmp(file_by[file1].key, folder) == 0) ++file1;
        size_t n = (sub1 - sub0) + (file1 - file0);
        for (size_t j = 0; j < ir->shortcut_count; ++j) n += strcmp(shortcut_dir_key(ir, &ir->shortcuts[j]), folder) == 0;
        for (size_t j = 0; j < ir->copy_count; ++j) n += strcmp(dkey(ir, ir->copies[j].dir), folder) == 0;
        for (size_t j = 0; j < ir->ini_count; ++j) n += strcmp(dkey(ir, ir->inis[j].dir), folder) == 0;
        if (n == 0) continue;
        sib_t *s = rp_mem_alloc(alloc, n, sizeof *s);
        if (s == NULL) {
            err = PROVEN_ERR_NOMEM;
            break;
        }
        size_t m = 0;
        for (size_t q = sub0; q < sub1; ++q) {
            dnode_t *x = &dirs.v[sub_by[q].at];
            s[m++] = (sib_t){ x->long_name, &x->short_name, 0 };
        }
        for (size_t q = file0; q < file1; ++q) {
            lfile_t *x = &files[file_by[q].at];
            s[m++] = (sib_t){ rp_cs(x->f->name), &x->short_name, 0 };
        }
        for (size_t j = 0; j < ir->shortcut_count; ++j) {
            if (strcmp(shortcut_dir_key(ir, &ir->shortcuts[j]), folder) == 0) {
                s[m++] = (sib_t){ rp_cs(ir->shortcuts[j].name), &dirs.sc_short[j], 0 };
            }
        }
        for (size_t j = 0; j < ir->copy_count; ++j) {
            if (strcmp(dkey(ir, ir->copies[j].dir), folder) != 0) continue;
            const char *longn = rp_cs(ir->copies[j].name);
            for (size_t f = 0; longn == NULL && f < ir->file_count; ++f) {
                if (RP_EQ(ir->files[f].id, ir->copies[j].source_file)) longn = rp_cs(ir->files[f].name);
            }
            s[m++] = (sib_t){ longn ? longn : rp_cs(ir->copies[j].id), &dirs.cp_short[j], 0 };
        }
        // An INI file that is also installed here, or named by an earlier entry, shares that short name
        // (filled in below); only new INI files take part in the assignment.
        for (size_t j = 0; j < ir->ini_count; ++j) {
            const rp_ir_ini_t *x = &ir->inis[j];
            if (strcmp(dkey(ir, x->dir), folder) != 0) continue;
            bool shared = false;
            for (size_t f = 0; f < ir->file_count; ++f) shared |= strcmp(files[f].dir_key, folder) == 0 && RP_EQ(files[f].f->name, x->file);
            for (size_t e = 0; e < j; ++e) shared |= strcmp(dkey(ir, ir->inis[e].dir), folder) == 0 && RP_EQ(ir->inis[e].file, x->file);
            if (!shared) s[m++] = (sib_t){ rp_cs(x->file), &dirs.ini_short[j], 0 };
        }
        assign_short(&k, s, m);
        rp_mem_free(alloc, s);
    }
    rp_mem_free(alloc, sub_by);
    rp_mem_free(alloc, file_by);

    for (size_t j = 0; err == PROVEN_OK && j < ir->ini_count; ++j) {     // the shared INI short names
        const rp_ir_ini_t *x = &ir->inis[j];
        for (size_t f = 0; dirs.ini_short[j] == NULL && f < ir->file_count; ++f) {
            if (strcmp(files[f].dir_key, dkey(ir, x->dir)) == 0 && RP_EQ(files[f].f->name, x->file)) dirs.ini_short[j] = files[f].short_name;
        }
        for (size_t e = 0; dirs.ini_short[j] == NULL && e < j; ++e) {
            if (RP_EQ(ir->inis[e].dir, x->dir) && RP_EQ(ir->inis[e].file, x->file)) dirs.ini_short[j] = dirs.ini_short[e];
        }
    }

    // File.FileName and Directory.DefaultDir hold `SHORT|Long` in 255 UTF-16 units, so a long name
    // that NTFS accepts can still not fit; say so at the source line (lint would only see the cell).
    for (size_t i = 0, units, most; err == PROVEN_OK && i < ir->file_count; ++i) {
        if ((units = name_cell_excess(files[i].short_name, rp_cs(files[i].f->name), &most)) != 0) {
            rp_srcdiag_add(diags, files[i].f->pos, "RP1514", false,
                           "file name is {} UTF-16 units; with its 8.3 short name MSI holds at most {}", proven_arg_u64(units), proven_arg_u64(most));
            err = PROVEN_ERR_INVALID_FORMAT;
        }
    }
    for (size_t i = 0, units, most; err == PROVEN_OK && i < ir->shortcut_count; ++i) {
        const rp_ir_shortcut_t *sc = &ir->shortcuts[i];
        if (dirs.sc_short[i] && (units = name_cell_excess_w(dirs.sc_short[i], rp_cs(sc->name), 128, &most)) != 0) {
            rp_srcdiag_add(diags, sc->pos, "RP1514", false,
                           "shortcut name is {} UTF-16 units; with its 8.3 short name MSI holds at most {}", proven_arg_u64(units), proven_arg_u64(most));
            err = PROVEN_ERR_INVALID_FORMAT;
        }
    }
    for (size_t i = 0, units, most; err == PROVEN_OK && i < dirs.count; ++i) {
        const dnode_t *n = &dirs.v[i];
        if (n->long_name && n->short_name && (units = name_cell_excess(n->short_name, n->long_name, &most)) != 0) {
            rp_srcdiag_add(diags, n->pos, "RP1514", false,
                           "folder name is {} UTF-16 units; with its 8.3 short name MSI holds at most {}", proven_arg_u64(units), proven_arg_u64(most));
            err = PROVEN_ERR_INVALID_FORMAT;
        }
    }

    // Identity.
    char product_code[39], package_code[39];
    if (err == PROVEN_OK) {
        if (ir->product_code.ptr) {
            (void)proven_fmt_to(product_code, sizeof product_code, "{}", proven_arg_cstr(rp_cs(ir->product_code)));
        } else {
            char v3[24];
            (void)proven_fmt_to(v3, sizeof v3, "{}.{}.{}", proven_arg_u32(ir->version_parts[0]), proven_arg_u32(ir->version_parts[1]), proven_arg_u32(ir->version_parts[2]));
            const char *fields[] = { rp_cs(ir->upgrade_code), arch_text(ir->arch), "machine", v3 };
            rp_uuid_derive("rubrapack.product", fields, 4, product_code);
        }
        if (opt->reproducible) {
            // First pass with a zero package code; the package code is derived from those bytes.
            // The two passes differ only in that code (the summary stream), so it is put into the
            // first pass's bytes in place when it can be found there once; otherwise (it straddles
            // two sectors) the package is written again, with the same result.
            uint8_t *first = NULL;
            size_t first_len = 0;
            rp_build_file_t *fcabs = NULL;
            size_t nfcabs = 0;
            static const char zero[] = "{00000000-0000-0000-0000-000000000000}";
            err = write_package(alloc, ir, &k, files, ir->file_count, &dirs, product_code, zero, limits, &first, &first_len,
                                diags, stem, &fcabs, &nfcabs, opt->jobs, bsink, 0, opt->cab_signer);
            if (err == PROVEN_OK) {
                uint8_t d[PROVEN_SHA256_SIZE];
                proven_sha256((proven_mem_view_t){ first, first_len }, d);
                for (size_t i = 0; i < nfcabs; ++i) {
                    uint8_t both[2 * PROVEN_SHA256_SIZE];
                    memcpy(both, d, PROVEN_SHA256_SIZE);
                    proven_sha256((proven_mem_view_t){ fcabs[i].data, fcabs[i].len }, both + PROVEN_SHA256_SIZE);
                    proven_sha256((proven_mem_view_t){ both, sizeof both }, d);
                }
                char hex[65];
                for (int i = 0; i < 32; ++i) (void)proven_fmt_to(hex + 2 * i, 3, "{:02x}", proven_arg_u32(d[i]));
                const char *fields[] = { hex };
                rp_uuid_derive("rubrapack.package", fields, 1, package_code);
                size_t zl = sizeof zero - 1, hits = 0, at = 0;
                for (size_t i = 0; i + zl <= first_len; ++i) {
                    if (first[i] == '{' && memcmp(first + i, zero, zl) == 0) {
                        ++hits;
                        at = i;
                    }
                }
                char *two = rp_pal_getenv(alloc, "RP_TEST_TWO_PASS");     // tests: take the other road
                if (hits == 1 && two == NULL && strlen(package_code) == zl) {
                    memcpy(first + at, package_code, zl);
                    *out = first;
                    *len = first_len;
                    *cabs = fcabs;
                    *cab_count = nfcabs;
                    done = true;
                } else {
                    rp_build_files_free(alloc, fcabs, nfcabs);
                    if (bsink) bsink->drop(bsink->ctx, first);
                    else rp_mem_free(alloc, first);
                }
                rp_mem_free(alloc, two);
            }
        } else {
            err = rp_uuid_random(package_code);
        }
    }
    if (err == PROVEN_OK && !done) {
        err = write_package(alloc, ir, &k, files, ir->file_count, &dirs, product_code, package_code, limits, out, len,
                            opt->reproducible ? &(rp_srcdiags_t){ 0 } : diags,  // the first pass reported already
                            stem, cabs, cab_count, opt->jobs, bsink, 0, opt->cab_signer);
    }
    if (err == PROVEN_OK && ir->summary_name.ptr == NULL && !rp_is_ascii(rp_cs(ir->name))) {
        rp_srcdiag_add(diags, ((rp_pos_t){ 1, 1 }), "RP1203", true,
                       "name is not ASCII and summary-name is missing; the summary Subject will read 'rubrapack package'");
    }
    // RFC-0031 B12: the base is on the heap (bsink was NULL); embed the instance transforms and move
    // the combined package into the real sink (the output file), so the caller's model is unchanged.
    if (err == PROVEN_OK && ir->instances > 1) {
        uint8_t *combined = NULL;
        size_t clen = 0;
        err = embed_instances(alloc, ir, &k, files, ir->file_count, &dirs, package_code, limits, stem, opt->jobs,
                              *out, *len, &combined, &clen, opt->cab_signer);
        rp_mem_free(alloc, *out);       // the heap base (bsink was NULL for the instances build)
        *out = NULL;
        *len = 0;
        if (err == PROVEN_OK) {
            if (opt->sink) {
                uint8_t *dst = NULL;
                err = opt->sink->get(opt->sink->ctx, clen, &dst);
                if (err == PROVEN_OK) { memcpy(dst, combined, clen); *out = dst; *len = clen; }
                rp_mem_free(alloc, combined);
            } else {
                *out = combined;
                *len = clen;
            }
        } else {
            rp_mem_free(alloc, combined);
        }
    }

    // One snapshot (RFC-0001 14.2) with mapped files: what was packed is still what was hashed.
    for (size_t i = 0; err == PROVEN_OK && files && i < ir->file_count; ++i) {
        uint8_t again[16];
        proven_md5((proven_mem_view_t){ (const proven_byte_t *)(files[i].data), files[i].size }, again);
        if (memcmp(again, files[i].md5, sizeof again) != 0) {
            rp_srcdiag_add(diags, files[i].f->pos, "RP1515", false, "source file '{}' changed while the package was being built",
                           proven_arg_cstr(rp_cs(files[i].f->source)));
            err = PROVEN_ERR_IO;
        }
    }
    for (size_t i = 0; files && i < ir->file_count; ++i) rp_pal_unmap(alloc, files[i].map);
    rp_mem_free(alloc, files);
    rp_mem_free(alloc, final_logical);
    rp_mem_free(alloc, dirs.sc_short);
    rp_mem_free(alloc, dirs.cp_short);
    rp_mem_free(alloc, dirs.ini_short);
    rp_mem_free(alloc, dirs.v);
    keep_free(&k);
    if (err == PROVEN_OK && k.nomem) err = PROVEN_ERR_NOMEM;
    return err;
}

void rp_cab_signer_free(proven_allocator_t alloc, rp_cab_signer_t *s) {
    for (size_t i = 0; s && i < RP_CAB_SIGNED_MAX; ++i) {
        rp_mem_free(alloc, s->hash[i]);
        s->hash[i] = NULL;
        s->hash_len[i] = 0;
    }
}
