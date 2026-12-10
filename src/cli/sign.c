// src/cli/sign.c - `rubrapack sign` and `rubrapack verify` (RFC-0007 S4; RFC-0008; RFC-0001 7, 12.6).
//
// Passwords come only from an environment variable or a file, never from the command line
// (process lists show arguments), and are wiped after use.

#include "rubrapack/cli.h"
#include "rubrapack/diag.h"
#include "rubrapack/lang.h"
#include "rubrapack/inspect.h"
#include "rubrapack/keys.h"
#include "rubrapack/mem.h"
#include "rubrapack/msix.h"
#include "rubrapack/num.h"
#include "rubrapack/pal.h"
#include "rubrapack/sign.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "proven/time.h"
#include "proven/heap.h"

enum { MAX_INPUT = 1u << 30, MAX_KEY = 1u << 22 };

static bool is_pe(const uint8_t *d, size_t n) { return n >= 2 && d[0] == 'M' && d[1] == 'Z'; }
static bool is_zip(const uint8_t *d, size_t n) { return n >= 4 && memcmp(d, "PK\3\4", 4) == 0; }
static bool is_cab(const uint8_t *d, size_t n) { return n >= 4 && memcmp(d, "MSCF", 4) == 0; }     // RFC-0031 B13
static bool is_cfb(const uint8_t *d, size_t n) {
    static const uint8_t sig[8] = { 0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1 };
    return n >= 8 && memcmp(d, sig, 8) == 0;
}

int rp_sign_key_option(rp_sign_args_t *a, const char *arg, const char *next) {
    static const struct {
        const char *name;
        size_t      field;
    } opts[] = {
        { "--key", offsetof(rp_sign_args_t, key) },           { "--cert", offsetof(rp_sign_args_t, cert) },
        { "--pass-env", offsetof(rp_sign_args_t, pass_env) }, { "--pass-file", offsetof(rp_sign_args_t, pass_file) },
        { "--pkcs11", offsetof(rp_sign_args_t, pkcs11) },     { "--key-label", offsetof(rp_sign_args_t, key_label) },
        { "--token-label", offsetof(rp_sign_args_t, token_label) }, { "--pin-env", offsetof(rp_sign_args_t, pin_env) },
        { "--pin-file", offsetof(rp_sign_args_t, pin_file) }, { "--key-store", offsetof(rp_sign_args_t, key_store) },
    };
    if (strcmp(arg, "--machine-store") == 0) {
        a->machine_store = true;
        return 1;
    }
    for (size_t i = 0; i < sizeof opts / sizeof opts[0]; ++i) {
        if (strcmp(arg, opts[i].name) == 0 && next) {
            const char **slot = (const char **)((char *)a + opts[i].field);
            *slot = next;
            return 2;
        }
    }
    return 0;
}

// The key options that go together (usage errors otherwise), or NULL when they are fine.
static const char *key_options_problem(const rp_sign_args_t *a) {
    int kinds = (a->key != NULL) + (a->pkcs11 != NULL) + (a->key_store != NULL);
    if (kinds > 1) return TR_N("give one of --key, --pkcs11 and --key-store");
    if ((a->pass_env || a->pass_file) && !a->key) return "--pass-env and --pass-file go with --key (a token takes --pin-env or --pin-file)";
    if (a->pass_env && a->pass_file) return TR_N("give --pass-env or --pass-file, not both");
    if ((a->key_label || a->token_label || a->pin_env || a->pin_file) && !a->pkcs11) return "--key-label, --token-label, --pin-env and --pin-file go with --pkcs11";
    if (a->pkcs11 && !a->key_label) return "--pkcs11 needs --key-label";
    if (a->pin_env && a->pin_file) return TR_N("give --pin-env or --pin-file, not both");
    if (a->machine_store && !a->key_store) return "--machine-store goes with --key-store";
    return NULL;
}

// A secret from an environment variable or a file (one closing line break dropped); never from the
// command line. RP_EXIT_OK, or the exit code after a diagnostic.
static int read_secret(proven_allocator_t heap, const char *env, const char *file, const char *what, uint8_t **out, size_t *len) {
    *out = NULL;
    *len = 0;
    if (env) {
        char *v = rp_pal_getenv(heap, env);
        if (v == NULL) {
            rp_diag_error(RP_DIAG_SIGN, "{} {}: the variable is not set", proven_arg_cstr(what), proven_arg_cstr(env));
            return RP_EXIT_USAGE;
        }
        *out = (uint8_t *)v;
        *len = strlen(v);
    } else if (file) {
        if (rp_pal_read_file(heap, file, 4096, out, len) != PROVEN_OK) {
            rp_diag_error(RP_DIAG_INPUT, "cannot read the {} file '{}'", proven_arg_cstr(what), proven_arg_cstr(file));
            return RP_EXIT_IO;
        }
        if (*len && (*out)[*len - 1] == '\n') --*len;
        if (*len && (*out)[*len - 1] == '\r') --*len;
    }
    return RP_EXIT_OK;
}

// A key in a token (--pkcs11) or the Windows store (--key-store), and --cert.
static int load_external(proven_allocator_t heap, const rp_sign_args_t *a, rp_keyfile_t *kf) {
    const char *why = NULL;
    proven_err_t err;
    if (a->pkcs11) {
        uint8_t *pin = NULL;
        size_t pin_len = 0;
        int rc = read_secret(heap, a->pin_env, a->pin_file, a->pin_env ? "--pin-env" : "--pin-file", &pin, &pin_len);
        if (rc != RP_EXIT_OK) return rc;
        err = rp_pkcs11_open(heap, a->pkcs11, a->token_label, a->key_label, pin, pin_len, kf, &why);
        if (pin) {
            rp_wipe(pin, pin_len);
            rp_mem_free(heap, pin);
        }
    } else {
        err = rp_ncrypt_open(heap, a->key_store, a->machine_store, kf, &why);
    }
    if (err != PROVEN_OK) {
        rp_diag_error(RP_DIAG_SIGN, "{}: {}", proven_arg_cstr(a->pkcs11 ? "PKCS#11 token" : "certificate store"), proven_arg_cstr(why ? why : "cannot use the key"));
        return err == PROVEN_ERR_NOMEM ? RP_EXIT_IO : err == PROVEN_ERR_UNSUPPORTED ? RP_EXIT_USAGE : RP_EXIT_SIGN;
    }
    if (kf->cert_count == 0 && a->cert == NULL) {
        rp_diag_error(RP_DIAG_SIGN, "PKCS#11 token: the token holds no certificate with the key's CKA_ID (give it with --cert)");
        rp_keyfile_free(kf);
        return RP_EXIT_SIGN;
    }
    if (a->cert) {
        uint8_t *data = NULL;
        size_t len = 0;
        if (rp_pal_read_file(heap, a->cert, MAX_KEY, &data, &len) != PROVEN_OK) {
            rp_diag_error(RP_DIAG_INPUT, "cannot read the certificate file '{}'", proven_arg_cstr(a->cert));
            rp_keyfile_free(kf);
            return RP_EXIT_IO;
        }
        err = rp_keyfile_add_certs(kf, data, len, &why);
        rp_mem_free(heap, data);
        if (err != PROVEN_OK) {
            rp_diag_error(RP_DIAG_SIGN, "certificate file '{}': {}", proven_arg_cstr(a->cert), proven_arg_cstr(why ? why : "unreadable"));
            rp_keyfile_free(kf);
            return RP_EXIT_SIGN;
        }
    }
    rp_cert_t c;                        // an EC key's curve, from its certificate
    if (kf->ec && kf->cert_count && rp_cert_parse(kf->certs[kf->ext_leaf], kf->cert_len[kf->ext_leaf], &c, NULL) && c.ec_curve >= 0) {
        kf->ec_curve = c.ec_curve;
    }
    return RP_EXIT_OK;
}

// Loads --key (with its password) and --cert into kf. The exit code, or RP_EXIT_OK.
static int load_key(proven_allocator_t heap, const char *key, const char *cert, const char *pass_env, const char *pass_file,
                    rp_keyfile_t *kf) {
    uint8_t *pass = NULL;
    size_t pass_len = 0;
    if (pass_env) {
        char *v = rp_pal_getenv(heap, pass_env);
        if (v == NULL) {
            rp_diag_error(RP_DIAG_SIGN, "--pass-env {}: the variable is not set", proven_arg_cstr(pass_env));
            return RP_EXIT_USAGE;
        }
        pass = (uint8_t *)v;
        pass_len = strlen(v);
    } else if (pass_file) {
        if (rp_pal_read_file(heap, pass_file, 4096, &pass, &pass_len) != PROVEN_OK) {
            rp_diag_error(RP_DIAG_INPUT, "cannot read the password file '{}'", proven_arg_cstr(pass_file));
            return RP_EXIT_IO;
        }
        if (pass_len && pass[pass_len - 1] == '\n') --pass_len;     // one closing line break
        if (pass_len && pass[pass_len - 1] == '\r') --pass_len;
    }
    uint8_t *data = NULL;
    size_t len = 0;
    int rc = RP_EXIT_OK;
    const char *why = NULL;
    if (rp_pal_read_file(heap, key, MAX_KEY, &data, &len) != PROVEN_OK) {
        rp_diag_error(RP_DIAG_INPUT, "cannot read the key file '{}'", proven_arg_cstr(key));
        rc = RP_EXIT_IO;
    } else {
        proven_err_t err = rp_keyfile_load(heap, data, len, pass, pass_len, kf, &why);
        if (err != PROVEN_OK) {
            rp_diag_error(RP_DIAG_SIGN, "key file '{}': {}", proven_arg_cstr(key), proven_arg_cstr(why ? why : "unreadable"));
            rc = err == PROVEN_ERR_PERMISSION ? RP_EXIT_SIGN : err == PROVEN_ERR_NOMEM ? RP_EXIT_IO : RP_EXIT_SIGN;
        }
        rp_wipe(data, len);
        rp_mem_free(heap, data);
    }
    if (pass) {
        rp_wipe(pass, pass_len);
        rp_mem_free(heap, pass);
    }
    if (rc == RP_EXIT_OK && cert) {
        if (rp_pal_read_file(heap, cert, MAX_KEY, &data, &len) != PROVEN_OK) {
            rp_diag_error(RP_DIAG_INPUT, "cannot read the certificate file '{}'", proven_arg_cstr(cert));
            rc = RP_EXIT_IO;
        } else {
            if (rp_keyfile_add_certs(kf, data, len, &why) != PROVEN_OK) {
                rp_diag_error(RP_DIAG_SIGN, "certificate file '{}': {}", proven_arg_cstr(cert), proven_arg_cstr(why ? why : "unreadable"));
                rc = RP_EXIT_SIGN;
            }
            rp_mem_free(heap, data);
        }
        if (rc != RP_EXIT_OK) rp_keyfile_free(kf);
    }
    return rc;
}

// Reads the certificates in `path` into kf (an empty key file with kf->alloc set) and lists them in
// *spans (freed by the caller). The exit code, or RP_EXIT_OK.
static int load_anchors(proven_allocator_t heap, const char *const *paths, size_t n, rp_keyfile_t *kf, rp_der_span_t **spans) {
    *spans = NULL;
    for (size_t i = 0; i < n; ++i) {
        uint8_t *d;
        size_t dn;
        const char *why;
        if (rp_pal_read_file(heap, paths[i], MAX_KEY, &d, &dn) != PROVEN_OK) {
            rp_diag_error(RP_DIAG_INPUT, "cannot read the certificates in '{}'", proven_arg_cstr(paths[i]));
            return RP_EXIT_IO;
        }
        proven_err_t err = rp_keyfile_add_certs(kf, d, dn, &why);
        rp_mem_free(heap, d);
        if (err != PROVEN_OK) {
            rp_diag_error(RP_DIAG_INPUT, "cannot read the certificates in '{}': {}", proven_arg_cstr(paths[i]), proven_arg_cstr(why ? why : "unreadable"));
            return RP_EXIT_IO;
        }
    }
    if (kf->cert_count == 0) return RP_EXIT_OK;
    *spans = rp_mem_alloc(heap, kf->cert_count, sizeof **spans);
    if (*spans == NULL) return RP_EXIT_IO;
    for (size_t i = 0; i < kf->cert_count; ++i) (*spans)[i] = (rp_der_span_t){ kf->certs[i], kf->cert_len[i] };
    return RP_EXIT_OK;
}

static void add_system_root(void *ctx, const uint8_t *data, size_t len) {
    size_t skipped = 0;
    (void)rp_keyfile_add_roots(ctx, data, len, &skipped);
}

// Adds the operating system's roots to kf and remakes *spans. The exit code, or RP_EXIT_OK.
static int load_system_roots(proven_allocator_t heap, rp_keyfile_t *kf, rp_der_span_t **spans) {
    if (rp_pal_system_roots(heap, add_system_root, kf) != PROVEN_OK || kf->cert_count == 0) {
        rp_diag_error(RP_DIAG_INPUT, "--system-roots: the operating system's root certificates cannot be read");
        return RP_EXIT_IO;
    }
    rp_mem_free(heap, *spans);
    *spans = rp_mem_alloc(heap, kf->cert_count, sizeof **spans);
    if (*spans == NULL) return RP_EXIT_IO;
    for (size_t i = 0; i < kf->cert_count; ++i) (*spans)[i] = (rp_der_span_t){ kf->certs[i], kf->cert_len[i] };
    return RP_EXIT_OK;
}

int rp_sign_cert(const rp_sign_args_t *a, uint8_t **der, size_t *len) {
    proven_allocator_t heap = proven_heap_allocator();
    *der = NULL;
    *len = 0;
    const char *problem = key_options_problem(a);
    if (problem) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "{}", proven_arg_cstr(problem));
        return RP_EXIT_USAGE;
    }
    rp_keyfile_t kf;
    int rc = a->key ? load_key(heap, a->key, a->cert, a->pass_env, a->pass_file, &kf) : load_external(heap, a, &kf);
    if (rc != RP_EXIT_OK) return rc;
    int leaf;
    const char *why = NULL;
    if (!rp_sign_check_key(&kf, (int64_t)(proven_time_now() / 1000000000), &leaf, &why)) {
        rp_diag_error(RP_DIAG_SIGN, "{}", proven_arg_cstr(why ? why : "the key cannot sign"));
        rc = RP_EXIT_SIGN;
    } else if ((*der = rp_mem_alloc(heap, kf.cert_len[leaf] + 1, 1)) == NULL) {
        rc = RP_EXIT_IO;
    } else {
        memcpy(*der, kf.certs[leaf], kf.cert_len[leaf]);
        *len = kf.cert_len[leaf];
    }
    rp_keyfile_free(&kf);
    return rc;
}

// A shared Win32 assembly's manifest, to make its signed catalog of (RFC-0031 B9).
typedef struct {
    const char *name;
    int64_t     this_update;
} sxs_t;

static int sign_with(const rp_sign_args_t *a, const char *label, const uint8_t *data, size_t len, const sxs_t *sxs, uint8_t **out,
                     size_t *out_len);

int rp_sign_bytes(const rp_sign_args_t *a, const char *label, const uint8_t *data, size_t len, uint8_t **out, size_t *out_len) {
    return sign_with(a, label, data, len, NULL, out, out_len);
}

int rp_sign_sxs_catalog(const rp_sign_args_t *a, const char *label, const char *manifest_name, const uint8_t *manifest, size_t len,
                        int64_t this_update, uint8_t **out, size_t *out_len) {
    sxs_t x = { manifest_name, this_update };
    return sign_with(a, label, manifest, len, &x, out, out_len);
}

static int sign_with(const rp_sign_args_t *a, const char *label, const uint8_t *data, size_t len, const sxs_t *sxs, uint8_t **out,
                     size_t *out_len) {
    proven_allocator_t heap = proven_heap_allocator();
    bool pe = !sxs && is_pe(data, len), cfb = !sxs && is_cfb(data, len), zip = !sxs && is_zip(data, len), cab = !sxs && is_cab(data, len);
    if (!sxs && !pe && !cfb && !zip && !cab) {
        rp_diag_error(RP_DIAG_SIGN, "'{}' is neither a PE file (.exe, .dll), an MSI package, an MSIX package or bundle nor a cabinet", proven_arg_cstr(label));
        return RP_EXIT_USAGE;
    }
    // Three trusts, never mixed (RFC-0008 T2): the key's own chain, the TSA's (--tsa-trust), and
    // an https TSA's TLS server (--tls-trust, --system-roots).
    rp_keyfile_t tsa_kf = { .alloc = heap }, tls_kf = { .alloc = heap };
    rp_der_span_t *tsa_anchors = NULL, *tls_anchors = NULL;
    int rc = RP_EXIT_OK;
    if (a->tsa_trust) rc = load_anchors(heap, &a->tsa_trust, 1, &tsa_kf, &tsa_anchors);
    if (rc == RP_EXIT_OK && a->tls_trust) rc = load_anchors(heap, &a->tls_trust, 1, &tls_kf, &tls_anchors);
    if (rc == RP_EXIT_OK && a->system_roots) rc = load_system_roots(heap, &tls_kf, &tls_anchors);
    rp_keyfile_t kf;
    const char *problem = key_options_problem(a);
    if (rc == RP_EXIT_OK && problem) {
        rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "{}", proven_arg_cstr(problem));
        rc = RP_EXIT_USAGE;
    }
    if (rc == RP_EXIT_OK) rc = a->key ? load_key(heap, a->key, a->cert, a->pass_env, a->pass_file, &kf) : load_external(heap, a, &kf);
    if (rc != RP_EXIT_OK) {
        rp_mem_free(heap, tsa_anchors);
        rp_mem_free(heap, tls_anchors);
        rp_keyfile_free(&tsa_kf);
        rp_keyfile_free(&tls_kf);
        return rc;
    }
    const char *why = NULL;
    bool external = false;
    int64_t now = (int64_t)(proven_time_now() / 1000000000);
    rp_tsa_t tsa = { .url = a->timestamp, .proxy = a->proxy, .anchors = tsa_anchors, .anchor_count = tsa_kf.cert_count, .tls_anchors = tls_anchors,
                     .tls_anchor_count = tls_kf.cert_count };
    rp_timestamper_t stamper = { rp_tsa_stamp, &tsa };
    const rp_timestamper_t *ts = a->timestamp ? &stamper : NULL;
    proven_err_t err = sxs   ? rp_sxs_catalog(heap, sxs->name, data, len, sxs->this_update ? sxs->this_update : now, &kf, now, ts, out, out_len, &why)
                       : pe  ? rp_pe_sign(heap, data, len, &kf, now, ts, out, out_len, &why)
                       : zip ? rp_msix_sign(heap, data, len, &kf, now, ts, out, out_len, &why)
                       : cab ? rp_cab_sign(heap, data, len, &kf, now, ts, out, out_len, &why)
                             : rp_msi_sign(heap, data, len, &kf, now, ts, a->allow_unsigned_cabs || a->cabs_signed, &external, out, out_len, &why);
    rp_keyfile_free(&kf);
    rp_mem_free(heap, tsa_anchors);
    rp_mem_free(heap, tls_anchors);
    rp_keyfile_free(&tsa_kf);
    rp_keyfile_free(&tls_kf);
    if (err != PROVEN_OK) {
        // A timestamp failure fails the signing (RFC-0008 1.4): the server, its answer, or its time.
        if (a->timestamp && (tsa.failed || tsa.gen_time)) {
            rp_diag_error(RP_DIAG_SIGN, "'{}': timestamp from {}: {}", proven_arg_cstr(label), proven_arg_cstr(a->timestamp), proven_arg_cstr(why ? why : "failed"));
            return RP_EXIT_NET;
        }
        rp_diag_error(RP_DIAG_SIGN, "'{}': {}", proven_arg_cstr(label), proven_arg_cstr(why ? why : "cannot sign"));
        return err == PROVEN_ERR_NOMEM ? RP_EXIT_IO : RP_EXIT_SIGN;
    }
    if (external && !a->cabs_signed) rp_diag_warning(RP_DIAG_SIGN, "'{}': its external cabinets are not covered by the signature (--allow-unsigned-cabs)", proven_arg_cstr(label));
    // Once a run: build --key signs each external cabinet and then the .msi with the same options.
    static bool told_timestamp;
    if (!a->timestamp && !told_timestamp) {
        told_timestamp = true;
        rp_diag_warning(RP_DIAG_SIGN, "'{}': no --timestamp: the signature stops being valid when the certificate expires", proven_arg_cstr(a->output ? a->output : label));
    }
    return RP_EXIT_OK;
}

int rp_cmd_sign(int argc, char **argv) {
    rp_sign_args_t a = { 0 };
    const char *file = NULL, *out = NULL;
    for (int i = 2; i < argc; ++i) {
        const char *arg = argv[i], *next = i + 1 < argc ? argv[i + 1] : NULL;
        int used = rp_sign_key_option(&a, arg, next);
        if (used) {
            i += used - 1;
            continue;
        }
        if (strcmp(arg, "--pin") == 0 || strncmp(arg, "--pin=", 6) == 0) {
            rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "a PIN is never taken on the command line (others can see it); use --pin-env or --pin-file");
            return RP_EXIT_USAGE;
        }
        const char **slot = strcmp(arg, "--timestamp") == 0 ? &a.timestamp : strcmp(arg, "--tsa-trust") == 0 ? &a.tsa_trust
                          : strcmp(arg, "--tls-trust") == 0 ? &a.tls_trust : strcmp(arg, "--proxy") == 0 ? &a.proxy
                          : strcmp(arg, "-o") == 0 ? &out : NULL;
        if (slot && next) {
            *slot = next;
            ++i;
        } else if (strcmp(arg, "--allow-unsigned-cabs") == 0) {
            a.allow_unsigned_cabs = true;
        } else if (strcmp(arg, "--system-roots") == 0) {
            a.system_roots = true;
        } else if (strcmp(arg, "--pass") == 0 || strncmp(arg, "--pass=", 7) == 0) {
            rp_diag_error(RP_DIAG_EXTRA_ARGUMENT, "a password is never taken on the command line (others can see it); use --pass-env or --pass-file");
            return RP_EXIT_USAGE;
        } else if (arg[0] == '-' || file) {
            file = NULL;
            break;
        } else {
            file = arg;
        }
    }
    if (file == NULL || !rp_sign_wanted(&a) || (a.pass_env && a.pass_file) || ((a.tsa_trust || a.tls_trust || a.system_roots || a.proxy) && !a.timestamp)) {
        (void)rp_cli_usage_error("sign");
        return RP_EXIT_USAGE;
    }
    proven_allocator_t heap = proven_heap_allocator();
    uint8_t *data = NULL, *signed_data = NULL;
    size_t len = 0, signed_len = 0;
    if (rp_pal_read_file(heap, file, MAX_INPUT, &data, &len) != PROVEN_OK) {
        rp_diag_error(RP_DIAG_INPUT, "cannot read '{}'", proven_arg_cstr(file));
        return RP_EXIT_IO;
    }
    int rc = rp_sign_bytes(&a, file, data, len, &signed_data, &signed_len);
    rp_mem_free(heap, data);
    if (rc != RP_EXIT_OK) return rc;
    // Written in one step: the original stays as it was if anything fails (RFC-0001 7.1).
    const char *target = out ? out : file;
    proven_err_t err = rp_pal_write_file_atomic(heap, target, signed_data, signed_len);
    rp_mem_free(heap, signed_data);
    if (err != PROVEN_OK) {
        rp_diag_error(RP_DIAG_OUTPUT, "cannot write '{}'", proven_arg_cstr(target));
        return RP_EXIT_IO;
    }
    char line[1200];
    rp_lang_format(line, sizeof line, "signed {}\n", proven_arg_cstr(target));
    return rp_pal_puts(RP_OUT_STDOUT, line) == PROVEN_OK ? RP_EXIT_OK : RP_EXIT_IO;
}

// "2026-09-27T07:44:31Z" from seconds since 1970 (days to civil date, proleptic Gregorian).
void rp_iso_time(int64_t t, char out[64]) {
    int64_t days = t / 86400, secs = t % 86400;
    if (secs < 0) {
        secs += 86400;
        --days;
    }
    int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097, doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153, d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9, y = yoe + era * 400 + (m <= 2);
    (void)proven_fmt_to(out, 64, "{:04}-{:02}-{:02}T{:02}:{:02}:{:02}Z", proven_arg_i64((long long)y), proven_arg_i64((long long)m), proven_arg_i64((long long)d), proven_arg_i64((long long)(secs / 3600)), proven_arg_i64((long long)(secs / 60 % 60)), proven_arg_i64((long long)(secs % 60)));
}

// The time the checks use: now, or RUBRAPACK_TEST_NOW (seconds since 1970) - a test hook, so the
// test harness can check an expired certificate without touching a clock (RFC-0001 12.7).
static int64_t check_time(proven_allocator_t heap) {
    char *v = rp_pal_getenv(heap, "RUBRAPACK_TEST_NOW");
    int64_t t = (int64_t)(proven_time_now() / 1000000000);
    if (v) {
        const char *end = v;
        int64_t n = 0;
        if (rp_read_i64(v, &end, &n) && *end == '\0') t = n;
        rp_mem_free(heap, v);
    }
    return t;
}

int rp_cmd_verify(int argc, char **argv) {
    const char *file = NULL;
    const char *trust[8], *tsa_trust[8];
    size_t ntrust = 0, ntsa = 0;
    bool system_roots = false;
    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--trust") == 0 && i + 1 < argc && ntrust < 8) {
            trust[ntrust++] = argv[++i];
        } else if (strcmp(argv[i], "--tsa-trust") == 0 && i + 1 < argc && ntsa < 8) {
            tsa_trust[ntsa++] = argv[++i];
        } else if (strcmp(argv[i], "--system-roots") == 0) {
            system_roots = true;
        } else if (argv[i][0] == '-' || file) {
            file = NULL;
            break;
        } else {
            file = argv[i];
        }
    }
    if (file == NULL) {
        (void)rp_cli_usage_error("verify");
        return RP_EXIT_USAGE;
    }
    proven_allocator_t heap = proven_heap_allocator();
    rp_keyfile_t anchors = { .alloc = heap }, tsa_anchors = { .alloc = heap };
    rp_der_span_t *a = NULL, *ta = NULL;
    uint8_t *data = NULL, *sig = NULL;
    size_t len = 0;
    int rc = load_anchors(heap, trust, ntrust, &anchors, &a);
    if (rc == RP_EXIT_OK && system_roots) rc = load_system_roots(heap, &anchors, &a);      // for the signer's chain only
    if (rc == RP_EXIT_OK) rc = load_anchors(heap, tsa_trust, ntsa, &tsa_anchors, &ta);
    if (rc != RP_EXIT_OK) goto done;
    if (rp_pal_read_file(heap, file, MAX_INPUT, &data, &len) != PROVEN_OK) {
        rp_diag_error(RP_DIAG_INPUT, "cannot read '{}'", proven_arg_cstr(file));
        rc = RP_EXIT_IO;
        goto done;
    }
    if (!is_pe(data, len) && !is_cfb(data, len) && !is_zip(data, len) && !is_cab(data, len)) {
        rp_diag_error(RP_DIAG_VERIFY, "'{}' is neither a PE file, an MSI package, an MSIX package or bundle nor a cabinet", proven_arg_cstr(file));
        rc = RP_EXIT_USAGE;
        goto done;
    }
    rp_authenticode_check_t r;
    const char *why = NULL;
    if (is_pe(data, len)) rp_pe_verify(data, len, &r, &why);
    else if (is_zip(data, len)) rp_msix_verify(heap, data, len, &r, &sig, &why);
    else if (is_cab(data, len)) rp_cab_verify(data, len, &r, &why);
    else rp_msi_verify(heap, data, len, &r, &sig, &why);
    int64_t now = check_time(heap);

    // The timestamp: its genTime replaces `now` for the signer's chain only when the TSA's own
    // chain is trusted through --tsa-trust (RFC-0001 12.6; RFC-0008 T2: --trust does not count).
    char ts_line[512], when[64];
    const char *ts_why = NULL;
    bool ts_ok = true;
    int64_t at = now;
    if (!r.parsed) {
        (void)proven_fmt_to(ts_line, sizeof ts_line, "-");
    } else if (r.ts_bad) {
        ts_ok = false;
        ts_why = TR_N("the unsigned attributes are malformed or hold more than one timestamp");
        rp_lang_format(ts_line, sizeof ts_line, "invalid - {}", proven_arg_cstr(ts_why));
    } else if (r.ts_legacy) {
        ts_ok = false;
        ts_why = TR_N("an old-style Authenticode timestamp (PKCS#9 counterSignature), which rubrapack does not check");
        rp_lang_format(ts_line, sizeof ts_line, "unsupported - {}", proven_arg_cstr(ts_why));
    } else if (r.ts_token.n == 0) {
        (void)proven_fmt_to(ts_line, sizeof ts_line, "{}", proven_arg_cstr(TR("not-present")));
    } else {
        rp_tsp_token_t t;
        if (!rp_tsp_token(r.ts_token.p, r.ts_token.n, r.sig.p, r.sig.n, NULL, &t, &ts_why)) {
            ts_ok = false;
            rp_lang_format(ts_line, sizeof ts_line, "invalid - {}", proven_arg_cstr(ts_why));
        } else {
            rp_iso_time(t.gen_time, when);
            if (ntsa == 0) {
                rp_lang_format(ts_line, sizeof ts_line, "{}, TSA not-checked (give --tsa-trust)", proven_arg_cstr(when));
            } else if (rp_chain_trusted_for(t.tsa_cert, t.certs, ta, tsa_anchors.cert_count, t.gen_time, RP_PURPOSE_TIMESTAMP, &ts_why)) {
                rp_lang_format(ts_line, sizeof ts_line, "{}, TSA trusted", proven_arg_cstr(when));
                at = t.gen_time;
            } else {
                ts_ok = false;
                rp_lang_format(ts_line, sizeof ts_line, "{}, TSA untrusted - {}", proven_arg_cstr(when), proven_arg_cstr(ts_why));
            }
        }
    }

    const char *chain = TR_N("not-checked (give --trust or --system-roots)");
    const char *chain_why = NULL;
    bool trusted = false;
    size_t nanchors = anchors.cert_count;
    if (r.parsed && nanchors) {
        trusted = rp_chain_trusted(r.signer_cert, r.certs, a, anchors.cert_count, at, &chain_why);
        chain = trusted ? TR_N("trusted") : TR_N("untrusted");
    }
    char out[2048];
    rp_lang_format(out, sizeof out,
             "{}\n  structure:  {}\n  digest:     {}\n  signature:  {}\n  chain:      {}{}{}\n  revocation: not-checked\n  timestamp:  {}\n",
             proven_arg_cstr(file), proven_arg_cstr(r.parsed ? "ok" : TR("invalid")), proven_arg_cstr(r.parsed ? (r.digest_ok ? "ok" : TR("mismatch")) : "-"),
             proven_arg_cstr(r.parsed ? (r.attrs_ok && r.signature_ok ? "ok" : TR("invalid")) : "-"), proven_arg_cstr(rp_tr(chain)), proven_arg_cstr(chain_why ? " - " : ""), proven_arg_cstr(chain_why ? rp_tr(chain_why) : ""),
             proven_arg_cstr(ts_line));
    bool sig_ok = r.parsed && r.digest_ok && r.attrs_ok && r.signature_ok;
    bool ok = sig_ok && ts_ok && trusted;
    if (!ok) {
        const char *reason = !sig_ok ? (why ? why : TR("the signature does not verify"))
                           : !ts_ok ? ts_why
                           : nanchors ? (chain_why ? chain_why : TR("untrusted")) : TR("no --trust given: the signature verifies but nothing says whom to trust");
        rp_diag_error(RP_DIAG_VERIFY, "'{}': {}{}", proven_arg_cstr(file), proven_arg_cstr(!sig_ok || ts_ok ? "" : TR("timestamp: ")), proven_arg_cstr(reason));
    }
    rc = rp_diag_write_shown(0, out, strlen(out)) ? RP_EXIT_OK : RP_EXIT_IO;     // names from certificates in it
    if (!ok) rc = RP_EXIT_SIGN;
done:
    rp_mem_free(heap, sig);
    rp_mem_free(heap, data);
    rp_mem_free(heap, a);
    rp_mem_free(heap, ta);
    rp_keyfile_free(&anchors);
    rp_keyfile_free(&tsa_anchors);
    return rc;
}
