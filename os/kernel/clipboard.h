/*
 * Die Zwischenablage, gemeinsam für alle Programme: ein Text oder eine Reihe
 * von Dateien und Ordnern. Es gilt, was zuletzt hineinkam; beim Ausschalten
 * ist sie leer.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* --- Text ------------------------------------------------------------------------- */

/* Legt eine Kopie des Texts hinein; false bei Speichermangel (dann bleibt alles, wie es war). */
bool clipboard_set_text(const char *text, size_t len);
bool clipboard_has_text(void);
/* Eine eigene Kopie (kfree), mit Nullbyte dahinter - oder NULL, wenn kein Text darin ist. */
char *clipboard_text(size_t *len);
/*
 * Für einzeilige Eingabefelder: der Text ohne Leerraum an den Rändern, jeder
 * Zeilenwechsel darin als Leerzeichen. Was nicht nach out passt, fehlt am Ende
 * (Umlaute ganz oder gar nicht). Liefert die Länge; 0: nichts einzufügen.
 */
size_t clipboard_line(char *out, size_t size);

/* --- Dateien ------------------------------------------------------------------------ */

/*
 * paths: Pfade der eigenen Dateien (siehe fs.h), hinter jedem ein '\n'. cut:
 * ausgeschnitten - Einfügen verschiebt sie, statt sie zu kopieren.
 */
bool clipboard_set_files(const char *paths, size_t len, bool cut);
bool clipboard_has_files(void);
/* Eine eigene Kopie der Pfade (kfree) oder NULL. */
char *clipboard_files(bool *cut);
/* Ist diese Datei ausgeschnitten und noch nicht eingefügt? */
bool clipboard_is_cut(const char *path);

/* Zählt bei jeder Änderung weiter. */
uint32_t clipboard_generation(void);
void clipboard_clear(void);
