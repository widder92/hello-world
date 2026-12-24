/*
 * Das Format, in dem SSH Zahlen und Texte verschickt - und in dem auch
 * Schlüsseldateien aufgebaut sind: Zahlen mit dem höchstwertigen Byte zuerst,
 * vor jedem Text seine Länge.
 */
#pragma once

#include "net.h"
#include "string.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* --- Zusammenbauen ----------------------------------------------------------------------- */

typedef struct {
    uint8_t *data;
    size_t len, cap;
} out_t;

static inline void put_bytes(out_t *o, const void *data, size_t len)
{
    if (o->len + len > o->cap) {
        o->len = o->cap + 1;            /* markiert den Überlauf */
        return;
    }
    memcpy(o->data + o->len, data, len);
    o->len += len;
}

static inline void put_u8(out_t *o, uint8_t v)
{
    put_bytes(o, &v, 1);
}

static inline void put_u32(out_t *o, uint32_t v)
{
    uint8_t b[4];
    put_be32(b, v);
    put_bytes(o, b, 4);
}

static inline void put_string(out_t *o, const void *data, size_t len)
{
    put_u32(o, (uint32_t)len);
    put_bytes(o, data, len);
}

static inline void put_text(out_t *o, const char *text)
{
    put_string(o, text, strlen(text));
}

/* Eine Zahl beliebiger Länge (höchstwertiges Byte zuerst); davor eine 0, damit sie positiv bleibt */
static inline void put_number(out_t *o, const uint8_t *data, size_t len)
{
    while (len > 0 && *data == 0) {
        data++;
        len--;
    }
    const bool zero = len > 0 && (*data & 0x80);
    put_u32(o, (uint32_t)(len + zero));
    if (zero)
        put_u8(o, 0);
    put_bytes(o, data, len);
}

/* --- Zerlegen ---------------------------------------------------------------------------- */

typedef struct {
    const uint8_t *p, *end;
    bool bad;
} in_t;

static inline uint8_t get_u8(in_t *i)
{
    if (i->p >= i->end) {
        i->bad = true;
        return 0;
    }
    return *i->p++;
}

static inline uint32_t get_u32(in_t *i)
{
    if (i->end - i->p < 4) {
        i->bad = true;
        i->p = i->end;
        return 0;
    }
    uint32_t v = get_be32(i->p);
    i->p += 4;
    return v;
}

static inline void get_string(in_t *i, const uint8_t **data, size_t *len)
{
    uint32_t n = get_u32(i);
    if ((size_t)(i->end - i->p) < n) {
        i->bad = true;
        n = 0;
    }
    *data = i->p;
    *len = n;
    i->p += n;
}

static inline bool string_is(const uint8_t *data, size_t len, const char *text)
{
    return strlen(text) == len && memcmp(data, text, len) == 0;
}

/* --- Base64 --------------------------------------------------------------------------------- */

/* out braucht Platz für 4 Zeichen je angefangene 3 Bytes und das Nullbyte. */
static inline size_t base64_encode(const uint8_t *data, size_t len, char *out)
{
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = 0;
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t v = (uint32_t)data[i] << 16 | (i + 1 < len ? (uint32_t)data[i + 1] << 8 : 0) |
                           (i + 2 < len ? data[i + 2] : 0);
        out[n++] = alphabet[v >> 18];
        out[n++] = alphabet[v >> 12 & 63];
        out[n++] = i + 1 < len ? alphabet[v >> 6 & 63] : '=';
        out[n++] = i + 2 < len ? alphabet[v & 63] : '=';
    }
    out[n] = '\0';
    return n;
}
