/*
 * Kryptografie-Bausteine für TLS 1.3, SSH und signierte Updates.
 *
 * Alles hier ist für HelloOS geschrieben und gegen eine etablierte Bibliothek
 * geprüft (siehe tests/crypto_test.c). Es ist aber keine gehärtete
 * Implementierung: Laufzeiten können von geheimen Werten abhängen.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* --- Hashfunktionen ------------------------------------------------------------ */

typedef struct {
    uint32_t state[8];
    uint64_t length;                    /* bisher verarbeitete Bytes */
    uint8_t buffer[64];
    size_t used;
} sha256_t;

void sha256_init(sha256_t *ctx);
void sha256_update(sha256_t *ctx, const void *data, size_t len);
void sha256_final(sha256_t *ctx, uint8_t out[32]);
void sha256(const void *data, size_t len, uint8_t out[32]);

typedef struct {
    uint64_t state[8];
    uint64_t length;
    uint8_t buffer[128];
    size_t used;
} sha512_t;

void sha512_init(sha512_t *ctx);
void sha512_update(sha512_t *ctx, const void *data, size_t len);
void sha512_final(sha512_t *ctx, uint8_t out[64]);

/* SHA-1 gilt als gebrochen; ältere Schlüsseldateien von PuTTY brauchen es noch. */
typedef struct {
    uint32_t state[5];
    uint64_t length;
    uint8_t buffer[64];
    size_t used;
} sha1_t;

void sha1_init(sha1_t *ctx);
void sha1_update(sha1_t *ctx, const void *data, size_t len);
void sha1_final(sha1_t *ctx, uint8_t out[20]);
void hmac_sha1(const uint8_t *key, size_t key_len, const void *data, size_t len, uint8_t out[20]);

/* Für Zertifikate: Hashfunktion zur Laufzeit wählbar */
typedef enum { HASH_SHA256, HASH_SHA384, HASH_SHA512 } hash_alg_t;
#define HASH_MAX 64

size_t hash_size(hash_alg_t alg);
void hash_compute(hash_alg_t alg, const void *data, size_t len, uint8_t *out);

/* Schlüsselabhängiger Hash und Schlüsselableitung (HMAC, HKDF) mit SHA-256 */
void hmac_sha256(const uint8_t *key, size_t key_len, const void *data,
                 size_t len, uint8_t out[32]);
void hkdf_extract(const uint8_t *salt, size_t salt_len, const uint8_t *ikm,
                  size_t ikm_len, uint8_t out[32]);
/* Liefert höchstens 32 Bytes - mehr braucht TLS 1.3 mit SHA-256 nicht. */
void hkdf_expand(const uint8_t prk[32], const uint8_t *info, size_t info_len,
                 uint8_t *out, size_t out_len);

/* --- Verschlüsselung mit Echtheitsprüfung: ChaCha20-Poly1305 -------------------- */

void chacha20poly1305_encrypt(const uint8_t key[32], const uint8_t nonce[12],
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *plain, size_t len, uint8_t *cipher,
                              uint8_t tag[16]);
/* Liefert false, wenn die Daten verändert wurden; plain ist dann ungültig. */
bool chacha20poly1305_decrypt(const uint8_t key[32], const uint8_t nonce[12],
                              const uint8_t *aad, size_t aad_len,
                              const uint8_t *cipher, size_t len,
                              const uint8_t tag[16], uint8_t *plain);

/* Die beiden Bausteine einzeln - SSH setzt sie anders zusammen als TLS. */
void chacha20_crypt(const uint8_t key[32], const uint8_t nonce[12],
                    uint32_t counter, const uint8_t *in, uint8_t *out, size_t len);
void poly1305_mac(const uint8_t key[32], const void *data, size_t len,
                  uint8_t tag[16]);

/* --- AES im Zählermodus (für SSH-Server ohne ChaCha20) ----------------------------- */

typedef struct {
    uint8_t round_keys[15][16];
    int rounds;
    uint8_t counter[16];
    uint8_t stream[16];                 /* aktueller Block des Schlüsselstroms */
    int used;
} aes_ctr_t;

/* key_len: 16, 24 oder 32 Bytes (AES-128/192/256). */
bool aes_ctr_init(aes_ctr_t *ctx, const uint8_t *key, size_t key_len,
                  const uint8_t iv[16]);
/* Ver- und Entschlüsseln sind dasselbe; der Zustand läuft über Aufrufe weiter. */
void aes_ctr_crypt(aes_ctr_t *ctx, const uint8_t *in, uint8_t *out, size_t len);

/* Entschlüsselt an Ort und Stelle, was mit AES-CBC geschützt ist; len: ganze Blöcke zu 16. */
bool aes_cbc_decrypt(const uint8_t *key, size_t key_len, const uint8_t iv[16], uint8_t *data,
                     size_t len);

/* --- Aus einem Passwort einen Schlüssel machen (für geschützte SSH-Schlüssel) ------ */

/* false: Der Speicher reicht nicht, oder eine Angabe ist leer. */
bool bcrypt_pbkdf(const char *password, size_t password_len, const uint8_t *salt, size_t salt_len,
                  uint32_t rounds, uint8_t *out, size_t out_len);

typedef enum { ARGON2_D, ARGON2_I, ARGON2_ID } argon2_t;

/* memory_kib KiB Speicher (mindestens 8 je lane), passes Durchgänge; sonst wie oben. */
bool argon2(argon2_t type, const void *password, size_t password_len, const uint8_t *salt,
            size_t salt_len, uint32_t memory_kib, uint32_t passes, uint32_t lanes, uint8_t *out,
            size_t out_len);

/* --- Elliptische Kurve 25519 ------------------------------------------------------ */

/* Schlüsselaustausch: out = scalar * point (X25519, RFC 7748). */
void x25519(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);
void x25519_public(uint8_t out[32], const uint8_t scalar[32]);

/* Prüft eine Ed25519-Signatur (RFC 8032). */
bool ed25519_verify(const uint8_t signature[64], const uint8_t public_key[32],
                    const void *message, size_t len);

/* Unterschreiben; das Geheimnis sind 32 beliebige, zufällige Bytes. */
void ed25519_public(uint8_t public_key[32], const uint8_t secret[32]);
void ed25519_sign(uint8_t signature[64], const uint8_t secret[32], const uint8_t public_key[32],
                  const void *message, size_t len);

/* --- Signaturen mit RSA und ECDSA (für Zertifikate und die SSH-Anmeldung) ---------- */

typedef enum { KEY_NONE, KEY_RSA, KEY_EC_P256, KEY_EC_P384 } key_type_t;

/* Öffentlicher Schlüssel; die Zeiger verweisen in das Zertifikat. */
typedef struct {
    key_type_t type;
    const uint8_t *modulus, *exponent;  /* RSA: Zahlen, höchstwertiges Byte zuerst */
    size_t modulus_len, exponent_len;
    const uint8_t *point;               /* EC: X und Y hintereinander */
} public_key_t;

/* hash ist jeweils der fertige Hashwert der signierten Daten. */
bool rsa_pkcs1_verify(const public_key_t *key, hash_alg_t alg,
                      const uint8_t *hash, const uint8_t *signature, size_t len);
bool rsa_pss_verify(const public_key_t *key, hash_alg_t alg, const uint8_t *hash,
                    const uint8_t *signature, size_t len);
/* signature ist DER-kodiert: SEQUENCE { r, s }. */
bool ecdsa_verify(const public_key_t *key, const uint8_t *hash, size_t hash_len,
                  const uint8_t *signature, size_t len);

/*
 * Unterschreiben. secret ist bei RSA der geheime Exponent, len die Länge des
 * Moduls; bei ECDSA sind secret, r und s so lang wie eine Koordinate (32 oder
 * 48 Bytes). false: Der Schlüssel ist unbrauchbar.
 */
bool rsa_pkcs1_sign(const public_key_t *key, const uint8_t *secret, size_t secret_len,
                    hash_alg_t alg, const uint8_t *hash, uint8_t *signature, size_t len);
bool ecdsa_sign(key_type_t type, const uint8_t *secret, const uint8_t *hash, size_t hash_len,
                uint8_t *r, uint8_t *s);
/* Der öffentliche Punkt (X und Y hintereinander) zu einem geheimen Wert */
bool ec_public(key_type_t type, const uint8_t *secret, uint8_t *point);

/*
 * Schlüsselaustausch über P-256 (ECDH). Punkte sind X und Y hintereinander
 * (64 Bytes). Liefert false, wenn secret kein gültiger Wert ist bzw. der
 * Punkt der Gegenseite nicht auf der Kurve liegt.
 */
bool ecdh_p256_public(const uint8_t secret[32], uint8_t point[64]);
bool ecdh_p256_shared(const uint8_t secret[32], const uint8_t peer[64],
                      uint8_t shared[32]);

/* --- Zufall ------------------------------------------------------------------------ */

/* Mischt beliebige Daten (Zeitpunkte von Eingaben, Paketen ...) in den Vorrat. */
void random_stir(const void *data, size_t len);
void random_bytes(void *out, size_t len);
