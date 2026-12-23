/*
 * Der Inhalt eines Ordners, sortiert und zum Anzeigen fertig - für alle
 * Programme, die eigene Dateien zur Auswahl stellen.
 */
#pragma once

#include "filetype.h"
#include "fs.h"

typedef enum { SORT_NAME, SORT_TYPE, SORT_SIZE } sort_t;

typedef struct {
    char name[FS_NAME_MAX];
    int index;                          /* Nummer für fs_entry() bzw. fs_trash_entry() */
    size_t size;                        /* bei Ordnern: so viel liegt direkt darin */
    bool folder, saved, builtin;
    const file_type_t *type;
} listed_t;

/*
 * Schreibt, was direkt in diesem Ordner liegt, nach out (max Plätze) und
 * liefert die Anzahl. Ordner stehen immer vorn. Mit trash geht es um das, was
 * im Papierkorb liegt; folder ist dann "".
 */
int list_folder(const char *folder, bool trash, sort_t sort, bool descending,
                listed_t *out, int max);

/*
 * Pfade (hinter jedem ein '\n') als Text für eine Eingabezeile: vom obersten
 * Ordner aus, getrennt durch Leerzeichen; in Anführungszeichen, wo es nötig
 * ist - mit quotes überall. Was nicht mehr ganz nach out passt, bleibt weg.
 */
void paths_as_text(const char *paths, bool quotes, char *out, size_t size);

/* "17 B", "4,2 KB", "3,1 MB" */
void format_file_size(size_t size, char *out, size_t n);
/* Die Angabe für die Spalte "Größe": bei Ordnern "leer" oder "12 Einträge" */
void format_listed_size(const listed_t *item, char *out, size_t n);
