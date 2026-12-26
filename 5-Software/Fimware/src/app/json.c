/**
 * @file    json.c
 * @brief   Flat JSON request parser, bounded JSON writer, path reader.
 */
#include <string.h>
#include "app/json.h"

/* ------------------------------------------------------------------ */
/* Parser                                                              */
/* ------------------------------------------------------------------ */
typedef struct {
    const char *p;
    const char *end;
} cur_t;

static void skip_ws(cur_t *c)
{
    while ((c->p < c->end) && ((*c->p == ' ') || (*c->p == '\t') || (*c->p == '\r') || (*c->p == '\n'))) {
        c->p++;
    }
}

static bool parse_string(cur_t *c, char *out, unsigned cap)
{
    unsigned n = 0u;
    if ((c->p >= c->end) || (*c->p != '"')) {
        return false;
    }
    c->p++;
    while (c->p < c->end) {
        char ch = *c->p++;
        if (ch == '"') {
            out[n] = '\0';
            return true;
        }
        if ((unsigned char)ch < 0x20u) {
            return false;               /* raw control character */
        }
        if (ch == '\\') {
            if (c->p >= c->end) {
                return false;
            }
            ch = *c->p++;
            switch (ch) {
            case '"':  ch = '"';  break;
            case '\\': ch = '\\'; break;
            case '/':  ch = '/';  break;
            case 'b':  ch = '\b'; break;
            case 'f':  ch = '\f'; break;
            case 'n':  ch = '\n'; break;
            case 'r':  ch = '\r'; break;
            case 't':  ch = '\t'; break;
            default:   return false;    /* \u and unknown escapes refused */
            }
        }
        if (n >= cap) {
            return false;
        }
        out[n++] = ch;
    }
    return false;
}

static bool match_word(cur_t *c, const char *w)
{
    size_t n = strlen(w);
    if ((size_t)(c->end - c->p) < n) {
        return false;
    }
    if (memcmp(c->p, w, n) != 0) {
        return false;
    }
    c->p += n;
    return true;
}

static bool parse_int(cur_t *c, int32_t *v)
{
    bool neg = false;
    int64_t acc = 0;
    unsigned digits = 0u;

    if ((c->p < c->end) && (*c->p == '-')) {
        neg = true;
        c->p++;
    }
    while ((c->p < c->end) && (*c->p >= '0') && (*c->p <= '9')) {
        acc = acc * 10 + (*c->p - '0');
        c->p++;
        if ((++digits > 10u) || (acc > 2147483648LL)) {
            return false;
        }
    }
    if (digits == 0u) {
        return false;
    }
    if ((c->p < c->end) && ((*c->p == '.') || (*c->p == 'e') || (*c->p == 'E'))) {
        return false;                   /* no floating point */
    }
    if (neg) {
        acc = -acc;
    }
    if ((acc > 2147483647LL) || (acc < -2147483648LL)) {
        return false;
    }
    *v = (int32_t)acc;
    return true;
}

bool json_parse_flat(const char *text, uint16_t len, json_obj_t *out)
{
    cur_t c;
    c.p = text;
    c.end = text + len;
    out->n = 0u;

    skip_ws(&c);
    if ((c.p >= c.end) || (*c.p != '{')) {
        return false;
    }
    c.p++;
    skip_ws(&c);
    if ((c.p < c.end) && (*c.p == '}')) {
        c.p++;
        skip_ws(&c);
        return c.p == c.end;
    }

    for (;;) {
        json_kv_t *kv;
        if (out->n >= JSON_MAX_KEYS) {
            return false;
        }
        kv = &out->kv[out->n];
        memset(kv, 0, sizeof(*kv));

        skip_ws(&c);
        if (!parse_string(&c, kv->key, JSON_MAX_KEY_LEN)) {
            return false;
        }
        skip_ws(&c);
        if ((c.p >= c.end) || (*c.p != ':')) {
            return false;
        }
        c.p++;
        skip_ws(&c);
        if (c.p >= c.end) {
            return false;
        }
        if (*c.p == '"') {
            kv->type = JV_STR;
            if (!parse_string(&c, kv->str, JSON_MAX_STR_LEN)) {
                return false;
            }
        } else if (match_word(&c, "true")) {
            kv->type = JV_BOOL;
            kv->b = true;
        } else if (match_word(&c, "false")) {
            kv->type = JV_BOOL;
            kv->b = false;
        } else if (match_word(&c, "null")) {
            kv->type = JV_NULL;
        } else if ((*c.p == '-') || ((*c.p >= '0') && (*c.p <= '9'))) {
            kv->type = JV_INT;
            if (!parse_int(&c, &kv->num)) {
                return false;
            }
        } else {
            return false;               /* objects, arrays, garbage */
        }
        out->n++;

        skip_ws(&c);
        if (c.p >= c.end) {
            return false;
        }
        if (*c.p == ',') {
            c.p++;
            continue;
        }
        if (*c.p == '}') {
            c.p++;
            skip_ws(&c);
            return c.p == c.end;
        }
        return false;
    }
}

const json_kv_t *json_find(const json_obj_t *o, const char *key)
{
    unsigned i;
    for (i = 0u; i < o->n; i++) {
        if (strcmp(o->kv[i].key, key) == 0) {
            return &o->kv[i];
        }
    }
    return NULL;
}

bool json_get_str(const json_obj_t *o, const char *key, const char **val, bool *bad)
{
    const json_kv_t *kv = json_find(o, key);
    if (kv == NULL) {
        return false;
    }
    if (kv->type != JV_STR) {
        *bad = true;
        return false;
    }
    *val = kv->str;
    return true;
}

static bool str_to_int(const char *s, int32_t *v)
{
    uint32_t acc = 0u;
    unsigned digits = 0u;
    if ((s[0] == '0') && ((s[1] == 'x') || (s[1] == 'X'))) {
        s += 2;
        while (*s != '\0') {
            char ch = *s++;
            uint32_t d;
            if ((ch >= '0') && (ch <= '9')) { d = (uint32_t)(ch - '0'); }
            else if ((ch >= 'a') && (ch <= 'f')) { d = (uint32_t)(ch - 'a' + 10); }
            else if ((ch >= 'A') && (ch <= 'F')) { d = (uint32_t)(ch - 'A' + 10); }
            else { return false; }
            if (++digits > 8u) {
                return false;
            }
            acc = (acc << 4) | d;
        }
    } else {
        while (*s != '\0') {
            char ch = *s++;
            if ((ch < '0') || (ch > '9') || (++digits > 9u)) {
                return false;
            }
            acc = acc * 10u + (uint32_t)(ch - '0');
        }
    }
    if ((digits == 0u) || (acc > 0x7FFFFFFFUL)) {
        return false;
    }
    *v = (int32_t)acc;
    return true;
}

bool json_get_int(const json_obj_t *o, const char *key, int32_t *val, bool *bad)
{
    const json_kv_t *kv = json_find(o, key);
    if (kv == NULL) {
        return false;
    }
    if (kv->type == JV_INT) {
        *val = kv->num;
        return true;
    }
    if ((kv->type == JV_STR) && str_to_int(kv->str, val)) {
        return true;
    }
    *bad = true;
    return false;
}

bool json_get_bool(const json_obj_t *o, const char *key, bool *val, bool *bad)
{
    const json_kv_t *kv = json_find(o, key);
    if (kv == NULL) {
        return false;
    }
    if (kv->type == JV_BOOL) {
        *val = kv->b;
        return true;
    }
    if ((kv->type == JV_INT) && ((kv->num == 0) || (kv->num == 1))) {
        *val = (kv->num == 1);
        return true;
    }
    *bad = true;
    return false;
}

/* ------------------------------------------------------------------ */
/* Writer                                                              */
/* ------------------------------------------------------------------ */
static void put(jw_t *w, const char *s, uint16_t n)
{
    if ((uint32_t)w->len + n >= w->cap) {
        w->overflow = true;
        return;
    }
    memcpy(&w->buf[w->len], s, n);
    w->len = (uint16_t)(w->len + n);
    w->buf[w->len] = '\0';
}

static void putc_(jw_t *w, char ch)
{
    put(w, &ch, 1u);
}

static void put_escaped(jw_t *w, const char *s)
{
    putc_(w, '"');
    while (*s != '\0') {
        char ch = *s++;
        if ((ch == '"') || (ch == '\\')) {
            putc_(w, '\\');
            putc_(w, ch);
        } else if ((unsigned char)ch < 0x20u) {
            putc_(w, ' ');              /* control characters are not expected */
        } else {
            putc_(w, ch);
        }
    }
    putc_(w, '"');
}

static void member(jw_t *w, const char *key)
{
    if (w->count[w->depth]++ != 0u) {
        putc_(w, ',');
    }
    if (key != NULL) {
        put_escaped(w, key);
        putc_(w, ':');
    }
}

void jw_init(jw_t *w, char *buf, uint16_t cap)
{
    memset(w, 0, sizeof(*w));
    w->buf = buf;
    w->cap = cap;
    if (cap > 0u) {
        buf[0] = '\0';
    }
}

static void open_(jw_t *w, const char *key, char ch)
{
    if (w->depth > 0u || w->count[0] != 0u) {
        member(w, key);
    } else {
        w->count[0] = 1u;               /* root */
    }
    putc_(w, ch);
    if (w->depth < JW_MAX_DEPTH) {
        w->depth++;
        w->count[w->depth] = 0u;
    } else {
        w->overflow = true;
    }
}

static void close_(jw_t *w, char ch)
{
    putc_(w, ch);
    if (w->depth > 0u) {
        w->depth--;
    }
}

void jw_obj_begin(jw_t *w, const char *key) { open_(w, key, '{'); }
void jw_obj_end(jw_t *w)                    { close_(w, '}'); }
void jw_arr_begin(jw_t *w, const char *key) { open_(w, key, '['); }
void jw_arr_end(jw_t *w)                    { close_(w, ']'); }

void jw_str(jw_t *w, const char *key, const char *val)
{
    member(w, key);
    if (val == NULL) {
        put(w, "null", 4u);
    } else {
        put_escaped(w, val);
    }
}

static void put_uint(jw_t *w, uint32_t v)
{
    char tmp[11];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    } while (v != 0u);
    while (n > 0) {
        putc_(w, tmp[--n]);
    }
}

void jw_int(jw_t *w, const char *key, int32_t v)
{
    member(w, key);
    if (v < 0) {
        putc_(w, '-');
        put_uint(w, (uint32_t)(-(v + 1)) + 1u);
    } else {
        put_uint(w, (uint32_t)v);
    }
}

void jw_uint(jw_t *w, const char *key, uint32_t v)
{
    member(w, key);
    put_uint(w, v);
}

void jw_bool(jw_t *w, const char *key, bool v)
{
    member(w, key);
    if (v) {
        put(w, "true", 4u);
    } else {
        put(w, "false", 5u);
    }
}

void jw_null(jw_t *w, const char *key)
{
    member(w, key);
    put(w, "null", 4u);
}

void jw_tenths(jw_t *w, const char *key, int32_t tenths)
{
    uint32_t a;
    member(w, key);
    if (tenths < 0) {
        putc_(w, '-');
        a = (uint32_t)(-(tenths + 1)) + 1u;
    } else {
        a = (uint32_t)tenths;
    }
    put_uint(w, a / 10u);
    putc_(w, '.');
    putc_(w, (char)('0' + (a % 10u)));
}

void jw_raw(jw_t *w, const char *text)
{
    put(w, text, (uint16_t)strlen(text));
}

void jw_mark(const jw_t *w, jw_mark_t *m)
{
    m->len = w->len;
    m->depth = w->depth;
    memcpy(m->count, w->count, sizeof(m->count));
}

void jw_rewind(jw_t *w, const jw_mark_t *m)
{
    w->len = m->len;
    w->depth = m->depth;
    memcpy(w->count, m->count, sizeof(w->count));
    w->overflow = false;
    if (w->cap > 0u) {
        w->buf[w->len] = '\0';
    }
}

/* ------------------------------------------------------------------ */
/* Reader                                                              */
/* ------------------------------------------------------------------ */
static const char *jr_ws(const char *p)
{
    while ((*p == ' ') || (*p == '\t') || (*p == '\r') || (*p == '\n')) {
        p++;
    }
    return p;
}

/* p at a value: returns the character after it, NULL on malformed text */
static const char *jr_skip(const char *p)
{
    p = jr_ws(p);
    if (*p == '"') {
        p++;
        while ((*p != '\0') && (*p != '"')) {
            if (*p == '\\') {
                p++;
                if (*p == '\0') {
                    return NULL;
                }
            }
            p++;
        }
        return (*p == '"') ? (p + 1) : NULL;
    }
    if ((*p == '{') || (*p == '[')) {
        unsigned depth = 0u;
        do {
            if (*p == '"') {
                p = jr_skip(p);
                if (p == NULL) {
                    return NULL;
                }
                continue;
            }
            if ((*p == '{') || (*p == '[')) {
                depth++;
            } else if ((*p == '}') || (*p == ']')) {
                depth--;
            } else if (*p == '\0') {
                return NULL;
            } else {
                /* other characters */
            }
            p++;
        } while (depth > 0u);
        return p;
    }
    while ((*p != '\0') && (*p != ',') && (*p != '}') && (*p != ']') &&
           (*p != ' ') && (*p != '\t') && (*p != '\r') && (*p != '\n')) {
        p++;
    }
    return p;
}

const char *jr_find(const char *json, const char *path, uint16_t *len)
{
    const char *p = jr_ws(json);
    const char *end;

    while (*path != '\0') {
        char seg[JSON_MAX_KEY_LEN + 1u];
        unsigned n = 0u;
        while ((*path != '\0') && (*path != '.')) {
            if (n < JSON_MAX_KEY_LEN) {
                seg[n++] = *path;
            }
            path++;
        }
        seg[n] = '\0';
        if (*path == '.') {
            path++;
        }

        if (*p == '{') {
            bool found = false;
            p = jr_ws(p + 1);
            while (*p == '"') {
                const char *k = p + 1;
                const char *q = jr_skip(p);
                size_t klen;
                if (q == NULL) {
                    return NULL;
                }
                klen = (size_t)(q - 1 - k);
                q = jr_ws(q);
                if (*q != ':') {
                    return NULL;
                }
                q = jr_ws(q + 1);
                if ((klen == n) && (memcmp(k, seg, n) == 0)) {
                    p = q;
                    found = true;
                    break;
                }
                q = jr_skip(q);
                if (q == NULL) {
                    return NULL;
                }
                q = jr_ws(q);
                if (*q == ',') {
                    q = jr_ws(q + 1);
                }
                p = q;
            }
            if (!found) {
                return NULL;
            }
        } else if (*p == '[') {
            unsigned idx = 0u;
            unsigned i;
            if (n == 0u) {
                return NULL;
            }
            for (i = 0u; i < n; i++) {
                if ((seg[i] < '0') || (seg[i] > '9')) {
                    return NULL;
                }
                idx = idx * 10u + (unsigned)(seg[i] - '0');
            }
            p = jr_ws(p + 1);
            if (*p == ']') {
                return NULL;
            }
            for (i = 0u; i < idx; i++) {
                p = jr_skip(p);
                if (p == NULL) {
                    return NULL;
                }
                p = jr_ws(p);
                if (*p != ',') {
                    return NULL;
                }
                p = jr_ws(p + 1);
            }
        } else {
            return NULL;
        }
    }
    end = jr_skip(p);
    if ((end == NULL) || (end == p)) {
        return NULL;
    }
    *len = (uint16_t)(end - p);
    return p;
}

bool jr_str(const char *json, const char *path, char *out, uint16_t cap)
{
    uint16_t len;
    uint16_t n = 0u;
    const char *p = jr_find(json, path, &len);

    if ((p == NULL) || (cap == 0u)) {
        return false;
    }
    if (*p == '"') {
        const char *e = p + len - 1u;   /* closing quote */
        p++;
        while ((p < e) && (n + 1u < cap)) {
            char ch = *p++;
            if ((ch == '\\') && (p < e)) {
                ch = *p++;
                switch (ch) {
                case 'n': ch = '\n'; break;
                case 'r': ch = '\r'; break;
                case 't': ch = '\t'; break;
                case 'b': ch = '\b'; break;
                case 'f': ch = '\f'; break;
                case 'u': {             /* \u00XX: the byte; others '?' */
                    unsigned v = 0u;
                    unsigned k;
                    for (k = 0u; (k < 4u) && (p < e); k++) {
                        char h = *p++;
                        v <<= 4;
                        if ((h >= '0') && (h <= '9')) {
                            v |= (unsigned)(h - '0');
                        } else if (((h | 0x20) >= 'a') && ((h | 0x20) <= 'f')) {
                            v |= (unsigned)((h | 0x20) - 'a' + 10);
                        } else {
                            v = 0xFFFFu;
                        }
                    }
                    ch = ((v >= 0x20u) && (v < 0x7Fu)) ? (char)v : '?';
                    break;
                }
                default:  break;        /* \" \\ \/ */
                }
            }
            out[n++] = ch;
        }
    } else {
        while ((n < len) && (n + 1u < cap)) {
            out[n] = p[n];
            n++;
        }
    }
    out[n] = '\0';
    return true;
}

bool jr_int(const char *json, const char *path, int32_t *v)
{
    uint16_t len;
    const char *p = jr_find(json, path, &len);
    int64_t acc = 0;
    bool neg = false;
    uint16_t i = 0u;

    if (p == NULL) {
        return false;
    }
    if (p[0] == '-') {
        neg = true;
        i = 1u;
    }
    if (i >= len) {
        return false;
    }
    for (; i < len; i++) {
        if ((p[i] < '0') || (p[i] > '9') || (acc > 2147483647LL)) {
            return false;
        }
        acc = acc * 10 + (p[i] - '0');
    }
    if (neg) {
        acc = -acc;
    }
    if ((acc > 2147483647LL) || (acc < -2147483648LL)) {
        return false;
    }
    *v = (int32_t)acc;
    return true;
}

bool jr_bool(const char *json, const char *path, bool *v)
{
    uint16_t len;
    const char *p = jr_find(json, path, &len);
    if ((p != NULL) && (len == 4u) && (memcmp(p, "true", 4u) == 0)) {
        *v = true;
        return true;
    }
    if ((p != NULL) && (len == 5u) && (memcmp(p, "false", 5u) == 0)) {
        *v = false;
        return true;
    }
    return false;
}

int jr_count(const char *json, const char *path)
{
    uint16_t len;
    const char *p = jr_find(json, path, &len);
    const char *e;
    int n = 0;

    if ((p == NULL) || ((*p != '[') && (*p != '{'))) {
        return -1;
    }
    e = p + len - 1;                    /* closing bracket */
    p = jr_ws(p + 1);
    while (p < e) {
        p = jr_skip(p);                 /* element, or key of a member */
        if (p == NULL) {
            return -1;
        }
        p = jr_ws(p);
        if (*p == ':') {
            p = jr_skip(p + 1);         /* member value */
            if (p == NULL) {
                return -1;
            }
            p = jr_ws(p);
        }
        n++;
        if (*p == ',') {
            p = jr_ws(p + 1);
        } else {
            break;
        }
    }
    return n;
}
