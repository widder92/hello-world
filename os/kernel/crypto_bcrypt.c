/*
 * Aus einem Passwort einen Schlüssel machen, wie es OpenSSH für geschützte
 * Schlüsseldateien tut ("bcrypt_pbkdf"). Das Verfahren ist absichtlich
 * langsam: Wer die Datei stiehlt, soll nicht viele Passwörter in der Sekunde
 * durchprobieren können.
 *
 * Darunter liegt die Blockchiffre Blowfish. Ihre Anfangstabellen sind die
 * ersten Nachkommastellen der Kreiszahl Pi; sie werden hier ausgerechnet
 * statt abgetippt.
 */
#include "crypto.h"
#include "memory.h"
#include "string.h"

#define P_WORDS 18
#define WORDS   (P_WORDS + 4 * 256)     /* so viele 32-Bit-Worte von Pi */
#define SPARE   2                       /* zusätzliche Stellen gegen Rundungsfehler */
#define DIGITS  (1 + WORDS + SPARE)     /* die 3 vor dem Komma, dann die Stellen */

typedef struct {
    uint32_t p[P_WORDS];
    uint32_t s[4][256];
} blowfish_t;

/* --- Pi ----------------------------------------------------------------------------------- */

/* Zahlen mit festem Komma: das höchstwertige Wort zuerst, es steht vor dem Komma. */
static void divide(uint32_t *a, uint32_t by)
{
    uint64_t rest = 0;
    for (int i = 0; i < DIGITS; i++) {
        rest = rest << 32 | a[i];
        a[i] = (uint32_t)(rest / by);
        rest %= by;
    }
}

static void add_or_subtract(uint32_t *a, const uint32_t *b, bool subtract)
{
    uint64_t carry = 0;
    for (int i = DIGITS - 1; i >= 0; i--) {
        const uint64_t sum = subtract ? (uint64_t)a[i] - b[i] - carry : (uint64_t)a[i] + b[i] + carry;
        a[i] = (uint32_t)sum;
        carry = (sum >> 32) & 1;
    }
}

static bool is_zero(const uint32_t *a)
{
    for (int i = 0; i < DIGITS; i++) {
        if (a[i])
            return false;
    }
    return true;
}

/* sum += factor * arctan(1/x) bzw. -=: 1/x - 1/(3 x^3) + 1/(5 x^5) - ... */
static void add_arctan(uint32_t *sum, uint32_t factor, uint32_t x, bool subtract, uint32_t *power,
                       uint32_t *term)
{
    memset(power, 0, DIGITS * sizeof(uint32_t));
    power[0] = factor;
    divide(power, x);
    for (uint32_t k = 1; !is_zero(power); k += 2) {
        memcpy(term, power, DIGITS * sizeof(uint32_t));
        divide(term, k);
        add_or_subtract(sum, term, subtract != (k % 4 == 3));
        divide(power, x * x);
    }
}

/* Die Tabellen am Anfang, nach der Formel von Machin: 16 arctan(1/5) - 4 arctan(1/239) */
static blowfish_t *pi_tables(void)
{
    static blowfish_t *ready;
    if (ready)
        return ready;
    uint32_t *work = kzalloc(3 * DIGITS * sizeof(uint32_t));
    blowfish_t *tables = work ? kmalloc(sizeof(*tables)) : NULL;
    if (tables) {
        add_arctan(work, 16, 5, false, work + DIGITS, work + 2 * DIGITS);
        add_arctan(work, 4, 239, true, work + DIGITS, work + 2 * DIGITS);
        memcpy(tables->p, work + 1, sizeof(tables->p));
        memcpy(tables->s, work + 1 + P_WORDS, sizeof(tables->s));
        ready = tables;
    }
    kfree(work);
    return tables;
}

/* --- Blowfish ------------------------------------------------------------------------------ */

static void encrypt(const blowfish_t *b, uint32_t *left, uint32_t *right)
{
    uint32_t l = *left, r = *right;
    for (int i = 0; i < 16; i += 2) {
        l ^= b->p[i];
        r ^= ((b->s[0][l >> 24] + b->s[1][l >> 16 & 255]) ^ b->s[2][l >> 8 & 255]) + b->s[3][l & 255];
        r ^= b->p[i + 1];
        l ^= ((b->s[0][r >> 24] + b->s[1][r >> 16 & 255]) ^ b->s[2][r >> 8 & 255]) + b->s[3][r & 255];
    }
    *left = r ^ b->p[17];
    *right = l ^ b->p[16];
}

/* Das nächste Wort aus 64 Bytes, die sich endlos wiederholen */
static uint32_t next_word(const uint8_t data[64], int *at)
{
    uint32_t word = 0;
    for (int i = 0; i < 4; i++)
        word = word << 8 | data[(*at)++ & 63];
    return word;
}

/* Mischt key und (wenn nicht NULL) salt in die Tabellen. */
static void expand(blowfish_t *b, const uint8_t *salt, const uint8_t key[64])
{
    uint32_t l = 0, r = 0;
    int at = 0;
    for (int i = 0; i < P_WORDS; i++)
        b->p[i] ^= next_word(key, &at);
    at = 0;
    for (int i = 0; i < WORDS; i += 2) {
        if (salt) {
            l ^= next_word(salt, &at);
            r ^= next_word(salt, &at);
        }
        encrypt(b, &l, &r);
        uint32_t *to = i < P_WORDS ? &b->p[i] : &b->s[(i - P_WORDS) / 256][(i - P_WORDS) % 256];
        to[0] = l;
        to[1] = r;
    }
}

/* --- Vom Passwort zum Schlüssel --------------------------------------------------------------- */

static void hash512(const void *data, size_t len, const uint8_t *more, size_t more_len,
                    uint8_t out[64])
{
    sha512_t ctx;
    sha512_init(&ctx);
    sha512_update(&ctx, data, len);
    sha512_update(&ctx, more, more_len);
    sha512_final(&ctx, out);
}

/* Der langsame Teil: 32 Bytes aus zwei Hashwerten */
static void bcrypt_hash(blowfish_t *b, const blowfish_t *start, const uint8_t password[64],
                        const uint8_t salt[64], uint8_t out[32])
{
    /* zweimal, weil next_word() 64 Bytes erwartet */
    static const char text[] = "OxychromaticBlowfishSwatDynamite" "OxychromaticBlowfishSwatDynamite";
    uint32_t words[8];
    int at = 0;
    *b = *start;
    expand(b, salt, password);
    for (int i = 0; i < 64; i++) {
        expand(b, NULL, salt);
        expand(b, NULL, password);
    }
    for (int i = 0; i < 8; i++)
        words[i] = next_word((const uint8_t *)text, &at);
    for (int i = 0; i < 64; i++) {
        for (int k = 0; k < 8; k += 2)
            encrypt(b, &words[k], &words[k + 1]);
    }
    for (int i = 0; i < 32; i++)        /* hier zählt das niederwertigste Byte zuerst */
        out[i] = (uint8_t)(words[i / 4] >> (8 * (i % 4)));
}

bool bcrypt_pbkdf(const char *password, size_t password_len, const uint8_t *salt, size_t salt_len,
                  uint32_t rounds, uint8_t *out, size_t out_len)
{
    const blowfish_t *start = pi_tables();
    blowfish_t *b = kmalloc(sizeof(*b));
    const size_t blocks = (out_len + 31) / 32;
    uint8_t hashed_password[64], hashed_salt[64], block[32], sum[32];
    const bool ok = start && b && password_len > 0 && salt_len > 0 && rounds > 0 && out_len > 0 &&
                    blocks < 256;

    hash512(password, password_len, NULL, 0, hashed_password);
    for (size_t count = 0; ok && count < blocks; count++) {
        const uint8_t number[4] = { 0, 0, 0, (uint8_t)(count + 1) };
        hash512(salt, salt_len, number, 4, hashed_salt);
        bcrypt_hash(b, start, hashed_password, hashed_salt, block);
        memcpy(sum, block, 32);
        for (uint32_t i = 1; i < rounds; i++) {
            hash512(block, 32, NULL, 0, hashed_salt);
            bcrypt_hash(b, start, hashed_password, hashed_salt, block);
            for (int k = 0; k < 32; k++)
                sum[k] ^= block[k];
        }
        for (size_t i = 0; i < 32; i++) {   /* die Blöcke liegen verschränkt ineinander */
            if (i * blocks + count < out_len)
                out[i * blocks + count] = sum[i];
        }
    }
    memset(hashed_password, 0, sizeof(hashed_password));
    memset(block, 0, sizeof(block));
    memset(sum, 0, sizeof(sum));
    if (b)
        memset(b, 0, sizeof(*b));
    kfree(b);
    return ok;
}
