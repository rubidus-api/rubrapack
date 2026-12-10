// src/net/http.c - HTTP/1.1 POST for timestamp servers (include/rubrapack/net.h; RFC 9110, RFC 9112).

#include "rubrapack/mem.h"
#include "rubrapack/lang.h"
#include "rubrapack/net.h"
#include "rubrapack/pal.h"
#include "rubrapack/str.h"
#include "rubrapack/tls.h"
#include "rubrapack/version.h"

#include "proven/time.h"

#include <stdio.h>
#include <string.h>

enum { MAX_HEAD = 65536, DEFAULT_BODY = 4 << 20, CONNECT_MS = 10000, TOTAL_MS = 60000, MAX_REDIRECTS = 3, RETRIES = 2 };

static bool host_char(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == ':';
}

bool rp_url_parse(const char *url, bool *https, char *host, size_t host_cap, uint16_t *port, char *path, size_t path_cap) {
    const char *p;
    if (strncmp(url, "http://", 7) == 0) {
        *https = false;
        p = url + 7;
        *port = 80;
    } else if (strncmp(url, "https://", 8) == 0) {
        *https = true;
        p = url + 8;
        *port = 443;
    } else {
        return false;
    }
    const char *end = p + strcspn(p, "/?#");
    if (memchr(p, '@', (size_t)(end - p))) return false;        // no user information in a URL
    const char *h = p, *he;
    const char *portp = NULL;
    if (*p == '[') {                                            // IPv6 literal
        h = p + 1;
        he = memchr(h, ']', (size_t)(end - h));
        if (he == NULL) return false;
        if (he + 1 < end) {
            if (he[1] != ':') return false;
            portp = he + 2;
        }
    } else {
        he = memchr(p, ':', (size_t)(end - p));
        if (he) portp = he + 1;
        else he = end;
    }
    size_t hl = (size_t)(he - h);
    if (hl == 0 || hl >= host_cap) return false;
    for (size_t i = 0; i < hl; ++i) {
        if (!host_char(h[i])) return false;
    }
    memcpy(host, h, hl);
    host[hl] = 0;
    if (portp) {
        unsigned v = 0;
        if (portp >= end) return false;
        for (const char *q = portp; q < end; ++q) {
            if (*q < '0' || *q > '9' || (v = v * 10 + (unsigned)(*q - '0')) > 65535) return false;
        }
        if (v == 0) return false;
        *port = (uint16_t)v;
    }
    const char *rest = end;
    if (*rest == '#') rest = "";
    size_t rl = strcspn(rest, "#");
    if (rl + 2 > path_cap) return false;
    if (rl == 0 || rest[0] != '/') {
        path[0] = '/';
        memcpy(path + 1, rest, rl);
        path[rl + 1] = 0;
    } else {
        memcpy(path, rest, rl);
        path[rl] = 0;
    }
    for (const char *q = path; *q; ++q) {
        if ((unsigned char)*q <= 0x20 || (unsigned char)*q >= 0x7F) return false;     // no spaces or raw bytes
    }
    return true;
}

typedef struct {
    rp_sock_t  *sock;
    rp_tls_t   *tls;                // https: the TLS client between the socket and HTTP
    const char *tls_why;            // what the TLS client said when it failed
    uint8_t     buf[16384];         // bytes for HTTP (decrypted for https)
    size_t      pos, len;
    uint8_t     raw[16384];         // https: bytes from the socket
    int64_t     deadline;
} conn_t;

static int left_ms(const conn_t *c) { return (int)(c->deadline - rp_pal_now_ms()); }

// Sends what the TLS client has queued.
static proven_err_t flush(conn_t *c) {
    const uint8_t *p;
    size_t n = rp_tls_pending(c->tls, &p);
    if (n == 0) return PROVEN_OK;
    proven_err_t err = rp_pal_tcp_send(c->sock, p, n, left_ms(c));
    if (err == PROVEN_OK) rp_tls_sent(c->tls, n);
    return err;
}

// Receives from the socket into the TLS client; PROVEN_ERR_PERMISSION when TLS refuses the peer.
static proven_err_t tls_pump(conn_t *c) {
    int left = left_ms(c);
    if (left <= 0) return PROVEN_ERR_AGAIN;
    size_t got = 0;
    proven_err_t err = rp_pal_tcp_recv(c->sock, c->raw, sizeof c->raw, &got, left);
    if (err != PROVEN_OK) return err;
    if (got == 0) return PROVEN_ERR_EOF;
    if (rp_tls_feed(c->tls, c->raw, got, &c->tls_why) != PROVEN_OK) {
        (void)flush(c);                                   // the alert, if the socket still takes it
        return PROVEN_ERR_PERMISSION;
    }
    return flush(c);                                      // a KeyUpdate answer, say
}

static proven_err_t fill(conn_t *c) {
    if (c->tls == NULL) {
        int left = left_ms(c);
        if (left <= 0) return PROVEN_ERR_AGAIN;
        size_t got = 0;
        proven_err_t err = rp_pal_tcp_recv(c->sock, c->buf, sizeof c->buf, &got, left);
        c->pos = 0;
        c->len = got;
        if (err == PROVEN_OK && got == 0) return PROVEN_ERR_EOF;
        return err;
    }
    for (;;) {
        size_t n = rp_tls_read(c->tls, c->buf, sizeof c->buf);
        if (n) {
            c->pos = 0;
            c->len = n;
            return PROVEN_OK;
        }
        if (rp_tls_eof(c->tls)) return PROVEN_ERR_EOF;
        proven_err_t err = tls_pump(c);
        if (err != PROVEN_OK) return err;
    }
}

static proven_err_t conn_send(conn_t *c, const uint8_t *data, size_t len) {
    if (c->tls == NULL) return rp_pal_tcp_send(c->sock, data, len, left_ms(c));
    proven_err_t err = rp_tls_write(c->tls, data, len);
    return err == PROVEN_OK ? flush(c) : err;
}

// The TLS 1.3 handshake on a connected socket.
static proven_err_t tls_start(proven_allocator_t alloc, conn_t *c, const rp_http_req_t *req, const char *host, const char **why) {
    rp_tls_config_t cfg = { host, req->tls_anchors, req->tls_anchor_count, req->tls_now ? req->tls_now : (int64_t)(proven_time_now() / 1000000000) };
    proven_err_t err = rp_tls_new(alloc, &cfg, &c->tls, why);
    while (err == PROVEN_OK && !rp_tls_connected(c->tls)) {
        err = flush(c);
        if (err == PROVEN_OK) err = tls_pump(c);
    }
    if (err == PROVEN_OK) return PROVEN_OK;
    if (c->tls_why) *why = c->tls_why;
    else if (*why == NULL) *why = err == PROVEN_ERR_AGAIN ? "the TLS handshake did not finish in time" : "the server closed the connection during the TLS handshake";
    return err;
}

// One byte, or an error (PROVEN_ERR_EOF at the end of the stream).
static proven_err_t get_byte(conn_t *c, uint8_t *b) {
    if (c->pos == c->len) {
        proven_err_t err = fill(c);
        if (err != PROVEN_OK) return err;
    }
    *b = c->buf[c->pos++];
    return PROVEN_OK;
}

// A line without its CRLF (bare LF accepted), at most cap-1 bytes.
static proven_err_t get_line(conn_t *c, char *line, size_t cap, size_t *total) {
    size_t n = 0;
    for (;;) {
        uint8_t b;
        proven_err_t err = get_byte(c, &b);
        if (err != PROVEN_OK) return err;
        if (++*total > MAX_HEAD) return PROVEN_ERR_OUT_OF_BOUNDS;
        if (b == '\n') break;
        if (n + 1 >= cap) return PROVEN_ERR_OUT_OF_BOUNDS;
        line[n++] = (char)b;
    }
    if (n && line[n - 1] == '\r') --n;
    line[n] = 0;
    return PROVEN_OK;
}

static bool ieq_prefix(const char *s, const char *name) {
    size_t n = strlen(name);
    return rp_ascii_ieq_n(s, name, n) && s[n] == ':';
}

static const char *value_of(const char *line) {
    const char *v = strchr(line, ':') + 1;
    while (*v == ' ' || *v == '\t') ++v;
    return v;
}

typedef struct {
    int    status;
    bool   chunked, has_length, location_long;
    size_t length;
    char   location[2048];
    char   content_type[128];
} head_t;

static proven_err_t read_head(conn_t *c, head_t *h, const char **why) {
    char line[8192];
    size_t total = 0;
    memset(h, 0, sizeof *h);
    proven_err_t err = get_line(c, line, sizeof line, &total);
    if (err != PROVEN_OK) {
        *why = err == PROVEN_ERR_AGAIN ? "the server did not answer in time" : "the server closed the connection without an answer";
        return err;
    }
    if (strncmp(line, "HTTP/1.", 7) != 0 || strlen(line) < 12 || line[8] != ' ' || line[9] < '0' || line[9] > '9' || line[10] < '0' ||
        line[10] > '9' || line[11] < '0' || line[11] > '9') {
        *why = TR_N("the server did not answer with HTTP/1.x");
        return PROVEN_ERR_INVALID_FORMAT;
    }
    h->status = (line[9] - '0') * 100 + (line[10] - '0') * 10 + (line[11] - '0');
    for (;;) {
        err = get_line(c, line, sizeof line, &total);
        if (err != PROVEN_OK) {
            *why = err == PROVEN_ERR_OUT_OF_BOUNDS ? "the response headers are too large" : "the response headers are cut off";
            return err;
        }
        if (line[0] == 0) break;
        if (ieq_prefix(line, "content-length")) {
            const char *v = value_of(line);
            size_t n = 0;
            if (*v == 0) goto bad_length;
            for (; *v >= '0' && *v <= '9'; ++v) {
                if (n > (SIZE_MAX - 9) / 10) goto bad_length;
                n = n * 10 + (size_t)(*v - '0');
            }
            if (*v != 0 && *v != ' ' && *v != '\t') goto bad_length;
            if (h->has_length && h->length != n) goto bad_length;
            h->has_length = true;
            h->length = n;
        } else if (ieq_prefix(line, "transfer-encoding")) {
            const char *v = value_of(line);
            size_t vl = strlen(v);
            while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) --vl;     // optional whitespace after the value
            if (vl != 7 || !rp_ascii_ieq_n(v, "chunked", 7)) {
                *why = TR_N("the response uses a transfer coding other than chunked");
                return PROVEN_ERR_UNSUPPORTED;
            }
            h->chunked = true;
        } else if (ieq_prefix(line, "location")) {
            const char *v = value_of(line);
            size_t vl = strlen(v);
            while (vl && (v[vl - 1] == ' ' || v[vl - 1] == '\t')) --vl;
            if (vl >= sizeof h->location) {
                h->location_long = true;            // refused if the answer is a redirect; never cut
                h->location[0] = 0;
            } else {
                memcpy(h->location, v, vl);
                h->location[vl] = 0;
            }
        } else if (ieq_prefix(line, "content-type")) {
            (void)proven_fmt_to(h->content_type, sizeof h->content_type, "{}", proven_arg_cstr(value_of(line)));
        }
    }
    if (h->chunked && h->has_length) {
        *why = TR_N("the response has both Content-Length and chunked (refused: a smuggling risk)");
        return PROVEN_ERR_INVALID_FORMAT;
    }
    return PROVEN_OK;
bad_length:
    *why = TR_N("the response has a malformed or conflicting Content-Length");
    return PROVEN_ERR_INVALID_FORMAT;
}

static proven_err_t read_n(conn_t *c, uint8_t *out, size_t n) {
    while (n) {
        if (c->pos == c->len) {
            proven_err_t err = fill(c);
            if (err != PROVEN_OK) return err;
        }
        size_t take = c->len - c->pos < n ? c->len - c->pos : n;
        memcpy(out, c->buf + c->pos, take);
        c->pos += take;
        out += take;
        n -= take;
    }
    return PROVEN_OK;
}

// Makes room for `need` bytes of body (at most max): from 4 KiB, doubling, never past max (+1 for
// the end). A response of known length takes exactly that.
static proven_err_t body_room(proven_allocator_t alloc, uint8_t **body, size_t *cap, size_t n, size_t need, size_t max) {
    if (need <= *cap) return PROVEN_OK;
    size_t c = *cap ? *cap : 4096;
    while (c < need) c = c > max / 2 ? max : c * 2;
    if (c > max) c = max;
    uint8_t *nb = rp_mem_alloc(alloc, c + 1, 1);
    if (nb == NULL) return PROVEN_ERR_NOMEM;
    if (n) memcpy(nb, *body, n);
    rp_mem_free(alloc, *body);
    *body = nb;
    *cap = c;
    return PROVEN_OK;
}

static proven_err_t read_body(proven_allocator_t alloc, conn_t *c, const head_t *h, size_t max, uint8_t **out, size_t *len, const char **why) {
    size_t cap = 0, n = 0;
    uint8_t *body = NULL;
    proven_err_t err = PROVEN_OK;
    if (h->has_length) {
        if (h->length > max) {
            *why = TR_N("the response is larger than 4 MiB");
            err = PROVEN_ERR_OUT_OF_BOUNDS;
        } else {
            cap = h->length;
            body = rp_mem_alloc(alloc, cap + 1, 1);
            err = body == NULL ? PROVEN_ERR_NOMEM : read_n(c, body, h->length);
            n = h->length;
        }
    } else if (h->chunked) {
        for (;;) {
            char line[256];
            size_t total = 0, size = 0;
            err = get_line(c, line, sizeof line, &total);
            if (err != PROVEN_OK) break;
            const char *q = line;
            if (*q == 0) {
                err = PROVEN_ERR_INVALID_FORMAT;
                break;
            }
            for (; *q && *q != ';' && *q != ' '; ++q) {
                int d = *q >= '0' && *q <= '9' ? *q - '0' : *q >= 'a' && *q <= 'f' ? *q - 'a' + 10 : *q >= 'A' && *q <= 'F' ? *q - 'A' + 10 : -1;
                if (d < 0 || size > (SIZE_MAX >> 4)) {
                    err = PROVEN_ERR_INVALID_FORMAT;
                    break;
                }
                size = size * 16 + (size_t)d;
            }
            if (err != PROVEN_OK) break;
            if (size == 0) {                        // trailers until an empty line
                do {
                    err = get_line(c, line, sizeof line, &total);
                } while (err == PROVEN_OK && line[0]);
                break;
            }
            if (size > max - n) {
                *why = TR_N("the response is larger than 4 MiB");
                err = PROVEN_ERR_OUT_OF_BOUNDS;
                break;
            }
            err = body_room(alloc, &body, &cap, n, n + size, max);
            if (err == PROVEN_OK) err = read_n(c, body + n, size);
            n += size;
            if (err == PROVEN_OK) err = get_line(c, line, sizeof line, &total);
            if (err == PROVEN_OK && line[0]) err = PROVEN_ERR_INVALID_FORMAT;
            if (err != PROVEN_OK) break;
        }
        if (err == PROVEN_ERR_INVALID_FORMAT && *why == NULL) *why = TR_N("the chunked response is malformed");
    } else {                                        // until the server closes
        for (;;) {
            if (c->pos == c->len) {
                err = fill(c);
                // Over TLS the end is the server's close_notify; a connection that just stops may
                // have been cut (RFC 9112 9.8), and the answer is not taken.
                if (err == PROVEN_ERR_EOF && (c->tls == NULL || rp_tls_eof(c->tls))) {
                    err = PROVEN_OK;
                    break;
                }
                if (err != PROVEN_OK) break;
            }
            size_t take = c->len - c->pos;
            if (take > max - n) {
                *why = TR_N("the response is larger than 4 MiB");
                err = PROVEN_ERR_OUT_OF_BOUNDS;
                break;
            }
            err = body_room(alloc, &body, &cap, n, n + take, max);
            if (err != PROVEN_OK) break;
            memcpy(body + n, c->buf + c->pos, take);
            c->pos += take;
            n += take;
        }
    }
    if (err == PROVEN_OK && body == NULL) {          // an empty body: still a buffer of its own
        body = rp_mem_alloc(alloc, 1, 1);
        if (body == NULL) err = PROVEN_ERR_NOMEM;
    }
    if (err != PROVEN_OK) {
        if (*why == NULL) *why = err == PROVEN_ERR_AGAIN ? "the server did not finish the answer in time" : err == PROVEN_ERR_NOMEM ? "out of memory" : "the answer was cut off";
        rp_mem_free(alloc, body);
        return err;
    }
    *out = body;
    *len = n;
    return PROVEN_OK;
}

// ---- proxies (RFC-0008 T5) --------------------------------------------------------------------

typedef struct {
    bool     on;
    char     host[256];
    uint16_t port;
} proxy_t;

// Whether `host` is in a no_proxy list: comma-separated names, each matching the host itself or
// any name under it ("example.com" and ".example.com" both cover a.example.com), "*" for all.
// Ports in entries are ignored; letters compare without case.
static bool no_proxy_covers(const char *list, const char *host) {
    size_t hl = strlen(host);
    while (*list) {
        while (*list == ',' || *list == ' ') ++list;
        const char *end = list;
        while (*end && *end != ',' && *end != ' ') ++end;
        size_t n = (size_t)(end - list);
        const char *colon = memchr(list, ':', n);
        if (colon && !memchr(colon + 1, ':', (size_t)(end - colon - 1))) n = (size_t)(colon - list);   // name:port (not IPv6)
        if (n && list[0] == '.') ++list, --n;
        if (n == 1 && list[0] == '*') return true;
        bool match = n && n <= hl;
        for (size_t i = 0; match && i < n; ++i) {
            char a = host[hl - n + i], b = list[i];
            if (a >= 'A' && a <= 'Z') a = (char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (char)(b + 32);
            match = a == b;
        }
        if (match && (n == hl || host[hl - n - 1] == '.')) return true;
        list = end;
    }
    return false;
}

// The proxy for a target: --proxy first, else https_proxy/HTTPS_PROXY for https and http_proxy
// for http (not HTTP_PROXY, which a CGI environment could set from a request header), unless
// no_proxy/NO_PROXY names the target.
static proven_err_t choose_proxy(proven_allocator_t alloc, const rp_http_req_t *req, bool https, const char *host, proxy_t *px,
                                 const char **why) {
    memset(px, 0, sizeof *px);
    char *env = NULL;
    const char *url = req->proxy;
    if (url == NULL) {
        const char *names[2] = { https ? "https_proxy" : "http_proxy", https ? "HTTPS_PROXY" : NULL };
        for (int i = 0; i < 2 && env == NULL && names[i]; ++i) env = rp_pal_getenv(alloc, names[i]);
        if (env == NULL || env[0] == 0) {
            if (env) rp_mem_free(alloc, env);
            return PROVEN_OK;
        }
        char *np = rp_pal_getenv(alloc, "no_proxy");
        if (np == NULL) np = rp_pal_getenv(alloc, "NO_PROXY");
        bool skip = np && no_proxy_covers(np, host);
        if (np) rp_mem_free(alloc, np);
        if (skip) {
            rp_mem_free(alloc, env);
            return PROVEN_OK;
        }
        url = env;
    }
    char full[1024];
    (void)proven_fmt_to(full, sizeof full, "{}{}", proven_arg_cstr(strstr(url, "://") ? "" : "http://"), proven_arg_cstr(url));
    bool proxy_https = false;
    char path[256];
    proven_err_t err = PROVEN_OK;
    if (strchr(full, '@')) {
        *why = TR_N("a proxy with a user name or password is not supported");
        err = PROVEN_ERR_UNSUPPORTED;
    } else if (!rp_url_parse(full, &proxy_https, px->host, sizeof px->host, &px->port, path, sizeof path)) {
        *why = TR_N("not a proxy URL rubrapack accepts (http://host:port)");
        err = PROVEN_ERR_INVALID_ARG;
    } else if (proxy_https) {
        *why = TR_N("an https:// proxy is not supported; give an http:// proxy (https servers are reached through CONNECT)");
        err = PROVEN_ERR_UNSUPPORTED;
    } else {
        px->on = true;
    }
    if (env) rp_mem_free(alloc, env);
    return err;
}

// Asks the proxy for a tunnel to host:port (RFC 9110 9.3.6).
static proven_err_t tunnel(conn_t *c, const char *hostport, const char **why) {
    char line[700];
    int n = rp_fmt_n(proven_fmt_to(line, sizeof line, "CONNECT {} HTTP/1.1\r\nHost: {}\r\nUser-Agent: rubrapack/" RUBRAPACK_VERSION_STRING "\r\n\r\n",
                                   proven_arg_cstr(hostport), proven_arg_cstr(hostport)));
    if (n < 0 || (size_t)n >= sizeof line) return PROVEN_ERR_OUT_OF_BOUNDS;
    proven_err_t err = conn_send(c, (const uint8_t *)line, (size_t)n);
    head_t h;
    if (err == PROVEN_OK) err = read_head(c, &h, why);
    if (err != PROVEN_OK) {
        if (*why == NULL) *why = TR_N("the proxy did not answer the tunnel request");
        return err;
    }
    if (h.status == 407) {
        *why = TR_N("the proxy asks for a password (407), which rubrapack does not support");
        return PROVEN_ERR_PERMISSION;
    }
    if (h.status < 200 || h.status > 299) {
        static char msg[80];
        (void)proven_fmt_to(msg, sizeof msg, "the proxy refused the tunnel (HTTP status {})", proven_arg_i32(h.status));
        *why = msg;
        return PROVEN_ERR_PERMISSION;
    }
    if (c->pos != c->len) {                               // nothing may follow the proxy's answer
        *why = TR_N("the proxy sent data after its answer to CONNECT");
        return PROVEN_ERR_INVALID_FORMAT;
    }
    return PROVEN_OK;
}

// One exchange with one server: connect (to the proxy, when there is one), send, read. *head gets
// the status and headers.
static proven_err_t exchange(proven_allocator_t alloc, const rp_http_req_t *req, const proxy_t *px, bool https, const char *host, uint16_t port,
                             const char *path, int64_t deadline, head_t *head, uint8_t **body, size_t *blen, const char **why) {
    conn_t *c = rp_mem_alloc(alloc, 1, sizeof *c);
    if (c == NULL) return PROVEN_ERR_NOMEM;
    memset(c, 0, sizeof *c);
    c->deadline = deadline;
    int left = (int)(deadline - rp_pal_now_ms());
    proven_err_t err = rp_pal_tcp_connect(alloc, px->on ? px->host : host, px->on ? px->port : port, left < CONNECT_MS ? left : CONNECT_MS, &c->sock);
    if (err != PROVEN_OK) {
        *why = px->on ? (err == PROVEN_ERR_NOT_FOUND ? "the proxy's name does not resolve" : err == PROVEN_ERR_AGAIN ? "the proxy did not accept the connection in time"
                                                                                                                  : "the proxy refused the connection")
                      : (err == PROVEN_ERR_NOT_FOUND ? "the server name does not resolve" : err == PROVEN_ERR_AGAIN ? "the server did not accept the connection in time"
                                                                                                                 : "the server refused the connection");
        rp_mem_free(alloc, c);
        return err;
    }
    char head_text[4096], hostport[300], target[2600];
    bool v6 = strchr(host, ':') != NULL;
    if (port == (https ? 443 : 80)) (void)proven_fmt_to(hostport, sizeof hostport, "{}{}{}", proven_arg_cstr(v6 ? "[" : ""), proven_arg_cstr(host), proven_arg_cstr(v6 ? "]" : ""));
    else (void)proven_fmt_to(hostport, sizeof hostport, "{}{}{}:{}", proven_arg_cstr(v6 ? "[" : ""), proven_arg_cstr(host), proven_arg_cstr(v6 ? "]" : ""), proven_arg_u32((unsigned)port));
    if (px->on && https) {
        char hp[300];                                     // CONNECT always names the port
        (void)proven_fmt_to(hp, sizeof hp, "{}{}{}:{}", proven_arg_cstr(v6 ? "[" : ""), proven_arg_cstr(host), proven_arg_cstr(v6 ? "]" : ""), proven_arg_u32((unsigned)port));
        err = tunnel(c, hp, why);
    }
    if (err == PROVEN_OK && https) err = tls_start(alloc, c, req, host, why);
    // Through a proxy, plain http asks for the absolute URL (RFC 9112 3.2.2).
    (void)proven_fmt_to(target, sizeof target, "{}{}{}", proven_arg_cstr(px->on && !https ? "http://" : ""), proven_arg_cstr(px->on && !https ? hostport : ""), proven_arg_cstr(path));
    int hn = rp_fmt_n(proven_fmt_to(head_text, sizeof head_text,
                                    "POST {} HTTP/1.1\r\nHost: {}\r\nUser-Agent: rubrapack/" RUBRAPACK_VERSION_STRING "\r\n"
                                    "Content-Type: {}\r\n{}{}{}Content-Length: {}\r\nConnection: close\r\n\r\n",
                                    proven_arg_cstr(target), proven_arg_cstr(hostport), proven_arg_cstr(req->content_type),
                                    proven_arg_cstr(req->accept ? "Accept: " : ""), proven_arg_cstr(req->accept ? req->accept : ""),
                                    proven_arg_cstr(req->accept ? "\r\n" : ""), proven_arg_u64(req->len)));
    if (err == PROVEN_OK && (hn < 0 || (size_t)hn >= sizeof head_text)) err = PROVEN_ERR_OUT_OF_BOUNDS;
    if (err == PROVEN_OK) err = conn_send(c, (const uint8_t *)head_text, (size_t)hn);
    if (err == PROVEN_OK) err = conn_send(c, req->body, req->len);
    if (err != PROVEN_OK && *why == NULL) *why = TR_N("the request could not be sent");
    if (err == PROVEN_OK) err = read_head(c, head, why);
    if (err == PROVEN_OK) err = read_body(alloc, c, head, req->max_body ? req->max_body : DEFAULT_BODY, body, blen, why);
    if (c->tls_why && err != PROVEN_OK) *why = c->tls_why;        // TLS said what really went wrong
    if (c->tls) {
        rp_tls_close(c->tls);
        (void)flush(c);
        rp_tls_free(c->tls);
    }
    rp_pal_tcp_close(c->sock);
    rp_mem_free(alloc, c);
    return err;
}

// RFC 3986 5.2.4: removes "." and ".." segments from a path (in place; the path starts with '/').
static void remove_dots(char *p) {
    char *in = p, *out = p;
    while (*in) {
        if (strncmp(in, "/./", 3) == 0) {
            in += 2;
        } else if (strcmp(in, "/.") == 0) {
            in[1] = 0;
        } else if (strncmp(in, "/../", 4) == 0 || strcmp(in, "/..") == 0) {
            in += 3;
            if (*in == 0) *--in = '/';             // "/.." ends as "/"
            while (out > p && *--out != '/') {}
        } else {
            do {
                *out++ = *in++;
            } while (*in && *in != '/');
        }
    }
    *out = 0;
}

// Whether a reference starts with a scheme ("name:" before any '/', '?' or '#').
static bool has_scheme(const char *r) {
    const char *q = r;
    if (!((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z'))) return false;
    while ((*q >= 'a' && *q <= 'z') || (*q >= 'A' && *q <= 'Z') || (*q >= '0' && *q <= '9') || *q == '+' || *q == '-' || *q == '.') ++q;
    return *q == ':';
}

// The URL a redirect's Location names, resolved against the request (RFC 3986 5.2): an absolute
// URL as it is, "//host/path" on the same scheme, "/path" on the same server, anything else
// relative to the request's path. False when the result does not fit `cap`.
static bool redirect_target(bool https, const char *host, uint16_t port, const char *path, const char *loc, char *url, size_t cap) {
    char base[512];
    const char *scheme = https ? "https" : "http";
    if (has_scheme(loc)) return rp_fmt_n(proven_fmt_to(url, cap, "{}", proven_arg_cstr(loc))) >= 0 && strlen(loc) < cap;
    if (loc[0] == '/' && loc[1] == '/') {
        return rp_fmt_n(proven_fmt_to(url, cap, "{}:{}", proven_arg_cstr(scheme), proven_arg_cstr(loc))) >= 0 && strlen(scheme) + 1 + strlen(loc) < cap;
    }
    (void)proven_fmt_to(base, sizeof base, "{}://{}{}{}:{}", proven_arg_cstr(scheme), proven_arg_cstr(strchr(host, ':') ? "[" : ""), proven_arg_cstr(host),
                        proven_arg_cstr(strchr(host, ':') ? "]" : ""), proven_arg_u32((unsigned)port));
    char merged[2048];
    if (loc[0] == '/') {
        if (strlen(loc) >= sizeof merged) return false;
        memcpy(merged, loc, strlen(loc) + 1);
    } else {
        // The request's path without its query, up to and with its last '/'.
        size_t dir = strcspn(path, "?#");
        while (dir > 0 && path[dir - 1] != '/') --dir;
        if (dir == 0) merged[dir++] = '/';
        else memcpy(merged, path, dir);
        if (dir + strlen(loc) >= sizeof merged) return false;
        memcpy(merged + dir, loc, strlen(loc) + 1);
    }
    // Dots only in the path part, not in a query.
    size_t q = strcspn(merged, "?#");
    char tail[2048];
    memcpy(tail, merged + q, strlen(merged + q) + 1);
    merged[q] = 0;
    remove_dots(merged);
    if (strlen(base) + strlen(merged) + strlen(tail) >= cap) return false;
    (void)proven_fmt_to(url, cap, "{}{}{}", proven_arg_cstr(base), proven_arg_cstr(merged), proven_arg_cstr(tail));
    return true;
}

proven_err_t rp_http_post(proven_allocator_t alloc, const rp_http_req_t *req, rp_http_resp_t *resp, const char **why) {
    memset(resp, 0, sizeof *resp);
    *why = NULL;
    int64_t deadline = rp_pal_now_ms() + (req->total_ms ? req->total_ms : TOTAL_MS);
    char url[2048];
    (void)proven_fmt_to(url, sizeof url, "{}", proven_arg_cstr(req->url));
    bool was_https = false;
    for (int redirects = 0;; ++redirects) {
        bool https;
        char host[256], path[2048];
        uint16_t port;
        if (!rp_url_parse(url, &https, host, sizeof host, &port, path, sizeof path)) {
            *why = TR_N("not an http:// or https:// URL rubrapack accepts");
            return PROVEN_ERR_INVALID_ARG;
        }
        if (was_https && !https) {
            *why = TR_N("the server redirected from https to http (refused)");
            return PROVEN_ERR_PERMISSION;
        }
        was_https = https;
        if (https && req->tls_anchor_count == 0) {
            *why = TR_N("an https server needs --tls-trust <certificates> or --system-roots to check it against");
            return PROVEN_ERR_PERMISSION;
        }
        proxy_t px;
        proven_err_t err = choose_proxy(alloc, req, https, host, &px, why);
        if (err != PROVEN_OK) return err;
        head_t head;
        uint8_t *body = NULL;
        size_t blen = 0;
        for (int attempt = 0; attempt <= RETRIES; ++attempt) {
            *why = NULL;
            err = exchange(alloc, req, &px, https, host, port, path, deadline, &head, &body, &blen, why);
            bool again = (err == PROVEN_ERR_AGAIN || err == PROVEN_ERR_IO || err == PROVEN_ERR_EOF || (err == PROVEN_OK && head.status >= 500)) &&
                         rp_pal_now_ms() < deadline;
            if (!again || attempt == RETRIES) break;
            if (err == PROVEN_OK) rp_mem_free(alloc, body);
        }
        if (err != PROVEN_OK) return err;
        if (px.on && head.status == 407) {                // a plain request the proxy itself refused
            rp_mem_free(alloc, body);
            *why = TR_N("the proxy asks for a password (407), which rubrapack does not support");
            return PROVEN_ERR_PERMISSION;
        }
        if (head.status == 301 || head.status == 302 || head.status == 307 || head.status == 308) {
            rp_mem_free(alloc, body);
            if (redirects == MAX_REDIRECTS) {
                *why = TR_N("more than 3 redirects");
                return PROVEN_ERR_OUT_OF_BOUNDS;
            }
            if (head.location_long) {
                *why = TR_N("the redirect location is too long");
                return PROVEN_ERR_OUT_OF_BOUNDS;
            }
            if (!redirect_target(https, host, port, path, head.location, url, sizeof url)) {
                *why = TR_N("the redirect location is too long");
                return PROVEN_ERR_OUT_OF_BOUNDS;
            }
            continue;
        }
        resp->status = head.status;
        resp->body = body;
        resp->len = blen;
        (void)proven_fmt_to(resp->content_type, sizeof resp->content_type, "{}", proven_arg_cstr(head.content_type));
        return PROVEN_OK;
    }
}
