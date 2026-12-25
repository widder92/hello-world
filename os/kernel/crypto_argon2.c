/*
 * Argon2 (RFC 9106): macht aus einem Passwort einen Schlüssel - mit Absicht
 * langsam und mit viel Speicher, damit sich Passwörter nicht massenhaft
 * durchprobieren lassen. PuTTY schützt seine Schlüsseldateien so.
 *
 * Der Speicher ist eine Tabelle aus Blöcken zu 1 KiB: eine Zeile je "lane",
 * vier Abschnitte je Zeile. Jeder Block entsteht aus seinem Vorgänger und
 * einem früheren, der erst beim Rechnen feststeht - wer Speicher spart, muss
 * diesen immer wieder neu ausrechnen. Gemischt wird mit BLAKE2b.
 */
#include "crypto.h"
#include "memory.h"
#include "string.h"

static inline uint64_t rotr64(uint64_t x, int n)
{
    return (x >> n) | (x << (64 - n));
}

static inline uint64_t get_le64(const uint8_t *p)
{
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}

static inline void put_le(uint8_t *p, uint64_t v, int bytes)
{
    for (int i = 0; i < bytes; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* --- BLAKE2b (RFC 7693) -------------------------------------------------------------------- */

typedef struct {
    uint64_t state[8];
    uint64_t length;
    uint8_t buffer[128];
    size_t used, out_len;
} blake2b_t;

/* dieselben Anfangswerte wie bei SHA-512 */
static const uint64_t start[8] = {
    0x6a09e667f3bcc908, 0xbb67ae8584caa73b, 0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
    0x510e527fade682d1, 0x9b05688c2b3e6c1f, 0x1f83d9abfb41bd6b, 0x5be0cd19137e2179,
};

static const uint8_t order[10][16] = {
    { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15 },
    { 14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3 },
    { 11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4 },
    { 7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8 },
    { 9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13 },
    { 2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9 },
    { 12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11 },
    { 13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10 },
    { 6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5 },
    { 10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0 },
};

static inline void mix(uint64_t *a, uint64_t *b, uint64_t *c, uint64_t *d, uint64_t x, uint64_t y)
{
    *a += *b + x;
    *d = rotr64(*d ^ *a, 32);
    *c += *d;
    *b = rotr64(*b ^ *c, 24);
    *a += *b + y;
    *d = rotr64(*d ^ *a, 16);
    *c += *d;
    *b = rotr64(*b ^ *c, 63);
}

static void blake2b_block(blake2b_t *ctx, bool last)
{
    uint64_t v[16], m[16];
    for (int i = 0; i < 8; i++) {
        v[i] = ctx->state[i];
        v[i + 8] = start[i];
    }
    v[12] ^= ctx->length;
    if (last)
        v[14] = ~v[14];
    for (int i = 0; i < 16; i++)
        m[i] = get_le64(ctx->buffer + 8 * i);
    for (int round = 0; round < 12; round++) {
        const uint8_t *o = order[round % 10];
        for (int i = 0; i < 4; i++)     /* die vier Spalten, dann die vier Diagonalen */
            mix(&v[i], &v[4 + i], &v[8 + i], &v[12 + i], m[o[2 * i]], m[o[2 * i + 1]]);
        for (int i = 0; i < 4; i++)
            mix(&v[i], &v[4 + (i + 1) % 4], &v[8 + (i + 2) % 4], &v[12 + (i + 3) % 4],
                m[o[8 + 2 * i]], m[o[9 + 2 * i]]);
    }
    for (int i = 0; i < 8; i++)
        ctx->state[i] ^= v[i] ^ v[i + 8];
}

static void blake2b_init(blake2b_t *ctx, size_t out_len)
{
    memset(ctx, 0, sizeof(*ctx));
    memcpy(ctx->state, start, sizeof(start));
    ctx->state[0] ^= 0x01010000 ^ out_len;
    ctx->out_len = out_len;
}

static void blake2b_update(blake2b_t *ctx, const void *data, size_t len)
{
    const uint8_t *p = data;
    while (len > 0) {
        if (ctx->used == sizeof(ctx->buffer)) {     /* es kommt noch etwas: nicht der letzte */
            ctx->length += sizeof(ctx->buffer);
            blake2b_block(ctx, false);
            ctx->used = 0;
        }
        size_t n = sizeof(ctx->buffer) - ctx->used;
        n = n < len ? n : len;
        memcpy(ctx->buffer + ctx->used, p, n);
        ctx->used += n;
        p += n;
        len -= n;
    }
}

static void blake2b_final(blake2b_t *ctx, uint8_t *out)
{
    uint8_t all[64];
    ctx->length += ctx->used;
    memset(ctx->buffer + ctx->used, 0, sizeof(ctx->buffer) - ctx->used);
    blake2b_block(ctx, true);
    for (int i = 0; i < 8; i++)
        put_le(all + 8 * i, ctx->state[i], 8);
    memcpy(out, all, ctx->out_len);
    memset(all, 0, sizeof(all));
    memset(ctx, 0, sizeof(*ctx));
}

static void hash_u32(blake2b_t *ctx, uint32_t v)
{
    uint8_t b[4];
    put_le(b, v, 4);
    blake2b_update(ctx, b, 4);
}

/* Derselbe Hash, aber beliebig lang: überlappende Stücke, von denen je 32 Bytes zählen */
static void long_hash(const uint8_t *data, size_t len, uint8_t *out, size_t out_len)
{
    uint8_t v[64];
    blake2b_t ctx;
    blake2b_init(&ctx, out_len < 64 ? out_len : 64);
    hash_u32(&ctx, (uint32_t)out_len);
    blake2b_update(&ctx, data, len);
    if (out_len <= 64) {
        blake2b_final(&ctx, out);
        return;
    }
    blake2b_final(&ctx, v);
    while (out_len > 64) {
        memcpy(out, v, 32);
        out += 32;
        out_len -= 32;
        blake2b_init(&ctx, out_len < 64 ? out_len : 64);
        blake2b_update(&ctx, v, 64);
        blake2b_final(&ctx, v);
    }
    memcpy(out, v, out_len);
    memset(v, 0, sizeof(v));
}

/* --- Argon2 ----------------------------------------------------------------------------------- */

#define WORDS  128                      /* ein Block: 1024 Bytes */
#define SLICES 4

typedef struct {
    uint64_t w[WORDS];
} block_t;

/* Wie mix(), nur mit einer Multiplikation: Die geht auf Spezialhardware kaum schneller. */
static inline uint64_t add(uint64_t a, uint64_t b)
{
    return a + b + 2 * (a & 0xFFFFFFFF) * (b & 0xFFFFFFFF);
}

static inline void mix_hard(uint64_t *a, uint64_t *b, uint64_t *c, uint64_t *d)
{
    *a = add(*a, *b);
    *d = rotr64(*d ^ *a, 32);
    *c = add(*c, *d);
    *b = rotr64(*b ^ *c, 24);
    *a = add(*a, *b);
    *d = rotr64(*d ^ *a, 16);
    *c = add(*c, *d);
    *b = rotr64(*b ^ *c, 63);
}

/* Mischt 16 Wörter: Paare ab w, die Paare liegen step Wörter auseinander. */
static inline void mix_16(uint64_t *w, int step)
{
    uint64_t *v[16];
    for (int i = 0; i < 16; i++)
        v[i] = w + (i / 2) * step + i % 2;
    for (int i = 0; i < 4; i++)
        mix_hard(v[i], v[4 + i], v[8 + i], v[12 + i]);
    for (int i = 0; i < 4; i++)
        mix_hard(v[i], v[4 + (i + 1) % 4], v[8 + (i + 2) % 4], v[12 + (i + 3) % 4]);
}

/* out (^=) Mischung aus a und b */
static void compress(block_t *out, const block_t *a, const block_t *b, bool keep)
{
    block_t r, z;
    for (int i = 0; i < WORDS; i++)
        z.w[i] = r.w[i] = a->w[i] ^ b->w[i];
    for (int i = 0; i < 8; i++)
        mix_16(z.w + 16 * i, 2);
    for (int i = 0; i < 8; i++)
        mix_16(z.w + 2 * i, 16);
    for (int i = 0; i < WORDS; i++)
        out->w[i] = (keep ? out->w[i] : 0) ^ r.w[i] ^ z.w[i];
}

typedef struct {
    argon2_t type;
    block_t *table;
    uint32_t passes, lanes, lane_len, segment;
} work_t;

/* Ein Abschnitt einer Zeile */
static void fill(const work_t *a, uint32_t pass, uint32_t lane, uint32_t slice)
{
    /* Wo der frühere Block liegt, hängt hier nicht vom Passwort ab. */
    const bool blind = a->type == ARGON2_I || (a->type == ARGON2_ID && pass == 0 && slice < 2);
    static const block_t zero;
    block_t input = { .w = { pass, lane, slice, (uint64_t)a->lanes * a->lane_len, a->passes, a->type } };
    block_t places;
    block_t *row = a->table + (size_t)lane * a->lane_len;

    for (uint32_t i = pass == 0 && slice == 0 ? 2 : 0; i < a->segment; i++) {
        const uint32_t at = slice * a->segment + i;
        const block_t *before = &row[(at ? at : a->lane_len) - 1];
        if (blind && (i % WORDS == 0 || input.w[6] == 0)) {
            input.w[6]++;
            compress(&places, &zero, &input, false);
            compress(&places, &zero, &places, false);
        }
        const uint64_t place = blind ? places.w[i % WORDS] : before->w[0];

        /* Aus welcher Zeile, und wie viele Blöcke stehen dort zur Wahl? */
        const uint32_t from = pass == 0 && slice == 0 ? lane : (uint32_t)(place >> 32) % a->lanes;
        uint32_t area = pass == 0 ? slice * a->segment : a->lane_len - a->segment;
        if (from == lane)
            area += i - 1;
        else if (i == 0)
            area--;
        const uint64_t x = (place & 0xFFFFFFFF) * (place & 0xFFFFFFFF) >> 32;
        const uint32_t back = area - 1 - (uint32_t)(area * x >> 32);
        const uint32_t first = pass == 0 || slice == SLICES - 1 ? 0 : (slice + 1) * a->segment;
        const block_t *other = a->table + (size_t)from * a->lane_len + (first + back) % a->lane_len;
        compress(&row[at], before, other, pass > 0);
    }
}

bool argon2(argon2_t type, const void *password, size_t password_len, const uint8_t *salt,
            size_t salt_len, uint32_t memory_kib, uint32_t passes, uint32_t lanes, uint8_t *out,
            size_t out_len)
{
    uint8_t seed[64 + 8], bytes[sizeof(block_t)];
    if (passes == 0 || lanes == 0 || lanes > 64 || memory_kib / 8 < lanes || out_len < 4)
        return false;
    work_t a = { .type = type, .passes = passes, .lanes = lanes };
    a.segment = memory_kib / (SLICES * lanes);
    a.lane_len = SLICES * a.segment;
    const size_t size = (size_t)a.lanes * a.lane_len * sizeof(block_t);
    a.table = kmalloc(size);
    if (!a.table)
        return false;

    blake2b_t ctx;
    blake2b_init(&ctx, 64);
    hash_u32(&ctx, lanes);
    hash_u32(&ctx, (uint32_t)out_len);
    hash_u32(&ctx, memory_kib);
    hash_u32(&ctx, passes);
    hash_u32(&ctx, 0x13);               /* Version 1.3 */
    hash_u32(&ctx, type);
    hash_u32(&ctx, (uint32_t)password_len);
    blake2b_update(&ctx, password, password_len);
    hash_u32(&ctx, (uint32_t)salt_len);
    blake2b_update(&ctx, salt, salt_len);
    hash_u32(&ctx, 0);                  /* weder zusätzliches Geheimnis noch weitere Daten */
    hash_u32(&ctx, 0);
    blake2b_final(&ctx, seed);

    for (uint32_t lane = 0; lane < lanes; lane++) {
        put_le(seed + 68, lane, 4);
        for (uint32_t i = 0; i < 2; i++) {
            put_le(seed + 64, i, 4);
            long_hash(seed, sizeof(seed), bytes, sizeof(bytes));
            for (int k = 0; k < WORDS; k++)
                a.table[(size_t)lane * a.lane_len + i].w[k] = get_le64(bytes + 8 * k);
        }
    }
    for (uint32_t pass = 0; pass < passes; pass++) {
        for (uint32_t slice = 0; slice < SLICES; slice++) {
            for (uint32_t lane = 0; lane < lanes; lane++)
                fill(&a, pass, lane, slice);
        }
    }

    block_t *last = &a.table[a.lane_len - 1];       /* die letzten Blöcke aller Zeilen */
    for (uint32_t lane = 1; lane < lanes; lane++) {
        for (int k = 0; k < WORDS; k++)
            last->w[k] ^= a.table[(size_t)(lane + 1) * a.lane_len - 1].w[k];
    }
    for (int k = 0; k < WORDS; k++)
        put_le(bytes + 8 * k, last->w[k], 8);
    long_hash(bytes, sizeof(bytes), out, out_len);
    memset(seed, 0, sizeof(seed));
    memset(bytes, 0, sizeof(bytes));
    memset(a.table, 0, size);
    kfree(a.table);
    return true;
}
