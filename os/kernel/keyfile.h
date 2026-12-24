/*
 * SSH-Schlüssel (sshkey.h) als eigene Dateien - für alles, was sich damit an
 * einem Server anmeldet.
 */
#pragma once

#include "fs.h"
#include "sshkey.h"

/* Wie sshkey_read(), aber aus einer eigenen Datei. */
sshkey_result_t keyfile_load(const char *path, const char *password, ssh_key_t **key, char *error,
                             size_t error_size);

/*
 * Legt in diesem Ordner einen neuen Schlüssel an: "id_ed25519" (notfalls
 * "id_ed25519-2" ...) mit dem geheimen Teil und daneben dieselbe Datei mit
 * ".pub" für den Server. path erfährt den Pfad der geheimen. Bei einem Fehler
 * bleibt keine von beiden zurück.
 */
bool keyfile_create(const char *folder, const char *password, char path[FS_PATH_MAX], char *error,
                    size_t error_size);
