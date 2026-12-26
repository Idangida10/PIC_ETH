/**
 * @file    json.h
 * @brief   Tiny JSON support for the protocol: a parser for one flat request
 *          object, a bounded writer for responses and a small path reader
 *          (used to show replies as text on the USB terminal).
 */
#ifndef APP_JSON_H
#define APP_JSON_H

#include <stdint.h>
#include <stdbool.h>

#define JSON_MAX_KEYS       16u
#define JSON_MAX_KEY_LEN    23u
#define JSON_MAX_STR_LEN    64u

typedef enum { JV_STR = 0, JV_INT, JV_BOOL, JV_NULL } json_type_t;

typedef struct {
    char        key[JSON_MAX_KEY_LEN + 1u];
    json_type_t type;
    char        str[JSON_MAX_STR_LEN + 1u];
    int32_t     num;
    bool        b;
} json_kv_t;

typedef struct {
    json_kv_t kv[JSON_MAX_KEYS];
    unsigned  n;
} json_obj_t;

/** Parse one flat JSON object. Returns false on any syntax error, nesting,
 *  floating point numbers, \u escapes, too many keys or too long strings. */
bool json_parse_flat(const char *text, uint16_t len, json_obj_t *out);

const json_kv_t *json_find(const json_obj_t *o, const char *key);

/** Typed getters. Return false if the key is absent; set *bad if present with
 *  the wrong type/range. */
bool json_get_str(const json_obj_t *o, const char *key, const char **val, bool *bad);
bool json_get_int(const json_obj_t *o, const char *key, int32_t *val, bool *bad);   /* int or "0x.." / decimal string */
bool json_get_bool(const json_obj_t *o, const char *key, bool *val, bool *bad);     /* true/false or 0/1 */

/* ---------------- writer ---------------- */
#define JW_MAX_DEPTH    4u

typedef struct {
    char    *buf;
    uint16_t cap;
    uint16_t len;
    bool     overflow;
    uint8_t  depth;
    uint8_t  count[JW_MAX_DEPTH + 1u];
} jw_t;

void jw_init(jw_t *w, char *buf, uint16_t cap);
void jw_obj_begin(jw_t *w, const char *key);    /* key NULL: root or array element */
void jw_obj_end(jw_t *w);
void jw_arr_begin(jw_t *w, const char *key);
void jw_arr_end(jw_t *w);
void jw_str(jw_t *w, const char *key, const char *val);    /* val NULL -> null */
void jw_int(jw_t *w, const char *key, int32_t v);
void jw_uint(jw_t *w, const char *key, uint32_t v);
void jw_bool(jw_t *w, const char *key, bool v);
void jw_null(jw_t *w, const char *key);
void jw_tenths(jw_t *w, const char *key, int32_t tenths);  /* 365 -> 36.5 */
void jw_raw(jw_t *w, const char *text);                     /* append verbatim */

/** Save/restore the writer state (used to drop partial output on errors). */
typedef struct { uint16_t len; uint8_t depth; uint8_t count[JW_MAX_DEPTH + 1u]; } jw_mark_t;
void jw_mark(const jw_t *w, jw_mark_t *m);
void jw_rewind(jw_t *w, const jw_mark_t *m);

/* ---------------- reader ----------------
 * For the USB terminal: finds values in a reply produced by the writer above
 * so it can be shown as text. Not a validating parser. */

/** Value at `path` in `json`: member names and array indices separated by
 *  '.', e.g. "usb.dtr", "selftest.fail.0", "pins.3.mode"; "" = the whole text.
 *  Returns a pointer to the first character of the value (its length in *len),
 *  or NULL if the path does not exist. */
const char *jr_find(const char *json, const char *path, uint16_t *len);

/** String value (unescaped); numbers, true, false and null as their text.
 *  Truncated to cap - 1 characters. False if the path does not exist. */
bool jr_str(const char *json, const char *path, char *out, uint16_t cap);

/** Integer value (no fraction). */
bool jr_int(const char *json, const char *path, int32_t *v);

/** true / false value. */
bool jr_bool(const char *json, const char *path, bool *v);

/** Elements of an array or members of an object; -1 if absent or a scalar. */
int  jr_count(const char *json, const char *path);

#endif /* APP_JSON_H */
