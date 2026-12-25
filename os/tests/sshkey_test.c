/*
 * Prüfprogramm für Schlüsseldateien (sshkey.c). Läuft auf dem Entwicklungs-
 * rechner und wird von tests/sshkey_test.py gefüttert: je Zeile eine Aufgabe,
 * Daten als Hex, "-" für leer.
 *
 *   read <Datei> <Passwort> <Nachricht>   Ergebnis; bei Erfolg Verfahren,
 *                                         öffentlicher Teil und Unterschrift
 *   create <Passwort>                     geheimer und öffentlicher Text
 *   damage <Datei> <Passwort> <Anzahl>    so oft zufällig beschädigt lesen
 *   memory <Datei> <Passwort>             lesen und erzeugen, während kmalloc()
 *                                         der Reihe nach überall scheitert
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../kernel/console.h"
#include "../kernel/memory.h"
#include "../kernel/sshkey.h"

/* --- Ersatz für den übrigen Kernel --------------------------------------------- */

static int memory_left = -1;            /* so viele kmalloc() gelingen noch; -1: alle */
static int blocks;                      /* so viele sind gerade vergeben */

void *kmalloc(size_t size)
{
    if (memory_left == 0)
        return NULL;
    memory_left -= memory_left > 0;
    blocks++;
    return malloc(size ? size : 1);
}
void *kzalloc(size_t size)
{
    void *p = kmalloc(size);
    return p ? memset(p, 0, size) : NULL;
}
void kfree(void *ptr)
{
    blocks -= ptr != NULL;
    free(ptr);
}
int ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, size, fmt, args);
    va_end(args);
    if (n < 0 || (size_t)n >= size) {
        fprintf(stderr, "Text passt nicht: %s\n", fmt);
        exit(1);
    }
    return n;
}

/* --- Aufgaben --------------------------------------------------------------------- */

static char field[3][2 * SSHKEY_FILE_MAX + 3];

/* Aus Hex wird ein eigener Block, damit jedes Lesen dahinter auffällt. */
static char *bytes(const char *hex, size_t *len)
{
    *len = strcmp(hex, "-") == 0 ? 0 : strlen(hex) / 2;
    char *out = malloc(*len + 1);
    for (size_t i = 0; i < *len; i++) {
        unsigned value;
        sscanf(hex + 2 * i, "%2x", &value);
        out[i] = (char)value;
    }
    return realloc(out, *len ? *len : 1);
}

static char *string(const char *hex)
{
    size_t len;
    char *data = bytes(hex, &len);
    data = realloc(data, len + 1);
    data[len] = '\0';
    return data;
}

static void print_hex(const void *data, size_t len)
{
    for (size_t i = 0; i < len; i++)
        printf("%02x", ((const uint8_t *)data)[i]);
}

static void check(bool ok, const char *what)
{
    if (ok)
        return;
    printf("FEHLER: %s\n", what);
    exit(1);
}

static sshkey_result_t read_checked(const char *text, size_t len, const char *password,
                                    ssh_key_t **key, char error[200])
{
    memset(error, 0, 200);
    const sshkey_result_t result = sshkey_read(text, len, password, key, error, 200);
    check((result == SSHKEY_OK) == (*key != NULL), "Ergebnis und Schlüssel passen nicht zusammen");
    check((result == SSHKEY_OK) == (*error == '\0'), "Ergebnis und Erklärung passen nicht zusammen");
    return result;
}

static void read_one(void)
{
    static const char *const names[] = { "OK", "PROTECTED", "WRONG", "BAD" };
    size_t len, message_len;
    char *text = bytes(field[0], &len), *password = string(field[1]);
    char *message = bytes(field[2], &message_len), error[200];
    ssh_key_t *key;
    const sshkey_result_t result = read_checked(text, len, password, &key, error);
    printf("%s", names[result]);
    if (result == SSHKEY_OK) {
        uint8_t blob[SSHKEY_BLOB_MAX];
        printf(" %s ", sshkey_algorithm(key));
        print_hex(blob, sshkey_public(key, blob));
        printf(" ");
        const size_t n = sshkey_sign(key, message, message_len, blob);
        print_hex(blob, n);
        printf("%s", n ? "" : "-");
    } else {
        printf(" %s", error);
    }
    printf(" %d\n", sshkey_is_secret(text, len));
    sshkey_free(key);
    free(text);
    free(password);
    free(message);
}

static void create_one(void)
{
    char secret[SSHKEY_TEXT_MAX], public[SSHKEY_TEXT_MAX], *password = string(field[0]);
    check(sshkey_create(password, "helloos", secret, public), "erzeugen");
    print_hex(secret, strlen(secret));
    printf(" ");
    print_hex(public, strlen(public));
    printf("\n");
    free(password);
}

static void damage(void)
{
    size_t len;
    char *text = bytes(field[0], &len), *password = string(field[1]), error[200];
    int still_good = 0;
    for (int n = atoi(field[2]); n > 0; n--) {
        char *copy = malloc(len + 1);
        size_t copy_len = len;
        memcpy(copy, text, len);
        const int changes = 1 + rand() % 3;
        for (int i = 0; i < changes; i++) {
            const size_t at = (size_t)rand() % copy_len;
            const int how = rand() % 4;
            if (how == 0)
                copy_len = at + 1;      /* abgeschnitten */
            else if (how == 1)
                copy[at] = (char)rand();
            else if (how == 2)          /* bleibt gültiges Base64 */
                copy[at] = "ABCDEFGHabcdefgh0123+/=\n"[rand() % 24];
            else
                memmove(copy + at, copy + at + 1, copy_len - at - 1);
        }
        copy = realloc(copy, copy_len);
        ssh_key_t *key;
        if (read_checked(copy, copy_len, password, &key, error) == SSHKEY_OK) {
            uint8_t blob[SSHKEY_BLOB_MAX];
            check(sshkey_public(key, blob) <= sizeof(blob), "öffentlicher Teil zu lang");
            if (still_good++ % 50 == 0)
                check(sshkey_sign(key, "x", 1, blob) <= sizeof(blob), "Unterschrift zu lang");
        }
        sshkey_free(key);
        free(copy);
    }
    printf("ok\n");
    free(text);
    free(password);
}

static void without_memory(void)
{
    size_t len;
    char *text = bytes(field[0], &len), *password = string(field[1]), error[200];
    char secret[SSHKEY_TEXT_MAX], public[SSHKEY_TEXT_MAX];
    ssh_key_t *key;
    int before = blocks;
    int n = 0;
    for (bool good = false; !good; n++) {
        check(n < 20, "gelingt nie");
        memory_left = n;
        const sshkey_result_t result = read_checked(text, len, password, &key, error);
        good = result == SSHKEY_OK;
        check(good || strcmp(error, "Nicht genug Speicher") == 0, "falsche Erklärung");
        sshkey_free(key);
        /* Die Tabellen von Blowfish bleiben, sobald es sie einmal gibt. */
        check(blocks >= before && blocks <= before + 1, "Speicher verloren");
    }
    /* Ohne Passwort braucht das Erzeugen keinen Speicher. */
    before = blocks;
    memory_left = 0;
    const bool created = sshkey_create(password, "x", secret, public);
    check(created == !*password && created == (*secret != '\0'), "Halbes geschrieben");
    memory_left = -1;
    check(sshkey_create(password, "x", secret, public) && blocks >= before && blocks <= before + 1,
          "Speicher verloren");
    printf("ok\n");
    free(text);
    free(password);
}

int main(void)
{
    static char line[sizeof(field) + 64];
    srand(20261224);
    while (fgets(line, sizeof(line), stdin)) {
        char *command = strtok(line, " \n");
        for (int i = 0; i < 3; i++) {
            const char *token = strtok(NULL, " \n");
            snprintf(field[i], sizeof(field[i]), "%s", token ? token : "-");
        }
        if (strcmp(command, "read") == 0)
            read_one();
        else if (strcmp(command, "create") == 0)
            create_one();
        else if (strcmp(command, "damage") == 0)
            damage();
        else if (strcmp(command, "memory") == 0)
            without_memory();
        else
            printf("unbekannt: %s\n", command);
        fflush(stdout);
    }
    return 0;
}
