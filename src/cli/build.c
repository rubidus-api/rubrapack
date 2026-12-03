// src/cli/build.c - `rubrapack build <src.toml> -o <out.msi> [options]` (RFC-0001 7, 7.1).

#include "rubrapack/cli.h"
#include "rubrapack/build.h"
#include "rubrapack/lang.h"
#include "rubrapack/chain.h"
#include "rubrapack/diag.h"
#include "rubrapack/inspect.h"
#include "rubrapack/ir.h"
#include "rubrapack/msix.h"
#include "rubrapack/mem.h"
#include "rubrapack/num.h"
#include "rubrapack/pal.h"
#include "rubrapack/parts.h"
#include "rubrapack/pki.h"
#include "rubrapack/sign.h"
#include "rubrapack/str.h"
#include "rubrapack/toml.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "rubrapack/winget.h"

#include "proven/heap.h"

enum { MAX_DEFINES = 64, MAX_SOURCE = 1u << 24 };

// RFC-0016 3: <out without .msix/.msixbundle>.appinstaller, when the source names the addresses.
static bool write_appinstaller(proven_allocator_t heap, const char *out, const uint8_t *data, size_t len) {
    if (data == NULL) return true;
    char path[1536];
    const char *dot = strrchr(out, '.');
    (void)proven_fmt_to(path, sizeof path, "{}.appinstaller", proven_arg_cstr_n(out, (int)(dot ? (size_t)(dot - out) : strlen(out))));
    if (rp_pal_write_file_atomic(heap, path, data, len) != PROVEN_OK) {
        rp_diag_error(RP_DIAG_OUTPUT, "cannot write '{}'", proven_arg_cstr(path));
        return false;
    }
    return true;
}

// A chain's setup program (RFC-0016 3): the packages the source names, after rubrapack's bootstrapper.
// [menu.*] items for the Windows 11 menu (plan 2026-10-09): rubrapack's menu DLL - and, for an MSI,
// the identity package - are made from the model just built, written beside the output as
// temporary files (`dll` and `pkg`, removed by the caller at the end), and the model is built again
// with them as files of the package. Leaves the model as it is when it has no such item.
// Returns an exit code; *err is the second model's result.
static int menu_files(proven_allocator_t heap, const rp_tdoc_t *doc, rp_ir_options_t *opt, rp_ir_t *ir, rp_srcdiags_t *d, bool msix,
                      const rp_sign_args_t *sign, const char *out, char *dll, char *pkg_path, size_t cap, proven_err_t *err) {
    if (!ir->menu_package) return RP_EXIT_OK;
    const unsigned char *part = ir->arch == RP_ARCH_X64 ? rp_menu_x64 : ir->arch == RP_ARCH_X86 ? rp_menu_x86 : rp_menu_arm64;
    size_t part_len = ir->arch == RP_ARCH_X64 ? rp_menu_x64_len : ir->arch == RP_ARCH_X86 ? rp_menu_x86_len : rp_menu_arm64_len;
    const char *exe_name = NULL;
    for (size_t k = 0; k < ir->file_count; ++k) {
        if (RP_EQ(ir->files[k].id, ir->menu_exe)) exe_name = rp_cs(ir->files[k].name);
    }
    if (part_len < 2 || exe_name == NULL) {
        rp_srcdiag_add(d, ((rp_pos_t){ 1, 1 }), "RP1317", true, "this rubrapack was built without its menu part: [menu.*] items do not reach the Windows 11 menu");
        return RP_EXIT_OK;
    }
    // Signed with --key when the source names the certificate's subject ([msix] publisher);
    // otherwise Windows' unsigned form, which an elevated installation may register.
    bool sign_it = !msix && rp_sign_wanted(sign) && ir->msix_publisher.ptr;
    static char publisher[8400];
    if (sign_it) (void)proven_fmt_to(publisher, sizeof publisher, "{}", proven_arg_cstr(rp_cs(ir->msix_publisher)));
    uint8_t *pkg = NULL;
    size_t pkg_len = 0;
    int rc = RP_EXIT_OK;
    if (!msix) {
        if (rp_msix_sparse(heap, ir, sign_it ? publisher : NULL, exe_name, "rubrapack_menu.dll", &pkg, &pkg_len) != PROVEN_OK) rc = RP_EXIT_IO;
        if (rc == RP_EXIT_OK && sign_it) {
            uint8_t *signed_pkg = NULL;
            size_t signed_len = 0;
            rc = rp_sign_bytes(sign, "rubrapack_menu.msix", pkg, pkg_len, &signed_pkg, &signed_len);
            rp_mem_free(heap, pkg);
            pkg = signed_pkg;
            pkg_len = signed_len;
        }
    }
    (void)proven_fmt_to(dll, cap, "{}.rp-menu-dll.tmp", proven_arg_cstr(out));
    if (!msix) (void)proven_fmt_to(pkg_path, cap, "{}.rp-menu-pkg.tmp", proven_arg_cstr(out));
    if (rc == RP_EXIT_OK && (rp_pal_write_file_atomic(heap, dll, part, part_len) != PROVEN_OK ||
                             (!msix && rp_pal_write_file_atomic(heap, pkg_path, pkg, pkg_len) != PROVEN_OK))) {
        rp_diag_error(RP_DIAG_OUTPUT, "cannot write the menu files beside '{}'", proven_arg_cstr(out));
        rc = RP_EXIT_IO;
    }
    rp_mem_free(heap, pkg);
    if (rc != RP_EXIT_OK) {
        rp_ir_free(ir);
        return rc;
    }
    rp_ir_free(ir);
    *d = (rp_srcdiags_t){ 0 };
    opt->menu_dll = RP_V(dll);
    opt->menu_pkg = RP_V(msix ? NULL : pkg_path);
    opt->menu_publisher = RP_V(sign_it ? publisher : NULL);
    *err = rp_ir_build(heap, doc, opt, ir, d);
    return RP_EXIT_OK;
}

static int build_chain(proven_allocator_t heap, const rp_tdoc_t *doc, const char *dir, const rp_define_t *defines, size_t ndef,
                       const char *arch, bool chain_out, bool lint, const rp_sign_args_t *sign, const char *out, const char *src,
                       rp_srcdiags_t *d) {
    if (!rp_chain_is(doc)) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "a setup .exe is built from a source with [chain]; '{}' builds a package (.msi, .msix)", proven_arg_cstr(src));
        return RP_EXIT_USAGE;
    }
    if (!chain_out && !lint) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "'{}' is a [chain]: it builds a setup program, -o setup.exe", proven_arg_cstr(src));
        return RP_EXIT_USAGE;
    }
    rp_ir_options_t opt = { .source_dir = RP_V(dir), .defines = defines, .define_count = ndef, .arch = RP_V(arch) };
    rp_chain_t chain;
    proven_err_t err = rp_chain_parse(heap, doc, &opt, &chain, d);
    uint8_t *exe = NULL;
    size_t exe_len = 0;
    rp_limits_t limits = rp_limits_default();
    if (err == PROVEN_OK) {
        err = rp_chain_write(heap, &chain, &limits, &exe, &exe_len, d);
        rp_chain_free(&chain);
    }
    int rc = err == PROVEN_OK ? RP_EXIT_OK : d->errors ? RP_EXIT_SOURCE : RP_EXIT_IO;
    if (rc == RP_EXIT_OK && !lint && rp_sign_wanted(sign)) {
        uint8_t *signed_exe = NULL;
        size_t signed_len = 0;
        rc = rp_sign_bytes(sign, out, exe, exe_len, &signed_exe, &signed_len);
        rp_mem_free(heap, exe);
        exe = signed_exe;
        exe_len = signed_len;
    }
    if (rc == RP_EXIT_OK && !lint && rp_pal_write_file_atomic(heap, out, exe, exe_len) != PROVEN_OK) {
        rp_diag_error(RP_DIAG_OUTPUT, "cannot write '{}'", proven_arg_cstr(out));
        rc = RP_EXIT_IO;
    }
    rp_mem_free(heap, exe);
    rp_srcdiag_print(d, src);
    return rc;
}

static bool winget_from(proven_allocator_t heap, const rp_ir_t *ir, rp_winget_t *wg, rp_srcdiags_t *d);

// A .msixbundle: the source built once per architecture (its own $(ARCH) each time), every package
// named <identity>_<version>_<arch>.msix inside, the architectures in the order given. A .msixupload
// (RFC-0031 B22) is that bundle, <identity>_<version>_<arch>_..._<arch>.msixbundle, in a plain ZIP
// with an <identity>_<version>_<arch>.appxsym (a ZIP of the [msix] symbols) for each architecture
// that names some.
static int build_bundle(proven_allocator_t heap, const rp_tdoc_t *doc, const char *dir, const rp_define_t *defines, size_t ndef,
                        char (*archs)[8], size_t narch, bool nfc, const rp_msix_options_t *mopt, const rp_sign_args_t *sign,
                        const char *out, const char *src, rp_srcdiags_t *d) {
    static const char *const arch_names[] = { "x64", "arm64", "x86" };
    enum { MAX_PARTS = 3 + 64 };
    rp_msix_part_t parts[MAX_PARTS];
    uint8_t *pkgs[MAX_PARTS] = { 0 }, *ai = NULL;
    size_t ai_len = 0;
    static char names[MAX_PARTS][320];
    size_t n = 0;
    rp_msix_langpack_t *lp = NULL;    // RFC-0019: the language resource packages, from the first build
    size_t nlp = 0;
    char lp_prefix[280] = "";
    bool upload = rp_ascii_ends_with_ci(out, ".msixupload");
    rp_winget_t wg = { 0 };
    rp_msix_part_t syms[3];
    uint8_t *sym_data[3] = { 0 };
    static char sym_names[3][320];
    char bundle_name[320] = "";
    size_t nsym = 0;
    proven_err_t err = PROVEN_OK;
    for (size_t k = 0; k < (narch ? narch : 1) && err == PROVEN_OK; ++k) {
        rp_ir_t ir;
        rp_ir_options_t opt = { .source_dir = RP_V(dir), .defines = defines, .define_count = ndef, .arch = RP_V(narch ? archs[k] : NULL), .output = RP_V(out), .nfc = nfc };
        err = rp_ir_build(heap, doc, &opt, &ir, d);
        if (err == PROVEN_OK && mopt->winget && !winget_from(heap, &ir, &wg, d)) err = PROVEN_ERR_INVALID_FORMAT;
        char menu_dll[1600] = "", menu_none[8] = "";
        if (err == PROVEN_OK) {
            char stem[1500];
            (void)proven_fmt_to(stem, sizeof stem, "{}.{}", proven_arg_cstr(out), proven_arg_u64(k));
            if (menu_files(heap, doc, &opt, &ir, d, true, sign, stem, menu_dll, menu_none, sizeof menu_dll, &err) != RP_EXIT_OK) err = PROVEN_ERR_IO;
        }
        if (err != PROVEN_OK) {
            if (menu_dll[0]) (void)rp_pal_remove_file(heap, menu_dll);
            break;
        }
        size_t len = 0;
        // Every architecture's build splits the texts the same way; the first one's packs serve all.
        rp_msix_langpack_t *more = NULL;
        size_t nmore = 0;
        rp_msix_options_t mo = *mopt;
        mo.langpacks = n == 0 ? &lp : &more;
        mo.nlangpacks = n == 0 ? &nlp : &nmore;
        err = rp_msix_from_ir(heap, &ir, &mo, &pkgs[n], &len, d);
        if (menu_dll[0]) (void)rp_pal_remove_file(heap, menu_dll);
        for (size_t i = 0; i < nmore; ++i) rp_mem_free(heap, more[i].data);
        rp_mem_free(heap, more);
        if (err == PROVEN_OK && n == 0) err = rp_msix_appinstaller(heap, &ir, mopt, true, &ai, &ai_len);
        if (err == PROVEN_OK) {
            unsigned v[4] = { 0 };
            for (size_t i = 0; i < ir.version_count && i < 4; ++i) v[i] = ir.version_parts[i];
            (void)proven_fmt_to(names[n], sizeof names[n], "{}_{}.{}.{}.{}_{}.msix", proven_arg_cstr(rp_cs(ir.msix_identity_name)), proven_arg_u32(v[0]), proven_arg_u32(v[1]), proven_arg_u32(v[2]), proven_arg_u32(v[3]), proven_arg_cstr(arch_names[ir.arch]));
            if (n == 0) (void)proven_fmt_to(lp_prefix, sizeof lp_prefix, "{}_{}.{}.{}.{}", proven_arg_cstr(rp_cs(ir.msix_identity_name)), proven_arg_u32(v[0]), proven_arg_u32(v[1]), proven_arg_u32(v[2]), proven_arg_u32(v[3]));
            if (n == 0) (void)proven_fmt_to(bundle_name, sizeof bundle_name, "{}", proven_arg_cstr(lp_prefix));
            size_t bn = strlen(bundle_name);
            (void)proven_fmt_to(bundle_name + bn, sizeof bundle_name - bn, "_{}", proven_arg_cstr(arch_names[ir.arch]));
            parts[n] = (rp_msix_part_t){ names[n], pkgs[n], len };
            ++n;
        }
        // RFC-0031 B22: this architecture's public symbols, zipped into its .appxsym.
        if (err == PROVEN_OK && upload && ir.msix_symbol_count) {
            size_t ns = ir.msix_symbol_count, np = 0;
            rp_msix_part_t *pdb = rp_mem_alloc(heap, ns, sizeof *pdb);
            uint8_t **pdb_data = rp_mem_alloc(heap, ns, sizeof *pdb_data);
            if (pdb == NULL || pdb_data == NULL) err = PROVEN_ERR_NOMEM;
            for (size_t i = 0; i < ns && err == PROVEN_OK; ++i) {
                const char *path = ir.msix_symbols[i], *base = strrchr(path, '/');
                base = base ? base + 1 : path;
                for (size_t j = 0; j < np && err == PROVEN_OK; ++j) {
                    if (!rp_ascii_ieq(pdb[j].file_name, base)) continue;
                    rp_diag_error(RP_DIAG_OUTPUT, "'{}' and '{}' are the same path in the package", proven_arg_cstr(pdb[j].file_name), proven_arg_cstr(base));
                    err = PROVEN_ERR_INVALID_ARG;
                }
                size_t pl = 0;
                if (err == PROVEN_OK && rp_pal_read_file(heap, path, (size_t)1 << 32, &pdb_data[np], &pl) != PROVEN_OK) {
                    rp_diag_error(RP_DIAG_INPUT, "cannot read '{}'", proven_arg_cstr(path));
                    err = PROVEN_ERR_IO;
                }
                if (err == PROVEN_OK) {
                    pdb[np] = (rp_msix_part_t){ base, pdb_data[np], pl };
                    ++np;
                }
            }
            if (err == PROVEN_OK) {
                unsigned v[4] = { 0 };
                for (size_t i = 0; i < ir.version_count && i < 4; ++i) v[i] = ir.version_parts[i];
                (void)proven_fmt_to(sym_names[nsym], sizeof sym_names[nsym], "{}_{}.{}.{}.{}_{}.appxsym", proven_arg_cstr(rp_cs(ir.msix_identity_name)), proven_arg_u32(v[0]), proven_arg_u32(v[1]), proven_arg_u32(v[2]), proven_arg_u32(v[3]), proven_arg_cstr(arch_names[ir.arch]));
                size_t sl = 0;
                err = rp_msix_plain_zip(heap, pdb, np, true, &sym_data[nsym], &sl);
                if (err == PROVEN_OK) syms[nsym] = (rp_msix_part_t){ sym_names[nsym], sym_data[nsym], sl }, ++nsym;
            }
            for (size_t i = 0; i < np; ++i) rp_mem_free(heap, pdb_data[i]);
            rp_mem_free(heap, pdb_data);
            rp_mem_free(heap, pdb);
        }
        rp_ir_free(&ir);
    }
    for (size_t i = 0; i < nlp && err == PROVEN_OK; ++i) {
        if (n == MAX_PARTS) {
            rp_diag_error(RP_DIAG_OUTPUT, "too many languages for one bundle");
            err = PROVEN_ERR_INVALID_ARG;
            break;
        }
        (void)proven_fmt_to(names[n], sizeof names[n], "{}_language-{}.msix", proven_arg_cstr(lp_prefix), proven_arg_cstr(lp[i].language));
        parts[n] = (rp_msix_part_t){ names[n], lp[i].data, lp[i].len };
        pkgs[n++] = lp[i].data;
        lp[i].data = NULL;
    }
    for (size_t i = 0; i < nlp; ++i) rp_mem_free(heap, lp[i].data);
    rp_mem_free(heap, lp);

    rp_srcdiag_print(d, src);
    int rc = err == PROVEN_OK ? RP_EXIT_OK : d->errors ? RP_EXIT_SOURCE : RP_EXIT_IO;
    if (err == PROVEN_OK) {
        rp_limits_t lim = rp_limits_default();
        uint8_t *b = NULL;
        size_t bl = 0;
        const char *why = NULL;
        // RFC-0031 B23: --flat signs each package by itself (Windows wants the bundle's certificate
        // on every one), then the bundle names them; they go beside it.
        for (size_t i = 0; mopt->flat && rp_sign_wanted(sign) && i < n && rc == RP_EXIT_OK; ++i) {
            uint8_t *sp = NULL;
            size_t sl = 0;
            rc = rp_sign_bytes(sign, out, pkgs[i], parts[i].len, &sp, &sl);
            if (rc != RP_EXIT_OK) break;
            rp_mem_free(heap, pkgs[i]);
            pkgs[i] = sp;
            parts[i].data = sp;
            parts[i].len = sl;
        }
        if (rc == RP_EXIT_OK) err = mopt->flat ? rp_msix_bundle_flat(heap, parts, n, &lim, &b, &bl, &why) : rp_msix_bundle(heap, parts, n, &lim, &b, &bl, &why);
        if (err == PROVEN_OK && rc == RP_EXIT_OK && rp_sign_wanted(sign)) {    // --key: the packages, then the bundle
            uint8_t *sb = NULL;
            size_t sl = 0;
            rc = rp_sign_bytes(sign, out, b, bl, &sb, &sl);
            rp_mem_free(heap, b);
            b = sb;
            bl = sl;
        }
        if (err == PROVEN_OK && rc == RP_EXIT_OK && upload) {      // RFC-0031 B22: the bundle and the symbols, stored
            rp_msix_part_t up[4];
            size_t nu = 0;
            size_t bn = strlen(bundle_name);
            (void)proven_fmt_to(bundle_name + bn, sizeof bundle_name - bn, ".msixbundle");
            up[nu++] = (rp_msix_part_t){ bundle_name, b, bl };
            for (size_t i = 0; i < nsym; ++i) up[nu++] = syms[i];
            uint8_t *u = NULL;
            size_t ul = 0;
            err = rp_msix_plain_zip(heap, up, nu, false, &u, &ul);
            rp_mem_free(heap, b);
            b = u;
            bl = ul;
            if (err != PROVEN_OK) why = "the upload file is too large";
        }
        if (err != PROVEN_OK) {
            rp_diag_error(RP_DIAG_OUTPUT, "cannot bundle the packages: {}", proven_arg_cstr(why ? why : "out of memory"));
            rc = RP_EXIT_IO;
        } else if (rc != RP_EXIT_OK) {
            // rp_sign_bytes said why
        } else if (rp_pal_write_file_atomic(heap, out, b, bl) != PROVEN_OK) {
            rp_diag_error(RP_DIAG_OUTPUT, "cannot write '{}'", proven_arg_cstr(out));
            rc = RP_EXIT_IO;
        } else if (!write_appinstaller(heap, out, ai, ai_len)) {
            rc = RP_EXIT_IO;
        }
        // The packages of a flat bundle, in the bundle's folder under the names it gives them.
        for (size_t i = 0; mopt->flat && rc == RP_EXIT_OK && i < n; ++i) {
            char path[1600];
            const char *slash = strrchr(out, '/');
#if defined(_WIN32)
            const char *bslash = strrchr(out, '\\');
            if (bslash && (!slash || bslash > slash)) slash = bslash;
#endif
            (void)proven_fmt_to(path, sizeof path, "{}{}", proven_arg_cstr_n(out, slash ? (int)(slash - out + 1) : 0), proven_arg_cstr(parts[i].file_name));
            if (rp_pal_write_file_atomic(heap, path, parts[i].data, parts[i].len) != PROVEN_OK) {
                rp_diag_error(RP_DIAG_OUTPUT, "cannot write '{}'", proven_arg_cstr(path));
                rc = RP_EXIT_IO;
            }
        }
        rp_mem_free(heap, b);
    }
    rp_mem_free(heap, ai);
    for (size_t i = 0; i < n; ++i) rp_mem_free(heap, pkgs[i]);
    for (size_t i = 0; i < nsym; ++i) rp_mem_free(heap, sym_data[i]);
    if (rc == RP_EXIT_OK && mopt->winget) rc = rp_winget_write(heap, &wg, out, mopt->winget);
    rp_winget_free(heap, &wg);
    return rc;
}

// RP1902, once, after everything else: what makes the package stop where a policy blocks the helper
// DLL (AppLocker, WDAC) - REG_QWORD values, which Windows Installer cannot write, and guarded folders.
// Every other use of the DLL is left out there (lower.c, gate_helper). Each with its source line.
static void helper_needed(const rp_ir_t *ir, rp_srcdiags_t *d) {
    struct { uint32_t line; const proven_u8str_view_t *id; bool dir; } at[64];
    size_t n = 0, more = 0;
    for (size_t i = 0; i < ir->registry_count + ir->dir_count; ++i) {
        bool dir = i >= ir->registry_count;
        const rp_ir_registry_t *r = dir ? NULL : &ir->registries[i];
        const rp_ir_dir_t *g = dir ? &ir->dirs[i - ir->registry_count] : NULL;
        if (dir ? !g->guard : r->type != RP_REG_QWORD || r->remove) continue;
        if (n == sizeof at / sizeof at[0]) { ++more; continue; }
        at[n++] = (typeof(at[0])){ dir ? g->pos.line : r->pos.line, dir ? &g->id : &r->id, dir };
    }
    if (n == 0) return;
    for (size_t i = 1; i < n; ++i) {        // in the order of the source
        for (size_t j = i; j > 0 && at[j - 1].line > at[j].line; --j) {
            typeof(at[0]) x = at[j]; at[j] = at[j - 1]; at[j - 1] = x;
        }
    }
    char list[900] = "";
    size_t len = 0;
    for (size_t i = 0; i < n; ++i) {
        char one[200];
        int w = rp_fmt_n(proven_fmt_to(one, sizeof one, at[i].dir ? "{}line {} [dir.{}] guard = true" : "{}line {} [registry.{}] type = \"qword\"",
                                       proven_arg_cstr("\n    "), proven_arg_u32(at[i].line), proven_arg_cstr_n((const char *)at[i].id->ptr, (int)at[i].id->size)));
        size_t wl = w > 0 ? strlen(one) : 0;
        if (wl == 0 || len + wl + 24 >= sizeof list) { ++more; continue; }
        memcpy(list + len, one, wl + 1);
        len += wl;
    }
    if (more) (void)proven_fmt_to(list + len, sizeof list - len, "\n    ... and {} more", proven_arg_u64(more));
    rp_srcdiag_add(d, ((rp_pos_t){ 0, 0 }), "RP1902", true,
                   "where a policy blocks rubrapack's helper DLL this package does not install (Windows Installer cannot do these without it):{}", proven_arg_cstr(list));
}

// `build`, or with `lint` set `lint <src.toml>`: the same steps (parse, model, tables, RP20xx/RP21xx)
// without writing anything (RFC-0006 1). --strict turns warnings into a lint failure.
// The package goes straight into its output file through a mapping (RFC-0013 R2b): no heap copy
// of it next to its cabinets. A second pass of a reproducible build replaces the first.
typedef struct {
    proven_allocator_t alloc;
    const char        *path;
    rp_outmap_t       *om;
    bool               failed;      // the output file could not be made (a missing folder, say)
} outfile_t;

static proven_err_t outfile_get(void *ctx, size_t len, uint8_t **data) {
    outfile_t *o = ctx;
    rp_pal_outmap_discard(o->alloc, o->om);
    o->om = NULL;
    proven_err_t err = rp_pal_outmap_create(o->alloc, o->path, len, data, &o->om);
    o->failed |= err != PROVEN_OK && err != PROVEN_ERR_NOMEM;
    return err;
}

static void outfile_drop(void *ctx, uint8_t *data) {
    (void)data;
    outfile_t *o = ctx;
    rp_pal_outmap_discard(o->alloc, o->om);
    o->om = NULL;
}

// --winget (RFC-0031 B28): the source must have a [winget] table, and the package must be one file.
static bool winget_from(proven_allocator_t heap, const rp_ir_t *ir, rp_winget_t *wg, rp_srcdiags_t *d) {
    if (!ir->has_winget) {
        rp_srcdiag_add(d, ((rp_pos_t){ 1, 1 }), "RP1202", false, "--winget needs a [winget] table: identifier, installer-url, license, short-description");
        return false;
    }
    if (ir->cab_external) {
        rp_srcdiag_add(d, ir->wg_pos, "RP1617", false, "--winget needs the package in one file: winget downloads one, so not cab = \"external\"");
        return false;
    }
    if (wg->id) return true;                // a bundle's first build gave it
    if (!rp_winget_take(heap, ir, wg)) {
        rp_srcdiag_add(d, ir->wg_pos, "RP1612", false, "out of memory");
        return false;
    }
    return true;
}

// RFC-0031 B13: build --key signs each external cabinet with the same key, as `rubrapack sign` would.
typedef struct {
    const rp_sign_args_t *args;
    const char           *label;
    rp_cab_signer_t      *signer;
    int                   rc;
} cab_sign_t;

static proven_err_t cab_sign(void *ctx, const uint8_t *cab, size_t len, uint8_t **out, size_t *out_len) {
    cab_sign_t *c = ctx;
    int rc = rp_sign_bytes(c->args, c->label, cab, len, out, out_len);
    if (rc == RP_EXIT_OK) return PROVEN_OK;
    c->rc = rc;
    c->signer->failed = true;
    return PROVEN_ERR_INVALID_ARG;
}

// RFC-0031 B9: each shared Win32 assembly gets the signed catalog of its manifest (<name>.cat
// beside it), made with --key, whose public key token the manifest must name. Without --key the
// package cannot be built: Windows refuses the assembly without its catalog.
static int sxs_catalogs(proven_allocator_t heap, rp_ir_t *ir, const rp_sign_args_t *sign, bool reproducible, rp_srcdiags_t *d) {
    size_t n = ir->file_count;
    uint8_t *cert = NULL;
    size_t cert_len = 0;
    char token[17] = "";
    int rc = RP_EXIT_OK;
    for (size_t i = 0; rc == RP_EXIT_OK && i < n; ++i) {
        const rp_ir_file_t *f = &ir->files[i], *m = NULL;
        if (!rp_ir_sxs_shared(f)) continue;
        for (size_t k = 0; k < n; ++k) {
            if (RP_EQ(ir->files[k].id, f->manifest)) m = &ir->files[k];
        }
        if (m == NULL) continue;                // refused by the checks
        if (!rp_sign_wanted(sign)) {
            rp_srcdiag_add(d, f->pos, "RP1316", false, "[file.{}]: a shared Win32 assembly goes into WinSxS with a catalog signed by the key its manifest's publicKeyToken names; build with --key (or give assembly-for = \"file:<program>\" for a private one)", proven_arg_cstr(rp_cs(f->id)));
            rc = RP_EXIT_SOURCE;
            break;
        }
        const char *why = NULL;
        if (cert == NULL) {
            rc = rp_sign_cert(sign, &cert, &cert_len);
            if (rc != RP_EXIT_OK) break;
            if (!rp_sxs_token(cert, cert_len, token, &why)) {
                rp_srcdiag_add(d, f->pos, "RP1316", false, "[file.{}]: {}", proven_arg_cstr(rp_cs(f->id)), proven_arg_cstr(why));
                rc = RP_EXIT_SIGN;
                break;
            }
        }
        const char *named = NULL;
        for (size_t k = 0; k < 6 && f->asm_names[k][0]; ++k) {
            if (strcmp(f->asm_names[k][0], "publicKeyToken") == 0) named = f->asm_names[k][1];
        }
        if (named == NULL || !rp_ascii_ieq(named, token)) {
            rp_srcdiag_add(d, f->pos, "RP1316", false, "[file.{}]: its manifest names publicKeyToken \"{}\", but the --key's token is \"{}\"", proven_arg_cstr(rp_cs(f->id)), proven_arg_cstr(named ? named : ""), proven_arg_cstr(token));
            rc = RP_EXIT_SOURCE;
            break;
        }
        uint8_t *man = NULL, *cat = NULL;
        size_t ml = 0, cl = 0;
        if (rp_pal_read_file(heap, rp_cs(m->source_path), 1u << 20, &man, &ml) != PROVEN_OK) {
            rp_srcdiag_add(d, m->pos, "RP1509", false, "cannot read source file '{}'", proven_arg_cstr(rp_cs(m->source)));
            rc = RP_EXIT_IO;
            break;
        }
        rp_cert_t c;
        int64_t when = reproducible && rp_cert_parse(cert, cert_len, &c, &why) ? c.not_before : 0;
        rc = rp_sign_sxs_catalog(sign, rp_cs(m->source), rp_cs(m->name), man, ml, when, &cat, &cl);
        rp_mem_free(heap, man);
        if (rc == RP_EXIT_OK && rp_ir_add_sxs_catalog(ir, i, cat, cl) != PROVEN_OK) {
            rp_mem_free(heap, cat);
            rc = RP_EXIT_IO;
        }
    }
    rp_mem_free(heap, cert);
    return rc;
}

static int run(int argc, char **argv, bool lint) {
    char menu_dll[1600] = "", menu_pkg[1600] = "";      // the Windows 11 menu's files beside the output, while building
    const char *src = NULL, *out = NULL, *arch = NULL, *compress = NULL;
    bool strict = false, nfc = false;
    rp_sign_args_t sign = { 0 };
    rp_define_t defines[MAX_DEFINES];
    char *define_buf[MAX_DEFINES];
    size_t ndef = 0;
    bool reproducible = false, msix_compress_given = false;
    size_t jobs = 0;
    bool lint_msix = false;
    rp_msix_options_t msix_opt = { 0 };
    rp_winget_t wg = { 0 };                 // --winget: what the manifest takes from the source
    const char *target = NULL;
    int rc = RP_EXIT_USAGE;

    for (int i = 2; i < argc; ++i) {
        const char *a = argv[i];
        const char *next = i + 1 < argc ? argv[i + 1] : NULL;
        int used = lint ? 0 : rp_sign_key_option(&sign, a, next);     // --key, --pkcs11, --key-store and theirs
        if (used) {
            i += used - 1;
            continue;
        }
        if (strcmp(a, "--pin") == 0 || strncmp(a, "--pin=", 6) == 0) {
            rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "a PIN is never taken on the command line (others can see it); use --pin-env or --pin-file");
            goto done;
        }
        if (lint && strcmp(a, "--target") == 0 && next) {        // RFC-0013 B2: which format the source is for
            if (strcmp(next, "msix") != 0 && strcmp(next, "msi") != 0) {
                rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--target takes msi or msix (got '{}')", proven_arg_cstr(next));
                goto done;
            }
            lint_msix = strcmp(next, "msix") == 0;
            ++i;
            continue;
        }
        if (lint && strcmp(a, "--strict") == 0) {
            strict = true;
        } else if (!lint && strcmp(a, "-o") == 0 && next) {
            out = next;
            ++i;
        } else if (strcmp(a, "-D") == 0 && next) {
            const char *eq = strchr(next, '=');
            if (eq == NULL || eq == next || ndef == MAX_DEFINES) {
                rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "-D needs NAME=VALUE (got '{}')", proven_arg_cstr(next));
                goto done;
            }
            size_t nl = (size_t)(eq - next);
            for (size_t k = 0; k < ndef; ++k) {
                if (defines[k].name.size == nl && memcmp(defines[k].name.ptr, next, nl) == 0) {
                    rp_diag_error("RP1402", "-D {} is given twice", proven_arg_cstr_n(next, (size_t)((int)nl)));
                    goto done;
                }
            }
            char *copy = rp_mem_alloc(proven_heap_allocator(), strlen(next) + 1, 1);
            if (copy == NULL) {
                rc = RP_EXIT_IO;
                goto done;
            }
            strcpy(copy, next);
            copy[nl] = '\0';
            define_buf[ndef] = copy;
            defines[ndef++] = (rp_define_t){ RP_V(copy), RP_V(copy + nl + 1)};
            ++i;
        } else if (strcmp(a, "--arch") == 0 && next) {
            arch = next;
            ++i;
        } else if (strcmp(a, "--compress") == 0 && next) {
            compress = next;
            ++i;
        } else if (strcmp(a, "--jobs") == 0 && next) {        // RFC-0013 E2: 1..64 (default: the processors)
            const char *end = next;
            int64_t v = 0;
            if (!rp_read_i64(next, &end, &v) || *end || v < 1 || v > 64) {
                rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--jobs takes a number from 1 to 64 (got '{}')", proven_arg_cstr(next));
                goto done;
            }
            jobs = (size_t)v;
            msix_opt.jobs = jobs;
            ++i;
        } else if (!lint && (strcmp(a, "--timestamp") == 0 || strcmp(a, "--tsa-trust") == 0 || strcmp(a, "--tls-trust") == 0 ||
                             strcmp(a, "--proxy") == 0) && next) {
            const char **slot = strcmp(a, "--timestamp") == 0 ? &sign.timestamp : strcmp(a, "--tsa-trust") == 0 ? &sign.tsa_trust
                              : strcmp(a, "--proxy") == 0 ? &sign.proxy : &sign.tls_trust;
            *slot = next;
            ++i;
        } else if (!lint && strcmp(a, "--system-roots") == 0) {
            sign.system_roots = true;
        } else if (!lint && strcmp(a, "--allow-unsigned-cabs") == 0) {
            sign.allow_unsigned_cabs = true;
        } else if (strcmp(a, "--pass") == 0 || strncmp(a, "--pass=", 7) == 0) {
            rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "a password is never taken on the command line (others can see it); use --pass-env or --pass-file");
            goto done;
        } else if (strcmp(a, "--nfc") == 0) {
            nfc = true;
        } else if (strcmp(a, "--reproducible") == 0) {
            reproducible = true;
        } else if (!lint && strcmp(a, "--unsigned-test") == 0) {
            msix_opt.unsigned_test = true;
        } else if (!lint && strcmp(a, "--flat") == 0) {
            msix_opt.flat = true;
        } else if (!lint && strcmp(a, "--winget") == 0 && next) {
            msix_opt.winget = next;
            ++i;
        } else if (!lint && strcmp(a, "--msix-compress") == 0 && next) {
            if (strcmp(next, "store") != 0 && strcmp(next, "deflate") != 0) {
                rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--msix-compress takes deflate or store (got '{}')", proven_arg_cstr(next));
                goto done;
            }
            msix_opt.store = strcmp(next, "store") == 0;
            msix_compress_given = true;
            ++i;
        } else if (strcmp(a, "--target") == 0 && next) {
            if (strcmp(next, "msi") != 0 && strcmp(next, "msix") != 0) {
                rp_diag_error(RP_DIAG_NOT_IMPLEMENTED, "--target {} is not implemented (msi or msix)", proven_arg_cstr(next));
                goto done;
            }
            target = next;
            ++i;
        } else if (a[0] == '-' && a[1] != '\0') {
            rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "unknown or incomplete {} option '{}'", proven_arg_cstr(lint ? "lint" : "build"), proven_arg_cstr(a));
            goto done;
        } else if (src == NULL) {
            src = a;
        } else {
            rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "more than one source file ('{}')", proven_arg_cstr(a));
            goto done;
        }
    }
    if (lint && src) {
        out = "package.msi";        // names the external cabinets only; nothing is written
    }
    if (!lint && (sign.cert || sign.allow_unsigned_cabs || sign.timestamp) && !rp_sign_wanted(&sign)) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--cert, --pass-env, --pass-file, --timestamp and --allow-unsigned-cabs go with --key");
        goto done;
    }
    if (!lint && (sign.tsa_trust || sign.tls_trust || sign.system_roots || sign.proxy) && !sign.timestamp) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--tsa-trust, --tls-trust, --system-roots and --proxy go with --timestamp");
        goto done;
    }
    if (src == NULL || out == NULL) {
        if (lint) (void)rp_cli_usage_error("lint");
        else (void)rp_cli_usage_error("build");
        goto done;
    }
    sign.output = out;
    bool bundle = !lint && (rp_ascii_ends_with_ci(out, ".msixbundle") || rp_ascii_ends_with_ci(out, ".msixupload"));
    bool msix = (!lint && (bundle || rp_ascii_ends_with_ci(out, ".msix"))) || lint_msix;
    bool chain_out = !lint && rp_ascii_ends_with_ci(out, ".exe");       // a setup program for a [chain] (RFC-0016 3)
    bool msm_out = !lint && rp_ascii_ends_with_ci(out, ".msm");          // a merge module, from a [module] source (RFC-0017)
    if (!lint && !msix && !chain_out && !msm_out && !rp_ascii_ends_with_ci(out, ".msi")) {
        rp_diag_error(RP_DIAG_NOT_IMPLEMENTED, "output '{}': rubrapack writes .msi, .msm, .msix, .msixbundle, .msixupload and a chain's setup .exe", proven_arg_cstr(out));
        goto done;
    }
    // A bundle takes a list of architectures (RFC-0010 P8b-2); everything else one.
    char arch_list[3][8];
    size_t narch = 0;
    if (arch && strchr(arch, ',') && !bundle) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--arch takes one architecture, or a list for a .msixbundle or .msixupload output");
        goto done;
    }
    for (const char *p = arch; bundle && p && *p;) {
        const char *comma = strchr(p, ',');
        size_t n = comma ? (size_t)(comma - p) : strlen(p);
        bool dup = false;
        for (size_t k = 0; k < narch; ++k) dup |= strlen(arch_list[k]) == n && memcmp(arch_list[k], p, n) == 0;
        if (narch == 3 || n == 0 || n >= sizeof arch_list[0] || dup) {
            rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--arch for a bundle: a list of x64, x86 and arm64, each once (got '{}')", proven_arg_cstr(arch));
            goto done;
        }
        memcpy(arch_list[narch], p, n);
        arch_list[narch++][n] = 0;
        p = comma ? comma + 1 : p + n;
    }
    if (target && strcmp(target, msix ? "msix" : "msi") != 0) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--target {} does not match the output '{}'", proven_arg_cstr(target), proven_arg_cstr(out));
        goto done;
    }
    if (msix_opt.winget && (chain_out || msm_out || rp_ascii_ends_with_ci(out, ".msixupload"))) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--winget is for a .msi, .msix or .msixbundle output");
        goto done;
    }
    if (msix_opt.flat && (!bundle || rp_ascii_ends_with_ci(out, ".msixupload"))) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--flat is for a .msixbundle output (its packages are written beside it)");
        goto done;
    }
    if (!msix && (msix_opt.unsigned_test || msix_compress_given)) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--unsigned-test and --msix-compress are for .msix outputs");
        goto done;
    }
    if (msix && compress) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--compress is for .msi; an MSIX takes --msix-compress deflate|store");
        goto done;
    }
    if (msix && rp_sign_wanted(&sign) && msix_opt.unsigned_test) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--unsigned-test is for packages without a signature; with --key leave it out");
        goto done;
    }
    if (msix && sign.allow_unsigned_cabs) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "--allow-unsigned-cabs is for .msi");
        goto done;
    }

    {
        proven_allocator_t heap = proven_heap_allocator();
        uint8_t *text = NULL;
        size_t text_len = 0;
        proven_err_t err = rp_pal_read_file(heap, src, MAX_SOURCE, &text, &text_len);
        if (err != PROVEN_OK) {
            rp_diag_error(RP_DIAG_INPUT, "cannot read '{}' ({})", proven_arg_cstr(src), proven_arg_cstr(err == PROVEN_ERR_NOT_FOUND ? "not found" : "read error"));
            rc = RP_EXIT_IO;
            goto done;
        }
        // The source's directory: everything up to the last '/' (or '\' on Windows).
        char dir[1024];
        const char *slash = strrchr(src, '/');
#if defined(_WIN32)
        const char *bslash = strrchr(src, '\\');
        if (bslash && (!slash || bslash > slash)) slash = bslash;
#endif
        if (slash) (void)proven_fmt_to(dir, sizeof dir, "{}", proven_arg_cstr_n(src, (int)(slash - src)));
        else (void)proven_fmt_to(dir, sizeof dir, ".");

        rp_srcdiags_t d = { 0 };
        rp_tdoc_t doc;
        rp_ir_t ir;
        err = rp_toml_parse(heap, text, text_len, &doc, &d);
        if (err == PROVEN_OK && (chain_out || rp_chain_is(&doc))) {
            rc = build_chain(heap, &doc, dir, defines, ndef, arch, chain_out, lint, &sign, out, src, &d);
            rp_toml_free(&doc);
            rp_mem_free(heap, text);
            goto done;
        }
        if (err == PROVEN_OK && bundle) {
            rc = build_bundle(heap, &doc, dir, defines, ndef, arch_list, narch, nfc, &msix_opt, &sign, out, src, &d);
            rp_toml_free(&doc);
            rp_mem_free(heap, text);
            goto done;
        }
        if (err == PROVEN_OK) {
            rp_ir_options_t opt = { .source_dir = RP_V(dir), .defines = defines, .define_count = ndef, .arch = RP_V(arch), .compress = RP_V(compress),
                                    .output = RP_V(lint ? (lint_msix ? "lint.msix" : NULL) : out), .nfc = nfc };
            err = rp_ir_build(heap, &doc, &opt, &ir, &d);
            if (err == PROVEN_OK && msix_opt.winget && !winget_from(heap, &ir, &wg, &d)) err = PROVEN_ERR_INVALID_FORMAT;
            if (err == PROVEN_OK && !lint) {
                int menu_rc = menu_files(heap, &doc, &opt, &ir, &d, msix, &sign, out, menu_dll, menu_pkg, sizeof menu_dll, &err);
                if (menu_rc != RP_EXIT_OK) {
                    rp_toml_free(&doc);
                    rp_mem_free(heap, text);
                    rp_srcdiag_print(&d, src);
                    rc = menu_rc;
                    goto done;
                }
            }
            rp_toml_free(&doc);
            if (err == PROVEN_OK && !lint && ir.module != msm_out) {
                rp_srcdiag_add(&d, ((rp_pos_t){ 1, 1 }), "RP1201", false,
                               ir.module ? TR_N("a [module] source builds a merge module: -o <name>.msm")
                                         : TR_N("a .msm output is a merge module, built from a source with [module] instead of [package]"));
                rp_ir_free(&ir);
                err = PROVEN_ERR_INVALID_FORMAT;
            }
        }
        rp_mem_free(heap, text);
        if (err == PROVEN_OK && msix) {
            uint8_t *pkg = NULL;
            size_t pkg_len = 0;
            err = rp_msix_from_ir(heap, &ir, &msix_opt, &pkg, &pkg_len, &d);
            uint8_t *ai = NULL;
            size_t ai_len = 0;
            if (err == PROVEN_OK) err = rp_msix_appinstaller(heap, &ir, &msix_opt, false, &ai, &ai_len);
            rp_ir_free(&ir);
            int sign_rc = RP_EXIT_OK;
            if (err == PROVEN_OK && rp_sign_wanted(&sign)) {   // --key: signed before anything is written
                uint8_t *signed_pkg = NULL;
                size_t signed_len = 0;
                sign_rc = rp_sign_bytes(&sign, out, pkg, pkg_len, &signed_pkg, &signed_len);
                rp_mem_free(heap, pkg);
                pkg = signed_pkg;
                pkg_len = signed_len;
            }
            if (err == PROVEN_OK && sign_rc == RP_EXIT_OK && !lint) {
                err = rp_pal_write_file_atomic(heap, out, pkg, pkg_len);
                if (err != PROVEN_OK) rp_diag_error(RP_DIAG_OUTPUT, "cannot write '{}'", proven_arg_cstr(out));
                else if (!write_appinstaller(heap, out, ai, ai_len)) err = PROVEN_ERR_IO;
            }
            rp_mem_free(heap, ai);
            rp_mem_free(heap, pkg);
            rp_srcdiag_print(&d, src);
            rc = sign_rc != RP_EXIT_OK ? sign_rc : err == PROVEN_OK ? RP_EXIT_OK : d.errors ? RP_EXIT_SOURCE : RP_EXIT_IO;
            if (rc == RP_EXIT_OK && msix_opt.winget && !lint) rc = rp_winget_write(heap, &wg, out, msix_opt.winget);
        } else if (err == PROVEN_OK) {
            rp_limits_t limits = rp_limits_default();
            int sxs_rc = lint ? RP_EXIT_OK : sxs_catalogs(heap, &ir, &sign, reproducible, &d);
            if (sxs_rc != RP_EXIT_OK) {
                rp_ir_free(&ir);
                rp_srcdiag_print(&d, src);
                rc = sxs_rc;
                goto done;
            }
            // External cabinets are named after the package: <stem>.cab next to <stem>.msi.
            char stem[512], cabpath[1536];
            const char *base = strrchr(out, '/');
#if defined(_WIN32)
            const char *bs = strrchr(out, '\\');
            if (bs && (!base || bs > base)) base = bs;
#endif
            base = base ? base + 1 : out;
            (void)proven_fmt_to(stem, sizeof stem, "{}", proven_arg_cstr_n(base, (int)(strlen(base) - 4)));
            size_t outdir = (size_t)(base - out);
            outfile_t of = { heap, out, NULL, false };
            rp_out_sink_t sink = { outfile_get, outfile_drop, &of };
            rp_build_options_t bopt = { reproducible, stem, jobs, lint ? NULL : &sink, NULL };
            // --key with external cabinets: each is signed and named in MsiDigitalSignature (RFC-0031 B13).
            char cablabel[1600];
            rp_cab_signer_t signer = { 0 };
            cab_sign_t cs = { &sign, cablabel, &signer, RP_EXIT_OK };
            uint8_t *cert = NULL;
            if (!lint && ir.cab_external && rp_sign_wanted(&sign)) {
                (void)proven_fmt_to(cablabel, sizeof cablabel, "{}{}.cab", proven_arg_cstr_n(out, (int)outdir), proven_arg_cstr(stem));
                int crc = rp_sign_cert(&sign, &cert, &signer.cert_len);
                if (crc != RP_EXIT_OK) {
                    rp_ir_free(&ir);
                    rp_srcdiag_print(&d, src);
                    rc = crc;
                    goto done;
                }
                signer.sign = cab_sign;
                signer.ctx = &cs;
                signer.cert = cert;
                bopt.cab_signer = &signer;
                sign.cabs_signed = true;
            }
            uint8_t *msi = NULL;
            size_t msi_len = 0;
            bool msi_on_heap = lint;        // otherwise it is the output file's mapping
            rp_build_file_t *cabs = NULL;
            size_t ncabs = 0;
            err = rp_msi_from_ir(heap, &ir, &bopt, &limits, &msi, &msi_len, &cabs, &ncabs, &d);
            if (err != PROVEN_OK && of.failed) rp_diag_error(RP_DIAG_OUTPUT, "cannot write '{}'", proven_arg_cstr(out));     // said nothing else
            if (err == PROVEN_OK) helper_needed(&ir, &d);
            rp_ir_free(&ir);
            rp_mem_free(heap, cert);
            rp_cab_signer_free(heap, &signer);
            if (signer.failed) {            // rp_sign_bytes said why
                rp_pal_outmap_discard(heap, of.om);
                rp_build_files_free(heap, cabs, ncabs);
                rp_srcdiag_print(&d, src);
                rc = cs.rc;
                goto done;
            }
            // --key: signed before anything is written (the same code as `rubrapack sign`).
            if (err == PROVEN_OK && !lint && rp_sign_wanted(&sign)) {
                uint8_t *signed_msi = NULL;
                size_t signed_len = 0;
                int src_rc = rp_sign_bytes(&sign, out, msi, msi_len, &signed_msi, &signed_len);
                rp_pal_outmap_discard(heap, of.om);     // the signed copy is written instead
                of.om = NULL;
                if (src_rc != RP_EXIT_OK) {
                    rp_build_files_free(heap, cabs, ncabs);
                    rp_srcdiag_print(&d, src);
                    rc = src_rc;
                    goto done;
                }
                msi = signed_msi;
                msi_on_heap = true;
                msi_len = signed_len;
            }
            // RFC-0001 7.1: never overwrite part of an earlier multi-file output; cabinets first, the
            // package last, so a package on disk always has its cabinets.
            for (size_t i = 0; !lint && err == PROVEN_OK && i < ncabs; ++i) {
                (void)proven_fmt_to(cabpath, sizeof cabpath, "{}{}", proven_arg_cstr_n(out, (int)outdir), proven_arg_cstr(cabs[i].name));
                uint64_t size = 0;
                if (rp_pal_stat(heap, cabpath, &size) != RP_FS_NONE) {
                    rp_diag_error(RP_DIAG_OUTPUT, "'{}' already exists; remove it or build into another folder", proven_arg_cstr(cabpath));
                    err = PROVEN_ERR_IO;
                }
            }
            for (size_t i = 0; !lint && err == PROVEN_OK && i < ncabs; ++i) {
                (void)proven_fmt_to(cabpath, sizeof cabpath, "{}{}", proven_arg_cstr_n(out, (int)outdir), proven_arg_cstr(cabs[i].name));
                err = rp_pal_write_file_atomic(heap, cabpath, cabs[i].data, cabs[i].len);
                if (err != PROVEN_OK) rp_diag_error(RP_DIAG_OUTPUT, "cannot write '{}'", proven_arg_cstr(cabpath));
            }
            if (!lint && err == PROVEN_OK) {
                if (of.om) err = rp_pal_outmap_commit(heap, of.om);  // the mapped file becomes the package
                else err = rp_pal_write_file_atomic(heap, out, msi, msi_len);
                of.om = NULL;
                if (err != PROVEN_OK) rp_diag_error(RP_DIAG_OUTPUT, "cannot write '{}'", proven_arg_cstr(out));
            }
            rp_pal_outmap_discard(heap, of.om);
            rp_build_files_free(heap, cabs, ncabs);
            if (msi_on_heap) rp_mem_free(heap, msi);
            rp_srcdiag_print(&d, src);
            rc = err == PROVEN_OK                  ? RP_EXIT_OK
                 : err == PROVEN_ERR_INVALID_STATE ? RP_EXIT_LINT     // rp_msi_lint refused the tables
                 : d.errors                        ? RP_EXIT_SOURCE
                                                   : RP_EXIT_IO;
            if (rc == RP_EXIT_OK && strict && d.warnings) rc = RP_EXIT_LINT;
            if (rc == RP_EXIT_OK && msix_opt.winget && !lint) rc = rp_winget_write(heap, &wg, out, msix_opt.winget);
        } else {
            rp_srcdiag_print(&d, src);
            rc = err == PROVEN_ERR_INVALID_FORMAT ? RP_EXIT_SOURCE : RP_EXIT_IO;
        }
    }
done:
    rp_winget_free(proven_heap_allocator(), &wg);
    if (menu_dll[0]) (void)rp_pal_remove_file(proven_heap_allocator(), menu_dll);
    if (menu_pkg[0]) (void)rp_pal_remove_file(proven_heap_allocator(), menu_pkg);
    for (size_t k = 0; k < ndef; ++k) rp_mem_free(proven_heap_allocator(), define_buf[k]);
    return rc;
}

int rp_cmd_build(int argc, char **argv) { return run(argc, argv, false); }

int rp_cmd_lint_source(int argc, char **argv) { return run(argc, argv, true); }
