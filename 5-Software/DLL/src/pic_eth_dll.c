/*
 * pic_eth_dll.c - PIC_ETH board access DLL, version 1.0.1 (UDP/JSON protocol v1).
 *
 * Plain C, Winsock 2 only, static C runtime (/MT): no third-party runtime is needed. It mirrors
 * tools\pic_eth.py: the same requests, the same seq rule (a retry reuses the seq, so the board answers from its
 * cache instead of executing twice; i2c_xfer is sent once), the same reply matching and the same discovery.
 *
 * Layout:
 *   - JSON: a small strict parser (tokens in an array), a path getter and a writer that escapes strings the way
 *     Python's json.dumps(ensure_ascii=False) does, so requests are byte-identical to the Python tool's.
 *   - Transport: a table of functions (send, recv, drain, from_board, describe, close, destroy). UDP is the only
 *     one today; a USB CDC (serial) transport can be added next to it without touching the protocol code.
 *   - Board: one handle = one transport + timeout/retries + an SRW lock (one request at a time per handle).
 *   - Handles: a table with generation numbers, so a closed handle gives PIC_ETH_ERR_HANDLE, not a crash.
 *
 * Build: build_dll.bat (MSVC, x64 and x86). Exports: pic_eth.def (undecorated __stdcall names).
 */
#define WIN32_LEAN_AND_MEAN
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pic_eth.h"

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

#define DISCOVERY_PORT      30303
#define SIM_DISCOVERY_PORT  30304
#define COMMAND_PORT        5000
#define DEFAULT_TIMEOUT_MS  500
#define DEFAULT_TRIES       3
#define DISCOVER_TIMEOUT_MS 1000
#define MAX_REQUEST         512
#define RECV_SIZE           65536
#define SEQ_MAX             2147483647L
#define MAX_HANDLES         1024
#define MAX_BCAST           16
#define JSON_MAX_DEPTH      64
#define LIMITED_BROADCAST   "255.255.255.255"

/* ============================================================================================ error state */

static __declspec(thread) int tl_code;
static __declspec(thread) char tl_text[PIC_ETH_ERROR_SIZE];

typedef struct board board_t;
static void board_set_error(board_t *b, int code, const char *text);

static int fail(board_t *b, int code, const char *fmt, ...)
{
    char text[PIC_ETH_ERROR_SIZE];
    va_list ap;
    va_start(ap, fmt);
    _vsnprintf(text, sizeof(text) - 1, fmt, ap);
    va_end(ap);
    text[sizeof(text) - 1] = 0;
    tl_code = code;
    strcpy(tl_text, text);
    board_set_error(b, code, text);
    return code;
}

static int succeed(board_t *b)
{
    tl_code = PIC_ETH_OK;
    tl_text[0] = 0;
    board_set_error(b, PIC_ETH_OK, "");
    return PIC_ETH_OK;
}

static void wsa_text(int err, char *out, size_t len)
{
    char msg[256];
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, (DWORD)err, 0, msg,
                             (DWORD)sizeof(msg), NULL);
    while (n > 0 && (msg[n - 1] == '\r' || msg[n - 1] == '\n' || msg[n - 1] == ' ' || msg[n - 1] == '.'))
        msg[--n] = 0;
    if (n == 0)
        _snprintf(out, len - 1, "Winsock error %d", err);
    else
        _snprintf(out, len - 1, "%s (Winsock error %d)", msg, err);
    out[len - 1] = 0;
}

/* Copy text to the caller's buffer. */
static int copy_out(const char *text, size_t len, char *out, int out_len)
{
    if (out == NULL || out_len <= 0)
        return PIC_ETH_OK;               /* caller does not want it */
    if (len + 1 > (size_t)out_len) {
        out[0] = 0;
        return PIC_ETH_ERR_BUFFER;
    }
    memcpy(out, text, len);
    out[len] = 0;
    return PIC_ETH_OK;
}

/* ==================================================================================================== JSON */

enum { JT_OBJECT = 1, JT_ARRAY, JT_STRING, JT_NUMBER, JT_TRUE, JT_FALSE, JT_NULL };

typedef struct {
    unsigned char type;
    int start, end;      /* text span; for strings the escaped content between the quotes */
    int size;            /* objects: number of keys; arrays: number of items */
    int next;            /* index of the first token after this token's subtree */
} jtok;

typedef struct {
    const char *s;
    int len, pos, depth;
    jtok *t;
    int nt, cap;
} jdoc;

static void jdoc_free(jdoc *d)
{
    free(d->t);
    d->t = NULL;
    d->nt = d->cap = 0;
}

static void j_ws(jdoc *d)
{
    while (d->pos < d->len) {
        char c = d->s[d->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
            d->pos++;
        else
            break;
    }
}

static int j_new(jdoc *d, int type, int start)
{
    if (d->nt >= d->cap) {
        int cap = d->cap ? d->cap * 2 : 64;
        jtok *t = (jtok *)realloc(d->t, (size_t)cap * sizeof(jtok));
        if (t == NULL)
            return -1;
        d->t = t;
        d->cap = cap;
    }
    d->t[d->nt].type = (unsigned char)type;
    d->t[d->nt].start = start;
    d->t[d->nt].end = start;
    d->t[d->nt].size = 0;
    d->t[d->nt].next = 0;
    return d->nt++;
}

static int is_hex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static int j_value(jdoc *d);

static int j_string(jdoc *d)
{
    int i = d->pos + 1, idx;
    while (i < d->len) {
        unsigned char c = (unsigned char)d->s[i];
        if (c == '"')
            break;
        if (c < 0x20)
            return -1;                        /* control characters must be escaped (strict, like Python) */
        if (c == '\\') {
            i++;
            if (i >= d->len)
                return -1;
            c = (unsigned char)d->s[i];
            if (c == 'u') {
                int k;
                for (k = 1; k <= 4; k++)
                    if (i + k >= d->len || !is_hex(d->s[i + k]))
                        return -1;
                i += 4;
            } else if (!strchr("\"\\/bfnrt", c) || c == 0) {
                return -1;
            }
        }
        i++;
    }
    if (i >= d->len)
        return -1;
    idx = j_new(d, JT_STRING, d->pos + 1);
    if (idx < 0)
        return -1;
    d->t[idx].end = i;
    d->t[idx].next = d->nt;
    d->pos = i + 1;
    return idx;
}

static int j_number(jdoc *d)
{
    int i = d->pos, idx;
    const char *s = d->s;
    if (i < d->len && s[i] == '-')
        i++;
    if (i >= d->len)
        return -1;
    if (s[i] == '0') {
        i++;
    } else if (s[i] >= '1' && s[i] <= '9') {
        while (i < d->len && s[i] >= '0' && s[i] <= '9')
            i++;
    } else {
        return -1;
    }
    if (i < d->len && s[i] == '.') {
        i++;
        if (i >= d->len || s[i] < '0' || s[i] > '9')
            return -1;
        while (i < d->len && s[i] >= '0' && s[i] <= '9')
            i++;
    }
    if (i < d->len && (s[i] == 'e' || s[i] == 'E')) {
        i++;
        if (i < d->len && (s[i] == '+' || s[i] == '-'))
            i++;
        if (i >= d->len || s[i] < '0' || s[i] > '9')
            return -1;
        while (i < d->len && s[i] >= '0' && s[i] <= '9')
            i++;
    }
    idx = j_new(d, JT_NUMBER, d->pos);
    if (idx < 0)
        return -1;
    d->t[idx].end = i;
    d->t[idx].next = d->nt;
    d->pos = i;
    return idx;
}

static int j_literal(jdoc *d, const char *word, int type)
{
    int n = (int)strlen(word), idx;
    if (d->pos + n > d->len || strncmp(d->s + d->pos, word, (size_t)n) != 0)
        return -1;
    idx = j_new(d, type, d->pos);
    if (idx < 0)
        return -1;
    d->t[idx].end = d->pos + n;
    d->t[idx].next = d->nt;
    d->pos += n;
    return idx;
}

static int j_container(jdoc *d, int object)
{
    char close = object ? '}' : ']';
    int idx = j_new(d, object ? JT_OBJECT : JT_ARRAY, d->pos);
    if (idx < 0 || ++d->depth > JSON_MAX_DEPTH)
        return -1;
    d->pos++;
    j_ws(d);
    if (d->pos < d->len && d->s[d->pos] == close) {
        d->pos++;
    } else {
        for (;;) {
            j_ws(d);
            if (object) {
                if (d->pos >= d->len || d->s[d->pos] != '"' || j_string(d) < 0)
                    return -1;
                j_ws(d);
                if (d->pos >= d->len || d->s[d->pos] != ':')
                    return -1;
                d->pos++;
                j_ws(d);
            }
            if (j_value(d) < 0)
                return -1;
            d->t[idx].size++;
            j_ws(d);
            if (d->pos < d->len && d->s[d->pos] == ',') {
                d->pos++;
                continue;
            }
            if (d->pos < d->len && d->s[d->pos] == close) {
                d->pos++;
                break;
            }
            return -1;
        }
    }
    d->depth--;
    d->t[idx].end = d->pos;
    d->t[idx].next = d->nt;
    return idx;
}

static int j_value(jdoc *d)
{
    char c;
    j_ws(d);
    if (d->pos >= d->len)
        return -1;
    c = d->s[d->pos];
    if (c == '{')
        return j_container(d, 1);
    if (c == '[')
        return j_container(d, 0);
    if (c == '"')
        return j_string(d);
    if (c == 't')
        return j_literal(d, "true", JT_TRUE);
    if (c == 'f')
        return j_literal(d, "false", JT_FALSE);
    if (c == 'n')
        return j_literal(d, "null", JT_NULL);
    return j_number(d);
}

/* Parse a whole JSON text. Returns 0, or -1 if it is not valid JSON. */
static int j_parse(jdoc *d, const char *s, int len)
{
    memset(d, 0, sizeof(*d));
    d->s = s;
    d->len = len;
    if (j_value(d) != 0) {
        jdoc_free(d);
        return -1;
    }
    j_ws(d);
    if (d->pos != d->len) {
        jdoc_free(d);
        return -1;
    }
    return 0;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return c - 'A' + 10;
}

static int put_utf8(unsigned long cp, char *out, int pos, int cap)
{
    char tmp[4];
    int n, k;
    if (cp < 0x80) {
        tmp[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        tmp[0] = (char)(0xC0 | (cp >> 6));
        tmp[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        tmp[0] = (char)(0xE0 | (cp >> 12));
        tmp[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        tmp[0] = (char)(0xF0 | (cp >> 18));
        tmp[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
        tmp[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
        tmp[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    if (out != NULL) {
        if (pos + n > cap)
            return -2;
        for (k = 0; k < n; k++)
            out[pos + k] = tmp[k];
    }
    return n;
}

/* Unescape a string token to UTF-8. out NULL: only count. Returns the length, -1 invalid (lone surrogate),
   -2 out too small. No terminating 0 is written. */
static int j_unescape(const jdoc *d, int tok, char *out, int cap)
{
    const char *s = d->s;
    int i = d->t[tok].start, end = d->t[tok].end, n = 0, r;
    while (i < end) {
        char c = s[i];
        if (c != '\\') {
            if (out != NULL) {
                if (n >= cap)
                    return -2;
                out[n] = c;
            }
            n++;
            i++;
            continue;
        }
        c = s[i + 1];
        if (c == 'u') {
            unsigned long cp = (unsigned long)((hexval(s[i + 2]) << 12) | (hexval(s[i + 3]) << 8) |
                                               (hexval(s[i + 4]) << 4) | hexval(s[i + 5]));
            i += 6;
            if (cp >= 0xD800 && cp <= 0xDBFF) {
                unsigned long lo;
                if (i + 6 > end || s[i] != '\\' || s[i + 1] != 'u')
                    return -1;
                lo = (unsigned long)((hexval(s[i + 2]) << 12) | (hexval(s[i + 3]) << 8) | (hexval(s[i + 4]) << 4) |
                                     hexval(s[i + 5]));
                if (lo < 0xDC00 || lo > 0xDFFF)
                    return -1;
                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                i += 6;
            } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                return -1;
            }
            r = put_utf8(cp, out, n, cap);
            if (r < 0)
                return r;
            n += r;
            continue;
        }
        switch (c) {
        case 'b': c = '\b'; break;
        case 'f': c = '\f'; break;
        case 'n': c = '\n'; break;
        case 'r': c = '\r'; break;
        case 't': c = '\t'; break;
        default: break;                        /* " \ / stand for themselves */
        }
        if (out != NULL) {
            if (n >= cap)
                return -2;
            out[n] = c;
        }
        n++;
        i += 2;
    }
    return n;
}

/* Compare a string token with a plain key. */
static int j_eq(const jdoc *d, int tok, const char *key)
{
    char buf[128];
    int n;
    if (d->t[tok].type != JT_STRING)
        return 0;
    n = j_unescape(d, tok, buf, (int)sizeof(buf) - 1);
    if (n < 0)
        return 0;
    buf[n] = 0;
    return strcmp(buf, key) == 0 && strlen(key) == (size_t)n;
}

/* Value token of 'key' in object token 'obj' (the last one if the key repeats, like Python), or -1. */
static int j_find(const jdoc *d, int obj, const char *key)
{
    int i, k, found = -1;
    if (obj < 0 || d->t[obj].type != JT_OBJECT)
        return -1;
    k = obj + 1;
    for (i = 0; i < d->t[obj].size; i++) {
        int val = d->t[k].next;               /* key tokens have no subtree: the value follows */
        if (j_eq(d, k, key))
            found = val;
        k = d->t[val].next;
    }
    return found;
}

static int j_item(const jdoc *d, int arr, int index)
{
    int i, k;
    if (arr < 0 || d->t[arr].type != JT_ARRAY || index < 0 || index >= d->t[arr].size)
        return -1;
    k = arr + 1;
    for (i = 0; i < index; i++)
        k = d->t[k].next;
    return k;
}

/* Token for a path such as "selftest.tests[2].name". -1 missing, -2 bad path. */
static int j_path(const jdoc *d, const char *path)
{
    int tok = 0;
    const char *p = path;
    while (*p) {
        if (*p == '.') {
            p++;
            continue;
        }
        if (*p == '[') {
            char *end;
            long index = strtol(p + 1, &end, 10);
            if (end == p + 1 || *end != ']')
                return -2;
            tok = j_item(d, tok, (int)index);
            if (tok < 0)
                return -1;
            p = end + 1;
        } else {
            char key[128];
            size_t n = 0;
            while (*p && *p != '.' && *p != '[') {
                if (n + 1 >= sizeof(key))
                    return -2;
                key[n++] = *p++;
            }
            key[n] = 0;
            tok = j_find(d, tok, key);
            if (tok < 0)
                return -1;
        }
    }
    return tok;
}

/* Integer value of a number token (no fraction/exponent), else 0 with *ok = 0. */
static long long j_int(const jdoc *d, int tok, int *ok)
{
    char buf[32];
    int n, i;
    *ok = 0;
    if (tok < 0)
        return 0;
    if (d->t[tok].type == JT_TRUE || d->t[tok].type == JT_FALSE) {
        *ok = 1;
        return d->t[tok].type == JT_TRUE;
    }
    if (d->t[tok].type != JT_NUMBER)
        return 0;
    n = d->t[tok].end - d->t[tok].start;
    if (n <= 0 || n >= (int)sizeof(buf) - 1 || n > 19)
        return 0;
    memcpy(buf, d->s + d->t[tok].start, (size_t)n);
    buf[n] = 0;
    for (i = 0; i < n; i++)
        if (buf[i] == '.' || buf[i] == 'e' || buf[i] == 'E')
            return 0;
    *ok = 1;
    return _strtoi64(buf, NULL, 10);
}

/* ------------------------------------------------------------------------------------------- JSON writer */

typedef struct {
    char *buf;
    size_t len, cap;
    int failed;          /* out of memory */
} jw;

static void jw_raw(jw *w, const char *s, size_t n)
{
    if (w->failed)
        return;
    if (w->len + n + 1 > w->cap) {
        size_t cap = w->cap ? w->cap : 256;
        char *b;
        while (cap < w->len + n + 1)
            cap *= 2;
        b = (char *)realloc(w->buf, cap);
        if (b == NULL) {
            w->failed = 1;
            return;
        }
        w->buf = b;
        w->cap = cap;
    }
    memcpy(w->buf + w->len, s, n);
    w->len += n;
    w->buf[w->len] = 0;
}

static void jw_s(jw *w, const char *s)
{
    jw_raw(w, s, strlen(s));
}

/* A string literal escaped like Python's json.dumps(ensure_ascii=False). */
static void jw_quote(jw *w, const char *s, size_t n)
{
    size_t i, run = 0;
    jw_raw(w, "\"", 1);
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        const char *esc = NULL;
        char u[8];
        switch (c) {
        case '"': esc = "\\\""; break;
        case '\\': esc = "\\\\"; break;
        case '\n': esc = "\\n"; break;
        case '\r': esc = "\\r"; break;
        case '\t': esc = "\\t"; break;
        case '\b': esc = "\\b"; break;
        case '\f': esc = "\\f"; break;
        default:
            if (c < 0x20) {
                _snprintf(u, sizeof(u), "\\u%04x", c);
                esc = u;
            }
        }
        if (esc != NULL) {
            jw_raw(w, s + run, i - run);
            jw_s(w, esc);
            run = i + 1;
        }
    }
    jw_raw(w, s + run, n - run);
    jw_raw(w, "\"", 1);
}

static void jw_key(jw *w, const char *key)
{
    if (w->len > 1)
        jw_raw(w, ",", 1);
    jw_quote(w, key, strlen(key));
    jw_raw(w, ":", 1);
}

static void jw_str(jw *w, const char *key, const char *val)
{
    jw_key(w, key);
    jw_quote(w, val, strlen(val));
}

static void jw_int(jw *w, const char *key, long long val)
{
    char num[32];
    jw_key(w, key);
    _snprintf(num, sizeof(num), "%lld", val);
    num[sizeof(num) - 1] = 0;
    jw_s(w, num);
}

static void jw_bool(jw *w, const char *key, int val)
{
    jw_key(w, key);
    jw_s(w, val ? "true" : "false");
}

/* Re-serialize a parsed value compactly (strings re-escaped like Python). Returns -1 on a bad string. */
static int jw_value(jw *w, const jdoc *d, int tok)
{
    const jtok *t = &d->t[tok];
    int i, k;
    switch (t->type) {
    case JT_STRING: {
        int n = j_unescape(d, tok, NULL, 0);
        char *tmp;
        if (n < 0)
            return -1;
        tmp = (char *)malloc((size_t)n + 1);
        if (tmp == NULL) {
            w->failed = 1;
            return -1;
        }
        j_unescape(d, tok, tmp, n);
        jw_quote(w, tmp, (size_t)n);
        free(tmp);
        return 0;
    }
    case JT_OBJECT:
    case JT_ARRAY:
        jw_raw(w, t->type == JT_OBJECT ? "{" : "[", 1);
        k = tok + 1;
        for (i = 0; i < t->size; i++) {
            if (i)
                jw_raw(w, ",", 1);
            if (t->type == JT_OBJECT) {
                if (jw_value(w, d, k) < 0)
                    return -1;
                jw_raw(w, ":", 1);
                k = d->t[k].next;
            }
            if (jw_value(w, d, k) < 0)
                return -1;
            k = d->t[k].next;
        }
        jw_raw(w, t->type == JT_OBJECT ? "}" : "]", 1);
        return 0;
    default:
        jw_raw(w, d->s + t->start, (size_t)(t->end - t->start));
        return 0;
    }
}

/* =============================================================================================== utilities */

static INIT_ONCE g_init_once = INIT_ONCE_STATIC_INIT;
static int g_wsa_ok;
static volatile LONG g_seq;

static BOOL CALLBACK init_once(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
    WSADATA wsa;
    LARGE_INTEGER qpc;
    unsigned long long mix;
    (void)once;
    (void)param;
    (void)ctx;
    g_wsa_ok = WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    QueryPerformanceCounter(&qpc);
    mix = (unsigned long long)qpc.QuadPart ^ ((unsigned long long)GetCurrentProcessId() << 20) ^ GetTickCount64();
    mix ^= mix >> 17;
    mix *= 0x9E3779B97F4A7C15ULL;
    g_seq = (LONG)((mix >> 33) % (1UL << 20)) + 1;     /* random start 1..2^20, like pic_eth.py */
    return TRUE;
}

static int ensure_init(void)
{
    InitOnceExecuteOnce(&g_init_once, init_once, NULL, NULL);
    if (!g_wsa_ok)
        return fail(NULL, PIC_ETH_ERR_NETWORK, "Winsock could not be started");
    return PIC_ETH_OK;
}

/* Next request seq, 1..2147483647, thread safe. */
static long next_seq(void)
{
    for (;;) {
        LONG cur = g_seq;
        LONG nxt = cur < SEQ_MAX ? cur + 1 : 1;
        if (InterlockedCompareExchange(&g_seq, nxt, cur) == cur)
            return nxt;
    }
}

static double now_ms(void)
{
    static LARGE_INTEGER freq;
    LARGE_INTEGER c;
    if (freq.QuadPart == 0)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)freq.QuadPart;
}

/* "aa:bb:cc:dd:ee:ff" from any of the usual forms. Returns 0 or -1. */
static int normalize_mac(const char *in, char out[18])
{
    char digits[13];
    int n = 0, i;
    if (in == NULL)
        return -1;
    for (; *in; in++) {
        char c = *in;
        if (c == ':' || c == '-' || c == '.' || c == ' ')
            continue;
        if (!is_hex(c) || n >= 12)
            return -1;
        digits[n++] = (char)((c >= 'A' && c <= 'F') ? c + 32 : c);
    }
    if (n != 12)
        return -1;
    for (i = 0; i < 6; i++) {
        out[i * 3] = digits[i * 2];
        out[i * 3 + 1] = digits[i * 2 + 1];
        out[i * 3 + 2] = i < 5 ? ':' : 0;
    }
    return 0;
}

static int resolve_ipv4(const char *host, struct in_addr *addr)
{
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (inet_pton(AF_INET, host, addr) == 1)
        return 0;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || res == NULL)
        return -1;
    *addr = ((struct sockaddr_in *)res->ai_addr)->sin_addr;
    freeaddrinfo(res);
    return 0;
}

/* Expand a broadcast setting into addresses (see pic_eth.py broadcast_addresses). Returns the count. */
static int broadcast_list(const char *bcast, char list[MAX_BCAST][64])
{
    int n = 0, i;
    char work[512];
    char *item, *ctx = NULL;
    if (bcast == NULL || !*bcast)
        bcast = LIMITED_BROADCAST;
    strncpy(work, bcast, sizeof(work) - 1);
    work[sizeof(work) - 1] = 0;
    for (item = strtok_s(work, ",", &ctx); item != NULL && n < MAX_BCAST; item = strtok_s(NULL, ",", &ctx)) {
        char add[MAX_BCAST][64];
        int na = 0, a;
        while (*item == ' ' || *item == '\t')
            item++;
        for (i = (int)strlen(item); i > 0 && (item[i - 1] == ' ' || item[i - 1] == '\t'); i--)
            item[i - 1] = 0;
        if (!*item)
            continue;
        if (_stricmp(item, "auto") == 0) {
            char host[256];
            struct addrinfo hints, *res = NULL, *r;
            strcpy(add[na++], LIMITED_BROADCAST);
            memset(&hints, 0, sizeof(hints));
            hints.ai_family = AF_INET;
            if (gethostname(host, sizeof(host)) == 0 && getaddrinfo(host, NULL, &hints, &res) == 0) {
                for (r = res; r != NULL && na < MAX_BCAST; r = r->ai_next) {
                    unsigned char *b = (unsigned char *)&((struct sockaddr_in *)r->ai_addr)->sin_addr;
                    if (b[0] == 127)
                        continue;
                    _snprintf(add[na], 64, "%u.%u.%u.255", b[0], b[1], b[2]);
                    add[na][63] = 0;
                    na++;
                }
                freeaddrinfo(res);
            }
        } else {
            strncpy(add[na], item, 63);
            add[na][63] = 0;
            na++;
        }
        for (a = 0; a < na && n < MAX_BCAST; a++) {
            int dup = 0;
            for (i = 0; i < n; i++)
                if (strcmp(list[i], add[a]) == 0)
                    dup = 1;
            if (!dup)
                strcpy(list[n++], add[a]);
        }
    }
    if (n == 0)
        strcpy(list[n++], LIMITED_BROADCAST);
    return n;
}

static SOCKET udp_socket(int broadcast, char *err, size_t errlen)
{
    struct sockaddr_in any;
    BOOL on = TRUE, off = FALSE;
    DWORD bytes = 0;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        wsa_text(WSAGetLastError(), err, errlen);
        return INVALID_SOCKET;
    }
    if (broadcast)
        setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char *)&on, sizeof(on));
    /* Windows would report an ICMP 'port unreachable' as WSAECONNRESET on the next receive: switch it off. */
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof(off), NULL, 0, &bytes, NULL, NULL);
    memset(&any, 0, sizeof(any));
    any.sin_family = AF_INET;
    any.sin_addr.s_addr = htonl(INADDR_ANY);
    any.sin_port = 0;
    if (bind(s, (struct sockaddr *)&any, sizeof(any)) != 0) {
        wsa_text(WSAGetLastError(), err, errlen);
        closesocket(s);
        return INVALID_SOCKET;
    }
    return s;
}

/* Wait up to timeout_ms for a datagram. 1 = got one, 0 = timeout, -1 = error (text in err). */
static int udp_wait_recv(SOCKET s, double timeout_ms, char *buf, int cap, int *got, struct sockaddr_in *from,
                         char *err, size_t errlen)
{
    fd_set rd;
    struct timeval tv;
    int r, flen = (int)sizeof(*from);
    if (timeout_ms < 1)
        timeout_ms = 1;
    tv.tv_sec = (long)(timeout_ms / 1000.0);
    tv.tv_usec = (long)((timeout_ms - tv.tv_sec * 1000.0) * 1000.0);
    FD_ZERO(&rd);
    FD_SET(s, &rd);
    r = select(0, &rd, NULL, NULL, &tv);
    if (r == 0)
        return 0;
    if (r == SOCKET_ERROR) {
        wsa_text(WSAGetLastError(), err, errlen);
        return -1;
    }
    r = recvfrom(s, buf, cap, 0, (struct sockaddr *)from, &flen);
    if (r == SOCKET_ERROR) {
        int e = WSAGetLastError();
        if (e == WSAECONNRESET || e == WSAEMSGSIZE || e == WSAEWOULDBLOCK || e == WSAEINTR)
            return 0;                          /* not fatal: keep waiting (like pic_eth.py) */
        wsa_text(e, err, errlen);
        return -1;
    }
    *got = r;
    return 1;
}

/* ============================================================================================== transports */

typedef struct transport transport;

typedef struct {
    char text[64];        /* e.g. "192.168.1.50" (UDP) or "COM5" (serial) */
    unsigned long ip;     /* UDP: IPv4 address in network order */
} source_t;

typedef struct {
    const char *kind;
    /* send one request; PIC_ETH_OK or PIC_ETH_ERR_NETWORK (text in err) */
    int (*send)(transport *t, const char *data, int len, char *err, size_t errlen);
    /* wait up to timeout_ms for one message: 1 = got (*got bytes, *src), 0 = timeout, -1 = error (text in err) */
    int (*recv)(transport *t, double timeout_ms, char *buf, int cap, int *got, source_t *src, char *err,
                size_t errlen);
    /* discard messages already waiting (late answers to earlier requests) */
    void (*drain)(transport *t, char *buf, int cap);
    /* 1 if a message from src can be this board's reply */
    int (*from_board)(transport *t, const source_t *src);
    /* short text for messages: "192.168.1.50:5000", "COM5" */
    void (*describe)(transport *t, char *out, size_t len);
    /* release the link; the next send opens it again */
    void (*close)(transport *t);
    /* free the object */
    void (*destroy)(transport *t);
} transport_ops;

struct transport {
    const transport_ops *ops;
};

/* ------------------------------------------------------------------------------------------ UDP transport */

typedef struct {
    transport base;
    SOCKET s;
    struct sockaddr_in addr;
    int broadcast;               /* target mode: SO_BROADCAST, replies from any address */
    char host[256];
    int port;
} udp_transport;

static int udp_open(udp_transport *u, char *err, size_t errlen)
{
    if (u->s == INVALID_SOCKET)
        u->s = udp_socket(u->broadcast, err, errlen);
    return u->s == INVALID_SOCKET ? -1 : 0;
}

static int udp_send(transport *t, const char *data, int len, char *err, size_t errlen)
{
    udp_transport *u = (udp_transport *)t;
    char why[256];
    if (udp_open(u, why, sizeof(why)) < 0 ||
        sendto(u->s, data, len, 0, (struct sockaddr *)&u->addr, sizeof(u->addr)) == SOCKET_ERROR) {
        if (u->s != INVALID_SOCKET)
            wsa_text(WSAGetLastError(), why, sizeof(why));
        _snprintf(err, errlen - 1, "cannot send to %s:%d: %s", u->host, u->port, why);
        err[errlen - 1] = 0;
        return PIC_ETH_ERR_NETWORK;
    }
    return PIC_ETH_OK;
}

static int udp_recv(transport *t, double timeout_ms, char *buf, int cap, int *got, source_t *src, char *err,
                    size_t errlen)
{
    udp_transport *u = (udp_transport *)t;
    struct sockaddr_in from;
    int r;
    if (udp_open(u, err, errlen) < 0)
        return -1;
    memset(&from, 0, sizeof(from));
    r = udp_wait_recv(u->s, timeout_ms, buf, cap, got, &from, err, errlen);
    if (r == 1) {
        src->ip = from.sin_addr.s_addr;
        inet_ntop(AF_INET, &from.sin_addr, src->text, sizeof(src->text));
    }
    return r;
}

static void udp_drain(transport *t, char *buf, int cap)
{
    udp_transport *u = (udp_transport *)t;
    struct sockaddr_in from;
    int flen, n = 0;
    fd_set rd;
    struct timeval tv;
    if (u->s == INVALID_SOCKET)
        return;
    while (n++ < 1000) {
        FD_ZERO(&rd);
        FD_SET(u->s, &rd);
        tv.tv_sec = 0;
        tv.tv_usec = 0;
        if (select(0, &rd, NULL, NULL, &tv) != 1)
            break;
        flen = (int)sizeof(from);
        recvfrom(u->s, buf, cap, 0, (struct sockaddr *)&from, &flen);
    }
}

static int udp_from_board(transport *t, const source_t *src)
{
    udp_transport *u = (udp_transport *)t;
    return u->broadcast || src->ip == u->addr.sin_addr.s_addr;
}

static void udp_describe(transport *t, char *out, size_t len)
{
    udp_transport *u = (udp_transport *)t;
    _snprintf(out, len - 1, "%s:%d", u->host, u->port);
    out[len - 1] = 0;
}

static void udp_close(transport *t)
{
    udp_transport *u = (udp_transport *)t;
    if (u->s != INVALID_SOCKET) {
        closesocket(u->s);
        u->s = INVALID_SOCKET;
    }
}

static void udp_destroy(transport *t)
{
    udp_close(t);
    free(t);
}

static const transport_ops UDP_OPS = {"udp", udp_send, udp_recv, udp_drain, udp_from_board, udp_describe,
                                      udp_close, udp_destroy};

/* New UDP transport to host:port. NULL on error (code and text set). */
static transport *udp_transport_new(const char *host, int port, int broadcast)
{
    udp_transport *u;
    struct in_addr addr;
    if (resolve_ipv4(host, &addr) != 0) {
        fail(NULL, PIC_ETH_ERR_NETWORK, "cannot resolve '%s'", host);
        return NULL;
    }
    u = (udp_transport *)calloc(1, sizeof(*u));
    if (u == NULL) {
        fail(NULL, PIC_ETH_ERR_NETWORK, "out of memory");
        return NULL;
    }
    u->base.ops = &UDP_OPS;
    u->s = INVALID_SOCKET;
    u->addr.sin_family = AF_INET;
    u->addr.sin_addr = addr;
    u->addr.sin_port = htons((u_short)port);
    u->broadcast = broadcast;
    u->port = port;
    strncpy(u->host, host, sizeof(u->host) - 1);
    return &u->base;
}

/* A serial (USB CDC) transport will be a second transport_ops table here, with its framing in send/recv,
   from_board returning 1 and describe returning the port name. Board code below does not change. */

/* ================================================================================================== boards */

struct board {
    SRWLOCK lock;                /* one request at a time */
    transport *link;
    int timeout_ms, retries;
    char target[18];             /* MAC in target mode, "" otherwise */
    char *rx;                    /* receive buffer, RECV_SIZE bytes */
    char *reply;                 /* last matching reply (0-terminated) */
    int reply_len;
    SRWLOCK err_lock;
    int last_code;
    char last_text[PIC_ETH_ERROR_SIZE];
};

static void board_set_error(board_t *b, int code, const char *text)
{
    if (b == NULL)
        return;
    AcquireSRWLockExclusive(&b->err_lock);
    b->last_code = code;
    strncpy(b->last_text, text, sizeof(b->last_text) - 1);
    b->last_text[sizeof(b->last_text) - 1] = 0;
    ReleaseSRWLockExclusive(&b->err_lock);
}

static void board_free(board_t *b)
{
    if (b == NULL)
        return;
    if (b->link != NULL)
        b->link->ops->destroy(b->link);
    free(b->rx);
    free(b->reply);
    free(b);
}

/* ---------------------------------------------------------------------------------------- handle table */

static SRWLOCK g_table = SRWLOCK_INIT;
static struct {
    board_t *b;
    unsigned gen;
    int refs;
    int closing;
} g_slots[MAX_HANDLES];

static PIC_ETH_HANDLE handle_add(board_t *b)
{
    int i;
    PIC_ETH_HANDLE h = NULL;
    AcquireSRWLockExclusive(&g_table);
    for (i = 0; i < MAX_HANDLES; i++) {
        if (g_slots[i].b == NULL) {
            g_slots[i].gen = (g_slots[i].gen + 1) & 0xFFFFF;
            if (g_slots[i].gen == 0)
                g_slots[i].gen = 1;
            g_slots[i].b = b;
            g_slots[i].refs = 0;
            g_slots[i].closing = 0;
            h = (PIC_ETH_HANDLE)(ULONG_PTR)(((ULONG_PTR)g_slots[i].gen << 11) | (ULONG_PTR)(i + 1));
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_table);
    return h;
}

static int handle_slot(PIC_ETH_HANDLE h)
{
    ULONG_PTR v = (ULONG_PTR)h;
    int i = (int)(v & 0x7FF) - 1;
    unsigned gen = (unsigned)(v >> 11);
    if (v == 0 || i < 0 || i >= MAX_HANDLES || g_slots[i].b == NULL || g_slots[i].gen != gen ||
        g_slots[i].closing)
        return -1;
    return i;
}

/* Board for a handle, with a reference held; NULL (and PIC_ETH_ERR_HANDLE set) if invalid. */
static board_t *board_get(PIC_ETH_HANDLE h)
{
    board_t *b = NULL;
    int i;
    AcquireSRWLockExclusive(&g_table);
    i = handle_slot(h);
    if (i >= 0) {
        g_slots[i].refs++;
        b = g_slots[i].b;
    }
    ReleaseSRWLockExclusive(&g_table);
    if (b == NULL)
        fail(NULL, PIC_ETH_ERR_HANDLE, "invalid or closed handle");
    return b;
}

static void board_put(PIC_ETH_HANDLE h)
{
    board_t *dead = NULL;
    ULONG_PTR v = (ULONG_PTR)h;
    int i = (int)(v & 0x7FF) - 1;
    AcquireSRWLockExclusive(&g_table);
    if (i >= 0 && i < MAX_HANDLES && g_slots[i].b != NULL && --g_slots[i].refs <= 0 && g_slots[i].closing) {
        dead = g_slots[i].b;
        g_slots[i].b = NULL;
    }
    ReleaseSRWLockExclusive(&g_table);
    board_free(dead);
}

/* --------------------------------------------------------------------------------------------- protocol */

typedef struct {
    long long seq;       /* expected seq */
    int seq_int;         /* 1 if the request's seq is an integer (always for our own requests) */
    const char *cmd;
} expect_t;

/* Does the message answer the request? (pic_eth.py Board._match) */
static int reply_matches(board_t *b, const char *data, int len, const source_t *src, const expect_t *ex)
{
    jdoc d;
    int tok, ok, okt, match = 0;
    long long rseq;
    if (j_parse(&d, data, len) != 0)
        return 0;
    if (d.t[0].type != JT_OBJECT || j_find(&d, 0, "event") >= 0 || !b->link->ops->from_board(b->link, src)) {
        jdoc_free(&d);
        return 0;
    }
    tok = j_find(&d, 0, "seq");
    if (tok < 0) {
        rseq = 0;
        ok = 1;
    } else {
        rseq = j_int(&d, tok, &ok);
        if (d.t[tok].type == JT_TRUE || d.t[tok].type == JT_FALSE)
            ok = 0;
    }
    if (ok && ex->seq_int && rseq == ex->seq)
        match = 1;
    else if ((tok < 0 || d.t[tok].type == JT_NULL || (ok && rseq == 0))) {
        /* A request the board could not parse cannot have its seq echoed. */
        okt = j_find(&d, 0, "ok");
        tok = j_find(&d, 0, "err");
        if (okt >= 0 && d.t[okt].type == JT_FALSE && tok >= 0 && (j_eq(&d, tok, "bad_json") || j_eq(&d, tok, "version")))
            match = 1;
    }
    jdoc_free(&d);
    return match;
}

/* Send a finished request and wait for the reply (pic_eth.py Board.transact). Caller holds b->lock.
   On a reply: PIC_ETH_OK and b->reply set. */
static int transact(board_t *b, const char *req, int req_len, const expect_t *ex, int tries)
{
    char err[400], where[300];
    int attempt, r;
    transport *link = b->link;
    if (tries < 1)
        tries = 1;
    link->ops->drain(link, b->rx, RECV_SIZE);
    for (attempt = 0; attempt < tries; attempt++) {
        double deadline;
        r = link->ops->send(link, req, req_len, err, sizeof(err));
        if (r != PIC_ETH_OK)
            return fail(b, r, "%s", err);
        deadline = now_ms() + b->timeout_ms;
        for (;;) {
            double remaining = deadline - now_ms();
            source_t src;
            int got = 0;
            if (remaining <= 0)
                break;
            memset(&src, 0, sizeof(src));
            r = link->ops->recv(link, remaining, b->rx, RECV_SIZE - 1, &got, &src, err, sizeof(err));
            if (r < 0)
                return fail(b, PIC_ETH_ERR_NETWORK, "receive failed: %s", err);
            if (r == 0)
                continue;
            if (!reply_matches(b, b->rx, got, &src, ex))
                continue;
            {
                char *copy = (char *)malloc((size_t)got + 1);
                if (copy == NULL)
                    return fail(b, PIC_ETH_ERR_NETWORK, "out of memory");
                memcpy(copy, b->rx, (size_t)got);
                copy[got] = 0;
                free(b->reply);
                b->reply = copy;
                b->reply_len = got;
            }
            return PIC_ETH_OK;
        }
    }
    link->ops->describe(link, where, sizeof(where));
    if (b->target[0])
        return fail(b, PIC_ETH_ERR_TIMEOUT, "no response from target %s via %s to '%s' (%d tr%s x %.2f s)",
                    b->target, where, ex->cmd, tries, tries == 1 ? "y" : "ies", b->timeout_ms / 1000.0);
    return fail(b, PIC_ETH_ERR_TIMEOUT, "no response from %s to '%s' (%d tr%s x %.2f s)", where, ex->cmd, tries,
                tries == 1 ? "y" : "ies", b->timeout_ms / 1000.0);
}

/* Finish request w (object still open), send it, copy the reply. Caller holds b->lock.
   check: map "ok":false to PIC_ETH_ERR_BOARD. */
static int run_request(board_t *b, jw *w, const expect_t *ex, char *out, int out_len)
{
    int r, tries, okt, code = PIC_ETH_OK;
    jdoc d;
    if (b->target[0])
        jw_str(w, "target", b->target);
    jw_raw(w, "}", 1);
    if (w->failed)
        return fail(b, PIC_ETH_ERR_NETWORK, "out of memory");
    if (w->len > MAX_REQUEST)
        return fail(b, PIC_ETH_ERR_ARG, "request is %u bytes, the board accepts at most %d", (unsigned)w->len,
                    MAX_REQUEST);
    tries = (ex->cmd != NULL && strcmp(ex->cmd, "i2c_xfer") == 0) ? 1 : b->retries;
    r = transact(b, w->buf, (int)w->len, ex, tries);
    if (r != PIC_ETH_OK)
        return r;
    if (j_parse(&d, b->reply, b->reply_len) == 0) {
        okt = j_find(&d, 0, "ok");
        if (okt >= 0 && d.t[okt].type == JT_FALSE) {
            char e[80] = "unknown", m[300] = "";
            int et = j_find(&d, 0, "err"), mt = j_find(&d, 0, "msg"), n;
            if (et >= 0 && d.t[et].type == JT_STRING && (n = j_unescape(&d, et, e, (int)sizeof(e) - 1)) >= 0)
                e[n] = 0;
            if (mt >= 0 && d.t[mt].type == JT_STRING && (n = j_unescape(&d, mt, m, (int)sizeof(m) - 1)) >= 0)
                m[n] = 0;
            code = m[0] ? fail(b, PIC_ETH_ERR_BOARD, "%s: %s", e, m) : fail(b, PIC_ETH_ERR_BOARD, "%s", e);
        }
        jdoc_free(&d);
    }
    if (copy_out(b->reply, (size_t)b->reply_len, out, out_len) != PIC_ETH_OK) {
        if (code == PIC_ETH_OK)
            return fail(b, PIC_ETH_ERR_BUFFER, "out is %d bytes; the reply needs %d (it is kept: pic_eth_last_reply)",
                        out_len, b->reply_len + 1);
        return code;
    }
    return code == PIC_ETH_OK ? succeed(b) : code;
}

/* Start a command request: {"v":1,"seq":N,"cmd":"..." */
static void begin(jw *w, expect_t *ex, const char *cmd)
{
    memset(w, 0, sizeof(*w));
    ex->seq = next_seq();
    ex->seq_int = 1;
    ex->cmd = cmd;
    jw_raw(w, "{", 1);
    jw_int(w, "v", PIC_ETH_PROTOCOL);
    jw_int(w, "seq", ex->seq);
    jw_str(w, "cmd", cmd);
}

/* ===================================================================================================== API */

const char *PIC_ETH_CALL pic_eth_version(void)
{
    return PIC_ETH_VERSION_TEXT;
}

const char *PIC_ETH_CALL pic_eth_strerror(int code)
{
    switch (code) {
    case PIC_ETH_OK: return "PIC_ETH_OK";
    case PIC_ETH_ERR_BOARD: return "PIC_ETH_ERR_BOARD";
    case PIC_ETH_ERR_TIMEOUT: return "PIC_ETH_ERR_TIMEOUT";
    case PIC_ETH_ERR_ARG: return "PIC_ETH_ERR_ARG";
    case PIC_ETH_ERR_BUFFER: return "PIC_ETH_ERR_BUFFER";
    case PIC_ETH_ERR_NETWORK: return "PIC_ETH_ERR_NETWORK";
    case PIC_ETH_ERR_HANDLE: return "PIC_ETH_ERR_HANDLE";
    case PIC_ETH_ERR_SEVERAL: return "PIC_ETH_ERR_SEVERAL";
    case PIC_ETH_ERR_NOT_FOUND: return "PIC_ETH_ERR_NOT_FOUND";
    case PIC_ETH_ERR_REPLY: return "PIC_ETH_ERR_REPLY";
    default: return "PIC_ETH_ERR_UNKNOWN";
    }
}

int PIC_ETH_CALL pic_eth_last_error(PIC_ETH_HANDLE h, char *out, int out_len)
{
    int code;
    const char *text;
    char copy[PIC_ETH_ERROR_SIZE];
    if (h == NULL) {
        code = tl_code;
        text = tl_text;
    } else {
        board_t *b;
        int i;
        AcquireSRWLockExclusive(&g_table);
        i = handle_slot(h);
        b = i >= 0 ? g_slots[i].b : NULL;
        if (b != NULL)
            g_slots[i].refs++;
        ReleaseSRWLockExclusive(&g_table);
        if (b == NULL) {
            code = PIC_ETH_ERR_HANDLE;
            text = "invalid or closed handle";
        } else {
            AcquireSRWLockExclusive(&b->err_lock);
            code = b->last_code;
            strcpy(copy, b->last_text);
            ReleaseSRWLockExclusive(&b->err_lock);
            board_put(h);
            text = copy;
        }
    }
    if (out != NULL && out_len > 0) {
        strncpy(out, text, (size_t)out_len - 1);
        out[out_len - 1] = 0;
    }
    return code;
}

/* ---------------------------------------------------------------------------------------------- discovery */

/* Collect discover answers into w (a JSON array text). Returns the code; *count = boards. */
static int discover_into(const char *bcast, int disc_port, int timeout_ms, int flags, jw *w, int *count)
{
    char list[MAX_BCAST][64], err[300], macs[256][18];
    int n, i, sent_ok = 0, resent = 0, found = 0;
    long seq;
    SOCKET s;
    char *buf;
    jw req;
    double start, deadline, resend_at;
    struct sockaddr_in to;

    if (bcast == NULL || !*bcast)
        bcast = (flags & PIC_ETH_SIM) ? "127.0.0.1" : LIMITED_BROADCAST;
    if (disc_port <= 0)
        disc_port = (flags & PIC_ETH_SIM) ? SIM_DISCOVERY_PORT : DISCOVERY_PORT;
    if (disc_port > 65535)
        return fail(NULL, PIC_ETH_ERR_ARG, "disc_port %d is not a port number", disc_port);
    if (timeout_ms <= 0)
        timeout_ms = DISCOVER_TIMEOUT_MS;
    n = broadcast_list(bcast, list);
    seq = next_seq();
    memset(&req, 0, sizeof(req));
    jw_raw(&req, "{", 1);
    jw_int(&req, "v", PIC_ETH_PROTOCOL);
    jw_str(&req, "cmd", "discover");
    jw_int(&req, "seq", seq);
    jw_raw(&req, "}", 1);
    s = udp_socket(1, err, sizeof(err));
    if (s == INVALID_SOCKET) {
        free(req.buf);
        return fail(NULL, PIC_ETH_ERR_NETWORK, "cannot open a UDP socket: %s", err);
    }
    buf = (char *)malloc(RECV_SIZE);
    if (buf == NULL || req.failed) {
        free(buf);
        free(req.buf);
        closesocket(s);
        return fail(NULL, PIC_ETH_ERR_NETWORK, "out of memory");
    }
    err[0] = 0;
    for (i = 0; i < n; i++) {
        memset(&to, 0, sizeof(to));
        to.sin_family = AF_INET;
        to.sin_port = htons((u_short)disc_port);
        if (resolve_ipv4(list[i], &to.sin_addr) != 0) {
            _snprintf(err, sizeof(err) - 1, "%s: cannot resolve", list[i]);
            continue;
        }
        if (sendto(s, req.buf, (int)req.len, 0, (struct sockaddr *)&to, sizeof(to)) == SOCKET_ERROR) {
            char why[200];
            wsa_text(WSAGetLastError(), why, sizeof(why));
            _snprintf(err, sizeof(err) - 1, "%s: %s", list[i], why);
        } else {
            sent_ok++;
        }
    }
    if (sent_ok == 0) {
        free(buf);
        free(req.buf);
        closesocket(s);
        return fail(NULL, PIC_ETH_ERR_NETWORK, "discovery request could not be sent (%s)", err);
    }
    jw_raw(w, "[", 1);
    start = now_ms();
    deadline = start + timeout_ms;
    resend_at = start + (timeout_ms / 3.0 < 300.0 ? timeout_ms / 3.0 : 300.0);   /* one repeat against loss */
    for (;;) {
        double now = now_ms(), wait;
        struct sockaddr_in from;
        int got = 0, r, mt = -1, ok;
        jdoc d;
        char mac[18], src[64];
        if (!resent && now >= resend_at) {
            for (i = 0; i < n; i++) {
                memset(&to, 0, sizeof(to));
                to.sin_family = AF_INET;
                to.sin_port = htons((u_short)disc_port);
                if (resolve_ipv4(list[i], &to.sin_addr) == 0)
                    sendto(s, req.buf, (int)req.len, 0, (struct sockaddr *)&to, sizeof(to));
            }
            resent = 1;
        }
        if (deadline - now <= 0)
            break;
        wait = deadline - now;
        if (!resent && resend_at - now < wait)
            wait = resend_at - now;
        r = udp_wait_recv(s, wait, buf, RECV_SIZE - 1, &got, &from, err, sizeof(err));
        if (r < 0) {
            free(buf);
            free(req.buf);
            closesocket(s);
            return fail(NULL, PIC_ETH_ERR_NETWORK, "receive failed: %s", err);
        }
        if (r == 0)
            continue;
        if (j_parse(&d, buf, got) != 0)
            continue;
        ok = d.t[0].type == JT_OBJECT && j_find(&d, 0, "event") < 0 && (mt = j_find(&d, 0, "cmd")) >= 0 &&
             j_eq(&d, mt, "discover");
        if (ok) {
            int okt = j_find(&d, 0, "ok"), st = j_find(&d, 0, "seq"), sok = 0;
            long long rseq = st < 0 ? 0 : j_int(&d, st, &sok);
            if (st < 0)
                sok = 1;
            if (okt >= 0 && d.t[okt].type == JT_FALSE)
                ok = 0;
            if (!sok || (rseq != seq && rseq != 0))
                ok = 0;
        }
        if (ok) {
            char raw[64];
            int at = j_find(&d, 0, "mac"), k;
            ok = 0;
            if (at >= 0 && d.t[at].type == JT_STRING && (k = j_unescape(&d, at, raw, 63)) >= 0) {
                raw[k] = 0;
                ok = normalize_mac(raw, mac) == 0;
            }
            for (k = 0; ok && k < found && k < 256; k++)
                if (strcmp(macs[k], mac) == 0)
                    ok = 0;                    /* already listed (first answer wins) */
        }
        if (ok) {
            /* the reply object plus "_src" */
            int end = d.t[0].end - 1;           /* index of the closing brace */
            inet_ntop(AF_INET, &from.sin_addr, src, sizeof(src));
            if (found)
                jw_raw(w, ",", 1);
            jw_raw(w, buf + d.t[0].start, (size_t)(end - d.t[0].start));
            if (d.t[0].size > 0)
                jw_raw(w, ",", 1);
            jw_quote(w, "_src", 4);
            jw_raw(w, ":", 1);
            jw_quote(w, src, strlen(src));
            jw_raw(w, "}", 1);
            if (found < 256)
                strcpy(macs[found], mac);
            found++;
        }
        jdoc_free(&d);
    }
    jw_raw(w, "]", 1);
    free(buf);
    free(req.buf);
    closesocket(s);
    if (count != NULL)
        *count = found;
    if (w->failed)
        return fail(NULL, PIC_ETH_ERR_NETWORK, "out of memory");
    return PIC_ETH_OK;
}

int PIC_ETH_CALL pic_eth_discover(const char *bcast, int disc_port, int timeout_ms, int flags, char *out,
                                  int out_len, int *count)
{
    jw w;
    int r, n = 0;
    if (count != NULL)
        *count = 0;
    if ((r = ensure_init()) != PIC_ETH_OK)
        return r;
    memset(&w, 0, sizeof(w));
    r = discover_into(bcast, disc_port, timeout_ms, flags, &w, &n);
    if (count != NULL)
        *count = n;
    if (r == PIC_ETH_OK && copy_out(w.buf, w.len, out, out_len) != PIC_ETH_OK)
        r = fail(NULL, PIC_ETH_ERR_BUFFER, "out is %d bytes; the list of %d board(s) needs %u", out_len, n,
                 (unsigned)w.len + 1);
    else if (r == PIC_ETH_OK)
        r = succeed(NULL);
    free(w.buf);
    return r;
}

/* ------------------------------------------------------------------------------------------- open / close */

static int board_new(transport *link, const char *target, int timeout_ms, int retries, PIC_ETH_HANDLE *handle)
{
    board_t *b = (board_t *)calloc(1, sizeof(*b));
    if (b == NULL || (b->rx = (char *)malloc(RECV_SIZE)) == NULL) {
        free(b);
        link->ops->destroy(link);
        return fail(NULL, PIC_ETH_ERR_NETWORK, "out of memory");
    }
    InitializeSRWLock(&b->lock);
    InitializeSRWLock(&b->err_lock);
    b->link = link;
    b->timeout_ms = timeout_ms > 0 ? timeout_ms : DEFAULT_TIMEOUT_MS;
    b->retries = retries > 0 ? retries : DEFAULT_TRIES;
    if (target != NULL)
        strcpy(b->target, target);
    *handle = handle_add(b);
    if (*handle == NULL) {
        board_free(b);
        return fail(NULL, PIC_ETH_ERR_HANDLE, "too many open handles (%d)", MAX_HANDLES);
    }
    return succeed(NULL);
}

static int check_port(int *port)
{
    if (*port == 0)
        *port = COMMAND_PORT;
    if (*port < 1 || *port > 65535)
        return fail(NULL, PIC_ETH_ERR_ARG, "port %d is not a port number", *port);
    return PIC_ETH_OK;
}

int PIC_ETH_CALL pic_eth_open_mac(const char *mac, const char *bcast, int port, int timeout_ms, int retries,
                                  int flags, PIC_ETH_HANDLE *handle)
{
    char norm[18], list[MAX_BCAST][64];
    transport *link;
    int r;
    if (handle == NULL)
        return fail(NULL, PIC_ETH_ERR_ARG, "handle pointer is NULL");
    *handle = NULL;
    if ((r = ensure_init()) != PIC_ETH_OK || (r = check_port(&port)) != PIC_ETH_OK)
        return r;
    if (normalize_mac(mac, norm) != 0)
        return fail(NULL, PIC_ETH_ERR_ARG, "invalid MAC address '%s'", mac ? mac : "(NULL)");
    if (bcast == NULL || !*bcast)
        bcast = (flags & PIC_ETH_SIM) ? "127.0.0.1" : LIMITED_BROADCAST;
    broadcast_list(bcast, list);
    link = udp_transport_new(list[0], port, 1);
    if (link == NULL)
        return tl_code;
    return board_new(link, norm, timeout_ms, retries, handle);
}

int PIC_ETH_CALL pic_eth_open(const char *ip, int port, int disc_port, int timeout_ms, int retries, int flags,
                              PIC_ETH_HANDLE *handle)
{
    transport *link;
    int r;
    if (handle == NULL)
        return fail(NULL, PIC_ETH_ERR_ARG, "handle pointer is NULL");
    *handle = NULL;
    if ((r = ensure_init()) != PIC_ETH_OK || (r = check_port(&port)) != PIC_ETH_OK)
        return r;
    if (ip == NULL || !*ip) {
        /* like the CLI without -b: discover and use the only board */
        jw w;
        jdoc d;
        int n = 0;
        char bip[64] = "", bmac[64] = "";
        memset(&w, 0, sizeof(w));
        r = discover_into(NULL, disc_port, DISCOVER_TIMEOUT_MS, flags, &w, &n);
        if (r != PIC_ETH_OK) {
            free(w.buf);
            return r;
        }
        if (n == 0) {
            free(w.buf);
            return fail(NULL, PIC_ETH_ERR_TIMEOUT, "no board answered the discovery broadcast; give an IP address "
                        "or use pic_eth_open_mac");
        }
        if (j_parse(&d, w.buf, (int)w.len) != 0) {
            free(w.buf);
            return fail(NULL, PIC_ETH_ERR_REPLY, "discovery list unreadable");
        }
        if (n > 1) {
            char text[PIC_ETH_ERROR_SIZE];
            int i, pos;
            pos = _snprintf(text, sizeof(text) - 1, "%d boards found, choose one by IP or MAC:", n);
            for (i = 0; i < n && pos > 0 && pos < (int)sizeof(text) - 80; i++) {
                int it = j_item(&d, 0, i), t1 = j_find(&d, it, "ip"), t2 = j_find(&d, it, "mac"), k;
                char a[64] = "?", m[64] = "?";
                if (t1 >= 0 && d.t[t1].type == JT_STRING && (k = j_unescape(&d, t1, a, 63)) >= 0)
                    a[k] = 0;
                if (t2 >= 0 && d.t[t2].type == JT_STRING && (k = j_unescape(&d, t2, m, 63)) >= 0)
                    m[k] = 0;
                pos += _snprintf(text + pos, sizeof(text) - 1 - (size_t)pos, " %s (%s)%s", a, m, i + 1 < n ? "," : "");
            }
            text[sizeof(text) - 1] = 0;
            jdoc_free(&d);
            free(w.buf);
            return fail(NULL, PIC_ETH_ERR_SEVERAL, "%s", text);
        }
        {
            int it = j_item(&d, 0, 0), t1 = j_find(&d, it, "ip"), t2 = j_find(&d, it, "mac"), k;
            if (t1 >= 0 && d.t[t1].type == JT_STRING && (k = j_unescape(&d, t1, bip, 63)) >= 0)
                bip[k] = 0;
            if (t2 >= 0 && d.t[t2].type == JT_STRING && (k = j_unescape(&d, t2, bmac, 63)) >= 0)
                bmac[k] = 0;
        }
        jdoc_free(&d);
        free(w.buf);
        if (!bip[0] || strcmp(bip, "0.0.0.0") == 0)        /* no address yet: target mode */
            return pic_eth_open_mac(bmac, NULL, port, timeout_ms, retries, flags, handle);
        link = udp_transport_new(bip, port, 0);
    } else {
        link = udp_transport_new(ip, port, 0);
    }
    if (link == NULL)
        return tl_code;
    return board_new(link, NULL, timeout_ms, retries, handle);
}

int PIC_ETH_CALL pic_eth_set_timeout(PIC_ETH_HANDLE h, int timeout_ms, int retries)
{
    board_t *b = board_get(h);
    if (b == NULL)
        return PIC_ETH_ERR_HANDLE;
    AcquireSRWLockExclusive(&b->lock);
    if (timeout_ms > 0)
        b->timeout_ms = timeout_ms;
    if (retries > 0)
        b->retries = retries;
    ReleaseSRWLockExclusive(&b->lock);
    succeed(b);
    board_put(h);
    return PIC_ETH_OK;
}

int PIC_ETH_CALL pic_eth_close(PIC_ETH_HANDLE h)
{
    board_t *dead = NULL;
    int i;
    AcquireSRWLockExclusive(&g_table);
    i = handle_slot(h);
    if (i >= 0) {
        g_slots[i].closing = 1;
        if (g_slots[i].refs <= 0) {
            dead = g_slots[i].b;
            g_slots[i].b = NULL;
        }
    }
    ReleaseSRWLockExclusive(&g_table);
    if (i < 0)
        return fail(NULL, PIC_ETH_ERR_HANDLE, "invalid or closed handle");
    board_free(dead);
    return succeed(NULL);
}

/* ------------------------------------------------------------------------------------------ any request */

int PIC_ETH_CALL pic_eth_request(PIC_ETH_HANDLE h, const char *json_request, char *out, int out_len)
{
    board_t *b;
    jdoc d;
    jw w;
    expect_t ex;
    int r, i, k, cmdt, seqt, has_v, has_target;
    char cmd[64] = "";
    if (json_request == NULL)
        return fail(NULL, PIC_ETH_ERR_ARG, "json_request is NULL");
    if (j_parse(&d, json_request, (int)strlen(json_request)) != 0)
        return fail(NULL, PIC_ETH_ERR_ARG, "json_request is not valid JSON");
    if (d.t[0].type != JT_OBJECT) {
        jdoc_free(&d);
        return fail(NULL, PIC_ETH_ERR_ARG, "json_request must be a JSON object");
    }
    b = board_get(h);
    if (b == NULL) {
        jdoc_free(&d);
        return PIC_ETH_ERR_HANDLE;
    }
    cmdt = j_find(&d, 0, "cmd");
    if (cmdt >= 0 && d.t[cmdt].type == JT_STRING && (k = j_unescape(&d, cmdt, cmd, (int)sizeof(cmd) - 1)) >= 0)
        cmd[k] = 0;
    seqt = j_find(&d, 0, "seq");
    has_v = j_find(&d, 0, "v") >= 0;
    has_target = j_find(&d, 0, "target") >= 0;
    memset(&w, 0, sizeof(w));
    memset(&ex, 0, sizeof(ex));
    ex.cmd = cmd[0] ? cmd : "?";
    jw_raw(&w, "{", 1);
    if (!has_v)
        jw_int(&w, "v", PIC_ETH_PROTOCOL);
    k = 1;
    r = PIC_ETH_OK;
    for (i = 0; i < d.t[0].size && r == PIC_ETH_OK; i++) {
        int val = d.t[k].next;
        if (w.len > 1)
            jw_raw(&w, ",", 1);
        if (jw_value(&w, &d, k) < 0 || (jw_raw(&w, ":", 1), jw_value(&w, &d, val) < 0))
            r = PIC_ETH_ERR_ARG;
        k = d.t[val].next;
    }
    if (r != PIC_ETH_OK) {
        jdoc_free(&d);
        free(w.buf);
        r = fail(b, PIC_ETH_ERR_ARG, "json_request has an invalid string (lone surrogate)");
        board_put(h);
        return r;
    }
    if (seqt < 0) {
        ex.seq = next_seq();
        ex.seq_int = 1;
        jw_int(&w, "seq", ex.seq);
    } else {
        ex.seq = j_int(&d, seqt, &ex.seq_int);
        if (d.t[seqt].type != JT_NUMBER)
            ex.seq_int = 0;
    }
    AcquireSRWLockExclusive(&b->lock);
    if (has_target) {
        /* an explicit target is kept (like pic_eth.py): do not add ours */
        char saved[18];
        strcpy(saved, b->target);
        b->target[0] = 0;
        r = run_request(b, &w, &ex, out, out_len);
        strcpy(b->target, saved);
    } else {
        r = run_request(b, &w, &ex, out, out_len);
    }
    ReleaseSRWLockExclusive(&b->lock);
    jdoc_free(&d);
    free(w.buf);
    board_put(h);
    return r;
}

int PIC_ETH_CALL pic_eth_last_reply(PIC_ETH_HANDLE h, char *out, int out_len, int *needed)
{
    board_t *b = board_get(h);
    int r;
    if (needed != NULL)
        *needed = 0;
    if (b == NULL)
        return PIC_ETH_ERR_HANDLE;
    AcquireSRWLockExclusive(&b->lock);
    if (b->reply == NULL) {
        if (out != NULL && out_len > 0)
            out[0] = 0;
        r = PIC_ETH_OK;
    } else {
        if (needed != NULL)
            *needed = b->reply_len + 1;
        r = copy_out(b->reply, (size_t)b->reply_len, out, out_len);
    }
    ReleaseSRWLockExclusive(&b->lock);
    /* this call does not change the handle's last error */
    tl_code = r;
    if (r == PIC_ETH_OK)
        tl_text[0] = 0;
    else
        _snprintf(tl_text, sizeof(tl_text) - 1, "out is %d bytes; the reply needs %d", out_len, b->reply_len + 1);
    board_put(h);
    return r;
}

/* ------------------------------------------------------------------------------------------ the commands */

typedef struct {
    PIC_ETH_HANDLE h;
    board_t *b;
    jw w;
    expect_t ex;
    const char *fail_if_zero;      /* selftest: reply path that must be true, else PIC_ETH_ERR_BOARD */
} call_t;

static int call_begin(call_t *c, PIC_ETH_HANDLE h, const char *cmd)
{
    c->h = h;
    c->fail_if_zero = NULL;
    c->b = board_get(h);
    if (c->b == NULL)
        return PIC_ETH_ERR_HANDLE;
    begin(&c->w, &c->ex, cmd);
    return PIC_ETH_OK;
}

/* Send, then release. When value is given, *value gets the integer at path in the reply (or -1). */
static int call_end(call_t *c, char *out, int out_len, const char *path, int *value)
{
    int r;
    AcquireSRWLockExclusive(&c->b->lock);
    r = run_request(c->b, &c->w, &c->ex, out, out_len);
    if (value != NULL) {
        *value = -1;
        if (c->b->reply != NULL && (r == PIC_ETH_OK || r == PIC_ETH_ERR_BOARD || r == PIC_ETH_ERR_BUFFER)) {
            jdoc d;
            if (j_parse(&d, c->b->reply, c->b->reply_len) == 0) {
                int ok, t = j_path(&d, path);
                long long v = j_int(&d, t, &ok);
                if (ok)
                    *value = (int)v;
                jdoc_free(&d);
            }
        }
        if (r == PIC_ETH_OK && c->fail_if_zero != NULL && *value != 1)
            r = fail(c->b, PIC_ETH_ERR_BOARD, "self-test failed (the tests with \"pass\":false are in the reply)");
    }
    ReleaseSRWLockExclusive(&c->b->lock);
    free(c->w.buf);
    board_put(c->h);
    return r;
}

static int call_abort(call_t *c, int code, const char *text)
{
    int r = fail(c->b, code, "%s", text);
    free(c->w.buf);
    board_put(c->h);
    return r;
}

static int one_of(const char *s, const char *const *list)
{
    if (s == NULL)
        return 0;
    for (; *list; list++)
        if (strcmp(s, *list) == 0)
            return 1;
    return 0;
}

static int pin_ok(const char *pin)
{
    return pin != NULL && *pin && strlen(pin) <= 64;
}

int PIC_ETH_CALL pic_eth_status(PIC_ETH_HANDLE h, char *out, int out_len)
{
    call_t c;
    if (call_begin(&c, h, "status") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    return call_end(&c, out, out_len, NULL, NULL);
}

int PIC_ETH_CALL pic_eth_selftest(PIC_ETH_HANDLE h, char *out, int out_len, int *passed)
{
    call_t c;
    int pass = -1, r;
    if (passed != NULL)
        *passed = 0;
    if (call_begin(&c, h, "selftest") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    c.fail_if_zero = "pass";              /* like the CLI: a failed self-test gives code 1 */
    r = call_end(&c, out, out_len, "pass", &pass);
    if (passed != NULL)
        *passed = pass == 1;
    return r;
}

int PIC_ETH_CALL pic_eth_gpio_get(PIC_ETH_HANDLE h, const char *pin, char *out, int out_len, int *value)
{
    call_t c;
    if (value != NULL)
        *value = -1;
    if (call_begin(&c, h, "gpio_get") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    if (pin != NULL && *pin) {
        if (!pin_ok(pin))
            return call_abort(&c, PIC_ETH_ERR_ARG, "pin name too long");
        jw_str(&c.w, "pin", pin);
        return call_end(&c, out, out_len, "value", value);
    }
    return call_end(&c, out, out_len, NULL, NULL);
}

int PIC_ETH_CALL pic_eth_gpio_mode(PIC_ETH_HANDLE h, const char *pin, const char *mode, const char *pull, int od,
                                   int value, char *out, int out_len)
{
    static const char *const MODES[] = {"in", "out", "analog", NULL};
    static const char *const PULLS[] = {"none", "up", "down", NULL};
    call_t c;
    if (call_begin(&c, h, "gpio_mode") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    if (!pin_ok(pin))
        return call_abort(&c, PIC_ETH_ERR_ARG, "pin is required, e.g. \"RG6\" or \"J4.3\"");
    if (!one_of(mode, MODES))
        return call_abort(&c, PIC_ETH_ERR_ARG, "mode must be \"in\", \"out\" or \"analog\"");
    if (pull != NULL && !one_of(pull, PULLS))
        return call_abort(&c, PIC_ETH_ERR_ARG, "pull must be NULL, \"none\", \"up\" or \"down\"");
    if (od < -1 || od > 1 || value < -1 || value > 1)
        return call_abort(&c, PIC_ETH_ERR_ARG, "od and value must be -1 (not sent), 0 or 1");
    jw_str(&c.w, "pin", pin);
    jw_str(&c.w, "mode", mode);
    if (pull != NULL)
        jw_str(&c.w, "pull", pull);
    if (od >= 0)
        jw_bool(&c.w, "od", od);
    if (value >= 0)
        jw_int(&c.w, "value", value);
    return call_end(&c, out, out_len, NULL, NULL);
}

int PIC_ETH_CALL pic_eth_gpio_set(PIC_ETH_HANDLE h, const char *pin, int value, char *out, int out_len)
{
    call_t c;
    if (call_begin(&c, h, "gpio_set") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    if (!pin_ok(pin))
        return call_abort(&c, PIC_ETH_ERR_ARG, "pin is required, e.g. \"RG6\" or \"J4.3\"");
    if (value != 0 && value != 1)
        return call_abort(&c, PIC_ETH_ERR_ARG, "value must be 0 or 1");
    jw_str(&c.w, "pin", pin);
    jw_int(&c.w, "value", value);
    return call_end(&c, out, out_len, NULL, NULL);
}

int PIC_ETH_CALL pic_eth_adc_read(PIC_ETH_HANDLE h, const char *pin, int samples, char *out, int out_len, int *mv)
{
    call_t c;
    if (mv != NULL)
        *mv = -1;
    if (call_begin(&c, h, "adc_read") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    if (pin != NULL && *pin) {
        if (!pin_ok(pin))
            return call_abort(&c, PIC_ETH_ERR_ARG, "pin name too long");
        jw_str(&c.w, "pin", pin);
    }
    if (samples > 0)
        jw_int(&c.w, "samples", samples);
    return call_end(&c, out, out_len, "adc[0].mv", mv);
}

int PIC_ETH_CALL pic_eth_led(PIC_ETH_HANDLE h, int led, const char *mode, char *out, int out_len)
{
    static const char *const MODES[] = {"auto", "on", "off", "blink", NULL};
    call_t c;
    if (call_begin(&c, h, "led") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    if (!one_of(mode, MODES))
        return call_abort(&c, PIC_ETH_ERR_ARG, "mode must be \"auto\", \"on\", \"off\" or \"blink\"");
    jw_int(&c.w, "led", led);
    jw_str(&c.w, "mode", mode);
    return call_end(&c, out, out_len, NULL, NULL);
}

int PIC_ETH_CALL pic_eth_identify(PIC_ETH_HANDLE h, int seconds, char *out, int out_len)
{
    call_t c;
    if (call_begin(&c, h, "identify") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    if (seconds > 0)
        jw_int(&c.w, "seconds", seconds);
    return call_end(&c, out, out_len, NULL, NULL);
}

int PIC_ETH_CALL pic_eth_reboot(PIC_ETH_HANDLE h, int delay_ms, char *out, int out_len)
{
    call_t c;
    if (call_begin(&c, h, "reboot") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    if (delay_ms >= 0)
        jw_int(&c.w, "delay_ms", delay_ms);
    return call_end(&c, out, out_len, NULL, NULL);
}

int PIC_ETH_CALL pic_eth_config_get(PIC_ETH_HANDLE h, char *out, int out_len)
{
    call_t c;
    if (call_begin(&c, h, "config_get") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    return call_end(&c, out, out_len, NULL, NULL);
}

int PIC_ETH_CALL pic_eth_config_set(PIC_ETH_HANDLE h, const char *ip_mode, const char *ip, const char *mask,
                                    const char *gw, const char *name, int apply, char *out, int out_len)
{
    static const char *const MODES[] = {"dhcp", "static", NULL};
    call_t c;
    if (call_begin(&c, h, "config_set") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    if (ip_mode != NULL && !one_of(ip_mode, MODES))
        return call_abort(&c, PIC_ETH_ERR_ARG, "ip_mode must be NULL, \"dhcp\" or \"static\"");
    if (apply < -1 || apply > 1)
        return call_abort(&c, PIC_ETH_ERR_ARG, "apply must be -1 (not sent), 0 or 1");
    if ((ip && strlen(ip) > 64) || (mask && strlen(mask) > 64) || (gw && strlen(gw) > 64) ||
        (name && strlen(name) > 64))
        return call_abort(&c, PIC_ETH_ERR_ARG, "a text argument is longer than 64 bytes");
    if (ip_mode != NULL)
        jw_str(&c.w, "ip_mode", ip_mode);
    if (ip != NULL)
        jw_str(&c.w, "ip", ip);
    if (mask != NULL)
        jw_str(&c.w, "mask", mask);
    if (gw != NULL)
        jw_str(&c.w, "gw", gw);
    if (name != NULL)
        jw_str(&c.w, "name", name);
    if (apply >= 0)
        jw_bool(&c.w, "apply", apply);
    return call_end(&c, out, out_len, NULL, NULL);
}

int PIC_ETH_CALL pic_eth_config_reset(PIC_ETH_HANDLE h, char *out, int out_len)
{
    call_t c;
    if (call_begin(&c, h, "config_reset") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    return call_end(&c, out, out_len, NULL, NULL);
}

int PIC_ETH_CALL pic_eth_i2c_scan(PIC_ETH_HANDLE h, char *out, int out_len)
{
    call_t c;
    if (call_begin(&c, h, "i2c_scan") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    return call_end(&c, out, out_len, NULL, NULL);
}

/* Hex bytes in the forms pic_eth.py to_hex() accepts -> lowercase hex string. -1 if invalid. */
static int norm_hex(const char *in, char *out, size_t cap)
{
    size_t n = 0;
    const char *p = in;
    while (*p) {
        if ((p[0] == '0') && (p[1] == 'x' || p[1] == 'X')) {
            p += 2;
            continue;
        }
        if (*p == ' ' || *p == ',' || *p == ':' || *p == '-' || *p == '_') {
            p++;
            continue;
        }
        if (!is_hex(*p) || n + 1 >= cap)
            return -1;
        out[n++] = (char)((*p >= 'A' && *p <= 'F') ? *p + 32 : *p);
        p++;
    }
    out[n] = 0;
    return (n % 2) ? -1 : (int)n;
}

int PIC_ETH_CALL pic_eth_i2c_xfer(PIC_ETH_HANDLE h, int addr, const char *write_hex, int read_len, char *out,
                                  int out_len)
{
    call_t c;
    char hex[200];
    if (call_begin(&c, h, "i2c_xfer") != PIC_ETH_OK)
        return PIC_ETH_ERR_HANDLE;
    if (write_hex == NULL && read_len < 0)
        return call_abort(&c, PIC_ETH_ERR_ARG, "i2c_xfer needs write data, a read count, or both");
    if (write_hex != NULL && norm_hex(write_hex, hex, sizeof(hex)) < 0)
        return call_abort(&c, PIC_ETH_ERR_ARG, "write_hex is not a list of hex bytes");
    jw_int(&c.w, "addr", addr);
    if (write_hex != NULL)
        jw_str(&c.w, "write", hex);
    if (read_len >= 0)
        jw_int(&c.w, "read", read_len);
    return call_end(&c, out, out_len, NULL, NULL);      /* sent once: run_request uses 1 try for i2c_xfer */
}

/* -------------------------------------------------------------------------------------------- JSON helpers */

static int json_lookup(const char *json, const char *path, jdoc *d, int *tok)
{
    if (json == NULL || path == NULL)
        return fail(NULL, PIC_ETH_ERR_ARG, "json and path are required");
    if (j_parse(d, json, (int)strlen(json)) != 0)
        return fail(NULL, PIC_ETH_ERR_ARG, "not valid JSON");
    *tok = j_path(d, path);
    if (*tok == -2) {
        jdoc_free(d);
        return fail(NULL, PIC_ETH_ERR_ARG, "bad path '%s'", path);
    }
    if (*tok < 0) {
        jdoc_free(d);
        return fail(NULL, PIC_ETH_ERR_NOT_FOUND, "'%s' is not in the JSON text", path);
    }
    return PIC_ETH_OK;
}

int PIC_ETH_CALL pic_eth_json_get(const char *json, const char *path, char *out, int out_len)
{
    jdoc d;
    int tok, r = json_lookup(json, path, &d, &tok);
    if (r != PIC_ETH_OK)
        return r;
    if (d.t[tok].type == JT_STRING) {
        int n = j_unescape(&d, tok, NULL, 0);
        if (n < 0) {
            r = fail(NULL, PIC_ETH_ERR_REPLY, "invalid string");
        } else if (out != NULL && out_len > 0) {
            if (n + 1 > out_len) {
                out[0] = 0;
                r = fail(NULL, PIC_ETH_ERR_BUFFER, "out is %d bytes; the value needs %d", out_len, n + 1);
            } else {
                j_unescape(&d, tok, out, n);
                out[n] = 0;
            }
        }
    } else {
        int n = d.t[tok].end - d.t[tok].start;
        if (copy_out(json + d.t[tok].start, (size_t)n, out, out_len) != PIC_ETH_OK)
            r = fail(NULL, PIC_ETH_ERR_BUFFER, "out is %d bytes; the value needs %d", out_len, n + 1);
    }
    jdoc_free(&d);
    return r == PIC_ETH_OK ? succeed(NULL) : r;
}

int PIC_ETH_CALL pic_eth_json_get_int(const char *json, const char *path, int *value)
{
    jdoc d;
    int tok, ok, r = json_lookup(json, path, &d, &tok);
    long long v;
    if (r != PIC_ETH_OK)
        return r;
    v = j_int(&d, tok, &ok);
    jdoc_free(&d);
    if (!ok || v < INT_MIN || v > INT_MAX)
        return fail(NULL, PIC_ETH_ERR_REPLY, "'%s' is not an integer", path);
    if (value != NULL)
        *value = (int)v;
    return succeed(NULL);
}

int PIC_ETH_CALL pic_eth_json_get_double(const char *json, const char *path, double *value)
{
    jdoc d;
    int tok, r = json_lookup(json, path, &d, &tok);
    double v = 0;
    if (r != PIC_ETH_OK)
        return r;
    if (d.t[tok].type == JT_NUMBER) {
        char buf[64];
        int n = d.t[tok].end - d.t[tok].start;
        if (n >= (int)sizeof(buf))
            n = (int)sizeof(buf) - 1;
        memcpy(buf, json + d.t[tok].start, (size_t)n);
        buf[n] = 0;
        v = strtod(buf, NULL);
    } else if (d.t[tok].type == JT_TRUE || d.t[tok].type == JT_FALSE) {
        v = d.t[tok].type == JT_TRUE;
    } else {
        jdoc_free(&d);
        return fail(NULL, PIC_ETH_ERR_REPLY, "'%s' is not a number", path);
    }
    jdoc_free(&d);
    if (value != NULL)
        *value = v;
    return succeed(NULL);
}
