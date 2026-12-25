/*
 * Schlüsseldateien für die Anmeldung an einem SSH-Server.
 *
 * Gelesen werden Ed25519, ECDSA (P-256, P-384) und RSA (2048 bis 4096 Bit)
 *   - im Format von OpenSSH, auch mit Passwort geschützt (aes*-ctr, aes*-cbc),
 *   - im Format von PuTTY (.ppk, Version 2 und 3), auch mit Passwort geschützt,
 *   - im älteren PEM-Format ("BEGIN RSA PRIVATE KEY", "BEGIN EC PRIVATE KEY",
 *     "BEGIN PRIVATE KEY"), wenn sie dort nicht geschützt sind.
 * Neue Schlüssel sind immer Ed25519 im Format von OpenSSH.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ssh_key ssh_key_t;

#define SSHKEY_FILE_MAX   16384         /* größer ist keine Schlüsseldatei */
#define SSHKEY_BLOB_MAX   600           /* öffentlicher Teil bzw. Unterschrift, im SSH-Format */
#define SSHKEY_TEXT_MAX   1024          /* so viel schreibt sshkey_create() höchstens */

typedef enum {
    SSHKEY_OK,
    SSHKEY_PROTECTED,                   /* sie ist geschützt, und password war leer */
    SSHKEY_WRONG,                       /* das Passwort passt nicht */
    SSHKEY_BAD,                         /* keine Schlüsseldatei oder eine, die hier nicht geht */
} sshkey_result_t;

/*
 * Liest eine Schlüsseldatei. password darf NULL sein; ist die Datei nicht
 * geschützt, bleibt es unbeachtet. Außer bei SSHKEY_OK steht in error ein Satz
 * dazu, und *key ist NULL.
 */
sshkey_result_t sshkey_read(const char *text, size_t len, const char *password, ssh_key_t **key,
                            char *error, size_t error_size);
/* Löscht das Geheimnis aus dem Speicher und gibt ihn frei. */
void sshkey_free(ssh_key_t *key);

/* Enthält dieser Text den geheimen Teil eines Schlüssels? */
bool sshkey_is_secret(const char *text, size_t len);

/* Das Verfahren, mit dem unterschrieben wird: "ssh-ed25519", "rsa-sha2-256" ... */
const char *sshkey_algorithm(const ssh_key_t *key);
/* Der öffentliche Teil; liefert die Länge. */
size_t sshkey_public(const ssh_key_t *key, uint8_t out[SSHKEY_BLOB_MAX]);
/* Unterschreibt; liefert die Länge oder 0, wenn der Schlüssel in sich nicht stimmt. */
size_t sshkey_sign(const ssh_key_t *key, const void *data, size_t len,
                   uint8_t out[SSHKEY_BLOB_MAX]);

/*
 * Denkt sich einen neuen Schlüssel aus: secret_text gehört in die geheime
 * Datei, public_text (eine Zeile) auf den Server. Ist password nicht "",
 * schützt es die geheime Datei. false: Der Speicher reicht nicht.
 */
bool sshkey_create(const char *password, const char *comment, char secret_text[SSHKEY_TEXT_MAX],
                   char public_text[SSHKEY_TEXT_MAX]);
