/*
 * Terminalfenster: eine Konsole (siehe console.h), die Text in ein Fenster
 * zeichnet und Tastendrücke aus dessen Ereignissen liest. Darin läuft die Shell.
 *
 * Mit der Maus lässt sich etwas markieren und mit Strg+C kopieren. Eingefügt
 * wird mit Strg+V, als wäre es getippt - Zeilenwechsel werden dabei zu
 * Leerzeichen, damit kein kopierter Text von selbst Befehle ausführt. Dateien,
 * die auf das Fenster gezogen werden, erscheinen als Pfade in der Eingabe.
 */
#include "apps.h"
#include "clipboard.h"
#include "console.h"
#include "cpu.h"
#include "gui.h"
#include "input.h"
#include "listing.h"
#include "memory.h"
#include "shell.h"
#include "string.h"
#include "task.h"

#define COLS    80                      /* Größe beim Öffnen */
#define ROWS    25
#define COLS_MIN 40
#define ROWS_MIN 8
#define PADDING 6

#define C_BACKGROUND RGB(16, 18, 24)
#define C_CURSOR     RGB(170, 176, 188)
#define C_MARKED     RGB(58, 84, 134)
#define PASTE_MAX    1000
#define TYPED_MAX    32

static const color_t palette[COLOR_COUNT] = {
    [COLOR_DEFAULT] = RGB(204, 208, 216),
    [COLOR_GREEN] = RGB(126, 214, 126),
    [COLOR_CYAN] = RGB(110, 200, 232),
    [COLOR_RED] = RGB(240, 104, 104),
    [COLOR_YELLOW] = RGB(238, 208, 110),
    [COLOR_WHITE] = RGB(255, 255, 255),
};

typedef struct {
    uint8_t ch;
    uint8_t color;
} cell_t;

typedef struct {
    console_t console;                  /* muss das erste Feld sein */
    window_t *window;
    surface_t *surface;
    int col, row;                       /* Position der Schreibmarke */
    console_color_t color;
    bool closed;
    int utf_pending;                    /* noch erwartete UTF-8-Folgebytes */
    uint32_t utf_codepoint;
    int cols, rows;                     /* Größe des Zeichenrasters */
    cell_t *cells;                      /* rows * cols Zellen */

    /* Markiert sind die Zellen zwischen diesen beiden Nummern (Zeile * cols + Spalte). */
    int mark_from, mark_to;
    bool dragging;

    char paste[PASTE_MAX];              /* Eingefügtes, das noch gelesen werden muss */
    const char *paste_at;
    int typed[TYPED_MAX];               /* getippt, während ein Befehl lief */
    int typed_count;
} terminal_t;

static cell_t *cell(terminal_t *t, int col, int row)
{
    return &t->cells[row * t->cols + col];
}

static void draw_cell(terminal_t *t, int col, int row, bool cursor)
{
    int x = PADDING + col * FONT_W;
    int y = PADDING + row * FONT_H;
    uint8_t ch = cell(t, col, row)->ch;
    color_t fg = palette[cell(t, col, row)->color];
    int at = row * t->cols + col;
    bool marked = (at >= t->mark_from && at < t->mark_to) || (at >= t->mark_to && at < t->mark_from);

    gfx_fill(t->surface, x, y, FONT_W, FONT_H, marked ? C_MARKED : cursor ? C_CURSOR : C_BACKGROUND);
    cursor = cursor && !marked;
    if (ch > ' ')
        gfx_glyph(t->surface, x, y, ch, cursor ? C_BACKGROUND : fg, false);
    window_invalidate(t->window, x, y, FONT_W, FONT_H);
}

/* Ändert die Markierung und zeichnet, was sich dadurch ändert. */
static void mark(terminal_t *t, int from, int to)
{
    int old_from = t->mark_from, old_to = t->mark_to;
    if (from == old_from && to == old_to)
        return;
    t->mark_from = from;
    t->mark_to = to;
    int first = old_from < old_to ? old_from : old_to, last = old_from < old_to ? old_to : old_from;
    if (old_from == old_to) {
        first = from < to ? from : to;
        last = from < to ? to : from;
    } else if (from != to) {
        first = from < first ? from : first;
        first = to < first ? to : first;
        last = from > last ? from : last;
        last = to > last ? to : last;
    }
    for (int i = first; i < last; i++)
        draw_cell(t, i % t->cols, i / t->cols, i == t->row * t->cols + t->col);
}

static void scroll(terminal_t *t)
{
    size_t line = (size_t)t->cols * sizeof(cell_t);
    memmove(t->cells, t->cells + t->cols, line * (size_t)(t->rows - 1));
    memset(cell(t, 0, t->rows - 1), 0, line);

    /* Die Pixel ebenfalls verschieben - schneller, als alles neu zu zeichnen */
    surface_t *s = t->surface;
    uint32_t *top = s->pixels + (size_t)PADDING * s->stride;
    memmove(top, top + (size_t)FONT_H * s->stride,
            (size_t)(t->rows - 1) * FONT_H * s->stride * sizeof(uint32_t));
    gfx_fill(s, 0, PADDING + (t->rows - 1) * FONT_H, s->width,
             s->height - PADDING - (t->rows - 1) * FONT_H, C_BACKGROUND);
    window_invalidate(t->window, 0, 0, s->width, s->height);
}

static void newline(terminal_t *t)
{
    t->col = 0;
    if (++t->row == t->rows) {
        t->row = t->rows - 1;
        scroll(t);
    }
}

static void put_codepoint(terminal_t *t, uint32_t cp)
{
    draw_cell(t, t->col, t->row, false);        /* Schreibmarke entfernen */

    switch (cp) {
    case '\n':
        newline(t);
        break;
    case '\r':
        t->col = 0;
        break;
    case '\t':
        do {
            put_codepoint(t, ' ');
        } while (t->col % 8 != 0);
        return;
    case '\b':
        if (t->col > 0) {
            t->col--;
        } else if (t->row > 0) {
            t->row--;
            t->col = t->cols - 1;
        }
        cell(t, t->col, t->row)->ch = 0;
        break;
    default:
        cell(t, t->col, t->row)->ch = cp <= 0xFF ? (uint8_t)cp : '?';
        cell(t, t->col, t->row)->color = (uint8_t)t->color;
        draw_cell(t, t->col, t->row, false);
        if (++t->col == t->cols)
            newline(t);
        break;
    }
    draw_cell(t, t->col, t->row, true);
}

/* --- Konsolen-Schnittstelle ---------------------------------------------------- */

static void term_putc(console_t *self, char c)
{
    terminal_t *t = (terminal_t *)self;
    uint8_t b = (uint8_t)c;

    /* Mehrere Tasks können auf dasselbe Terminal schreiben: kurz sperren. */
    uint64_t flags = irq_save();
    mark(t, 0, 0);                      /* der Inhalt ändert sich: Die Stellen stimmen nicht mehr */
    if (t->utf_pending > 0 && (b & 0xC0) == 0x80) {
        t->utf_codepoint = (t->utf_codepoint << 6) | (b & 0x3F);
        if (--t->utf_pending == 0)
            put_codepoint(t, t->utf_codepoint);
    } else if (b >= 0xF0) {
        t->utf_pending = 3;
        t->utf_codepoint = b & 0x07;
    } else if (b >= 0xE0) {
        t->utf_pending = 2;
        t->utf_codepoint = b & 0x0F;
    } else if (b >= 0xC0) {
        t->utf_pending = 1;
        t->utf_codepoint = b & 0x1F;
    } else {
        t->utf_pending = 0;
        put_codepoint(t, b < 0x80 ? b : '?');
    }
    irq_restore(flags);
}

static void term_set_color(console_t *self, console_color_t color)
{
    ((terminal_t *)self)->color = color;
}

static void term_clear(console_t *self)
{
    terminal_t *t = (terminal_t *)self;
    uint64_t flags = irq_save();
    memset(t->cells, 0, (size_t)t->cols * t->rows * sizeof(cell_t));
    t->mark_from = t->mark_to = 0;
    t->col = 0;
    t->row = 0;
    gfx_fill(t->surface, 0, 0, t->surface->width, t->surface->height,
             C_BACKGROUND);
    draw_cell(t, 0, 0, true);
    window_invalidate(t->window, 0, 0, t->surface->width, t->surface->height);
    irq_restore(flags);
}

/* Alles aus dem Zeichenraster neu zeichnen. */
static void redraw(terminal_t *t)
{
    gfx_fill(t->surface, 0, 0, t->surface->width, t->surface->height, C_BACKGROUND);
    for (int row = 0; row < t->rows; row++) {
        for (int col = 0; col < t->cols; col++) {
            if (cell(t, col, row)->ch > ' ' || (col == t->col && row == t->row))
                draw_cell(t, col, row, col == t->col && row == t->row);
        }
    }
    window_invalidate(t->window, 0, 0, t->surface->width, t->surface->height);
}

/* Das Fenster bekommt eine neue Größe: Das Raster wächst oder schrumpft mit. */
static void resize(terminal_t *t, int width, int height)
{
    int cols = (width - 2 * PADDING) / FONT_W;
    int rows = (height - 2 * PADDING) / FONT_H;
    if (cols < COLS_MIN || rows < ROWS_MIN)
        return;
    cell_t *cells = kzalloc((size_t)cols * rows * sizeof(cell_t));
    if (!cells)
        return;

    /* Andere Tasks können gerade hierhin schreiben - der Wechsel geschieht am Stück. */
    uint64_t flags = irq_save();
    surface_t *surface = window_resize(t->window, width, height);
    if (!surface) {
        irq_restore(flags);
        kfree(cells);
        return;
    }
    /* Die untersten Zeilen bis zur Schreibmarke bleiben erhalten. */
    int first = t->row >= rows ? t->row - rows + 1 : 0;
    for (int row = first; row <= t->row; row++) {
        int n = cols < t->cols ? cols : t->cols;
        memcpy(cells + (size_t)(row - first) * cols, cell(t, 0, row),
               (size_t)n * sizeof(cell_t));
    }
    cell_t *old = t->cells;
    t->mark_from = t->mark_to = 0;
    t->cells = cells;
    t->cols = cols;
    t->rows = rows;
    t->row -= first;
    if (t->col >= cols)
        t->col = cols - 1;
    t->surface = surface;
    redraw(t);
    irq_restore(flags);
    kfree(old);
}

/* --- Zwischenablage ----------------------------------------------------------------- */

/*
 * Kopiert, was markiert ist: Leerraum am Zeilenende bleibt weg, und Zeilen, die
 * bis an den rechten Rand beschrieben sind, gehen ohne Umbruch in die nächste über.
 */
static void copy(terminal_t *t)
{
    int from = t->mark_from < t->mark_to ? t->mark_from : t->mark_to;
    int to = t->mark_from < t->mark_to ? t->mark_to : t->mark_from;
    size_t n = 0;
    char *text = from < to ? kmalloc((size_t)(to - from) * 2 + (size_t)t->rows + 1) : NULL;
    if (!text)
        return;
    while (from < to) {
        int end = (from / t->cols + 1) * t->cols, last = end < to ? end : to;
        bool full = t->cells[end - 1].ch > ' ';
        while (last > from && t->cells[last - 1].ch <= ' ')
            last--;
        for (int i = from; i < last; i++) {
            uint8_t ch = t->cells[i].ch;
            if (ch >= 0x80)
                text[n++] = (char)(0xC0 | (ch >> 6));
            text[n++] = ch >= 0x80 ? (char)(0x80 | (ch & 0x3F)) : ch < ' ' ? ' ' : (char)ch;
        }
        if (end < to && !full)
            text[n++] = '\n';
        from = end;
    }
    if (n > 0)
        clipboard_set_text(text, n);
    kfree(text);
}

static void paste(terminal_t *t)
{
    if (clipboard_line(t->paste, sizeof(t->paste)) > 0)
        t->paste_at = t->paste;
}

/* Etwas wird über das Fenster gezogen (EV_DRAG) oder darauf losgelassen (EV_DROP). */
static void drag_files(terminal_t *t, event_type_t type)
{
    drag_t *d = type == EV_DRAG ? window_drag(t->window) : window_take_drop(t->window);
    if (!d)
        return;
    const bool files = d->kind == DRAG_FILES;
    if (type == EV_DRAG) {
        window_answer_drag(t->window, !files ? NULL : d->count == 1 ? "Pfad einfügen"
                                                                    : "Pfade einfügen");
    } else if (files) {
        paths_as_text(d->paths, false, t->paste, sizeof(t->paste));
        t->paste_at = t->paste;
    }
    drag_release(d);
}

/* Die Lücke zwischen zwei Zellen, die dem Zeiger am nächsten ist */
static int cell_at(const terminal_t *t, int x, int y)
{
    int col = x > PADDING ? (x - PADDING + FONT_W / 2) / FONT_W : 0;
    int row = y > PADDING ? (y - PADDING) / FONT_H : 0;
    col = col > t->cols ? t->cols : col;
    if (row >= t->rows)
        return t->rows * t->cols;
    return row * t->cols + col;
}

/* Doppelklick markiert, was bis zu den nächsten Leerstellen reicht; der dritte Klick die Zeile. */
static void mark_around(terminal_t *t, int x, int y, bool line)
{
    int at = cell_at(t, x - FONT_W / 2, y), cells = t->rows * t->cols;
    if (at >= cells)
        return;
    int start = at / t->cols * t->cols, from = at, to = at;
    if (line) {
        mark(t, start, start + t->cols);
        return;
    }
    while (from > start && t->cells[from - 1].ch > ' ')
        from--;
    while (to < start + t->cols && t->cells[to].ch > ' ')
        to++;
    mark(t, from, t->cells[at].ch > ' ' ? to : from);
}

enum { CMD_COPY = 1, CMD_PASTE };

static void handle_mouse(terminal_t *t, const event_t *ev)
{
    uint64_t flags = irq_save();        /* andere Tasks können gleichzeitig hierhin schreiben */
    if (ev->type == EV_MOUSE_DOWN) {
        int at = cell_at(t, ev->x, ev->y), run = (ev->run - 1) % 3;
        t->dragging = run == 0;
        if (run > 0)
            mark_around(t, ev->x, ev->y, run == 2);
        else if (ev->mods & MOD_SHIFT && t->mark_from != t->mark_to)
            mark(t, t->mark_from, at);
        else
            mark(t, at, at);
    } else if (ev->type == EV_MOUSE_MOVE && t->dragging) {
        mark(t, t->mark_from, cell_at(t, ev->x, ev->y));
    } else if (ev->type == EV_MOUSE_UP) {
        t->dragging = false;
    }
    irq_restore(flags);
}

static void copy_marked(terminal_t *t)
{
    copy(t);
    uint64_t flags = irq_save();
    mark(t, 0, 0);
    irq_restore(flags);
}

/* Bearbeitet ein Ereignis; liefert die Taste, wenn sie für den laufenden Befehl ist, sonst 0. */
static int handle_event(terminal_t *t, event_t *ev)
{
    const bool marked = t->mark_from != t->mark_to;
    if (ev->type == EV_CLOSE) {
        t->closed = true;
    } else if (ev->type == EV_RESIZE) {
        resize(t, ev->x, ev->y);
    } else if (ev->type == EV_DRAG || ev->type == EV_DROP) {
        drag_files(t, ev->type);
    } else if (ev->type == EV_CONTEXT) {
        const menu_item_t items[] = {
            { "Kopieren", "Strg+C", CMD_COPY, !marked },
            { "Einfügen", "Strg+V", CMD_PASTE, !clipboard_has_text() },
        };
        window_show_menu(t->window, ev->x, ev->y, items, 2);
    } else if (ev->type == EV_MENU) {
        if (ev->key == CMD_COPY)
            copy_marked(t);
        else
            paste(t);
    } else if (ev->type == EV_KEY && !(ev->mods & MOD_ALT)) {
        const bool ctrl = ev->mods & MOD_CTRL;
        if (ctrl && (ev->key == 22 || ev->key == 'V'))
            paste(t);
        else if (ctrl && (ev->key == 'C' || (ev->key == 3 && marked)))
            copy_marked(t);             /* ist nichts markiert, bricht Strg+C die Eingabe ab */
        else
            return ev->key;
    } else {
        handle_mouse(t, ev);
    }
    return 0;
}

static int term_getchar(console_t *self)
{
    terminal_t *t = (terminal_t *)self;
    while (!t->closed) {
        event_t ev;
        if (t->typed_count > 0) {
            const int key = t->typed[0];
            t->typed_count--;
            memmove(t->typed, t->typed + 1, (size_t)t->typed_count * sizeof(t->typed[0]));
            return key;
        }
        if (t->paste_at && *t->paste_at)
            return (int)utf8_next(&t->paste_at);
        window_get_event(t->window, &ev, 0);
        const int key = handle_event(t, &ev);
        if (key)
            return key;
    }
    return -1;
}

static bool term_interrupted(console_t *self)
{
    terminal_t *t = (terminal_t *)self;
    event_t ev;
    while (!t->closed && window_get_event(t->window, &ev, 1)) {
        const int key = handle_event(t, &ev);
        if (key == 3) {
            t->typed_count = 0;
            return true;
        }
        if (key && t->typed_count < TYPED_MAX)
            t->typed[t->typed_count++] = key;
    }
    return t->closed;
}

/* Wird aufgerufen, wenn kein Task mehr auf dieses Terminal schreibt. */
static void term_release(console_t *self)
{
    terminal_t *t = (terminal_t *)self;
    window_unref(t->window);
    kfree(t->cells);
    kfree(t);
}

void terminal_app(void *arg)
{
    (void)arg;
    terminal_t *t = kzalloc(sizeof(*t));
    if (!t)
        return;
    t->cols = COLS;
    t->rows = ROWS;
    t->cells = kzalloc((size_t)COLS * ROWS * sizeof(cell_t));
    t->window = t->cells ? window_create("Terminal", COLS * FONT_W + 2 * PADDING,
                                         ROWS * FONT_H + 2 * PADDING) : NULL;
    if (!t->window) {
        kfree(t->cells);
        kfree(t);
        return;
    }
    window_set_icon(t->window, ICON_TERMINAL);
    window_accept_drops(t->window);
    window_set_resizable(t->window, COLS_MIN * FONT_W + 2 * PADDING,
                         ROWS_MIN * FONT_H + 2 * PADDING);
    /*
     * Das Fenster gehört ab jetzt der Konsole: Es wird erst freigegeben,
     * wenn auch der letzte Task fertig ist, der hierhin schreibt.
     */
    window_keep(t->window);
    t->surface = window_surface(t->window);
    t->console.putc = term_putc;
    t->console.set_color = term_set_color;
    t->console.clear = term_clear;
    t->console.getchar = term_getchar;
    t->console.interrupted = term_interrupted;
    t->console.release = term_release;
    term_clear(&t->console);

    task_set_console(&t->console);
    shell_run();
    window_close(t->window);
}
