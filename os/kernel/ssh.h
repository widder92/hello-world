/*
 * SSH-Client (Protokoll 2): eine verschlüsselte, geprüfte Verbindung zu einem
 * Server, Anmeldung mit Benutzername und Passwort oder Schlüssel - auch in
 * mehreren Schritten -, darauf ein Kanal für einen Dienst wie SFTP.
 *
 * Unterstützt wird, was aktuelle Server anbieten:
 *   Schlüsselaustausch  curve25519-sha256, ecdh-sha2-nistp256
 *   Serverschlüssel     ssh-ed25519, ecdsa-sha2-nistp256/384, rsa-sha2-256/512
 *   Verschlüsselung     chacha20-poly1305@openssh.com, aes128/192/256-ctr
 *                       (mit hmac-sha2-256)
 *
 * Anders als bei HTTPS gibt es keine Zertifizierungsstellen: Beim ersten
 * Verbinden zeigt HelloOS den Fingerabdruck des Serverschlüssels und merkt
 * ihn sich, wenn der Benutzer zustimmt. Ändert er sich später, wird gewarnt.
 */
#pragma once

#include "sshkey.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ssh ssh_t;

/*
 * Fragt, ob dem Serverschlüssel vertraut werden soll. changed: Für diesen
 * Server war bisher ein anderer Schlüssel gespeichert.
 */
typedef bool (*ssh_trust_t)(void *ctx, const char *server, const char *key_type,
                            const char *fingerprint, bool changed);

/*
 * Der Server will bei der Anmeldung noch etwas wissen, etwa einen Code vom
 * Handy oder - nach dem Schlüssel - ein Passwort. about ist ein Satz dazu,
 * question die Frage selbst, meist in seinen Worten. secret: Die Antwort soll
 * beim Eintippen nicht zu sehen sein. false: Der Benutzer bricht ab.
 */
typedef bool (*ssh_ask_t)(void *ctx, const char *about, const char *question, bool secret,
                          char *answer, size_t size);

typedef struct {
    const char *host;
    uint16_t port;                      /* 0: Standard (22) */
    const char *user;
    const char *password;               /* beachtet wird es nur ohne key */
    const ssh_key_t *key;               /* damit anmelden statt mit dem Passwort; oder NULL */
    ssh_trust_t trust;
    ssh_ask_t ask;
    void *ctx;                          /* für trust und ask */
} ssh_options_t;

/* Verbindet und meldet an; bei einem Fehler NULL und eine Erklärung in error. */
ssh_t *ssh_connect(const ssh_options_t *options, char *error, size_t error_size);

/* Öffnet einen Kanal und startet darin einen Dienst des Servers ("sftp"). */
bool ssh_open_subsystem(ssh_t *ssh, const char *name);

/* Daten des Kanals: senden bzw. genau len Bytes empfangen. */
bool ssh_write(ssh_t *ssh, const void *data, size_t len);
bool ssh_read(ssh_t *ssh, void *buffer, size_t len);

/* Erklärung zum letzten Fehler. */
const char *ssh_error(const ssh_t *ssh);
void ssh_close(ssh_t *ssh);
