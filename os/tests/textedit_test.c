/*
 * Test für das Textfeld (textedit.c) und die Zwischenablage (clipboard.c) auf
 * dem Entwicklungsrechner: Markieren, Kopieren und Einfügen, Rückgängig und
 * Wiederholen, Suchen, Ersetzen, Maus. Dazu lange zufällige Folgen von Eingaben, bei
 * denen jede Fassung des Texts gemerkt und beim Zurücknehmen verglichen wird.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

#include "../kernel/textedit.c"

static int checks, failures;

#define CHECK(condition) do { \
    checks++; \
    if (!(condition)) { \
        failures++; \
        if (failures < 40) \
            printf("FEHLER Zeile %d: %s\n", __LINE__, #condition); \
    } \
} while (0)

static int memory_left = -1;            /* so viele kmalloc() gelingen noch; -1: alle */

void *kmalloc(size_t size)
{
    if (memory_left == 0)
        return NULL;
    memory_left -= memory_left > 0;
    return malloc(size ? size : 1);
}
void *kzalloc(size_t size)
{
    void *p = kmalloc(size);
    return p ? memset(p, 0, size) : NULL;
}
void kfree(void *ptr) { free(ptr); }
int ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, size, fmt, args);
    va_end(args);
    return n;
}

/* Statt zu zeichnen, wird notiert, was wo erscheint. */
static char screen[40][100];
static bool marked[40][100];
static color_t tint[40][100];
static int cursors, cursor_row, cursor_column;
void gfx_fill(surface_t *s, int x, int y, int w, int h, color_t color)
{
    (void)s; (void)h;
    int row = (y - 4) / TEXTEDIT_LINE_H, column = (x - PAD) / FONT_W;
    if (color == C_MARKED && w == FONT_W)
        marked[row][column] = true;
    if (color == C_TEXT) {
        cursors++;
        cursor_row = row;
        cursor_column = column;
    }
}
void gfx_glyph(surface_t *s, int x, int y, uint32_t cp, color_t color, bool bold)
{
    (void)s;
    screen[(y - 4) / TEXTEDIT_LINE_H][(x - PAD) / FONT_W] = cp < 128 ? (char)cp : '#';
    tint[(y - 4) / TEXTEDIT_LINE_H][(x - PAD) / FONT_W] = color + bold;
}
int gfx_text(surface_t *s, int x, int y, const char *text, color_t color, bool bold)
{
    (void)s; (void)y; (void)text; (void)color; (void)bold;
    return x;
}
uint32_t utf8_next(const char **text)
{
    const uint8_t *p = (const uint8_t *)*text;
    uint32_t cp = *p++;
    if (cp >= 0xC0 && (*p & 0xC0) == 0x80)
        cp = (cp & 0x1F) << 6 | (*p++ & 0x3F);
    *text = (const char *)p;
    return cp;
}
static void paint(const textedit_t *t)
{
    memset(screen, ' ', sizeof(screen));
    memset(marked, 0, sizeof(marked));
    memset(tint, 0, sizeof(tint));
    cursors = 0;
    textedit_draw(t, NULL, 0, 0, false);
}

/* --- Helfer ------------------------------------------------------------------------------ */

static bool is(const textedit_t *t, const char *text)
{
    bool same = t->len == strlen(text) && memcmp(t->text, text, t->len) == 0;
    if (!same)
        printf("  erwartet \"%s\", da steht \"%.*s\"\n", text, (int)t->len, t->text);
    return same;
}
static bool selected(const textedit_t *t, const char *text)
{
    size_t from, to;
    textedit_selection(t, &from, &to);
    bool same = to - from == strlen(text) && memcmp(t->text + from, text, to - from) == 0;
    if (!same)
        printf("  erwartet \"%s\", markiert ist \"%.*s\"\n", text, (int)(to - from), t->text + from);
    return same;
}
static void type_text(textedit_t *t, const char *text)
{
    while (*text)
        textedit_key(t, (int)utf8_next(&text), 0);
}
static void ctrl(textedit_t *t, char letter) { textedit_key(t, letter & 0x1F, MOD_CTRL); }
static void keys(textedit_t *t, int key, int mods, int n)
{
    while (n-- > 0)
        textedit_key(t, key, mods);
}
static void start(textedit_t *t, const char *text)
{
    textedit_free(t);
    textedit_init(t, 60, 10);
    textedit_set(t, text, strlen(text));
}

/* Was immer gelten muss */
static void sane(const textedit_t *t)
{
    CHECK(t->cursor <= t->len && t->anchor <= t->len && t->top <= t->len);
    CHECK(t->len < t->capacity || t->len == 0);
    CHECK(t->top == 0 || t->text[t->top - 1] == '\n');
    CHECK(t->cursor == t->len || !continuation(t->text[t->cursor]));
    CHECK(t->anchor == t->len || !continuation(t->text[t->anchor]));
    CHECK(t->left >= 0);
    size_t bytes = 0, steps = 0, newer = 0;
    bool past = t->step == NULL;
    for (const struct edit_step *s = t->oldest; s; s = s->newer) {
        bytes += sizeof(*s) + s->removed.capacity + s->added.capacity;
        CHECK(!s->newer || s->newer->older == s);
        newer += past;
        past = past || s == t->step;
        steps++;
    }
    CHECK(past && bytes == t->history);
    (void)steps; (void)newer;
}

/* --- Einzelne Fälle ------------------------------------------------------------------------ */

static void test_selection(void)
{
    textedit_t t = { 0 };
    start(&t, "eins zwei drei\nvier fünf\n\nsechs");
    keys(&t, KEY_RIGHT, MOD_SHIFT, 4);
    CHECK(selected(&t, "eins"));
    keys(&t, KEY_RIGHT, 0, 1);          /* hebt die Markierung auf und bleibt am Rand */
    CHECK(selected(&t, "") && t.cursor == 4);
    keys(&t, KEY_RIGHT, MOD_SHIFT | MOD_CTRL, 1);
    CHECK(selected(&t, " "));
    keys(&t, KEY_RIGHT, MOD_SHIFT | MOD_CTRL, 1);
    CHECK(selected(&t, " zwei "));
    keys(&t, KEY_LEFT, 0, 1);
    CHECK(selected(&t, "") && t.cursor == 4);
    keys(&t, KEY_END, MOD_SHIFT, 1);
    CHECK(selected(&t, " zwei drei"));
    keys(&t, KEY_DOWN, MOD_SHIFT, 1);
    CHECK(selected(&t, " zwei drei\nvier fünf"));
    type_text(&t, "X");
    CHECK(is(&t, "einsX\n\nsechs"));
    ctrl(&t, 'z');
    CHECK(is(&t, "eins zwei drei\nvier fünf\n\nsechs") && selected(&t, " zwei drei\nvier fünf"));
    CHECK(!t.modified);
    ctrl(&t, 'y');
    CHECK(is(&t, "einsX\n\nsechs") && t.modified);
    ctrl(&t, 'a');
    CHECK(selected(&t, "einsX\n\nsechs"));
    keys(&t, '\b', 0, 1);
    CHECK(is(&t, ""));
    CHECK(t.top == 0 && t.cursor == 0);
    keys(&t, '\b', 0, 1);
    keys(&t, KEY_DELETE, 0, 1);
    keys(&t, KEY_DELETE, MOD_CTRL, 1);
    keys(&t, '\b', MOD_CTRL, 1);
    CHECK(is(&t, ""));
    keys(&t, 'Z', MOD_CTRL | MOD_SHIFT, 1);     /* nichts zu wiederholen */
    ctrl(&t, 'z');
    CHECK(is(&t, "einsX\n\nsechs"));
    keys(&t, 'Z', MOD_CTRL | MOD_SHIFT, 1);
    CHECK(is(&t, ""));

    start(&t, "alpha beta  gamma\n  delta");
    keys(&t, KEY_END, MOD_CTRL, 1);
    keys(&t, '\b', MOD_CTRL, 1);
    CHECK(is(&t, "alpha beta  gamma\n  "));
    keys(&t, '\b', MOD_CTRL, 2);
    CHECK(is(&t, "alpha beta  gamma"));
    keys(&t, KEY_LEFT, MOD_CTRL, 2);
    CHECK(t.cursor == 6);
    keys(&t, KEY_DELETE, MOD_CTRL, 1);
    CHECK(is(&t, "alpha gamma"));
    textedit_free(&t);
}

static void test_undo(void)
{
    textedit_t t = { 0 };
    start(&t, "");
    type_text(&t, "das ist gut");
    ctrl(&t, 'z');
    CHECK(is(&t, "das ist "));
    ctrl(&t, 'z');
    ctrl(&t, 'z');
    CHECK(is(&t, "") && !t.modified);
    CHECK(!textedit_possible(&t, TEXT_UNDO) && textedit_possible(&t, TEXT_REDO));
    ctrl(&t, 'z');
    keys(&t, 25, MOD_CTRL, 5);
    CHECK(is(&t, "das ist gut") && !textedit_possible(&t, TEXT_REDO));
    keys(&t, '\b', 0, 3);
    type_text(&t, "ä");
    keys(&t, '\b', 0, 1);
    ctrl(&t, 'z');
    CHECK(is(&t, "das ist ä"));
    ctrl(&t, 'z');
    ctrl(&t, 'z');
    CHECK(is(&t, "das ist gut"));       /* dreimal Rücktaste war ein Schritt */
    keys(&t, KEY_HOME, 0, 1);
    keys(&t, KEY_DELETE, 0, 4);
    CHECK(is(&t, "ist gut"));
    CHECK(!textedit_possible(&t, TEXT_REDO));
    ctrl(&t, 'z');
    CHECK(is(&t, "das ist gut"));

    /* Gespeichert: "geändert" heißt anders als diese Fassung - in beide Richtungen. */
    textedit_saved(&t);
    CHECK(!t.modified);
    type_text(&t, "X");
    CHECK(t.modified);
    ctrl(&t, 'z');
    CHECK(!t.modified);
    ctrl(&t, 'z');
    CHECK(t.modified);
    ctrl(&t, 'y');
    CHECK(!t.modified);
    ctrl(&t, 'z');
    type_text(&t, "Y");                 /* die gespeicherte Fassung ist jetzt unerreichbar */
    ctrl(&t, 'z');
    CHECK(t.modified);
    keys(&t, 26, MOD_CTRL, 20);
    CHECK(t.modified && is(&t, ""));

    /* Tippen direkt nach dem Speichern darf nicht im alten Schritt landen. */
    start(&t, "");
    type_text(&t, "ab");
    textedit_saved(&t);
    type_text(&t, "c");
    ctrl(&t, 'z');
    CHECK(is(&t, "ab") && !t.modified);
    textedit_free(&t);
}

static void test_clipboard(void)
{
    textedit_t t = { 0 };
    char line[8];
    bool was_cut;
    clipboard_clear();
    start(&t, "eins\nzwei");
    CHECK(!textedit_possible(&t, TEXT_PASTE) && !textedit_possible(&t, TEXT_COPY));
    ctrl(&t, 'v');
    ctrl(&t, 'c');
    ctrl(&t, 'x');
    CHECK(is(&t, "eins\nzwei") && !clipboard_has_text() && !t.modified);
    keys(&t, KEY_DOWN, MOD_SHIFT, 1);
    ctrl(&t, 'x');
    CHECK(is(&t, "zwei"));
    keys(&t, KEY_END, 0, 1);
    ctrl(&t, 'v');
    ctrl(&t, 'v');
    CHECK(is(&t, "zweieins\neins\n"));
    ctrl(&t, 'a');
    ctrl(&t, 'v');
    CHECK(is(&t, "eins\n") && t.cursor == 5);
    ctrl(&t, 'z');
    CHECK(is(&t, "zweieins\neins\n") && selected(&t, "zweieins\neins\n"));

    CHECK(textedit_insert(&t, "a\r\nb\rc\0d\n\r\n", 11));
    CHECK(is(&t, "a\nb\ncd\n\n"));

    /* Einzeilig: Ränder weg, Umbrüche zu Leerzeichen, Umlaute nie halb */
    clipboard_set_text("  \n ab\r\ncd \n", 12);
    CHECK(clipboard_line(line, sizeof(line)) == 5 && strcmp(line, "ab cd") == 0);
    clipboard_set_text("abcdefü", 8);
    CHECK(clipboard_line(line, sizeof(line)) == 6 && strcmp(line, "abcdef") == 0);
    clipboard_set_text("abcdeü", 7);
    CHECK(clipboard_line(line, sizeof(line)) == 7 && strcmp(line, "abcdeü") == 0);
    clipboard_set_text("abcdeüx", 8);
    CHECK(clipboard_line(line, sizeof(line)) == 7 && strcmp(line, "abcdeü") == 0);
    clipboard_set_text(" \n ", 3);
    CHECK(clipboard_line(line, sizeof(line)) == 0 && line[0] == '\0');

    /* Text und Dateien verdrängen einander. */
    CHECK(clipboard_set_files("Fotos/a.png\nb.txt\n", 18, true));
    CHECK(!clipboard_has_text() && clipboard_has_files() && !clipboard_text(NULL));
    CHECK(clipboard_line(line, sizeof(line)) == 0);
    CHECK(clipboard_is_cut("b.txt") && clipboard_is_cut("Fotos/a.png"));
    CHECK(!clipboard_is_cut("a.png") && !clipboard_is_cut("Fotos") && !clipboard_is_cut(""));
    char *files = clipboard_files(&was_cut);
    CHECK(files && was_cut && strcmp(files, "Fotos/a.png\nb.txt\n") == 0);
    kfree(files);
    ctrl(&t, 'a');
    ctrl(&t, 'v');
    CHECK(is(&t, "a\nb\ncd\n\n"));
    uint32_t before = clipboard_generation();
    clipboard_set_files("b.txt\n", 6, false);
    CHECK(!clipboard_is_cut("b.txt") && clipboard_generation() != before);
    clipboard_clear();
    CHECK(!clipboard_has_files() && !clipboard_files(&was_cut));

    /* Kein Speicher: Ausschneiden darf den Text dann nicht verschwinden lassen. */
    ctrl(&t, 'a');
    memory_left = 0;
    ctrl(&t, 'x');
    memory_left = -1;
    CHECK(is(&t, "a\nb\ncd\n\n") && t.refused);
    textedit_free(&t);
}

/* Die einzeiligen Felder (Adresszeile, Suchfeld, Kennwort ...) */
static void test_line(void)
{
    char text[12] = "";
    size_t len = 0;
    clipboard_clear();
#define KEY(key, mods, flags) textline_key(text, &len, sizeof(text), key, mods, flags)
#define SHOWS(what) (strcmp(text, what) == 0 && len == strlen(what))
    CHECK(KEY('a', 0, 0) && KEY(0xE4, 0, 0) && KEY(' ', 0, 0) && KEY('b', 0, 0) && SHOWS("aä b"));
    CHECK(KEY(3, MOD_CTRL, LINE_SECRET) && !clipboard_has_text());
    CHECK(KEY(24, MOD_CTRL, LINE_SECRET) && !clipboard_has_text() && SHOWS("aä b"));
    CHECK(KEY(3, MOD_CTRL, 0) && clipboard_has_text() && SHOWS("aä b"));
    CHECK(KEY(22, MOD_CTRL, 0) && SHOWS("aä baä b"));
    CHECK(KEY(22, MOD_CTRL, 0) && SHOWS("aä baä ba"));       /* mehr passt nicht hinein */
    CHECK(KEY('\b', 0, 0) && KEY('\b', 0, 0) && KEY('\b', 0, 0) && SHOWS("aä baä"));
    CHECK(KEY(24, MOD_CTRL, 0) && SHOWS(""));
    CHECK(KEY('\b', 0, 0) && KEY(24, MOD_CTRL, 0) && SHOWS("") && clipboard_has_text());
    CHECK(KEY(' ', 0, LINE_NO_SPACES) && KEY(22, MOD_CTRL, LINE_NO_SPACES) && SHOWS("aäbaä"));
    CHECK(!KEY('\n', 0, 0) && !KEY(27, 0, 0) && !KEY(KEY_LEFT, 0, 0) && !KEY('\t', 0, 0));
    CHECK(!KEY(6, MOD_CTRL, 0) && !KEY('+', MOD_CTRL, 0) && SHOWS("aäbaä"));
    for (int i = 0; i < 20; i++)
        KEY(i % 3 ? 0xFC : 'x', 0, 0);
    CHECK(len == sizeof(text) - 1 && !text[len]);
    /* Voll: Ein Umlaut passt ganz oder gar nicht. */
    for (size_t i = 0; i < len; i++)
        CHECK(continuation(text[i]) == (i > 0 && (uint8_t)text[i - 1] >= 0xC0));
    clipboard_clear();
}

static void test_indent(void)
{
    textedit_t t = { 0 };
    start(&t, "a\n\n\tb\n  c\nd");
    keys(&t, KEY_DOWN, MOD_SHIFT, 4);   /* bis zum Anfang der letzten Zeile */
    keys(&t, '\t', 0, 1);
    CHECK(is(&t, "    a\n\n    \tb\n      c\nd"));
    CHECK(selected(&t, "    a\n\n    \tb\n      c"));
    keys(&t, '\t', MOD_SHIFT, 1);
    CHECK(is(&t, "a\n\n\tb\n  c\nd"));
    keys(&t, '\t', MOD_SHIFT, 1);
    CHECK(is(&t, "a\n\nb\nc\nd"));
    keys(&t, '\t', MOD_SHIFT, 1);
    CHECK(is(&t, "a\n\nb\nc\nd"));
    keys(&t, 26, MOD_CTRL, 3);
    CHECK(is(&t, "a\n\n\tb\n  c\nd") && !t.modified);

    start(&t, "      wort");
    keys(&t, KEY_RIGHT, 0, 8);
    keys(&t, '\t', MOD_SHIFT, 1);
    CHECK(is(&t, "  wort") && t.cursor == 4);
    keys(&t, KEY_HOME, 0, 1);
    keys(&t, '\t', MOD_SHIFT, 1);
    CHECK(is(&t, "wort") && t.cursor == 0);
    keys(&t, KEY_RIGHT, 0, 2);
    keys(&t, '\t', 0, 1);
    CHECK(is(&t, "wo  rt"));
    keys(&t, KEY_HOME, 0, 1);
    keys(&t, '\t', 0, 1);
    keys(&t, KEY_END, 0, 1);
    keys(&t, '\n', 0, 1);
    CHECK(is(&t, "    wo  rt\n    ") && t.cursor == 15);
    textedit_free(&t);
}

static find_t find(textedit_t *t, const char *what, int step)
{
    return textedit_find(t, &(pattern_t){ what, strlen(what), false }, step);
}
static find_t find_exact(textedit_t *t, const char *what, int step)
{
    return textedit_find(t, &(pattern_t){ what, strlen(what), true }, step);
}
static bool swap(textedit_t *t, const char *what, const char *with, bool exact)
{
    return textedit_replace(t, &(pattern_t){ what, strlen(what), exact }, with, strlen(with));
}
static int swap_all(textedit_t *t, const char *what, const char *with, bool exact)
{
    return textedit_replace_all(t, &(pattern_t){ what, strlen(what), exact }, with, strlen(with));
}
/* "3/7": der dritte von sieben Funden ist markiert */
static bool counted(const textedit_t *t, const char *what, bool exact, int number, int count)
{
    int at;
    return textedit_count(t, &(pattern_t){ what, strlen(what), exact }, &at) == count && at == number;
}

static void test_find(void)
{
    textedit_t t = { 0 };
    start(&t, "Über Äpfel und äpfel, aber auch ÄPFEL");
    CHECK(find(&t, "äpfel", 0) == FIND_FOUND && selected(&t, "Äpfel"));
    CHECK(find(&t, "äpfel", 0) == FIND_FOUND && selected(&t, "Äpfel"));
    CHECK(find(&t, "äpfel", 1) == FIND_FOUND && selected(&t, "äpfel"));
    CHECK(find(&t, "äpfel", 1) == FIND_FOUND && selected(&t, "ÄPFEL"));
    CHECK(find(&t, "äpfel", 1) == FIND_WRAPPED && selected(&t, "Äpfel"));
    CHECK(find(&t, "äpfel", -1) == FIND_WRAPPED && selected(&t, "ÄPFEL"));
    CHECK(find(&t, "äpfel", -1) == FIND_FOUND && selected(&t, "äpfel"));
    CHECK(find(&t, "ÜBER", 1) == FIND_WRAPPED && selected(&t, "Über"));
    CHECK(find(&t, "ÜBER", 1) == FIND_WRAPPED && selected(&t, "Über"));
    CHECK(find(&t, "Birne", 1) == FIND_NOTHING && selected(&t, "Über"));
    CHECK(find(&t, "", 1) == FIND_NOTHING);
    start(&t, "aaaa");
    CHECK(find(&t, "aa", 0) == FIND_FOUND && t.anchor == 0);
    CHECK(find(&t, "aa", 1) == FIND_FOUND && t.anchor == 1);
    CHECK(find(&t, "aa", 1) == FIND_FOUND && t.anchor == 2);
    CHECK(find(&t, "aa", 1) == FIND_WRAPPED && t.anchor == 0);
    CHECK(find(&t, "aaaaa", 1) == FIND_NOTHING);
    keys(&t, KEY_END, 0, 1);
    CHECK(find(&t, "aaa", 0) == FIND_WRAPPED && t.anchor == 0);
    keys(&t, KEY_END, 0, 1);
    CHECK(find(&t, "aaa", -1) == FIND_FOUND && t.anchor == 1);
    start(&t, "");
    CHECK(find(&t, "a", 1) == FIND_NOTHING);
    textedit_free(&t);
}

static void test_replace(void)
{
    textedit_t t = { 0 };
    /* Groß- und Kleinschreibung */
    start(&t, "Haus haus HAUS Über über");
    CHECK(find_exact(&t, "haus", 0) == FIND_FOUND && t.anchor == 5);
    CHECK(find_exact(&t, "haus", 1) == FIND_WRAPPED && t.anchor == 5);
    CHECK(find_exact(&t, "über", 1) == FIND_FOUND && selected(&t, "über"));
    CHECK(find_exact(&t, "HAus", 1) == FIND_NOTHING);
    /* Zählen */
    CHECK(counted(&t, "haus", false, 0, 3) && counted(&t, "haus", true, 0, 1));
    CHECK(find(&t, "haus", 1) == FIND_WRAPPED && counted(&t, "haus", false, 1, 3));
    CHECK(find(&t, "haus", 1) == FIND_FOUND && counted(&t, "haus", false, 2, 3));
    CHECK(counted(&t, "haus", true, 1, 1) && counted(&t, "Haus", true, 0, 1));
    CHECK(counted(&t, "hau", false, 0, 3) && counted(&t, "", false, 0, 0));

    /* Einzeln: nur, was markiert ist und passt; danach geht es dahinter weiter. */
    CHECK(!swap(&t, "Haus", "Hof", true) && !swap(&t, "hau", "Hof", false));
    CHECK(swap(&t, "Haus", "Haushaus", false) && is(&t, "Haus Haushaus HAUS Über über"));
    CHECK(t.cursor == 13 && t.anchor == 13 && t.modified);
    CHECK(find(&t, "haus", 1) == FIND_FOUND && t.anchor == 14);
    CHECK(swap(&t, "haus", "", false) && is(&t, "Haus Haushaus  Über über"));
    ctrl(&t, 'z');
    CHECK(is(&t, "Haus Haushaus HAUS Über über") && selected(&t, "HAUS"));
    ctrl(&t, 'z');
    CHECK(is(&t, "Haus haus HAUS Über über") && selected(&t, "haus") && !t.modified);
    ctrl(&t, 'y');
    CHECK(is(&t, "Haus Haushaus HAUS Über über") && t.cursor == 13);

    /* Alle: ein Schritt, und die Schreibmarke bleibt bei ihrem Text. */
    start(&t, "eins zwei eins\nzwei eins zwei\neins");
    keys(&t, KEY_DOWN, 0, 1);
    keys(&t, KEY_RIGHT, 0, 2);                          /* zw|ei */
    CHECK(swap_all(&t, "EINS", "x", true) == 0 && !t.modified && !textedit_possible(&t, TEXT_UNDO));
    CHECK(swap_all(&t, "EINS", "fünf", false) == 4);
    CHECK(is(&t, "fünf zwei fünf\nzwei fünf zwei\nfünf"));
    textedit_key(&t, '|', 0);
    CHECK(is(&t, "fünf zwei fünf\nzw|ei fünf zwei\nfünf"));
    textedit_key(&t, '\b', 0);
    ctrl(&t, 'z');
    ctrl(&t, 'z');
    CHECK(is(&t, "fünf zwei fünf\nzwei fünf zwei\nfünf"));
    ctrl(&t, 'z');
    CHECK(is(&t, "eins zwei eins\nzwei eins zwei\neins") && !t.modified && t.cursor == 17);
    ctrl(&t, 'y');
    CHECK(is(&t, "fünf zwei fünf\nzwei fünf zwei\nfünf"));
    /* Mitten in einer Fundstelle: dahinter; ganz am Ende bleibt am Ende. */
    start(&t, "abcabc");
    keys(&t, KEY_RIGHT, 0, 4);
    CHECK(swap_all(&t, "abc", "-", false) == 2 && is(&t, "--") && t.cursor == 2);
    start(&t, "abcabcd");
    keys(&t, KEY_END, 0, 1);
    CHECK(swap_all(&t, "abc", "", false) == 2 && is(&t, "d") && t.cursor == 1);
    start(&t, "aaaaa");
    CHECK(swap_all(&t, "aa", "b", false) == 2 && is(&t, "bba") && t.cursor == 0);
    start(&t, "aaa");
    CHECK(swap_all(&t, "a", "aa", false) == 3 && is(&t, "aaaaaa"));
    CHECK(swap_all(&t, "", "x", false) == 0 && is(&t, "aaaaaa"));
    CHECK(swap_all(&t, "aaaaaa", "", false) == 1 && is(&t, "") && t.cursor == 0 && t.top == 0);
    start(&t, "");
    CHECK(swap_all(&t, "a", "b", false) == 0 && !swap(&t, "", "b", false) && is(&t, ""));

    /* Der Ausschnitt springt nicht zur ersten Fundstelle. */
    char text[1601];
    for (int i = 0; i < 200; i++)
        memcpy(text + i * 8, "Zeile x\n", 9);
    start(&t, text);
    textedit_resize(&t, 40, 10);
    keys(&t, KEY_DOWN, 0, 100);
    int before = line_number(&t, t.top);
    CHECK(before > 80 && swap_all(&t, "x", "ist viel länger", false) == 200);
    CHECK(line_number(&t, t.top) == before && line_number(&t, t.cursor) == 100);
    CHECK(swap_all(&t, "eile ist viel länger", "", false) == 200);
    CHECK(line_number(&t, t.top) == before && line_number(&t, t.cursor) == 100);
    textedit_resize(&t, 40, 20);

    /* Zu viel Text, zu wenig Speicher: Dann bleibt alles, wie es war. */
    size_t big = TEXTEDIT_MAX / 2;
    char *full = malloc(big);
    memset(full, 'a', big);
    CHECK(textedit_set(&t, full, big));
    CHECK(swap_all(&t, "a", "bcd", false) == -1 && t.refused && t.len == big && !t.modified);
    t.refused = false;
    CHECK(swap_all(&t, "a", "bc", false) == (int)big && t.len == TEXTEDIT_MAX && !t.refused);
    ctrl(&t, 'z');
    CHECK(t.len == big && !t.modified && !t.refused);
    free(full);
    start(&t, "eins");
    memory_left = 0;
    CHECK(swap_all(&t, "eins", "zwei", false) == -1 && t.refused);
    memory_left = -1;
    CHECK(is(&t, "eins") && !t.modified);
    t.refused = false;
    textedit_free(&t);
}

#define X(column) (PAD + (column) * FONT_W + 1)
#define Y(row)    (4 + (row) * TEXTEDIT_LINE_H + 3)

static void test_mouse(void)
{
    textedit_t t = { 0 };
    start(&t, "eins zwei, drei\n\tvier\n\nfünf sechs");
    textedit_press(&t, X(6), Y(0), 1, false);
    CHECK(t.cursor == 6 && selected(&t, ""));
    textedit_press(&t, X(6), Y(0), 2, false);
    CHECK(selected(&t, "zwei"));
    textedit_drag(&t, X(12), Y(0));     /* wortweise weiter */
    CHECK(selected(&t, "zwei, drei"));
    textedit_drag(&t, X(1), Y(0));
    CHECK(selected(&t, "eins zwei") && t.cursor == 0);
    textedit_press(&t, X(6), Y(0), 3, false);
    CHECK(selected(&t, "eins zwei, drei\n"));
    textedit_drag(&t, X(0), Y(2));
    CHECK(selected(&t, "eins zwei, drei\n\tvier\n\n"));
    textedit_press(&t, -5, Y(3), 1, false);     /* auf der Zeilennummer */
    CHECK(selected(&t, "fünf sechs"));
    textedit_drag(&t, -5, Y(1));
    CHECK(selected(&t, "\tvier\n\nfünf sechs"));
    textedit_press(&t, X(2), Y(0), 1, false);
    textedit_press(&t, X(3), Y(3), 1, true);
    CHECK(selected(&t, "ns zwei, drei\n\tvier\n\nfün"));
    textedit_drag(&t, X(0), Y(0));
    CHECK(selected(&t, "ei"));
    textedit_context(&t, X(1), Y(0));   /* innerhalb: bleibt */
    CHECK(selected(&t, "ei"));
    textedit_context(&t, X(9), Y(0));
    CHECK(selected(&t, "") && t.cursor == 9);
    textedit_press(&t, X(1), Y(1), 2, false);   /* auf dem breiten Tabulator */
    CHECK(selected(&t, "\t"));
    textedit_press(&t, X(5), Y(1), 2, false);
    CHECK(selected(&t, "vier"));
    textedit_press(&t, X(40), Y(1), 2, false);  /* hinter dem Zeilenende: das letzte Wort */
    CHECK(selected(&t, "vier"));
    textedit_press(&t, X(4), Y(2), 2, false);
    CHECK(selected(&t, ""));
    textedit_press(&t, X(40), Y(30), 1, false);
    CHECK(t.cursor == t.len);

    /* Rollen: höchstens bis zur letzten Zeile unten, und die Schreibmarke bleibt. */
    char many[200] = "";
    for (int i = 0; i < 50; i++) {
        many[2 * i] = (char)('0' + i % 10);
        many[2 * i + 1] = '\n';
    }
    many[99] = '\0';
    start(&t, many);
    textedit_scroll(&t, 7);
    CHECK(t.top == 14 && t.cursor == 0);
    textedit_scroll(&t, 1000);
    CHECK(t.top == 80);
    textedit_scroll(&t, -1000);
    CHECK(t.top == 0);
    textedit_press(&t, X(0), Y(2), 1, false);
    for (int i = 0; i < 20; i++)
        textedit_drag(&t, X(1), Y(30));         /* unterhalb des Felds: rollt mit */
    CHECK(t.top > 0 && t.anchor == 4 && t.cursor > 50);
    for (int i = 0; i < 60; i++)
        textedit_drag(&t, X(0), -40);
    CHECK(t.top == 0 && t.cursor == 0 && t.anchor == 4);

    /* Gezeichnet wird, was markiert ist. */
    start(&t, "ab\tcä\nzeile");
    keys(&t, KEY_RIGHT, 0, 1);
    keys(&t, KEY_RIGHT, MOD_SHIFT, 3);
    paint(&t);
    CHECK(memcmp(screen[0], "ab  c#", 6) == 0 && memcmp(screen[1], "zeile", 5) == 0);
    CHECK(!marked[0][0] && marked[0][1] && marked[0][2] && marked[0][3] && marked[0][4]);
    CHECK(!marked[0][5] && !marked[1][0]);
    CHECK(cursors == 1 && cursor_row == 0 && cursor_column == 5);
    keys(&t, KEY_END, MOD_CTRL, 1);
    paint(&t);
    CHECK(cursors == 1 && cursor_row == 1 && cursor_column == 5 && !marked[0][1]);
    textedit_free(&t);
}

/* Welche Farbe hat das Zeichen in dieser Zeile und Spalte? */
static bool has_ink(int row, int column, ink_t ink)
{
    return tint[row][column] == inks[ink].color + inks[ink].bold;
}

static void test_colours(void)
{
    textedit_t t = { 0 };
    start(&t, "int a = 1; /* b\n\tc */ return \"\xC3\xA4\\n\";\n\n// d");
    paint(&t);
    CHECK(has_ink(0, 0, INK_TEXT) && has_ink(0, 11, INK_TEXT));
    textedit_highlight(&t, LANG_C);
    paint(&t);
    CHECK(has_ink(0, 0, INK_TYPE) && has_ink(0, 4, INK_TEXT) && has_ink(0, 8, INK_NUMBER));
    CHECK(has_ink(0, 11, INK_COMMENT) && has_ink(1, 4, INK_COMMENT) && has_ink(1, 7, INK_COMMENT));
    CHECK(has_ink(1, 9, INK_KEYWORD) && has_ink(1, 16, INK_STRING) && has_ink(1, 17, INK_STRING));
    CHECK(has_ink(1, 20, INK_STRING) && has_ink(1, 21, INK_TEXT) && has_ink(3, 0, INK_COMMENT));

    /* Waagerecht gerollt, mit Markierung */
    t.left = 5;
    ctrl(&t, 'a');
    paint(&t);
    CHECK(marked[0][0] && has_ink(0, 3, INK_NUMBER) && has_ink(0, 6, INK_COMMENT));
    t.left = 0;
    textedit_press(&t, X(0), Y(1), 1, false);
    textedit_scroll(&t, 1);             /* geht nicht: Alles passt hinein */
    textedit_resize(&t, 60, 2);
    textedit_scroll(&t, 1);
    paint(&t);
    CHECK(has_ink(0, 4, INK_COMMENT) && has_ink(0, 9, INK_KEYWORD));

    /* Eine Änderung weiter oben färbt um; Rückgängig stellt es wieder her. */
    textedit_press(&t, X(0), Y(0), 1, false);
    keys(&t, KEY_UP, 0, 1);
    keys(&t, KEY_END, 0, 1);
    keys(&t, '\b', 0, 4);
    textedit_scroll(&t, 1);
    paint(&t);
    CHECK(has_ink(0, 4, INK_TEXT));
    ctrl(&t, 'z');
    textedit_scroll(&t, 1);
    paint(&t);
    CHECK(has_ink(0, 4, INK_COMMENT));

    /* Ein neuer Text beginnt von vorn, ohne Sprache ist alles einfarbig. */
    textedit_set(&t, "int */ 1", 8);
    paint(&t);
    CHECK(has_ink(0, 0, INK_TYPE) && has_ink(0, 7, INK_NUMBER));
    textedit_highlight(&t, LANG_NONE);
    paint(&t);
    CHECK(!t.colours && has_ink(0, 0, INK_TEXT));
    memory_left = 0;
    textedit_highlight(&t, LANG_C);
    memory_left = -1;
    paint(&t);
    CHECK(!t.colours && has_ink(0, 0, INK_TEXT));

    /*
     * Lange Texte: Was unterwegs gemerkt wurde, muss nach jeder Änderung
     * dieselben Farben ergeben wie ein Neuanfang.
     */
    static const char *const lines[] = {
        "int a = b / 2;\n", "/* Anfang\n", "Ende */ return 1;\n", "x = \"text\";\n", "\n",
        "// Zeile\n", "sehr lange Zeile mit vielen Wörtern und 12345 Zahlen darin, die weitergeht\n",
    };
    const size_t size = 300000;
    char *text = malloc(size + 200);
    for (int round = 0; round < 12; round++) {
        size_t len = 0;
        srand((unsigned)round);
        while (len < size) {
            const char *line = lines[rand() % 200 ? rand() % 7 : 1];
            memcpy(text + len, line, strlen(line));
            len += strlen(line);
        }
        start(&t, "");
        textedit_highlight(&t, round % 2 ? LANG_JS : LANG_C);
        textedit_set(&t, text, len);
        for (int step = 0; step < 60; step++) {
            static color_t before[40][100];
            static const char *const typed[] = { "/*", "*/", "`", "\"", "x\n", "\n\n" };
            size_t at = line_start(&t, (size_t)rand() % t.len);
            if (rand() % 3 == 0) {
                t.cursor = t.anchor = at;
                if (rand() % 3 == 0)
                    ctrl(&t, rand() % 2 ? 'z' : 'y');
                else if (rand() % 2)
                    t.anchor = at + (size_t)rand() % (t.len - at) % 40000;
                const char *add = typed[rand() % 6];
                textedit_insert(&t, add, strlen(add));
            }
            t.top = line_start(&t, rand() % 3 ? (size_t)rand() % t.len : t.top);
            paint(&t);
            memcpy(before, tint, sizeof(before));
            for (int i = 1; i < t.colours->count; i++)
                CHECK(t.colours->mark[i].at > t.colours->mark[i - 1].at &&
                      t.colours->mark[i].at >= (size_t)i * MARK_EVERY &&
                      t.text[t.colours->mark[i].at - 1] == '\n');
            const int count = t.colours->count;
            t.colours->count = 1;
            paint(&t);
            CHECK(memcmp(before, tint, sizeof(before)) == 0);
            CHECK(t.colours->count <= count && t.colours->count >= (int)(t.top / MARK_EVERY));
        }
    }
    /* Eine einzige riesige Zeile: Ihre Farben kosten höchstens einen Durchgang. */
    memset(text, 'a', size);
    memcpy(text, "/*", 2);
    textedit_set(&t, text, size);
    t.left = (int)size - 10;
    paint(&t);
    CHECK(has_ink(0, 0, INK_COMMENT) && t.colours->count == 1);
    keys(&t, '\n', 0, 1);
    t.top = line_start(&t, t.len);
    paint(&t);
    free(text);
    textedit_free(&t);
    CHECK(!t.colours);
}

static void test_limits(void)
{
    textedit_t t = { 0 };
    size_t size = TEXTEDIT_MAX - 3;
    char *big = malloc(size + 1);
    memset(big, 'x', size);
    for (size_t i = 79; i < size; i += 80)
        big[i] = '\n';
    big[size] = '\0';
    start(&t, "");
    CHECK(textedit_insert(&t, big, size) && !t.refused);
    CHECK(textedit_insert(&t, "abc", 3) && !t.refused);
    CHECK(!textedit_insert(&t, "d", 1) && t.refused && t.len == TEXTEDIT_MAX);
    t.refused = false;
    keys(&t, KEY_LEFT, MOD_SHIFT, 2);
    CHECK(textedit_insert(&t, "BC", 2) && !t.refused);
    /* Alles löschen und zurückholen - auch wenn der Verlauf dafür Altes vergessen muss. */
    for (int i = 0; i < 4; i++) {
        ctrl(&t, 'a');
        ctrl(&t, 'x');
        CHECK(t.len == 0);
        ctrl(&t, 'v');
        CHECK(t.len == TEXTEDIT_MAX);
    }
    CHECK(t.history <= HISTORY_MAX + TEXTEDIT_MAX + 4096);
    ctrl(&t, 'z');
    CHECK(t.len == 0);
    ctrl(&t, 'z');
    CHECK(t.len == TEXTEDIT_MAX && memcmp(t.text, big, size) == 0 &&
          memcmp(t.text + size, "aBC", 3) == 0);
    keys(&t, 26, MOD_CTRL, 30);
    CHECK(t.modified);                  /* der Anfang ist vergessen, nicht verwechselt */
    sane(&t);
    clipboard_clear();
    free(big);
    textedit_free(&t);
}

/* --- Zufällige Eingaben ----------------------------------------------------------------------- */

#define VERSIONS 4000
static struct { char *text; size_t len; bool saved; } versions[VERSIONS];

static void remember(int i, const textedit_t *t)
{
    free(versions[i].text);
    versions[i].text = malloc(t->len + 1);
    versions[i].len = t->len;
    if (t->len)
        memcpy(versions[i].text, t->text, t->len);
}
static int find_version(const textedit_t *t, int from)
{
    for (int i = from; i >= 0; i--) {
        if (versions[i].len == t->len && memcmp(versions[i].text, t->text, t->len) == 0)
            return i;
    }
    return -1;
}

static void random_key(textedit_t *t)
{
    static const int moves[] = { KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN, KEY_HOME, KEY_END,
                                 KEY_PAGE_UP, KEY_PAGE_DOWN };
    static const int typed[] = { 'a', 'b', 'Z', ' ', ' ', 0xE4, 0xDF, '.', '\n', '\t', '7' };
    static const char letters[] = "acxvvzzyfq";
    static const char *const words[] = { "a", "äß", "ä ", "\n" };
    const char *wanted = words[rand() % 4];
    int what = rand() % 100, mods = (rand() % 3 == 0 ? MOD_SHIFT : 0) | (rand() % 5 == 0 ? MOD_CTRL : 0);
    if (what < 45)
        textedit_key(t, typed[rand() % 11], rand() % 12 == 0 ? MOD_SHIFT : 0);
    else if (what < 65)
        textedit_key(t, moves[rand() % 8], mods);
    else if (what < 75)
        textedit_key(t, rand() % 2 ? '\b' : KEY_DELETE, rand() % 6 == 0 ? MOD_CTRL : 0);
    else if (what < 88)
        ctrl(t, letters[rand() % 10]);
    else if (what < 91)
        textedit_press(t, rand() % 600 - 40, rand() % 300 - 40, 1 + rand() % 3, rand() % 4 == 0);
    else if (what < 95)
        textedit_drag(t, rand() % 600 - 40, rand() % 300 - 40);
    else if (what < 96)
        textedit_context(t, rand() % 600 - 40, rand() % 300 - 40);
    else if (what < 98)
        textedit_scroll(t, rand() % 9 - 4);
    else if (what < 99 && rand() % 2)
        find(t, wanted, rand() % 3 - 1);
    else if (what < 99 && rand() % 2)
        swap(t, wanted, words[rand() % 4], rand() % 2);
    else if (what < 99)
        swap_all(t, wanted, rand() % 3 ? words[rand() % 4] : "", rand() % 2);
    else
        textedit_resize(t, 8 + rand() % 40, 2 + rand() % 12);
}

static void test_random(void)
{
    textedit_t t = { 0 };
    for (int round = 0; round < 60; round++) {
        srand((unsigned)round);
        start(&t, round % 3 ? "Erste Zeile\n\tzweite äöü\n\n    vierte\n" : "");
        textedit_resize(&t, 12, 4);
        /* Wie viele Schritte auch immer dazwischenliegen: Jede Eingabe zählt eine Fassung. */
        remember(0, &t);
        int count = 1;
        for (int i = 0; i < 1500; i++) {
            random_key(&t);
            sane(&t);
            paint(&t);
            CHECK(cursors <= 1);
            t.refused = false;
            if (rand() % 200 == 0)
                textedit_saved(&t);
            if (count < VERSIONS)
                remember(count++, &t);
        }
        /* Rückwärts muss jede erreichte Fassung eine sein, die es einmal gab ... */
        char *end = malloc(t.len + 1);
        size_t end_len = t.len;
        if (end_len)
            memcpy(end, t.text, end_len);
        while (textedit_possible(&t, TEXT_REDO))
            ctrl(&t, 'y');
        int steps = 0;
        while (textedit_possible(&t, TEXT_UNDO)) {
            ctrl(&t, 'z');
            sane(&t);
            CHECK(find_version(&t, count - 1) >= 0);
            steps++;
        }
        CHECK(find_version(&t, 0) == 0);        /* ... und ganz am Ende der Anfang stehen. */
        /* Vorwärts dieselbe Zahl von Schritten, bis nichts mehr zu wiederholen ist. */
        for (; steps > 0; steps--) {
            CHECK(textedit_possible(&t, TEXT_REDO));
            ctrl(&t, 'y');
            sane(&t);
        }
        CHECK(!textedit_possible(&t, TEXT_REDO));
        CHECK(find_version(&t, count - 1) >= 0);
        free(end);
    }

    /* Knapper Speicher: Nichts stürzt ab, und der Verlauf bleibt stimmig. */
    for (int round = 0; round < 300; round++) {
        srand((unsigned)(1000 + round));
        start(&t, "Zeile eins\nZeile zwei\n");
        for (int i = 0; i < 120; i++) {
            memory_left = rand() % 4;
            size_t len = t.len;
            random_key(&t);
            memory_left = -1;
            sane(&t);
            if (t.refused)
                CHECK(t.len == len);
            t.refused = false;
        }
        remember(0, &t);
        int back = 0;
        while (textedit_possible(&t, TEXT_UNDO)) {
            ctrl(&t, 'z');
            back++;
        }
        while (back-- > 0)
            ctrl(&t, 'y');
        CHECK(find_version(&t, 0) == 0);
    }
    for (int i = 0; i < VERSIONS; i++)
        free(versions[i].text);
    clipboard_clear();
    textedit_free(&t);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_selection();
    test_undo();
    test_clipboard();
    test_line();
    test_indent();
    test_find();
    test_replace();
    test_mouse();
    test_colours();
    test_limits();
    test_random();
    printf("Textfeld und Zwischenablage: %d Prüfungen, %d Fehler\n", checks, failures);
    return failures != 0;
}
