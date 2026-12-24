/*
 * Mehrzeiliges Textfeld: der Kern des Editors, auch für Formularfelder im
 * Browser. Der Text ist ein zusammenhängender UTF-8-Puffer, die Schreibmarke
 * eine Byte-Position darin; Zeilen werden nicht umbrochen.
 *
 * Markiert ist, was zwischen Schreibmarke und Anker liegt. Jede Änderung
 * lässt sich rückgängig machen; die Zwischenablage teilen sich alle Programme
 * (siehe clipboard.h).
 */
#pragma once

#include "gfx.h"
#include "gui.h"
#include "highlight.h"

#define TEXTEDIT_LINE_H (FONT_H + 1)
#define TEXTEDIT_GUTTER RGB(236, 236, 232) /* hinter den Zeilennummern */
#define TEXTEDIT_MAX    (4u * 1024 * 1024)

struct edit_step;
struct edit_colours;

typedef struct {
    char *text;
    size_t len, capacity;
    size_t cursor;
    size_t anchor;                      /* das andere Ende der Markierung; gleich cursor: keine */
    int wanted_column;                  /* Spalte, die Pfeil hoch/runter anpeilen */
    size_t top;                         /* Anfang der ersten sichtbaren Zeile */
    int left;                           /* erste sichtbare Spalte */
    bool modified;                      /* anders als beim Laden bzw. letzten Speichern */
    bool refused;                       /* eine Änderung ging nicht: zu lang oder kein Speicher */
    int columns, rows;                  /* Größe des sichtbaren Ausschnitts in Zeichen */

    /* Verlauf: vom ältesten zum neuesten Schritt; step ist der letzte, der gerade gilt */
    struct edit_step *oldest, *step;
    size_t history;                     /* Bytes in allen Schritten */
    bool sealed;                        /* die nächste Taste beginnt einen neuen Schritt */
    uint64_t state, base_state, saved_state, last_state;        /* Kennungen von Textfassungen */

    /* Ziehen mit der Maus: markiert wird in ganzen Zeichen, Wörtern oder Zeilen */
    int unit;
    size_t unit_from, unit_to;          /* womit das Ziehen begann */

    struct edit_colours *colours;       /* farbige Hervorhebung; NULL: alles in einer Farbe */
} textedit_t;

void textedit_init(textedit_t *t, int columns, int rows);
void textedit_free(textedit_t *t);
/* Neue Größe des sichtbaren Ausschnitts; die Schreibmarke bleibt im Blick. */
void textedit_resize(textedit_t *t, int columns, int rows);

/*
 * Färbt den Text nach den Regeln dieser Sprache, bei LANG_NONE gar nicht. Reicht
 * der Speicher dafür nicht, bleibt er einfarbig.
 */
void textedit_highlight(textedit_t *t, language_t language);

/* Übernimmt einen Puffer (kmalloc, capacity Bytes) als neuen Inhalt; der Verlauf beginnt neu. */
void textedit_adopt(textedit_t *t, char *text, size_t len, size_t capacity);
/* Wie textedit_adopt(), aber mit einer eigenen Kopie; false bei Speichermangel. */
bool textedit_set(textedit_t *t, const char *text, size_t len);
/* Der Text ist so, wie er jetzt ist, gesichert: modified gilt ab hier. */
void textedit_saved(textedit_t *t);

/* Verarbeitet eine Taste; false, wenn sie mit dem Text nichts zu tun hat. */
bool textedit_key(textedit_t *t, int key, int mods);

/* Befehle, wie sie auch im Menü der rechten Maustaste stehen */
enum {
    TEXT_UNDO = 1000, TEXT_REDO, TEXT_CUT, TEXT_COPY, TEXT_PASTE, TEXT_DELETE, TEXT_ALL,
};
bool textedit_possible(const textedit_t *t, int command);
void textedit_command(textedit_t *t, int command);
/* Schreibt das Menü nach items (Platz für TEXTEDIT_MENU) und liefert die Anzahl der Einträge. */
#define TEXTEDIT_MENU 9
int textedit_menu(const textedit_t *t, menu_item_t *items);

/* Ersetzt, was markiert ist (oder fügt ein); false, wenn es nicht geht. */
bool textedit_insert(textedit_t *t, const char *text, size_t len);

/* Maus: x und y in Pixeln relativ zum Textbereich (x < 0: auf den Zeilennummern). */
/* clicks: 2 markiert das Wort, 3 die Zeile; extend: bis hierher erweitern (Umschalt) */
void textedit_press(textedit_t *t, int x, int y, int clicks, bool extend);
/* Der Zeiger wurde bei gedrückter Taste bewegt; am Rand rollt der Ausschnitt mit. */
void textedit_drag(textedit_t *t, int x, int y);
/* Rechte Maustaste: Außerhalb der Markierung setzt sie die Schreibmarke. */
void textedit_context(textedit_t *t, int x, int y);
/* Rollt um so viele Zeilen (negativ: nach oben); die Schreibmarke bleibt, wo sie ist. */
void textedit_scroll(textedit_t *t, int lines);

/* Was ist markiert? false: nichts (dann ist from gleich to). */
bool textedit_selection(const textedit_t *t, size_t *from, size_t *to);

/* Wonach gesucht wird: ein Stück Text (UTF-8) */
typedef struct {
    const char *text;
    size_t len;
    bool exact;                         /* Groß- und Kleinschreibung muss stimmen */
} pattern_t;

/*
 * Sucht und markiert den Fund: step 1 den nächsten, -1 den vorigen, 0 den
 * ersten ab der Markierung (sie selbst eingeschlossen). Am Ende geht es von
 * vorn weiter.
 */
typedef enum { FIND_NOTHING, FIND_FOUND, FIND_WRAPPED } find_t;
find_t textedit_find(textedit_t *t, const pattern_t *what, int step);
/* Wie viele Fundstellen gibt es? number erfährt, die wievielte gerade markiert ist (0: keine). */
int textedit_count(const textedit_t *t, const pattern_t *what, int *number);
/*
 * Ersetzt die Fundstelle, die gerade markiert ist; die Schreibmarke steht
 * danach dahinter. false: Markiert ist etwas anderes (oder es ging nicht:
 * refused).
 */
bool textedit_replace(textedit_t *t, const pattern_t *what, const char *with, size_t len);
/*
 * Ersetzt alle Fundstellen in einem Schritt, den ein einziges "Rückgängig"
 * zurücknimmt; die Schreibmarke bleibt an ihrer Stelle im Text. Liefert die
 * Anzahl, -1: Es ging nicht (refused).
 */
int textedit_replace_all(textedit_t *t, const pattern_t *what, const char *with, size_t len);

/*
 * Die kleine Schwester für einzeilige Eingabefelder, bei denen die Schreibmarke
 * immer am Ende steht: Zeichen, Rücktaste, Strg+V; Strg+C und Strg+X nehmen das
 * ganze Feld. size ist der Platz in text samt Nullbyte. false, wenn die Taste
 * mit dem Text nichts zu tun hat.
 */
enum {
    LINE_SECRET = 1,                    /* Kennwort: nichts davon in die Zwischenablage */
    LINE_NO_SPACES = 2,
};
bool textline_key(char *text, size_t *len, size_t size, int key, int mods, int flags);

/* Zeile und Spalte der Schreibmarke, ab 1 gezählt. */
void textedit_position(const textedit_t *t, int *line, int *column);

/* Breite und Höhe der gezeichneten Fläche in Pixeln. */
int textedit_width(const textedit_t *t, bool numbers);
int textedit_height(const textedit_t *t);
/* Zeichnet den Ausschnitt ab (x, y); numbers: mit Zeilennummern am linken Rand. */
void textedit_draw(const textedit_t *t, surface_t *s, int x, int y, bool numbers);
