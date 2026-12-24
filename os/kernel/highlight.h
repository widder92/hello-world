/*
 * Farbige Hervorhebung für den Editor: zerlegt eine Zeile in Stücke -
 * Schlüsselwörter, Zeichenketten, Kommentare, Auszeichnungen. Welche Sprache
 * es ist, sagt die Endung des Dateinamens; in Webseiten wird das CSS,
 * JavaScript und PHP darin nach den eigenen Regeln gefärbt.
 *
 * Geprüft wird nichts: Auch Halbfertiges und Unsinn ergibt irgendeine
 * Zerlegung. Was über das Zeilenende hinausreicht (ein Kommentar, ein
 * PHP-Block), steht in highlight_t. Wer weiter unten im Text anfangen will,
 * hebt sich diesen Zustand auf und muss nicht wieder von vorn beginnen.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    LANG_NONE,
    LANG_HTML, LANG_XML, LANG_PHP,      /* PHP: eine Webseite mit PHP darin */
    LANG_CSS, LANG_SCSS,
    LANG_JS, LANG_TS, LANG_JSON,
    LANG_C, LANG_CPP, LANG_JAVA, LANG_PYTHON, LANG_SQL,
    LANG_SHELL, LANG_INI, LANG_CONF, LANG_MARKDOWN,
    LANG_PHP_CODE,                      /* was zwischen <?php und ?> steht */
    LANGUAGES,
} language_t;

typedef enum {
    INK_TEXT, INK_COMMENT, INK_KEYWORD, INK_STRING, INK_NUMBER,
    INK_TAG,                            /* HTML-Elemente, CSS-Selektoren */
    INK_NAME,                           /* Attribute, Eigenschaften, Variablen, Schlüssel */
    INK_TYPE,                           /* Typen, feste Werte, Namen beim Festlegen */
    INK_HEADING, INK_STRONG,
    INKS,
} ink_t;

#define HIGHLIGHT_NESTED 4              /* so tief lassen sich `...${ }...` verschachteln */

/* Der Stand in einer Sprache */
typedef struct {
    uint8_t language;
    uint8_t mode;                       /* worin der Text gerade steckt */
    uint8_t before;                     /* was zuletzt kam */
    char quote;                         /* womit die Zeichenkette aufhört */
    uint8_t depth, braces[HIGHLIGHT_NESTED];
    bool fresh;                         /* in dieser Zeile kamen bisher nur Leerzeichen */
    bool carry;                         /* '\' am Zeilenende: Die Zeichenkette geht weiter */
    bool triple;                        /* drei Anführungszeichen */
    bool key;                           /* die Zeichenkette ist ein Schlüssel (JSON) */
    bool pending;                       /* mit der nächsten Zeile beginnt ein <<<TEXT */
    uint32_t word;                      /* womit er aufhört */
} highlight_part_t;

typedef struct {
    highlight_part_t part[3];           /* die Datei selbst, <script> oder <style>, PHP */
    uint8_t level;                      /* welcher Teil gerade gilt */
    uint8_t under;                      /* und welcher nach dem PHP wieder */
} highlight_t;

/* Die Sprache zu einem Dateinamen; LANG_NONE: nichts zum Hervorheben. */
language_t highlight_language(const char *name);

/* Am Anfang des Texts */
void highlight_begin(highlight_t *h, language_t language);
/*
 * Das nächste Stück ab p; end ist das Ende der Zeile, p < end. Liefert seine
 * Länge (mindestens 1) und in ink, was es ist.
 */
size_t highlight_next(highlight_t *h, const char *p, const char *end, ink_t *ink);
/* Die Zeile ist zu Ende. */
void highlight_newline(highlight_t *h);
