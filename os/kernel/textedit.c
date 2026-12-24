#include "textedit.h"
#include "clipboard.h"
#include "console.h"
#include "input.h"
#include "memory.h"
#include "string.h"

#define TAB          4
#define GUTTER       (6 * FONT_W)               /* Zeilennummern */
#define PAD          6
#define HISTORY_MAX  (16u * 1024 * 1024)        /* ältere Schritte fallen weg */

#define C_BACKGROUND RGB(252, 252, 250)
#define C_NUMBER     RGB(150, 152, 158)
#define C_TEXT       RGB(34, 38, 48)
#define C_LINE       RGB(240, 244, 252)         /* Zeile mit der Schreibmarke */
#define C_MARKED     RGB(176, 206, 248)

static const struct {
    color_t color;
    bool bold;
} inks[INKS] = {
    [INK_TEXT]    = { C_TEXT, false },
    [INK_COMMENT] = { RGB(104, 112, 108), false },
    [INK_KEYWORD] = { RGB(26, 76, 190), false },
    [INK_STRING]  = { RGB(24, 112, 52), false },
    [INK_NUMBER]  = { RGB(176, 72, 0), false },
    [INK_TAG]     = { RGB(164, 28, 72), false },
    [INK_NAME]    = { RGB(116, 74, 8), false },
    [INK_TYPE]    = { RGB(0, 106, 122), false },
    [INK_HEADING] = { RGB(26, 76, 190), true },
    [INK_STRONG]  = { C_TEXT, true },
};

/*
 * Ein Schritt im Verlauf: An der Stelle at stand removed, dann added. Getipptes
 * und mit der Rücktaste Gelöschtes wächst im selben Schritt weiter, bis die
 * Schreibmarke versetzt wird oder ein neues Wort beginnt.
 */
typedef enum { STEP_OTHER, STEP_TYPE, STEP_BACK, STEP_DELETE } step_kind_t;

typedef struct {
    char *data;
    size_t len, capacity;
} bytes_t;

struct edit_step {
    struct edit_step *older, *newer;
    step_kind_t kind;
    uint64_t state;                             /* Kennung des Texts nach diesem Schritt */
    size_t at;
    bytes_t removed, added;
    size_t cursor, anchor;                      /* davor ... */
    size_t new_cursor, new_anchor;              /* ... und danach */
};

enum { UNIT_CHAR, UNIT_WORD, UNIT_LINE };

/* --- Verlauf --------------------------------------------------------------------------- */

static void free_step(textedit_t *t, struct edit_step *step)
{
    t->history -= sizeof(*step) + step->removed.capacity + step->added.capacity;
    kfree(step->removed.data);
    kfree(step->added.data);
    kfree(step);
}

/* Was nach step kommt (NULL: alles), lässt sich danach nicht mehr wiederholen. */
static void forget_newer(textedit_t *t, struct edit_step *step)
{
    struct edit_step *s = step ? step->newer : t->oldest;
    while (s) {
        struct edit_step *newer = s->newer;
        free_step(t, s);
        s = newer;
    }
    if (step)
        step->newer = NULL;
    else
        t->oldest = NULL;
}

static void forget_all(textedit_t *t)
{
    forget_newer(t, NULL);
    t->step = NULL;
    t->base_state = t->state;
}

static void set_state(textedit_t *t, uint64_t state)
{
    t->state = state;
    t->modified = state != t->saved_state;
}

static bool grow(textedit_t *t, bytes_t *b, size_t more)
{
    if (b->len + more <= b->capacity)
        return true;
    size_t capacity = b->len + more + (b->len ? b->len + 32 : 0);
    char *data = kmalloc(capacity);
    if (!data)
        return false;
    if (b->len)
        memcpy(data, b->data, b->len);
    kfree(b->data);
    t->history += capacity - b->capacity;
    b->data = data;
    b->capacity = capacity;
    return true;
}

/* Hält eine Änderung fest, bevor sie geschieht; false bei Speichermangel. */
static bool record(textedit_t *t, size_t from, size_t to, const char *added, size_t n,
                   step_kind_t kind)
{
    struct edit_step *s = t->step;
    size_t gone = to - from;
    forget_newer(t, s);

    if (s && !t->sealed && kind != STEP_OTHER && s->kind == kind) {
        /* Geht es genau dort weiter, wo der letzte Schritt aufgehört hat? */
        if (kind == STEP_TYPE && gone == 0 && from == s->at + s->added.len &&
            grow(t, &s->added, n)) {
            memcpy(s->added.data + s->added.len, added, n);
            s->added.len += n;
            return true;
        }
        if (kind == STEP_BACK && to == s->at && grow(t, &s->removed, gone)) {
            memmove(s->removed.data + gone, s->removed.data, s->removed.len);
            memcpy(s->removed.data, t->text + from, gone);
            s->removed.len += gone;
            s->at = from;
            return true;
        }
        if (kind == STEP_DELETE && from == s->at && grow(t, &s->removed, gone)) {
            memcpy(s->removed.data + s->removed.len, t->text + from, gone);
            s->removed.len += gone;
            return true;
        }
    }

    s = kzalloc(sizeof(*s));
    if (!s)
        return false;
    t->history += sizeof(*s);
    if (!grow(t, &s->removed, gone) || !grow(t, &s->added, n)) {
        free_step(t, s);
        return false;
    }
    if (gone)
        memcpy(s->removed.data, t->text + from, gone);
    if (n)
        memcpy(s->added.data, added, n);
    s->removed.len = gone;
    s->added.len = n;
    s->at = from;
    s->kind = kind;
    s->cursor = t->cursor;
    s->anchor = t->anchor;
    s->older = t->step;
    if (t->step)
        t->step->newer = s;
    else
        t->oldest = s;
    t->step = s;
    t->sealed = false;

    while (t->history > HISTORY_MAX && t->oldest != s) {
        struct edit_step *old = t->oldest;
        t->oldest = old->newer;
        t->oldest->older = NULL;
        t->base_state = old->state;
        free_step(t, old);
    }
    return true;
}

/* --- Farben ------------------------------------------------------------------------------- */

/*
 * Wie eine Zeile zu färben ist, hängt von allem davor ab - vielleicht hat weit
 * oben ein Kommentar begonnen. Damit das Zeichnen nicht jedes Mal vom Anfang
 * des Texts ausgeht, steht hier alle paar Kilobyte, wie es dort aussah.
 */
#define MARKS       256
#define MARK_EVERY  (TEXTEDIT_MAX / MARKS)

struct edit_colours {
    language_t language;
    int count;                                  /* so viele gelten, mindestens die erste */
    struct {
        size_t at;                              /* die erste Zeile ab i * MARK_EVERY */
        highlight_t state;
    } mark[MARKS];
};

/* Ab from ist der Text ein anderer: Was dahinter gemerkt war, stimmt nicht mehr. */
static void forget_colours(textedit_t *t, size_t from)
{
    struct edit_colours *c = t->colours;
    while (c && c->count > 1 && c->mark[c->count - 1].at > from)
        c->count--;
}

void textedit_highlight(textedit_t *t, language_t language)
{
    if (language == LANG_NONE) {
        kfree(t->colours);
        t->colours = NULL;
        return;
    }
    if (!t->colours)
        t->colours = kmalloc(sizeof(*t->colours));
    if (!t->colours)
        return;
    t->colours->language = language;
    t->colours->count = 1;
    t->colours->mark[0].at = 0;
    highlight_begin(&t->colours->mark[0].state, language);
}

/* --- Anfang und Ende ---------------------------------------------------------------------- */

void textedit_init(textedit_t *t, int columns, int rows)
{
    memset(t, 0, sizeof(*t));
    t->columns = columns;
    t->rows = rows;
}

void textedit_free(textedit_t *t)
{
    forget_all(t);
    kfree(t->text);
    kfree(t->colours);
    t->text = NULL;
    t->colours = NULL;
    t->len = t->capacity = 0;
    t->cursor = t->anchor = t->top = 0;
}

void textedit_adopt(textedit_t *t, char *text, size_t len, size_t capacity)
{
    kfree(t->text);
    t->text = text;
    t->len = len;
    t->capacity = capacity;
    t->cursor = t->anchor = 0;
    t->top = 0;
    t->left = 0;
    t->wanted_column = 0;
    t->refused = false;
    t->unit = UNIT_CHAR;
    t->unit_from = t->unit_to = 0;
    t->state = ++t->last_state;
    forget_all(t);
    forget_colours(t, 0);
    textedit_saved(t);
}

bool textedit_set(textedit_t *t, const char *text, size_t len)
{
    char *copy = kmalloc(len + 1);
    if (!copy)
        return false;
    memcpy(copy, text, len);
    textedit_adopt(t, copy, len, len + 1);
    return true;
}

void textedit_saved(textedit_t *t)
{
    t->saved_state = t->state;
    t->modified = false;
    t->sealed = true;                   /* was jetzt kommt, ist ein neuer Schritt */
}

bool textedit_selection(const textedit_t *t, size_t *from, size_t *to)
{
    *from = t->cursor < t->anchor ? t->cursor : t->anchor;
    *to = t->cursor < t->anchor ? t->anchor : t->cursor;
    return *from != *to;
}

/* --- Bewegen im Text ------------------------------------------------------------------ */

static bool continuation(char c)
{
    return ((uint8_t)c & 0xC0) == 0x80;
}

static size_t line_start(const textedit_t *t, size_t pos)
{
    while (pos > 0 && t->text[pos - 1] != '\n')
        pos--;
    return pos;
}

static size_t line_end(const textedit_t *t, size_t pos)
{
    while (pos < t->len && t->text[pos] != '\n')
        pos++;
    return pos;
}

static size_t next_char(const textedit_t *t, size_t pos)
{
    if (pos < t->len)
        pos++;
    while (pos < t->len && continuation(t->text[pos]))
        pos++;
    return pos;
}

static size_t previous_char(const textedit_t *t, size_t pos)
{
    if (pos > 0)
        pos--;
    while (pos > 0 && continuation(t->text[pos]))
        pos--;
    return pos;
}

/* Bildschirmspalte einer Position (Tabulatoren springen zur nächsten Marke). */
static int column_of(const textedit_t *t, size_t pos)
{
    int column = 0;
    for (size_t p = line_start(t, pos); p < pos; p++) {
        if (t->text[p] == '\t')
            column += TAB - column % TAB;
        else if (!continuation(t->text[p]))
            column++;
    }
    return column;
}

/* Position in der Zeile ab start, die der Spalte am nächsten kommt. */
static size_t position_at(const textedit_t *t, size_t start, int wanted)
{
    int column = 0;
    size_t p = start;
    while (p < t->len && t->text[p] != '\n' && column < wanted) {
        column += t->text[p] == '\t' ? TAB - column % TAB : 1;
        p = next_char(t, p);
    }
    return p;
}

typedef enum { CLASS_NEWLINE, CLASS_SPACE, CLASS_WORD, CLASS_SIGN } class_t;

static class_t class_at(const textedit_t *t, size_t pos)
{
    char c = t->text[pos];
    return c == '\n' ? CLASS_NEWLINE : c == ' ' || c == '\t' ? CLASS_SPACE
           : (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
             c == '_' || (uint8_t)c >= 0x80 ? CLASS_WORD : CLASS_SIGN;
}

/* Anfang des nächsten Worts; am Zeilenende der Anfang der nächsten Zeile */
static size_t next_word(const textedit_t *t, size_t pos)
{
    if (pos >= t->len)
        return t->len;
    class_t c = class_at(t, pos);
    if (c == CLASS_NEWLINE)
        return pos + 1;
    while (pos < t->len && class_at(t, pos) == c)
        pos++;
    while (pos < t->len && class_at(t, pos) == CLASS_SPACE)
        pos++;
    return pos;
}

static size_t previous_word(const textedit_t *t, size_t pos)
{
    if (pos > 0 && class_at(t, pos - 1) == CLASS_NEWLINE)
        return pos - 1;
    while (pos > 0 && class_at(t, pos - 1) == CLASS_SPACE)
        pos--;
    if (pos == 0 || class_at(t, pos - 1) == CLASS_NEWLINE)
        return pos;
    class_t c = class_at(t, pos - 1);
    while (pos > 0 && class_at(t, pos - 1) == c)
        pos--;
    return pos;
}

/* Das Zeichen, das Wort oder die Zeile an dieser Stelle */
static void unit_at(const textedit_t *t, size_t pos, int unit, size_t *from, size_t *to)
{
    *from = *to = pos;
    if (unit == UNIT_LINE) {
        *from = line_start(t, pos);
        *to = line_end(t, pos);
        *to += *to < t->len;            /* der Zeilenwechsel gehört dazu */
    } else if (unit == UNIT_WORD) {
        bool at_end = pos >= t->len || class_at(t, pos) == CLASS_NEWLINE;
        if (at_end && (pos == 0 || class_at(t, pos - 1) == CLASS_NEWLINE))
            return;                     /* leere Zeile */
        class_t c = class_at(t, at_end ? pos - 1 : pos);
        while (*from > 0 && class_at(t, *from - 1) == c)
            (*from)--;
        while (*to < t->len && class_at(t, *to) == c)
            (*to)++;
    }
}

static int line_number(const textedit_t *t, size_t pos)
{
    int line = 0;
    for (size_t p = 0; p < pos; p++) {
        if (t->text[p] == '\n')
            line++;
    }
    return line;
}

void textedit_position(const textedit_t *t, int *line, int *column)
{
    *line = line_number(t, t->cursor) + 1;
    *column = column_of(t, t->cursor) + 1;
}

/* Verschiebt den Ausschnitt so, dass die Schreibmarke zu sehen ist. */
static void scroll_to_cursor(textedit_t *t)
{
    size_t start = line_start(t, t->cursor);
    if (start < t->top) {
        t->top = start;
    } else {
        int below = 0;
        for (size_t p = t->top; p < start; p++) {
            if (t->text[p] == '\n')
                below++;
        }
        while (below >= t->rows) {
            t->top = line_end(t, t->top) + 1;
            below--;
        }
    }
    int column = column_of(t, t->cursor);
    if (column < t->left)
        t->left = column > 8 ? column - 8 : 0;
    else if (column >= t->left + t->columns)
        t->left = column - t->columns + 8;
}

void textedit_resize(textedit_t *t, int columns, int rows)
{
    t->columns = columns < 8 ? 8 : columns;
    t->rows = rows < 2 ? 2 : rows;
    if (t->text)
        scroll_to_cursor(t);
}

static void move_vertical(textedit_t *t, int lines)
{
    size_t start = line_start(t, t->cursor);
    while (lines < 0 && start > 0) {
        start = line_start(t, start - 1);
        lines++;
    }
    while (lines > 0 && line_end(t, start) < t->len) {
        start = line_end(t, start) + 1;
        lines--;
    }
    t->cursor = position_at(t, start, t->wanted_column);
}

/* --- Ändern ---------------------------------------------------------------------------- */

static bool reserve(textedit_t *t, size_t len)
{
    if (len + 1 <= t->capacity)
        return true;
    size_t capacity = (len + 1) * 2 + 256;
    char *bigger = kmalloc(capacity);
    if (!bigger)
        return false;
    if (t->len)
        memcpy(bigger, t->text, t->len);
    kfree(t->text);
    t->text = bigger;
    t->capacity = capacity;
    return true;
}

static void swap_bytes(textedit_t *t, size_t from, size_t to, const char *bytes, size_t n)
{
    memmove(t->text + from + n, t->text + to, t->len - to);
    if (n)
        memcpy(t->text + from, bytes, n);
    t->len = t->len - (to - from) + n;
    forget_colours(t, from);
}

/* Rückt den Anfang des Ausschnitts zurecht, wenn sich der Text davor geändert hat. */
static void keep_top(textedit_t *t, size_t from)
{
    if (t->top > from)
        t->top = line_start(t, from);
    /* Wird gerade mit der Maus markiert, geht es von der Schreibmarke aus weiter. */
    t->unit = UNIT_CHAR;
    t->unit_from = t->unit_to = t->cursor;
}

/*
 * Jede Änderung läuft hier durch: Statt der Bytes von from bis to stehen dort
 * danach n andere (nicht aus dem Text selbst). Die Schreibmarke steht dahinter.
 */
static bool replace(textedit_t *t, size_t from, size_t to, const char *bytes, size_t n,
                    step_kind_t kind)
{
    size_t len = t->len - (to - from) + n;
    if (from == to && n == 0)
        return true;
    if (len > TEXTEDIT_MAX || !reserve(t, len)) {
        t->refused = true;
        return false;
    }
    bool kept = record(t, from, to, bytes, n, kind);
    swap_bytes(t, from, to, bytes, n);
    t->cursor = t->anchor = from + n;
    keep_top(t, from);
    set_state(t, ++t->last_state);
    if (kept) {
        t->step->state = t->state;
        t->step->new_cursor = t->step->new_anchor = t->cursor;
    } else {
        forget_all(t);                  /* kein Speicher: lieber ohne Verlauf als mit falschem */
    }
    return true;
}

/* Markiert nach einer Änderung etwas; "Wiederholen" stellt das wieder her. */
static void select_after(textedit_t *t, size_t anchor, size_t cursor)
{
    t->anchor = anchor;
    t->cursor = cursor;
    if (t->step && t->step->state == t->state) {
        t->step->new_anchor = anchor;
        t->step->new_cursor = cursor;
    }
}

static void undo(textedit_t *t)
{
    struct edit_step *s = t->step;
    if (!s)
        return;
    if (!reserve(t, t->len - s->added.len + s->removed.len)) {
        t->refused = true;
        return;
    }
    swap_bytes(t, s->at, s->at + s->added.len, s->removed.data, s->removed.len);
    t->cursor = s->cursor;
    t->anchor = s->anchor;
    keep_top(t, s->at);
    t->step = s->older;
    t->sealed = true;
    set_state(t, t->step ? t->step->state : t->base_state);
}

static void redo(textedit_t *t)
{
    struct edit_step *s = t->step ? t->step->newer : t->oldest;
    if (!s)
        return;
    if (!reserve(t, t->len - s->removed.len + s->added.len)) {
        t->refused = true;
        return;
    }
    swap_bytes(t, s->at, s->at + s->removed.len, s->added.data, s->added.len);
    t->cursor = s->new_cursor;
    t->anchor = s->new_anchor;
    keep_top(t, s->at);
    t->step = s;
    t->sealed = true;
    set_state(t, s->state);
}

/* Löscht, was markiert ist; sonst das Stück von from bis to. */
static void erase(textedit_t *t, size_t from, size_t to, step_kind_t kind)
{
    size_t a, b;
    if (textedit_selection(t, &a, &b))
        replace(t, a, b, NULL, 0, STEP_OTHER);
    else if (from < to)
        replace(t, from, to, NULL, 0, kind);
}

/* Ein getipptes Zeichen */
static void type(textedit_t *t, const char *bytes, size_t n)
{
    size_t from, to;
    bool marked = textedit_selection(t, &from, &to);
    /* Mit jedem Wort beginnt ein neuer Schritt - sonst nähme Strg+Z zu viel zurück. */
    if (!marked && from > 0 && class_at(t, from - 1) == CLASS_SPACE && bytes[0] != ' ')
        t->sealed = true;
    if (marked)
        t->sealed = true;
    replace(t, from, to, bytes, n, STEP_TYPE);
}

bool textedit_insert(textedit_t *t, const char *text, size_t len)
{
    size_t from, to, n = 0;
    char *clean = kmalloc(len + 1);
    if (!clean) {
        t->refused = true;
        return false;
    }
    /* Zeilenenden wie im Editor üblich; Nullbytes kann er nicht darstellen. */
    for (size_t i = 0; i < len; i++) {
        if (text[i] == '\r')
            clean[n++] = '\n';
        else if (text[i] != '\0' && !(text[i] == '\n' && i > 0 && text[i - 1] == '\r'))
            clean[n++] = text[i];
    }
    textedit_selection(t, &from, &to);
    bool ok = replace(t, from, to, clean, n, STEP_OTHER);
    kfree(clean);
    return ok;
}

/*
 * Rückt alle Zeilen, in denen etwas markiert ist, um eine Stufe ein - oder
 * aus, dann auch nur die Zeile der Schreibmarke.
 */
static void indent(textedit_t *t, bool out)
{
    size_t from, to;
    bool marked = textedit_selection(t, &from, &to);
    size_t start = line_start(t, from);
    if (to > from && t->text[to - 1] == '\n')
        to--;                           /* die Zeile dahinter ist nicht gemeint */
    size_t end = line_end(t, to), lines = 1, n = 0;
    for (size_t p = start; p < end; p++)
        lines += t->text[p] == '\n';
    char *fresh = kmalloc(end - start + lines * TAB + 1);
    if (!fresh) {
        t->refused = true;
        return;
    }
    size_t cursor = t->cursor;
    for (size_t p = start; p <= end; ) {
        size_t stop = line_end(t, p);
        if (out) {
            size_t skip = 0;
            while (skip < TAB && p + skip < stop && t->text[p + skip] == ' ')
                skip++;
            if (skip == 0 && p < stop && t->text[p] == '\t')
                skip = 1;
            if (!marked)
                cursor = cursor > p + skip ? cursor - skip : p;
            p += skip;
        } else if (p < stop) {          /* leere Zeilen bleiben leer */
            memcpy(fresh + n, "    ", TAB);
            n += TAB;
        }
        memcpy(fresh + n, t->text + p, stop - p);
        n += stop - p;
        if (stop < end)
            fresh[n++] = '\n';
        p = stop + 1;
    }
    if (n != end - start && replace(t, start, end, fresh, n, STEP_OTHER)) {
        if (marked)
            select_after(t, start, start + n);
        else
            select_after(t, cursor, cursor);
    }
    kfree(fresh);
}

/* --- Befehle ------------------------------------------------------------------------------- */

bool textedit_possible(const textedit_t *t, int command)
{
    switch (command) {
    case TEXT_UNDO:   return t->step != NULL;
    case TEXT_REDO:   return t->step ? t->step->newer != NULL : t->oldest != NULL;
    case TEXT_PASTE:  return clipboard_has_text();
    case TEXT_ALL:    return t->len > 0;
    default:          return t->cursor != t->anchor;
    }
}

static void finish(textedit_t *t)
{
    t->wanted_column = column_of(t, t->cursor);
    scroll_to_cursor(t);
}

void textedit_command(textedit_t *t, int command)
{
    size_t from, to, len;
    if (!textedit_possible(t, command))
        return;
    textedit_selection(t, &from, &to);
    switch (command) {
    case TEXT_UNDO:
        undo(t);
        break;
    case TEXT_REDO:
        redo(t);
        break;
    case TEXT_CUT:
    case TEXT_COPY:
        /* Erst wenn der Text sicher in der Zwischenablage liegt, darf er hier weg. */
        if (!clipboard_set_text(t->text + from, to - from))
            t->refused = true;
        else if (command == TEXT_CUT)
            erase(t, 0, 0, STEP_OTHER);
        if (command == TEXT_COPY)
            return;                     /* der Ausschnitt bleibt, wo er ist */
        break;
    case TEXT_PASTE: {
        char *text = clipboard_text(&len);
        if (text)
            textedit_insert(t, text, len);
        else
            t->refused = true;
        kfree(text);
        break;
    }
    case TEXT_DELETE:
        erase(t, 0, 0, STEP_OTHER);
        break;
    case TEXT_ALL:
        t->anchor = 0;
        t->cursor = t->len;
        t->sealed = true;
        t->wanted_column = column_of(t, t->cursor);
        return;                         /* ohne ans Ende zu springen */
    }
    finish(t);
}

int textedit_menu(const textedit_t *t, menu_item_t *items)
{
    static const menu_item_t all[TEXTEDIT_MENU] = {
        { "Rückgängig", "Strg+Z", TEXT_UNDO, false },
        { "Wiederholen", "Strg+Y", TEXT_REDO, false },
        { NULL, NULL, 0, false },
        { "Ausschneiden", "Strg+X", TEXT_CUT, false },
        { "Kopieren", "Strg+C", TEXT_COPY, false },
        { "Einfügen", "Strg+V", TEXT_PASTE, false },
        { "Löschen", "Entf", TEXT_DELETE, false },
        { NULL, NULL, 0, false },
        { "Alles markieren", "Strg+A", TEXT_ALL, false },
    };
    for (int i = 0; i < TEXTEDIT_MENU; i++) {
        items[i] = all[i];
        items[i].disabled = all[i].label && !textedit_possible(t, all[i].id);
    }
    return TEXTEDIT_MENU;
}

/* --- Tasten -------------------------------------------------------------------------------- */

/* Strg und ein Buchstabe; 0: kein Befehl */
static int command_for(int key, int mods)
{
    switch (key) {
    case 1:  return TEXT_ALL;
    case 3:  return TEXT_COPY;
    case 22: return TEXT_PASTE;
    case 24: return TEXT_CUT;
    case 25: return TEXT_REDO;
    case 26: return TEXT_UNDO;
    default: return key == 'Z' && (mods & MOD_SHIFT) ? TEXT_REDO : 0;
    }
}

/* Ein getipptes Zeichen als UTF-8; liefert die Zahl der Bytes, 0: kein Schriftzeichen. */
static size_t encode(int key, char bytes[2])
{
    if (key < 32 || key >= 0x800 || key == 127)
        return 0;
    if (key < 0x80) {
        bytes[0] = (char)key;
        return 1;
    }
    bytes[0] = (char)(0xC0 | (key >> 6));
    bytes[1] = (char)(0x80 | (key & 0x3F));
    return 2;
}

/* Wohin eine Taste die Schreibmarke bewegt; false: Es ist keine zum Bewegen. */
static bool move(textedit_t *t, int key, int mods, bool *keep_column)
{
    bool word = mods & MOD_CTRL;
    size_t from, to;
    bool marked = textedit_selection(t, &from, &to) && !(mods & MOD_SHIFT);

    if (key == KEY_LEFT) {
        /* Ohne Umschalt hebt der Pfeil eine Markierung auf und bleibt an ihrem Rand. */
        t->cursor = marked && !word ? from : word ? previous_word(t, t->cursor)
                                                  : previous_char(t, t->cursor);
    } else if (key == KEY_RIGHT) {
        t->cursor = marked && !word ? to : word ? next_word(t, t->cursor)
                                                : next_char(t, t->cursor);
    } else if (key == KEY_HOME) {
        t->cursor = word ? 0 : line_start(t, t->cursor);
    } else if (key == KEY_END) {
        t->cursor = word ? t->len : line_end(t, t->cursor);
    } else if (!word && (key == KEY_UP || key == KEY_DOWN)) {
        move_vertical(t, key == KEY_UP ? -1 : 1);
        *keep_column = true;
    } else if (!word && (key == KEY_PAGE_UP || key == KEY_PAGE_DOWN)) {
        int page = t->rows > 3 ? t->rows - 2 : 1;
        move_vertical(t, key == KEY_PAGE_UP ? -page : page);
        *keep_column = true;
    } else {
        return false;
    }
    if (!(mods & MOD_SHIFT))
        t->anchor = t->cursor;
    t->sealed = true;
    return true;
}

bool textedit_key(textedit_t *t, int key, int mods)
{
    bool keep_column = false, ctrl = mods & MOD_CTRL;
    size_t from, to;

    if (ctrl && command_for(key, mods)) {
        textedit_command(t, command_for(key, mods));
        return true;
    }
    if (move(t, key, mods, &keep_column)) {
        /* nur die Schreibmarke */
    } else if (key == '\b') {
        erase(t, ctrl ? previous_word(t, t->cursor) : previous_char(t, t->cursor), t->cursor,
              STEP_BACK);
    } else if (key == KEY_DELETE) {
        erase(t, t->cursor, ctrl ? next_word(t, t->cursor) : next_char(t, t->cursor),
              STEP_DELETE);
    } else if (ctrl) {
        return false;
    } else if (key == '\n') {
        /* Die neue Zeile übernimmt die Einrückung der alten. */
        char fresh[64];
        size_t n = 0;
        textedit_selection(t, &from, &to);
        fresh[n++] = '\n';
        for (size_t p = line_start(t, from);
             p < from && (t->text[p] == ' ' || t->text[p] == '\t') && n < sizeof(fresh); p++)
            fresh[n++] = t->text[p];
        replace(t, from, to, fresh, n, STEP_OTHER);
    } else if (key == '\t') {
        bool lines = false;
        textedit_selection(t, &from, &to);
        for (size_t p = from; p < to; p++)
            lines = lines || t->text[p] == '\n';
        if (lines || (mods & MOD_SHIFT))
            indent(t, mods & MOD_SHIFT);
        else
            replace(t, from, to, "    ", (size_t)(TAB - column_of(t, from) % TAB), STEP_OTHER);
    } else {
        char bytes[2];
        size_t n = encode(key, bytes);
        if (n == 0)
            return false;
        type(t, bytes, n);
    }

    if (!keep_column)
        t->wanted_column = column_of(t, t->cursor);
    scroll_to_cursor(t);
    return true;
}

bool textline_key(char *text, size_t *len, size_t size, int key, int mods, int flags)
{
    char bytes[2];
    size_t n = encode(key, bytes);
    int command = mods & MOD_CTRL ? command_for(key, mods) : 0;

    if (command == TEXT_COPY || command == TEXT_CUT) {
        if (flags & LINE_SECRET || *len == 0)
            return true;
        if (clipboard_set_text(text, *len) && command == TEXT_CUT)
            *len = 0;
    } else if (command == TEXT_PASTE) {
        size_t end = *len + clipboard_line(text + *len, size - *len);
        for (size_t i = *len; i < end; i++) {
            if (text[i] != ' ' || !(flags & LINE_NO_SPACES))
                text[(*len)++] = text[i];
        }
    } else if (key == '\b') {
        while (*len > 0 && continuation(text[*len - 1]))
            (*len)--;
        *len -= *len > 0;
    } else if (n > 0 && !(mods & MOD_CTRL)) {
        if ((key != ' ' || !(flags & LINE_NO_SPACES)) && *len + n < size) {
            memcpy(text + *len, bytes, n);
            *len += n;
        }
    } else {
        return false;
    }
    text[*len] = '\0';
    return true;
}

/* --- Maus ----------------------------------------------------------------------------------- */

/*
 * Die Stelle unter dem Zeiger: between zählt die Lücke zwischen zwei Zeichen,
 * sonst das Zeichen selbst. Oberhalb und unterhalb des Ausschnitts ist es die
 * Zeile gleich daneben.
 */
static size_t position_under(const textedit_t *t, int x, int y, bool between)
{
    size_t start = t->top;
    if (y < 4 && start > 0) {
        start = line_start(t, start - 1);
    } else if (y >= 4) {
        int row = (y - 4) / TEXTEDIT_LINE_H;
        row = row > t->rows ? t->rows : row;
        for (int i = 0; i < row && line_end(t, start) < t->len; i++)
            start = line_end(t, start) + 1;
    }
    int dx = x - PAD + (between ? FONT_W / 2 : 0);
    int column = t->left + (dx >= 0 ? dx / FONT_W : -((-dx + FONT_W - 1) / FONT_W));
    if (between)
        return position_at(t, start, column > 0 ? column : 0);
    /* Das Zeichen, das diese Spalte überdeckt - ein Tabulator ist mehrere breit. */
    size_t p = start;
    while (p < t->len && t->text[p] != '\n' && column_of(t, next_char(t, p)) <= column)
        p = next_char(t, p);
    return p;
}

void textedit_press(textedit_t *t, int x, int y, int clicks, bool extend)
{
    t->unit = x < 0 || clicks == 3 ? UNIT_LINE : clicks == 2 ? UNIT_WORD : UNIT_CHAR;
    size_t pos = position_under(t, x, y, t->unit != UNIT_WORD);
    t->sealed = true;
    if (extend) {
        /* von der bisherigen Stelle bis hierher; dort bleibt auch beim Ziehen das andere Ende */
        t->unit_from = t->unit_to = t->anchor;
        t->unit = UNIT_CHAR;
        t->cursor = pos;
    } else {
        unit_at(t, pos, t->unit, &t->unit_from, &t->unit_to);
        t->anchor = t->unit_from;
        t->cursor = t->unit_to;
    }
    t->wanted_column = column_of(t, t->cursor);
}

void textedit_drag(textedit_t *t, int x, int y)
{
    size_t from, to;
    unit_at(t, position_under(t, x, y, t->unit != UNIT_WORD), t->unit, &from, &to);
    if (from < t->unit_from) {
        t->anchor = t->unit_to;
        t->cursor = from;
    } else {
        t->anchor = t->unit_from;
        t->cursor = to > t->unit_to ? to : t->unit_to;
    }
    /* Beim Markieren ganzer Zeilen nach unten steht die Schreibmarke schon in der nächsten. */
    if (t->unit != UNIT_LINE || y < 4 || y >= 4 + t->rows * TEXTEDIT_LINE_H)
        scroll_to_cursor(t);
    t->wanted_column = column_of(t, t->cursor);
}

void textedit_context(textedit_t *t, int x, int y)
{
    size_t from, to, pos = position_under(t, x, y, true);
    if (!textedit_selection(t, &from, &to) || pos < from || pos > to)
        textedit_press(t, x, y, 1, false);
}

void textedit_scroll(textedit_t *t, int lines)
{
    for (; lines < 0 && t->top > 0; lines++)
        t->top = line_start(t, t->top - 1);
    if (lines <= 0)
        return;
    /* Weiter als bis zur letzten Zeile am unteren Rand geht es nicht. */
    size_t last = line_start(t, t->len);
    for (int i = 1; i < t->rows && last > 0; i++)
        last = line_start(t, last - 1);
    for (; lines > 0 && t->top < last; lines--)
        t->top = line_end(t, t->top) + 1;
}

/* --- Suchen und Ersetzen --------------------------------------------------------------------- */

/* Großbuchstaben wie kleine, auch Umlaute (in UTF-8 folgen sie auf das Byte C3). */
static uint8_t fold(uint8_t c, uint8_t before)
{
    if (c >= 'A' && c <= 'Z')
        return (uint8_t)(c + 32);
    return before == 0xC3 && c >= 0x80 && c <= 0x9E && c != 0x97 ? (uint8_t)(c + 32) : c;
}

/* Steht es an dieser Stelle? (Dahinter muss noch Platz dafür sein.) */
static bool matches(const textedit_t *t, size_t pos, const pattern_t *what)
{
    if (what->exact)
        return memcmp(t->text + pos, what->text, what->len) == 0;
    for (size_t i = 0; i < what->len; i++) {
        uint8_t a = (uint8_t)t->text[pos + i], b = (uint8_t)what->text[i];
        if (fold(a, i ? (uint8_t)t->text[pos + i - 1] : 0) !=
            fold(b, i ? (uint8_t)what->text[i - 1] : 0))
            return false;
    }
    return true;
}

/* Ist genau eine Fundstelle markiert? */
static bool on_match(const textedit_t *t, const pattern_t *what)
{
    size_t from, to;
    return textedit_selection(t, &from, &to) && to - from == what->len && matches(t, from, what);
}

find_t textedit_find(textedit_t *t, const pattern_t *what, int step)
{
    size_t from, to, len = what->len;
    textedit_selection(t, &from, &to);
    if (len == 0 || len > t->len)
        return FIND_NOTHING;

    /* places Stellen, an denen es beginnen kann - ab der Markierung einmal rundherum */
    size_t places = t->len - len + 1;
    size_t start = step < 0 ? from + places - 1 : step > 0 ? from + (from != to) : from;
    if (from >= places)
        start = step < 0 ? 2 * places - 1 : places;
    for (size_t i = 0; i < places; i++) {
        size_t at = step < 0 ? start - i : start + i;
        bool wrapped = step < 0 ? at < places : at >= places;
        at %= places;
        if (matches(t, at, what)) {
            t->anchor = at;
            t->cursor = at + len;
            t->sealed = true;
            finish(t);
            return wrapped ? FIND_WRAPPED : FIND_FOUND;
        }
    }
    return FIND_NOTHING;
}

int textedit_count(const textedit_t *t, const pattern_t *what, int *number)
{
    size_t from, to;
    int count = 0;
    textedit_selection(t, &from, &to);
    *number = 0;
    for (size_t p = 0; what->len > 0 && p + what->len <= t->len; p++) {
        if (!matches(t, p, what))
            continue;
        count++;
        if (p == from && on_match(t, what))
            *number = count;
    }
    return count;
}

bool textedit_replace(textedit_t *t, const pattern_t *what, const char *with, size_t len)
{
    size_t from, to;
    textedit_selection(t, &from, &to);
    if (!on_match(t, what) || !replace(t, from, to, with, len, STEP_OTHER))
        return false;
    finish(t);
    return true;
}

/* Wo eine Stelle nach dem Ersetzen liegt; from und to waren die Fundstelle, fresh ihr neues Ende. */
static void follow(size_t old, size_t *now, size_t from, size_t to, size_t fresh)
{
    if (old >= to)
        *now = fresh + (old - to);
    else if (old > from)
        *now = fresh;
}

int textedit_replace_all(textedit_t *t, const pattern_t *what, const char *with, size_t len)
{
    /* Ersetzt wird das ganze Stück von der ersten bis zur letzten Fundstelle. */
    size_t first = 0, last = 0, count = 0;
    for (size_t p = 0; what->len > 0 && p + what->len <= t->len; ) {
        if (!matches(t, p, what)) {
            p++;
            continue;
        }
        if (count++ == 0)
            first = p;
        p += what->len;
        last = p;
    }
    if (count == 0)
        return 0;
    size_t size = last - first - count * what->len + count * len, n = 0;
    char *fresh = t->len - (last - first) + size > TEXTEDIT_MAX ? NULL : kmalloc(size + 1);
    if (!fresh) {
        t->refused = true;
        return -1;
    }

    /* Schreibmarke und Ausschnitt bleiben bei dem Text, bei dem sie waren. */
    size_t cursor = t->cursor, top = t->top;
    for (size_t p = first; p < last; ) {
        if (p + what->len > last || !matches(t, p, what)) {
            fresh[n++] = t->text[p++];
            continue;
        }
        memcpy(fresh + n, with, len);
        n += len;
        follow(t->cursor, &cursor, p, p + what->len, first + n);
        follow(t->top, &top, p, p + what->len, first + n);
        p += what->len;
    }
    bool done = replace(t, first, last, fresh, n, STEP_OTHER);
    kfree(fresh);
    if (!done)
        return -1;
    select_after(t, cursor, cursor);
    t->top = line_start(t, top);
    t->wanted_column = column_of(t, t->cursor);
    return (int)count;
}

/* --- Zeichnen -------------------------------------------------------------------------- */

int textedit_width(const textedit_t *t, bool numbers)
{
    return (numbers ? GUTTER : 0) + PAD + t->columns * FONT_W + PAD;
}

int textedit_height(const textedit_t *t)
{
    return t->rows * TEXTEDIT_LINE_H + 8;
}

/* Der Zustand am Anfang der Zeile start */
static highlight_t colours_at(const textedit_t *t, size_t start)
{
    struct edit_colours *c = t->colours;
    int i = c->count - 1;
    while (i > 0 && c->mark[i].at > start)
        i--;
    size_t p = c->mark[i].at;
    highlight_t state = c->mark[i].state;

    while (p < start) {
        const char *at = t->text + p, *end = t->text + line_end(t, p);
        ink_t ink;
        while (at < end)
            at += highlight_next(&state, at, end, &ink);
        highlight_newline(&state);
        p = (size_t)(end - t->text) + 1;
        while (c->count < MARKS && p >= (size_t)c->count * MARK_EVERY) {
            c->mark[c->count].at = p;
            c->mark[c->count++].state = state;
        }
    }
    return state;
}

void textedit_draw(const textedit_t *t, surface_t *s, int x, int y, bool numbers)
{
    int gutter = numbers ? GUTTER : 0;
    int width = textedit_width(t, numbers), height = textedit_height(t);
    int text_x = x + gutter + PAD;
    size_t cursor_line = line_start(t, t->cursor);
    int number = line_number(t, t->top) + 1;
    size_t p = t->top, from, to;
    const bool marked = textedit_selection(t, &from, &to);
    highlight_t state;
    if (t->colours)
        state = colours_at(t, t->top);

    gfx_fill(s, x, y, width, height, C_BACKGROUND);
    if (numbers)
        gfx_fill(s, x, y, gutter, height, TEXTEDIT_GUTTER);

    for (int row = 0; row < t->rows; row++, number++) {
        int line_y = y + 4 + row * TEXTEDIT_LINE_H;
        char label[12];

        if (p == cursor_line && !marked)
            gfx_fill(s, x + gutter, line_y, width - gutter, TEXTEDIT_LINE_H, C_LINE);
        if (numbers) {
            ksnprintf(label, sizeof(label), "%5d", number);
            gfx_text(s, x, line_y, label, C_NUMBER, false);
        }

        int column = 0;
        const char *text = t->text + p;
        const char *end = t->text + line_end(t, p);
        const char *piece = t->colours ? text : end;    /* so weit gilt ink */
        ink_t ink = INK_TEXT;
        while (text < end) {
            size_t pos = (size_t)(text - t->text);
            while (piece <= text && piece < end)
                piece += highlight_next(&state, piece, end, &ink);
            uint32_t cp = utf8_next(&text);
            int cells = cp == '\t' ? TAB - column % TAB : 1;
            for (int i = 0; i < cells; i++, column++) {
                int cell_x = text_x + (column - t->left) * FONT_W;
                if (column < t->left || column >= t->left + t->columns)
                    continue;
                if (pos >= from && pos < to)
                    gfx_fill(s, cell_x, line_y, FONT_W, TEXTEDIT_LINE_H, C_MARKED);
                if (cp != '\t')
                    gfx_glyph(s, cell_x, line_y, cp, inks[ink].color, inks[ink].bold);
                if (pos == t->cursor && i == 0)
                    gfx_fill(s, cell_x, line_y, 2, FONT_H, C_TEXT);
            }
        }
        if (t->colours)
            highlight_newline(&state);
        size_t at_end = (size_t)(end - t->text);
        int end_x = text_x + (column - t->left) * FONT_W;
        /* Ein markierter Zeilenwechsel ist als halbes Zeichen zu sehen. */
        if (at_end >= from && at_end < to && column >= t->left && column < t->left + t->columns)
            gfx_fill(s, end_x, line_y, FONT_W / 2, TEXTEDIT_LINE_H, C_MARKED);
        if (at_end == t->cursor && column >= t->left && column <= t->left + t->columns)
            gfx_fill(s, end_x, line_y, 2, FONT_H, C_TEXT);

        p = (size_t)(end - t->text);
        if (p >= t->len)
            break;                      /* hinter der letzten Zeile ist nichts mehr */
        p++;
    }
}
