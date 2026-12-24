/*
 * Schlüsseldateien lesen, erzeugen und mit ihnen unterschreiben.
 *
 * So meldet man sich ohne Passwort an: Der Server kennt nur den öffentlichen
 * Teil des Schlüssels. HelloOS unterschreibt mit dem geheimen Teil etwas, das
 * es nur in dieser einen Sitzung gibt - der geheime Teil selbst verlässt den
 * Rechner nie.
 */
#include "sshkey.h"
#include "console.h"
#include "crypto.h"
#include "memory.h"
#include "sshwire.h"
#include "string.h"

#define MAGIC         "openssh-key-v1"  /* gefolgt von einem Nullbyte */
#define NEW_ROUNDS    24                /* wie bei OpenSSH */
#define ROUNDS_MAX    20000
#define RSA_MAX       512
#define MODULUS_MIN   256

typedef enum { ED25519, ECDSA_256, ECDSA_384, RSA } kind_t;

struct ssh_key {
    kind_t kind;
    uint8_t secret[RSA_MAX];            /* bei RSA der Exponent, sonst der geheime Wert */
    size_t secret_len;
    uint8_t point[1 + 2 * 48];          /* Ed25519: 32 Bytes; ECDSA: 4, X und Y */
    uint8_t modulus[RSA_MAX], exponent[8];
    size_t modulus_len, exponent_len;
};

static const struct {
    const char *name, *curve;
    size_t size, point_len;             /* Länge des geheimen Werts und des Punkts */
    key_type_t type;
} kinds[] = {
    [ED25519]   = { "ssh-ed25519", "", 32, 32, KEY_NONE },
    [ECDSA_256] = { "ecdsa-sha2-nistp256", "nistp256", 32, 65, KEY_EC_P256 },
    [ECDSA_384] = { "ecdsa-sha2-nistp384", "nistp384", 48, 97, KEY_EC_P384 },
    [RSA]       = { "ssh-rsa", "", 0, 0, KEY_RSA },
};

static sshkey_result_t say(sshkey_result_t result, const char *text, char *error, size_t size)
{
    strlcpy(error, text, size);
    return result;
}

static const char DAMAGED[] = "Die Schlüsseldatei ist beschädigt";

/* --- Die Teile eines Schlüssels übernehmen und prüfen ------------------------------------------ */

/* Übernimmt eine Zahl; Nullen am Anfang zählen nicht. */
static bool take_number(uint8_t *out, size_t max, size_t *out_len, const uint8_t *data, size_t len)
{
    while (len > 0 && *data == 0) {
        data++;
        len--;
    }
    *out_len = len;
    if (len == 0 || len > max)
        return false;
    memcpy(out, data, len);
    return true;
}

static const char *take_rsa(ssh_key_t *key, const uint8_t *n, size_t n_len, const uint8_t *e,
                            size_t e_len, const uint8_t *d, size_t d_len)
{
    key->kind = RSA;
    if (!take_number(key->modulus, sizeof(key->modulus), &key->modulus_len, n, n_len) ||
        key->modulus_len < MODULUS_MIN)
        return key->modulus_len ? "RSA-Schlüssel gehen hier nur mit 2048 bis 4096 Bit" : DAMAGED;
    return take_number(key->exponent, sizeof(key->exponent), &key->exponent_len, e, e_len) &&
           take_number(key->secret, sizeof(key->secret), &key->secret_len, d, d_len)
               ? NULL : DAMAGED;
}

/* Der geheime Wert genügt: Der öffentliche Teil folgt daraus. */
static const char *take_secret(ssh_key_t *key, kind_t kind, const uint8_t *secret, size_t len)
{
    const size_t size = kinds[kind].size;
    key->kind = kind;
    key->secret_len = size;
    while (kind != ED25519 && len > size && *secret == 0) {
        secret++;
        len--;
    }
    if (len > size || (kind == ED25519 && len != size))
        return DAMAGED;
    memset(key->secret, 0, size - len);
    memcpy(key->secret + size - len, secret, len);
    if (kind == ED25519) {
        ed25519_public(key->point, key->secret);
        return NULL;
    }
    key->point[0] = 4;
    return ec_public(kinds[kind].type, key->secret, key->point + 1) ? NULL : DAMAGED;
}

/* --- Das Format von OpenSSH ---------------------------------------------------------------------- */

/* Der entschlüsselte innere Teil */
static const char *read_inner(ssh_key_t *key, in_t i)
{
    const uint8_t *type, *a, *b, *c;
    size_t type_len, a_len, b_len, c_len;
    get_string(&i, &type, &type_len);
    if (string_is(type, type_len, kinds[RSA].name)) {
        get_string(&i, &a, &a_len);
        get_string(&i, &b, &b_len);
        get_string(&i, &c, &c_len);
        return i.bad ? DAMAGED : take_rsa(key, a, a_len, b, b_len, c, c_len);
    }
    if (string_is(type, type_len, kinds[ED25519].name)) {
        get_string(&i, &a, &a_len);
        get_string(&i, &b, &b_len);     /* erst das Geheimnis, dann noch einmal der Punkt */
        if (i.bad || a_len != 32 || b_len != 64)
            return DAMAGED;
        const char *why = take_secret(key, ED25519, b, 32);
        return why ? why : memcmp(key->point, a, 32) ? DAMAGED : NULL;
    }
    for (kind_t kind = ECDSA_256; kind <= ECDSA_384; kind++) {
        if (!string_is(type, type_len, kinds[kind].name))
            continue;
        get_string(&i, &a, &a_len);     /* die Kurve */
        get_string(&i, &b, &b_len);
        get_string(&i, &c, &c_len);
        if (i.bad || !string_is(a, a_len, kinds[kind].curve))
            return DAMAGED;
        const char *why = take_secret(key, kind, c, c_len);
        return why ? why : b_len != kinds[kind].point_len || memcmp(key->point, b, b_len) ? DAMAGED
                                                                                        : NULL;
    }
    return i.bad ? DAMAGED : "Diese Schlüsselart geht hier nicht - nur Ed25519, RSA und ECDSA (P-256, P-384)";
}

/* Schlüssel und Startwert für AES aus dem Passwort. false: Der Speicher reicht nicht. */
static bool start_cipher(aes_ctr_t *aes, size_t key_len, const char *password, const uint8_t *salt,
                         size_t salt_len, uint32_t rounds)
{
    uint8_t derived[32 + 16];
    const bool ok = bcrypt_pbkdf(password, strlen(password), salt, salt_len, rounds, derived,
                                 key_len + 16) &&
                    aes_ctr_init(aes, derived, key_len, derived + key_len);
    memset(derived, 0, sizeof(derived));
    return ok;
}

/* data wird dabei entschlüsselt. */
static sshkey_result_t read_openssh(ssh_key_t *key, uint8_t *data, size_t len, const char *password,
                                    char *error, size_t error_size)
{
    const uint8_t *cipher, *kdf, *options, *salt, *skip, *inner;
    size_t cipher_len, kdf_len, options_len, salt_len, skip_len, inner_len, key_len = 0;
    if (len < sizeof(MAGIC) || memcmp(data, MAGIC, sizeof(MAGIC)) != 0)
        return say(SSHKEY_BAD, DAMAGED, error, error_size);

    in_t i = { data + sizeof(MAGIC), data + len, false };
    get_string(&i, &cipher, &cipher_len);
    get_string(&i, &kdf, &kdf_len);
    get_string(&i, &options, &options_len);
    const uint32_t count = get_u32(&i);
    get_string(&i, &skip, &skip_len);   /* der öffentliche Teil steht innen noch einmal */
    get_string(&i, &inner, &inner_len);
    if (i.bad || count != 1 || inner_len < 8)
        return say(SSHKEY_BAD, DAMAGED, error, error_size);

    if (string_is(cipher, cipher_len, "aes256-ctr"))
        key_len = 32;
    else if (string_is(cipher, cipher_len, "aes192-ctr"))
        key_len = 24;
    else if (string_is(cipher, cipher_len, "aes128-ctr"))
        key_len = 16;
    else if (!string_is(cipher, cipher_len, "none"))
        return say(SSHKEY_BAD, "Diese Verschlüsselung geht hier nicht - bitte am PC umwandeln: "
                               "ssh-keygen -p -Z aes256-ctr -f datei", error, error_size);
    if (key_len) {
        in_t o = { options, options + options_len, false };
        get_string(&o, &salt, &salt_len);
        const uint32_t rounds = get_u32(&o);
        if (o.bad || !string_is(kdf, kdf_len, "bcrypt") || salt_len == 0 || rounds == 0 ||
            rounds > ROUNDS_MAX)
            return say(SSHKEY_BAD, DAMAGED, error, error_size);
        if (!password || !*password)
            return say(SSHKEY_PROTECTED, "Der Schlüssel ist mit einem Passwort geschützt", error,
                       error_size);
        aes_ctr_t aes;
        if (!start_cipher(&aes, key_len, password, salt, salt_len, rounds))
            return say(SSHKEY_BAD, "Nicht genug Speicher", error, error_size);
        aes_ctr_crypt(&aes, inner, data + (inner - data), inner_len);
        memset(&aes, 0, sizeof(aes));
    }
    /* Am Anfang steht zweimal dieselbe Zahl: So ist ein falsches Passwort zu erkennen. */
    if (memcmp(inner, inner + 4, 4) != 0)
        return key_len ? say(SSHKEY_WRONG, "Das Passwort passt nicht zu diesem Schlüssel", error,
                             error_size)
                       : say(SSHKEY_BAD, DAMAGED, error, error_size);
    const char *why = read_inner(key, (in_t){ inner + 8, inner + inner_len, false });
    return why ? say(SSHKEY_BAD, why, error, error_size) : SSHKEY_OK;
}

/* --- Das PEM-Format (ASN.1) ----------------------------------------------------------------------- */

/* Holt das nächste Feld, wenn es von dieser Art ist; sonst ist in->bad gesetzt. */
static in_t field(in_t *in, uint8_t tag)
{
    in_t none = { in->end, in->end, true };
    if (in->bad || in->end - in->p < 2 || in->p[0] != tag) {
        in->bad = true;
        return none;
    }
    const uint8_t *p = in->p + 2;
    size_t len = in->p[1];
    if (len & 0x80) {                   /* die Länge steht in den nächsten Bytes */
        int more = (int)(len & 0x7F);
        len = 0;
        if (more < 1 || more > 2 || in->end - p < more) {
            in->bad = true;
            return none;
        }
        while (more-- > 0)
            len = len << 8 | *p++;
    }
    if ((size_t)(in->end - p) < len) {
        in->bad = true;
        return none;
    }
    in->p = p + len;
    return (in_t){ p, p + len, false };
}

enum { NUMBER = 0x02, BYTES = 0x04, NAME = 0x06, SEQUENCE = 0x30, CURVE = 0xA0 };

static bool field_is(in_t f, const void *data, size_t len)
{
    return !f.bad && (size_t)(f.end - f.p) == len && memcmp(f.p, data, len) == 0;
}

static const char *read_pem_rsa(ssh_key_t *key, in_t in)
{
    in_t list = field(&in, SEQUENCE);
    field(&list, NUMBER);               /* die Version */
    in_t n = field(&list, NUMBER), e = field(&list, NUMBER), d = field(&list, NUMBER);
    return list.bad ? DAMAGED : take_rsa(key, n.p, (size_t)(n.end - n.p), e.p, (size_t)(e.end - e.p),
                                         d.p, (size_t)(d.end - d.p));
}

static const char *read_pem_ec(ssh_key_t *key, in_t in, in_t curve)
{
    static const uint8_t p256[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07 };
    static const uint8_t p384[] = { 0x2B, 0x81, 0x04, 0x00, 0x22 };
    in_t list = field(&in, SEQUENCE);
    field(&list, NUMBER);
    in_t secret = field(&list, BYTES);
    if (list.bad)
        return DAMAGED;
    if (curve.bad) {                    /* dann muss sie hier drin stehen */
        in_t inside = field(&list, CURVE);
        curve = field(&inside, NAME);
    }
    const bool is_256 = field_is(curve, p256, sizeof(p256));
    if (!is_256 && !field_is(curve, p384, sizeof(p384)))
        return "Diese Kurve geht hier nicht - nur Ed25519, P-256 und P-384";
    return take_secret(key, is_256 ? ECDSA_256 : ECDSA_384, secret.p, (size_t)(secret.end - secret.p));
}

/* "BEGIN PRIVATE KEY": Die Art steht vor dem eigentlichen Schlüssel. */
static const char *read_pem_any(ssh_key_t *key, in_t in)
{
    static const uint8_t rsa[] = { 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01 };
    static const uint8_t ec[] = { 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01 };
    static const uint8_t ed25519[] = { 0x2B, 0x65, 0x70 };
    in_t list = field(&in, SEQUENCE);
    field(&list, NUMBER);
    in_t algorithm = field(&list, SEQUENCE), inner = field(&list, BYTES);
    in_t name = field(&algorithm, NAME);
    if (list.bad || name.bad)
        return DAMAGED;
    if (field_is(name, rsa, sizeof(rsa)))
        return read_pem_rsa(key, inner);
    if (field_is(name, ec, sizeof(ec)))
        return read_pem_ec(key, inner, field(&algorithm, NAME));
    if (!field_is(name, ed25519, sizeof(ed25519)))
        return "Diese Schlüsselart geht hier nicht - nur Ed25519, RSA und ECDSA (P-256, P-384)";
    in_t secret = field(&inner, BYTES);
    return inner.bad ? DAMAGED : take_secret(key, ED25519, secret.p, (size_t)(secret.end - secret.p));
}

/* --- Die Datei ------------------------------------------------------------------------------------ */

/* Die Stelle von what in text oder NULL */
static const char *find(const char *text, const char *end, const char *what)
{
    const size_t n = strlen(what);
    for (; (size_t)(end - text) >= n; text++) {
        if (memcmp(text, what, n) == 0)
            return text;
    }
    return NULL;
}

static bool starts(const char *text, const char *end, const char *what)
{
    const size_t n = strlen(what);
    return (size_t)(end - text) >= n && memcmp(text, what, n) == 0;
}

/* Liefert die Zahl der Bytes oder 0, wenn etwas anderes als Base64 darin steht. */
static size_t base64_decode(const char *text, const char *end, uint8_t *out)
{
    uint32_t bits = 0;
    int have = 0;
    size_t n = 0;
    for (; text < end && *text != '='; text++) {
        const char c = *text;
        if (c == '\n' || c == '\r' || c == ' ' || c == '\t')
            continue;
        const int value = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26
                          : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1;
        if (value < 0)
            return 0;
        bits = bits << 6 | (uint32_t)value;
        have += 6;
        if (have >= 8) {
            have -= 8;
            out[n++] = (uint8_t)(bits >> have);
        }
    }
    return n;
}

static const char BEGIN[] = "-----BEGIN ", DASHES[] = "-----";

bool sshkey_is_secret(const char *text, size_t len)
{
    const char *end = text + len;
    if (find(text, end, "PuTTY-User-Key-File-"))
        return true;
    for (const char *p = text; (p = find(p, end, BEGIN)) != NULL; p++) {
        const char *label = p + strlen(BEGIN), *stop = find(label, end, DASHES);
        if (stop && stop - label < 40 && find(label, stop, "PRIVATE KEY"))
            return true;
    }
    return false;
}

static sshkey_result_t read_file(ssh_key_t *key, const char *text, size_t len, uint8_t *data,
                                 const char *password, char *error, size_t error_size)
{
    const char *end = text + len, *begin = find(text, end, BEGIN);
    while (text < end && (uint8_t)*text <= ' ')
        text++;
    if (starts(text, end, "PuTTY-User-Key-File-"))
        return say(SSHKEY_BAD, "Ein Schlüssel von PuTTY - bitte dort umwandeln: PuTTYgen, "
                               "Conversions, Export OpenSSH key", error, error_size);
    if (starts(text, end, "ssh-") || starts(text, end, "ecdsa-") || starts(text, end, "sk-") ||
        starts(text, end, "---- BEGIN SSH2 PUBLIC KEY") || (begin && !sshkey_is_secret(text, len)))
        return say(SSHKEY_BAD, "Das ist nur der öffentliche Teil - gebraucht wird die geheime Datei "
                               "(meist ohne .pub)", error, error_size);
    if (!begin)
        return say(SSHKEY_BAD, "Das ist keine Schlüsseldatei", error, error_size);

    const char *label = begin + strlen(BEGIN), *stop = find(label, end, DASHES);
    const char *body = stop ? stop + strlen(DASHES) : end, *last = find(body, end, "-----END ");
    if (!last)
        return say(SSHKEY_BAD, "Von der Schlüsseldatei fehlt das Ende", error, error_size);
    if (starts(label, stop, "ENCRYPTED") || find(body, last, "ENCRYPTED"))
        return say(SSHKEY_BAD, "In dieser Form geschützt geht der Schlüssel nicht - bitte am PC "
                               "umwandeln: ssh-keygen -p -f datei", error, error_size);
    const size_t n = base64_decode(body, last, data);
    const in_t in = { data, data + n, false }, none = { data, data, true };
    const char *why = "Diese Schlüsselart geht hier nicht - nur Ed25519, RSA und ECDSA (P-256, P-384)";
    if (n == 0)
        why = DAMAGED;
    else if (starts(label, stop, "OPENSSH "))
        return read_openssh(key, data, n, password, error, error_size);
    else if (starts(label, stop, "RSA "))
        why = read_pem_rsa(key, in);
    else if (starts(label, stop, "EC "))
        why = read_pem_ec(key, in, none);
    else if (starts(label, stop, "PRIVATE "))
        why = read_pem_any(key, in);
    return why ? say(SSHKEY_BAD, why, error, error_size) : SSHKEY_OK;
}

sshkey_result_t sshkey_read(const char *text, size_t len, const char *password, ssh_key_t **key,
                            char *error, size_t error_size)
{
    *key = NULL;
    if (len > SSHKEY_FILE_MAX)
        return say(SSHKEY_BAD, "Das ist keine Schlüsseldatei", error, error_size);
    ssh_key_t *k = kzalloc(sizeof(*k));
    uint8_t *data = kmalloc(len + 1);
    sshkey_result_t result = !k || !data ? say(SSHKEY_BAD, "Nicht genug Speicher", error, error_size)
                                         : read_file(k, text, len, data, password, error, error_size);
    if (data)
        memset(data, 0, len + 1);
    kfree(data);
    if (result == SSHKEY_OK)
        *key = k;
    else
        sshkey_free(k);
    return result;
}

void sshkey_free(ssh_key_t *key)
{
    if (key)
        memset(key, 0, sizeof(*key));
    kfree(key);
}

/* --- Benutzen ------------------------------------------------------------------------------------ */

const char *sshkey_algorithm(const ssh_key_t *key)
{
    return key->kind == RSA ? "rsa-sha2-256" : kinds[key->kind].name;
}

size_t sshkey_public(const ssh_key_t *key, uint8_t out[SSHKEY_BLOB_MAX])
{
    out_t o = { out, 0, SSHKEY_BLOB_MAX };
    put_text(&o, kinds[key->kind].name);
    if (key->kind == RSA) {
        put_number(&o, key->exponent, key->exponent_len);
        put_number(&o, key->modulus, key->modulus_len);
    } else {
        if (*kinds[key->kind].curve)
            put_text(&o, kinds[key->kind].curve);
        put_string(&o, key->point, kinds[key->kind].point_len);
    }
    return o.len;
}

size_t sshkey_sign(const ssh_key_t *key, const void *data, size_t len, uint8_t out[SSHKEY_BLOB_MAX])
{
    uint8_t digest[HASH_MAX], signature[RSA_MAX], numbers[2 * (4 + 1 + 48)];
    size_t signature_len = 0;
    out_t o = { out, 0, SSHKEY_BLOB_MAX }, rs = { numbers, 0, sizeof(numbers) };
    put_text(&o, sshkey_algorithm(key));

    if (key->kind == ED25519) {
        ed25519_sign(signature, key->secret, key->point, data, len);
        signature_len = 64;
    } else if (key->kind == RSA) {
        const public_key_t public_key = {
            .type = KEY_RSA, .modulus = key->modulus, .modulus_len = key->modulus_len,
            .exponent = key->exponent, .exponent_len = key->exponent_len,
        };
        signature_len = key->modulus_len;
        hash_compute(HASH_SHA256, data, len, digest);
        if (!rsa_pkcs1_sign(&public_key, key->secret, key->secret_len, HASH_SHA256, digest,
                            signature, signature_len))
            return 0;
    } else {
        const size_t size = kinds[key->kind].size;
        const hash_alg_t alg = size == 48 ? HASH_SHA384 : HASH_SHA256;
        hash_compute(alg, data, len, digest);
        if (!ecdsa_sign(kinds[key->kind].type, key->secret, digest, hash_size(alg), signature,
                        signature + size))
            return 0;
        put_number(&rs, signature, size);
        put_number(&rs, signature + size, size);
        put_string(&o, numbers, rs.len);
        return o.len;
    }
    put_string(&o, signature, signature_len);
    return o.len;
}

/* --- Erzeugen ------------------------------------------------------------------------------------- */

bool sshkey_create(const char *password, const char *comment, char secret_text[SSHKEY_TEXT_MAX],
                   char public_text[SSHKEY_TEXT_MAX])
{
    const bool protect = *password != '\0';
    const size_t block = protect ? 16 : 8;
    uint8_t secret[32], point[32], check[4], salt[16], blob[64], inner[256], options[32], data[400];
    char line[600];
    random_bytes(secret, sizeof(secret));
    random_bytes(check, sizeof(check));
    random_bytes(salt, sizeof(salt));
    ed25519_public(point, secret);

    out_t p = { blob, 0, sizeof(blob) };
    put_text(&p, kinds[ED25519].name);
    put_string(&p, point, sizeof(point));

    out_t i = { inner, 0, sizeof(inner) };
    put_bytes(&i, check, sizeof(check));
    put_bytes(&i, check, sizeof(check));
    put_text(&i, kinds[ED25519].name);
    put_string(&i, point, sizeof(point));
    put_u32(&i, sizeof(secret) + sizeof(point));
    put_bytes(&i, secret, sizeof(secret));
    put_bytes(&i, point, sizeof(point));
    put_string(&i, comment, strlen(comment) < 40 ? strlen(comment) : 40);
    for (uint8_t fill = 1; i.len % block; fill++)
        put_u8(&i, fill);

    out_t o = { options, 0, sizeof(options) };
    bool ok = true;
    if (protect) {
        aes_ctr_t aes;
        put_string(&o, salt, sizeof(salt));
        put_u32(&o, NEW_ROUNDS);
        ok = start_cipher(&aes, 32, password, salt, sizeof(salt), NEW_ROUNDS);
        if (ok)
            aes_ctr_crypt(&aes, inner, inner, i.len);
        memset(&aes, 0, sizeof(aes));
    }

    out_t d = { data, 0, sizeof(data) };
    put_bytes(&d, MAGIC, sizeof(MAGIC));
    put_text(&d, protect ? "aes256-ctr" : "none");
    put_text(&d, protect ? "bcrypt" : "none");
    put_string(&d, options, o.len);
    put_u32(&d, 1);
    put_string(&d, blob, p.len);
    put_string(&d, inner, i.len);

    size_t n = base64_encode(data, d.len, line);
    int at = ksnprintf(secret_text, SSHKEY_TEXT_MAX, "-----BEGIN OPENSSH PRIVATE KEY-----\n");
    for (size_t from = 0; from < n; from += 70) {
        char part[71];
        strlcpy(part, line + from, sizeof(part));
        at += ksnprintf(secret_text + at, SSHKEY_TEXT_MAX - (size_t)at, "%s\n", part);
        memset(part, 0, sizeof(part));
    }
    ksnprintf(secret_text + at, SSHKEY_TEXT_MAX - (size_t)at, "-----END OPENSSH PRIVATE KEY-----\n");
    base64_encode(blob, p.len, line);
    ksnprintf(public_text, SSHKEY_TEXT_MAX, "%s %s %s\n", kinds[ED25519].name, line, comment);
    if (!ok)
        memset(secret_text, 0, SSHKEY_TEXT_MAX);
    memset(secret, 0, sizeof(secret));
    memset(inner, 0, sizeof(inner));
    memset(data, 0, sizeof(data));
    memset(line, 0, sizeof(line));
    return ok;
}
