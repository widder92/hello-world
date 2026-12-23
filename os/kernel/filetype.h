/* Dateiarten: Was eine Endung bedeutet und welches Programm sie öffnet */
#pragma once

#include "icons.h"

typedef struct {
    const char *extension;
    const char *label;                  /* "Bild", "Text" ... */
    icon_t icon;
    const char *app;                    /* für gui_launch_with(); NULL: unbekannt */
} file_type_t;

/* Liefert immer etwas; für unbekannte Endungen eine allgemeine Beschreibung. */
const file_type_t *file_type(const char *name);
bool file_is_picture(const char *name);
/* Dieselbe Beschreibung für Ordner */
extern const file_type_t file_type_folder;

/* Vergleicht zwei Namen für die Sortierung: ohne Groß/klein, Zahlen nach ihrem Wert. */
int file_name_compare(const char *a, const char *b);
