/*
 * Texteditor: bearbeitet eine der eigenen Dateien (siehe fs.h).
 *
 * Alles, was mit dem Text selbst geschieht - Tippen, Markieren, Rückgängig -,
 * macht das Textfeld (textedit.h). Hier geht es um die Datei, das Öffnen, die
 * Statuszeile und die Leiste zum Suchen und Ersetzen darüber.
 */
#include "apps.h"
#include "console.h"
#include "fs.h"
#include "gui.h"
#include "input.h"
#include "listing.h"
#include "memory.h"
#include "sound.h"
#include "string.h"
#include "textedit.h"

#define KEY_F3       (KEY_F1 + 2)
#define COLS         90
#define ROWS         27
#define STATUS_H     26
#define PANEL_ROW    32                 /* eine Zeile der Leiste zum Suchen und Ersetzen */
#define LABEL_W      84
#define C_BACKGROUND RGB(252, 252, 250)
#define C_TEXT       RGB(34, 38, 48)
#define C_STATUS     RGB(44, 52, 70)
#define C_STATUS_TXT RGB(226, 230, 238)
#define C_WARN       RGB(255, 214, 102)
#define C_LINK       RGB(48, 104, 196)
#define C_MUTED      RGB(120, 124, 134)
#define C_SELECTED   RGB(210, 226, 250)
#define C_PANEL      RGB(58, 68, 90)
#define C_FOCUS      RGB(90, 150, 240)
#define C_MISSING    RGB(190, 40, 40)   /* was gesucht wird, kommt nicht vor */

typedef enum {
    MODE_EDIT,
    MODE_OPEN,                          /* Dateiname wird abgefragt */
    MODE_UNSAVED,                       /* Schließen trotz ungesicherter Änderungen? */
} edit_mode_t;

/* Die Leiste unter dem Text, und wer die Tasten bekommt */
typedef enum { PANEL_NONE, PANEL_FIND, PANEL_REPLACE } panel_t;
typedef enum { FOCUS_TEXT, FOCUS_FIND, FOCUS_WITH } focus_t;

typedef struct {
    char text[100];
    size_t len;
} field_t;

typedef struct {
    window_t *window;
    int width, height;
    char path[FS_PATH_MAX];
    textedit_t edit;
    bool crlf;                          /* Datei hatte Windows-Zeilenenden */
    edit_mode_t mode;

    /* Beim Öffnen: der gezeigte Ordner, sein Inhalt und was als Name getippt ist */
    char folder[FS_PATH_MAX];
    listed_t *items;                    /* FS_MAX_FILES Plätze, solange die Liste offen ist */
    int item_count, selected, top;      /* selected -1: nichts */
    char input[FS_PATH_MAX];
    size_t input_len;

    panel_t panel;
    focus_t focus;
    field_t find;                       /* der gesuchte Text; bleibt für F3 stehen */
    field_t with;                       /* wodurch er ersetzt wird */
    bool fresh;                         /* Tippen ersetzt den Inhalt des Felds, statt ihn zu verlängern */
    bool exact;                         /* Groß- und Kleinschreibung beachten */

    bool dragging;                      /* mit der Maus wird markiert ... */
    int drag_x, drag_y;                 /* ... und hier steht der Zeiger */

    char message[200];
    bool warning;
} editor_t;

#define WIDTH   (e->width)
#define HEIGHT  (e->height)
#define TEXT_H  (HEIGHT - STATUS_H - panel_height(e))
#define LINE_H  TEXTEDIT_LINE_H

/* Im Textfeld zählt x ab der ersten Spalte; links davon stehen die Zeilennummern. */
static int text_x(const editor_t *e, int x)
{
    return x - (textedit_width(&e->edit, true) - textedit_width(&e->edit, false));
}

static int panel_height(const editor_t *e)
{
    return e->mode == MODE_OPEN ? 0 : e->panel * PANEL_ROW + (e->panel ? 4 : 0);
}

static void set_message(editor_t *e, bool warning, const char *text)
{
    strlcpy(e->message, text, sizeof(e->message));
    e->warning = warning;
}

/* --- Laden und Speichern ---------------------------------------------------------------- */

static void set_path(editor_t *e, const char *path)
{
    strlcpy(e->path, path, sizeof(e->path));
    window_set_title(e->window, fs_base_name(e->path));
    textedit_highlight(&e->edit, highlight_language(fs_base_name(e->path)));
}

static void show_folder(editor_t *e, const char *folder);

/* Öffnet die Datei; gibt es sie noch nicht, beginnt eine leere mit diesem Namen. */
static void open_file(editor_t *e, const char *path)
{
    char *data, folder[FS_PATH_MAX];
    size_t size;
    if (fs_is_folder(path)) {
        show_folder(e, path);
        return;
    }
    int err = fs_read(path, &data, &size);
    fs_parent(path, folder);
    if (err == FS_ERR_NOT_FOUND && !fs_is_folder(folder))
        err = FS_ERR_NO_FOLDER;

    if (err == FS_ERR_NOT_FOUND) {
        data = kmalloc(1);
        size = 0;
        err = data ? FS_OK : FS_ERR_MEMORY;
        set_message(e, false, "Neue Datei");
    } else if (err == FS_OK) {
        set_message(e, false, "");
        bool binary = false;
        for (size_t i = 0; i < size && !binary; i++)
            binary = data[i] == '\0';
        if (size > TEXTEDIT_MAX || binary) {
            kfree(data);
            set_message(e, true, size > TEXTEDIT_MAX ? "Die Datei ist zu groß für den Editor"
                                                     : "Das ist keine Textdatei");
            return;
        }
    }
    if (err != FS_OK) {
        char text[80];
        ksnprintf(text, sizeof(text), "Das geht nicht: %s", fs_error_text(err));
        set_message(e, true, text);
        return;
    }

    /* Windows-Zeilenenden (CR LF) werden intern zu LF und beim Speichern zurück. */
    size_t out = 0;
    e->crlf = false;
    for (size_t i = 0; i < size; i++) {
        if (data[i] == '\r' && i + 1 < size && data[i + 1] == '\n') {
            e->crlf = true;
            continue;
        }
        data[out++] = data[i];
    }

    textedit_adopt(&e->edit, data, out, size + 1);
    /* Der Name bleibt so geschrieben, wie er schon gespeichert ist. */
    const file_t *existing = fs_find(path);
    set_path(e, existing ? existing->path : path);
    e->mode = MODE_EDIT;
    kfree(e->items);
    e->items = NULL;
}

/*
 * Schreibt die Datei. Hat jemand inzwischen ihren Ordner gelöscht oder
 * umbenannt, soll der Text trotzdem nicht verloren gehen: Dann kommt sie auf
 * die oberste Ebene, unter einem freien Namen.
 */
static int write_text(editor_t *e, const char *text, size_t len, bool *elsewhere)
{
    char path[FS_PATH_MAX];
    int err = fs_write(e->path, text, len, false);
    *elsewhere = false;
    if (err == FS_ERR_NO_FOLDER && fs_unique_path(fs_base_name(e->path), false, path)) {
        err = fs_write(path, text, len, false);
        *elsewhere = err == FS_OK;
        if (*elsewhere)
            set_path(e, path);
    }
    return err;
}

static bool save_file(editor_t *e)
{
    bool elsewhere;
    const textedit_t *t = &e->edit;
    int err;
    if (e->crlf) {
        size_t lines = 0;
        for (size_t i = 0; i < t->len; i++)
            lines += t->text[i] == '\n';
        char *out = kmalloc(t->len + lines + 1);
        if (!out) {
            set_message(e, true, "Nicht genug Speicher zum Speichern");
            return false;
        }
        size_t n = 0;
        for (size_t i = 0; i < t->len; i++) {
            if (t->text[i] == '\n')
                out[n++] = '\r';
            out[n++] = t->text[i];
        }
        err = write_text(e, out, n, &elsewhere);
        kfree(out);
    } else {
        err = write_text(e, t->text, t->len, &elsewhere);
    }
    if (err != FS_OK) {
        char text[128];
        ksnprintf(text, sizeof(text), "Speichern fehlgeschlagen: %s", fs_error_text(err));
        set_message(e, true, text);
        sound_play(SOUND_ERROR);
        return false;
    }
    textedit_saved(&e->edit);
    const file_t *f = fs_find(e->path);
    if (elsewhere)
        set_message(e, true, "Den Ordner gibt es nicht mehr - liegt jetzt bei den eigenen Dateien");
    else if (f && f->saved)
        set_message(e, false, "Gespeichert und auf dem Datenträger gesichert");
    else
        set_message(e, true, "Gespeichert - aber nur im Arbeitsspeicher, kein Datenträger");
    return true;
}

/* --- Zeichnen -------------------------------------------------------------------------- */

/* Die Liste zum Öffnen: der Inhalt eines Ordners; ganz oben geht es eine Ebene höher. */
#define LIST_Y       66
#define LIST_ROWS    ((TEXT_H - LIST_Y - 6) / LINE_H)

static int parent_row(const editor_t *e)
{
    return *e->folder ? 1 : 0;
}

static int list_count(const editor_t *e)
{
    return e->item_count + parent_row(e);
}

static void reveal(editor_t *e)
{
    int max = list_count(e) - LIST_ROWS;
    if (e->selected >= 0 && e->selected < e->top)
        e->top = e->selected;
    if (e->selected >= e->top + LIST_ROWS)
        e->top = e->selected - LIST_ROWS + 1;
    e->top = e->top > max ? max : e->top;
    e->top = e->top < 0 ? 0 : e->top;
}

/* Zeigt diesen Ordner zur Auswahl. */
static void show_folder(editor_t *e, const char *folder)
{
    char path[FS_PATH_MAX];
    const file_t *f = fs_find(folder);
    strlcpy(path, f ? f->path : "", sizeof(path));
    if (!e->items)
        e->items = kmalloc(FS_MAX_FILES * sizeof(listed_t));
    strlcpy(e->folder, path, sizeof(e->folder));
    e->item_count = e->items ? list_folder(e->folder, false, SORT_NAME, false, e->items,
                                           FS_MAX_FILES) : 0;
    e->mode = MODE_OPEN;
    e->selected = -1;
    e->top = 0;
    e->input[0] = '\0';
    e->input_len = 0;
    set_message(e, false, "");
}

/* Öffnet, was in dieser Zeile der Liste steht. */
static void open_row(editor_t *e, int row)
{
    char path[FS_PATH_MAX];
    int i = row - parent_row(e);
    if (i < 0) {
        fs_parent(e->folder, path);
        show_folder(e, path);
    } else if (i < e->item_count && fs_join(e->folder, e->items[i].name, path)) {
        open_file(e, path);
    }
}

static rect_t list_rect(const editor_t *e, int row)
{
    return rect_make(12, LIST_Y + (row - e->top) * LINE_H, WIDTH - 24, LINE_H);
}

static void draw_open(editor_t *e, surface_t *s)
{
    char line[FS_PATH_MAX + 32], size[24];

    gfx_fill(s, 0, 0, WIDTH, TEXT_H, C_BACKGROUND);
    ksnprintf(line, sizeof(line), "Datei öffnen oder neu anlegen in: %s",
              *e->folder ? e->folder : "Eigene Dateien");
    gfx_text(s, 20, 12, line, C_TEXT, true);
    ksnprintf(line, sizeof(line), "Name: %s", e->input);
    int x = gfx_text(s, 20, 36, line, C_TEXT, false);
    gfx_fill(s, x + 1, 36, 2, FONT_H, C_TEXT);

    for (int row = e->top; row < list_count(e) && row < e->top + LIST_ROWS; row++) {
        rect_t r = list_rect(e, row);
        const listed_t *item = row < parent_row(e) ? NULL : &e->items[row - parent_row(e)];
        if (row == e->selected)
            gfx_fill(s, r.x, r.y, r.w, r.h, C_SELECTED);
        icon_draw(s, r.x + 6, r.y + (LINE_H - 16) / 2, 16, item ? item->type->icon : ICON_FOLDER);
        gfx_text(s, r.x + 30, r.y + (LINE_H - FONT_H) / 2, item ? item->name : "..", C_LINK, false);
        strlcpy(size, "eine Ebene höher", sizeof(size));
        if (item)
            format_listed_size(item, size, sizeof(size));
        int size_x = r.x + r.w - 8 - gfx_text_width(size);
        gfx_fill(s, size_x - 8, r.y, r.w - (size_x - 8 - r.x), r.h,
                 row == e->selected ? C_SELECTED : C_BACKGROUND);
        gfx_text(s, size_x, r.y + (LINE_H - FONT_H) / 2, size, C_MUTED, false);
    }
    if (list_count(e) > LIST_ROWS) {
        ksnprintf(line, sizeof(line), "%d bis %d von %d", e->top + 1, e->top + LIST_ROWS,
                  list_count(e));
        gfx_text(s, WIDTH - 20 - gfx_text_width(line), 36, line, C_MUTED, false);
    }
}

/* --- Die Leiste zum Suchen und Ersetzen --- */

enum { P_BACK, P_NEXT, P_EXACT, P_CLOSE, P_REPLACE, P_ALL, PANEL_BUTTONS };

static rect_t panel_button(const editor_t *e, int i)
{
    static const int right[PANEL_BUTTONS] = { 146, 114, 82, 36, 146, 58 };
    static const int w[PANEL_BUTTONS] = { 28, 28, 34, 28, 84, 50 };
    return rect_make(WIDTH - right[i], TEXT_H + 5 + (i >= P_REPLACE ? PANEL_ROW : 0), w[i], 26);
}

static rect_t field_rect(const editor_t *e, focus_t field)
{
    return rect_make(8 + LABEL_W, TEXT_H + 5 + (field == FOCUS_WITH ? PANEL_ROW : 0),
                     WIDTH - 154 - 8 - LABEL_W, 26);
}

static pattern_t pattern(const editor_t *e)
{
    return (pattern_t){ e->find.text, e->find.len, e->exact };
}

static void draw_field(const editor_t *e, surface_t *s, focus_t which, const char *label,
                       const char *note, uint32_t colour)
{
    const field_t *f = which == FOCUS_FIND ? &e->find : &e->with;
    rect_t r = field_rect(e, which);
    const bool focused = e->focus == which;
    const int y = r.y + 5, width = gfx_text_width(f->text), room = r.w - 14;
    int x = r.x + 6 - (width > room ? width - room : 0);    /* zu lang: Das Ende ist zu sehen */

    gfx_text(s, 8, y, label, C_STATUS_TXT, false);
    gfx_fill(s, r.x, r.y, r.w, r.h, C_BACKGROUND);
    gfx_frame(s, r.x, r.y, r.w, r.h, focused ? C_FOCUS : C_MUTED);
    if (width + gfx_text_width(note) + 24 < r.w)
        gfx_text(s, r.x + r.w - 7 - gfx_text_width(note), y, note, C_MUTED, false);
    gfx_set_clip(s, rect_make(r.x + 2, r.y + 1, r.w - 4, r.h - 2));
    if (focused && e->fresh)
        gfx_fill(s, x, y, width, FONT_H, C_SELECTED);
    gfx_text(s, x, y, f->text, colour, false);
    if (focused)
        gfx_fill(s, x + width + 1, y, 2, FONT_H, C_TEXT);
    gfx_reset_clip(s);
}

static void draw_panel(const editor_t *e, surface_t *s)
{
    static const char *const label[PANEL_BUTTONS] = { "<", ">", "Aa", "x", "Ersetzen", "Alle" };
    char note[32] = "";
    int number, count = 1;
    if (e->find.len > 0) {
        const pattern_t what = pattern(e);
        count = textedit_count(&e->edit, &what, &number);
        if (count == 0)
            strlcpy(note, "nichts gefunden", sizeof(note));
        else if (number)
            ksnprintf(note, sizeof(note), "%d von %d", number, count);
        else
            ksnprintf(note, sizeof(note), "%d gefunden", count);
    }
    gfx_fill(s, 0, TEXT_H, WIDTH, panel_height(e), C_PANEL);
    draw_field(e, s, FOCUS_FIND, "Suchen", note, count ? C_TEXT : C_MISSING);
    if (e->panel == PANEL_REPLACE)
        draw_field(e, s, FOCUS_WITH, "Ersetzen", e->with.len ? "" : "durch nichts", C_TEXT);
    for (int i = 0; i < (e->panel == PANEL_REPLACE ? PANEL_BUTTONS : P_REPLACE); i++)
        ui_button(s, panel_button(e, i), label[i], i == P_EXACT && e->exact);
}

static int marked_characters(const textedit_t *t)
{
    size_t from, to;
    int count = 0;
    textedit_selection(t, &from, &to);
    for (; from < to; from++)
        count += ((uint8_t)t->text[from] & 0xC0) != 0x80;
    return count;
}

/* So viele Spalten und Zeilen, wie über die Leiste und die Statuszeile passen */
static void layout(editor_t *e)
{
    textedit_t *t = &e->edit;
    int fixed = textedit_width(t, true) - t->columns * FONT_W;
    int columns = (WIDTH - fixed) / FONT_W, rows = (TEXT_H - 8) / LINE_H;
    if (e->mode != MODE_OPEN && (columns != t->columns || rows != t->rows))
        textedit_resize(t, columns, rows);
}

static void draw(editor_t *e)
{
    surface_t *s = window_surface(e->window);
    char status[FS_PATH_MAX + 64], marked[48];

    layout(e);
    if (e->mode == MODE_OPEN) {
        draw_open(e, s);
    } else {
        /* Das Textfeld füllt das Fenster nur auf ganze Zeichen genau. */
        gfx_fill(s, 0, 0, WIDTH, TEXT_H, C_BACKGROUND);
        gfx_fill(s, 0, 0, -text_x(e, 0), TEXT_H, TEXTEDIT_GUTTER);
        textedit_draw(&e->edit, s, 0, 0, true);
        if (e->panel)
            draw_panel(e, s);
    }

    const int status_y = HEIGHT - STATUS_H + 5;
    gfx_fill(s, 0, HEIGHT - STATUS_H, WIDTH, STATUS_H, C_STATUS);
    if (e->mode == MODE_UNSAVED) {
        ksnprintf(status, sizeof(status),
                  "Ungesicherte Änderungen:  S speichern   V verwerfen   Esc zurück");
        gfx_text(s, 8, status_y, status, C_WARN, true);
    } else if (e->mode == MODE_OPEN) {
        gfx_text(s, 8, status_y,
                 e->message[0] ? e->message
                               : "Namen tippen, anklicken oder Pfeiltasten   Enter öffnen   Esc zurück",
                 e->message[0] && e->warning ? C_WARN : C_STATUS_TXT, false);
    } else {
        int line, column;
        textedit_position(&e->edit, &line, &column);
        ksnprintf(status, sizeof(status), "%s%s   Zeile %d, Spalte %d", e->path,
                  e->edit.modified ? " *" : "", line, column);
        int x = gfx_text(s, 8, status_y, status, C_STATUS_TXT, true);
        const char *hint =
            e->message[0]            ? e->message
            : e->focus == FOCUS_FIND ? "Enter weiter   Umschalt+Enter zurück   Esc fertig"
            : e->focus == FOCUS_WITH ? "Enter ersetzt   Strg+Enter ersetzt alle   Esc fertig"
                                     : "Strg+S speichern   Strg+F suchen   Strg+H ersetzen";
        int count = e->message[0] || e->focus != FOCUS_TEXT ? 0 : marked_characters(&e->edit);
        if (count > 0) {
            ksnprintf(marked, sizeof(marked), "%d Zeichen markiert", count);
            hint = marked;
        }
        int hint_x = WIDTH - 8 - gfx_text_width(hint);
        if (hint_x > x + 16)
            gfx_text(s, hint_x, status_y, hint,
                     e->message[0] && e->warning ? C_WARN : C_STATUS_TXT, false);
    }
    window_invalidate(e->window, 0, 0, WIDTH, HEIGHT);
}

/* --- Eingaben --------------------------------------------------------------------------- */

static void start_open(editor_t *e)
{
    char folder[FS_PATH_MAX];
    fs_parent(e->path, folder);         /* dort, wo die Datei liegt */
    show_folder(e, folder);
}

/* true: Das Fenster soll geschlossen werden. */
static bool key_open(editor_t *e, int key, int mods)
{
    if (key == 27) {
        if (!e->edit.text)
            return true;                /* es war noch gar nichts geöffnet */
        e->mode = MODE_EDIT;
        kfree(e->items);
        e->items = NULL;
        set_message(e, false, "");
    } else if (key == '\n') {
        char path[FS_PATH_MAX];
        if (e->input_len == 0 && e->selected >= 0)
            open_row(e, e->selected);
        else if (e->input_len > 0 && fs_resolve(e->folder, e->input, path))
            open_file(e, path);
        else if (e->input_len > 0)
            set_message(e, true, "Der Pfad ist zu lang");
    } else if (key >= KEY_UP) {
        int page = LIST_ROWS - 1, count = list_count(e), to = e->selected;
        to = key == KEY_UP ? to - 1 : key == KEY_DOWN ? to + 1 : key == KEY_PAGE_UP ? to - page
             : key == KEY_PAGE_DOWN ? to + page : key == KEY_HOME ? 0
             : key == KEY_END ? count - 1 : to;
        if (to != e->selected && count > 0)
            e->selected = to < 0 ? 0 : to >= count ? count - 1 : to;
        reveal(e);
    } else if (key == '\b' && e->input_len == 0 && *e->folder) {
        open_row(e, 0);                 /* eine Ebene höher */
    } else {
        textline_key(e->input, &e->input_len, sizeof(e->input), key, mods, 0);
    }
    return false;
}

/* --- Suchen und Ersetzen ------------------------------------------------------------------ */

/* Zu wenig Speicher oder zu viel Text: Das soll niemand übersehen. */
static void check_refused(editor_t *e)
{
    if (!e->edit.refused)
        return;
    e->edit.refused = false;
    set_message(e, true, "Das ging nicht: zu viel Text oder zu wenig Speicher");
    sound_play(SOUND_ERROR);
}

/* step wie bei textedit_find() */
static find_t find(editor_t *e, int step)
{
    const pattern_t what = pattern(e);
    find_t found = textedit_find(&e->edit, &what, step);
    if (e->find.len == 0)
        set_message(e, false, "");
    else if (found == FIND_NOTHING)
        set_message(e, true, "Nicht gefunden");
    else if (found == FIND_WRAPPED && step)
        set_message(e, false, step > 0 ? "Am Ende angekommen - weiter von vorn"
                                       : "Am Anfang angekommen - weiter von hinten");
    else
        set_message(e, false, "");
    return found;
}

static void set_focus(editor_t *e, focus_t focus)
{
    e->focus = focus;
    e->fresh = focus == FOCUS_FIND ? e->find.len > 0 : focus == FOCUS_WITH && e->with.len > 0;
}

/* Öffnet die Leiste; was markiert ist, wird gleich gesucht. */
static void start_find(editor_t *e, panel_t panel)
{
    const textedit_t *t = &e->edit;
    size_t from, to;
    bool line = textedit_selection(t, &from, &to) && to - from < sizeof(e->find.text);
    for (size_t i = from; i < to && line; i++)
        line = t->text[i] != '\n' && t->text[i] != '\t';
    if (line) {
        memcpy(e->find.text, t->text + from, to - from);
        e->find.len = to - from;
        e->find.text[e->find.len] = '\0';
    }
    e->panel = panel;
    set_focus(e, FOCUS_FIND);
    set_message(e, false, "");
}

static void close_panel(editor_t *e)
{
    e->panel = PANEL_NONE;
    set_focus(e, FOCUS_TEXT);
    set_message(e, false, "");
}

/* Ersetzt die markierte Fundstelle und geht zur nächsten; ist keine markiert, nur das. */
static void replace_one(editor_t *e)
{
    const pattern_t what = pattern(e);
    if (e->find.len == 0) {
        set_message(e, true, "Erst eintragen, was gesucht wird");
        return;
    }
    bool done = textedit_replace(&e->edit, &what, e->with.text, e->with.len);
    if (e->edit.refused) {
        check_refused(e);
        return;
    }
    if (find(e, 0) == FIND_NOTHING && done)
        set_message(e, false, "Ersetzt - das war die letzte Stelle");
    else if (done && !e->message[0])
        set_message(e, false, "Ersetzt");
}

static void replace_all(editor_t *e)
{
    char text[80];
    const pattern_t what = pattern(e);
    if (e->find.len == 0) {
        set_message(e, true, "Erst eintragen, was gesucht wird");
        return;
    }
    int count = textedit_replace_all(&e->edit, &what, e->with.text, e->with.len);
    if (count > 0)
        ksnprintf(text, sizeof(text), "%d %s ersetzt   (Strg+Z nimmt es zurück)", count,
                  count == 1 ? "Stelle" : "Stellen");
    else
        strlcpy(text, "Nicht gefunden", sizeof(text));
    set_message(e, count == 0, text);
    check_refused(e);
}

static void toggle_exact(editor_t *e)
{
    e->exact = !e->exact;
    find(e, 0);
    if (!e->message[0])
        set_message(e, false, e->exact ? "Groß- und Kleinschreibung zählt"
                                       : "Groß- und Kleinschreibung ist egal");
}

/* Eine Taste, während ein Feld der Leiste dran ist. false: Sie gehört nicht dorthin. */
static bool key_field(editor_t *e, int key, int mods)
{
    field_t *f = e->focus == FOCUS_FIND ? &e->find : &e->with;
    if (key == '\t') {
        if (e->panel == PANEL_REPLACE)
            set_focus(e, e->focus == FOCUS_FIND ? FOCUS_WITH : FOCUS_FIND);
        return true;
    }
    if (key == '\n') {
        e->fresh = false;
        if (e->panel == PANEL_REPLACE && (mods & MOD_CTRL))
            replace_all(e);
        else if (e->focus == FOCUS_WITH)
            replace_one(e);
        else
            find(e, mods & MOD_SHIFT ? -1 : 1);
        return true;
    }
    if ((mods & MOD_CTRL) && key == 1) {                /* Strg+A */
        e->fresh = f->len > 0;
        return true;
    }
    const bool cut = (mods & MOD_CTRL) && key == 24, copy = (mods & MOD_CTRL) && key == 3;
    const bool typed = cut || key == '\b' || ((mods & MOD_CTRL) && key == 22) ||
                       (key >= ' ' && key < 0x800 && !(mods & MOD_CTRL));
    if (!copy && !typed)
        return false;
    if (typed && !cut && e->fresh) {
        f->len = 0;
        f->text[0] = '\0';
    }
    textline_key(f->text, &f->len, sizeof(f->text), key, mods, 0);
    if (typed)
        e->fresh = false;
    if (typed && e->focus == FOCUS_FIND)
        find(e, 0);                     /* gleich mitsuchen */
    return true;
}

static void key_edit(editor_t *e, int key, int mods)
{
    const bool ctrl = mods & MOD_CTRL;
    if (key == 27 && e->panel) {
        close_panel(e);
        return;
    }
    if (e->focus != FOCUS_TEXT && key_field(e, key, mods))
        return;
    set_message(e, false, "");
    if (ctrl && key == 6) {                             /* Strg+F */
        start_find(e, e->panel == PANEL_REPLACE ? PANEL_REPLACE : PANEL_FIND);
    } else if (key == KEY_CTRL_H) {
        start_find(e, PANEL_REPLACE);
    } else if (ctrl && key == 7 && e->panel) {          /* Strg+G */
        toggle_exact(e);
    } else if (key == KEY_F3) {
        if (e->find.len == 0)
            start_find(e, PANEL_FIND);
        else
            find(e, mods & MOD_SHIFT ? -1 : 1);
    } else if (ctrl && key == 19) {                     /* Strg+S */
        save_file(e);
    } else if (ctrl && key == 15) {                     /* Strg+O */
        if (e->edit.modified)
            set_message(e, true, "Erst speichern (Strg+S) - es gibt Änderungen");
        else
            start_open(e);
    } else {
        /* Was nicht in ein Feld gehört, gilt dem Text; die Pfeile führen auch dorthin zurück. */
        if (key >= KEY_UP && key <= KEY_DELETE)
            set_focus(e, FOCUS_TEXT);
        textedit_key(&e->edit, key, mods);
        check_refused(e);
    }
}

/* --- Maus und Menü ------------------------------------------------------------------------- */

static void mouse_edit(editor_t *e, const event_t *ev)
{
    if (ev->type == EV_MOUSE_DOWN && ev->y < TEXT_H) {
        set_focus(e, FOCUS_TEXT);
        set_message(e, false, "");
        textedit_press(&e->edit, text_x(e, ev->x), ev->y, (ev->run - 1) % 3 + 1,
                       ev->mods & MOD_SHIFT);
        e->dragging = true;
    } else if (ev->type == EV_MOUSE_MOVE && e->dragging) {
        textedit_drag(&e->edit, text_x(e, ev->x), ev->y);
    }
    e->drag_x = ev->x;
    e->drag_y = ev->y;
}

static void click_panel(editor_t *e, int x, int y)
{
    int hit = PANEL_BUTTONS;
    for (int i = 0; i < (e->panel == PANEL_REPLACE ? PANEL_BUTTONS : P_REPLACE); i++) {
        if (rect_contains(panel_button(e, i), x, y))
            hit = i;
    }
    switch (hit) {
    case P_BACK:    find(e, -1); break;
    case P_NEXT:    find(e, 1); break;
    case P_EXACT:   toggle_exact(e); break;
    case P_CLOSE:   close_panel(e); break;
    case P_REPLACE: replace_one(e); break;
    case P_ALL:     replace_all(e); break;
    default:
        /* Der erste Klick in ein Feld nimmt es ganz, der nächste setzt die Schreibmarke ans Ende. */
        for (focus_t f = FOCUS_FIND; f <= (e->panel == PANEL_REPLACE ? FOCUS_WITH : FOCUS_FIND); f++) {
            if (!rect_contains(field_rect(e, f), x, y))
                continue;
            if (e->focus == f)
                e->fresh = false;
            else
                set_focus(e, f);
        }
    }
}

enum { CMD_FIND = 1, CMD_REPLACE, CMD_SAVE };

static void show_menu(editor_t *e, int x, int y)
{
    menu_item_t items[TEXTEDIT_MENU + 4];
    int n;
    set_focus(e, FOCUS_TEXT);
    set_message(e, false, "");
    textedit_context(&e->edit, text_x(e, x), y);
    n = textedit_menu(&e->edit, items);
    items[n++] = (menu_item_t){ NULL, NULL, 0, false };
    items[n++] = (menu_item_t){ "Suchen", "Strg+F", CMD_FIND, false };
    items[n++] = (menu_item_t){ "Ersetzen", "Strg+H", CMD_REPLACE, false };
    items[n++] = (menu_item_t){ "Speichern", "Strg+S", CMD_SAVE, false };
    window_show_menu(e->window, x, y, items, n);
}

static void menu_command(editor_t *e, int id)
{
    if (e->mode != MODE_EDIT)
        return;
    set_message(e, false, "");
    if (id == CMD_FIND || id == CMD_REPLACE)
        start_find(e, id == CMD_REPLACE ? PANEL_REPLACE : PANEL_FIND);
    else if (id == CMD_SAVE)
        save_file(e);
    else
        textedit_command(&e->edit, id);
    check_refused(e);
}

static void click_open(editor_t *e, int x, int y)
{
    for (int row = e->top; row < list_count(e) && row < e->top + LIST_ROWS; row++) {
        if (rect_contains(list_rect(e, row), x, y)) {
            open_row(e, row);
            return;
        }
    }
}

/*
 * Eine Datei wird über das Fenster gezogen (EV_DRAG) oder darauf losgelassen
 * (EV_DROP). Gibt es hier ungesicherte Änderungen, öffnet sie sich daneben.
 */
static void drag_files(editor_t *e, event_type_t type)
{
    char path[FS_PATH_MAX];
    drag_t *d = type == EV_DRAG ? window_drag(e->window) : window_take_drop(e->window);
    const char *paths = d ? d->paths : "";
    const bool good = d && d->kind == DRAG_FILES && d->count == 1 && fs_next_path(&paths, path) &&
                      !fs_is_folder(path);
    if (type == EV_DRAG)
        window_answer_drag(e->window, !good              ? NULL
                                      : e->edit.modified ? "In neuem Fenster öffnen"
                                                         : "Hier öffnen");
    else if (good && !e->edit.modified)
        open_file(e, path);
    else if (good && !gui_launch_with("editor", path))
        set_message(e, true, "Das Fenster ließ sich nicht öffnen");
    drag_release(d);
}

void editor_app(void *arg)
{
    char *path = arg;                   /* Pfad der Datei (kmalloc) oder NULL */
    editor_t *e = kzalloc(sizeof(*e));
    if (e) {
        textedit_init(&e->edit, COLS, ROWS);
        e->width = textedit_width(&e->edit, true);
        e->height = textedit_height(&e->edit) + STATUS_H;
        e->window = window_create("Editor", WIDTH, HEIGHT);
    }
    if (e && e->window) {
        window_set_icon(e->window, ICON_EDITOR);
        window_set_resizable(e->window, 46 * FONT_W, 10 * LINE_H + STATUS_H);
        window_own_key(e->window, KEY_F3);
        window_accept_drops(e->window);
    }
    if (!e || !e->window) {
        kfree(e);
        kfree(path);
        return;
    }

    start_open(e);
    if (path && *path) {
        open_file(e, path);
        if (e->mode == MODE_OPEN && !fs_is_folder(path))
            strlcpy(e->input, path, sizeof(e->input));  /* ließ sich nicht öffnen: vorbelegen */
        e->input_len = strlen(e->input);
    }
    kfree(path);

    for (bool running = true; running; ) {
        draw(e);

        /* Steht der Zeiger beim Markieren über oder unter dem Text, rollt der von selbst weiter. */
        event_t ev;
        bool beyond = e->dragging && (e->drag_y < 4 || e->drag_y >= TEXT_H - 4);
        if (!window_get_event(e->window, &ev, beyond ? 40 : 0)) {
            textedit_drag(&e->edit, text_x(e, e->drag_x), e->drag_y);
            continue;
        }
        const bool editing = e->mode == MODE_EDIT;
        if (ev.type == EV_MOUSE_UP || ev.type == EV_KEY || ev.type == EV_CLOSE)
            e->dragging = false;
        if (ev.type == EV_RESIZE) {
            if (window_resize(e->window, ev.x, ev.y)) {
                e->width = ev.x;
                e->height = ev.y;
                layout(e);
                if (e->mode == MODE_OPEN)
                    reveal(e);
            }
        } else if (ev.type == EV_CLOSE) {
            if (e->edit.modified && e->mode != MODE_UNSAVED) {
                e->mode = MODE_UNSAVED;
                sound_play(SOUND_NOTIFY);
            } else {
                running = false;
            }
        } else if (ev.type == EV_KEY && e->mode == MODE_UNSAVED) {
            if (ev.key == 's' || ev.key == 'S') {
                e->mode = MODE_EDIT;
                running = !save_file(e);
            } else if (ev.key == 'v' || ev.key == 'V') {
                running = false;
            } else if (ev.key == 27) {
                e->mode = MODE_EDIT;
            }
        } else if (ev.type == EV_KEY && e->mode == MODE_OPEN) {
            running = !key_open(e, ev.key, ev.mods);
        } else if (ev.type == EV_KEY) {
            key_edit(e, ev.key, ev.mods);
        } else if (ev.type == EV_SCROLL && editing) {
            textedit_scroll(&e->edit, -3 * ev.y);
        } else if (ev.type == EV_SCROLL && e->mode == MODE_OPEN) {
            int max = list_count(e) - LIST_ROWS;
            e->top -= ev.y * 3;
            e->top = e->top > max ? max : e->top;
            e->top = e->top < 0 ? 0 : e->top;
        } else if (ev.type == EV_DRAG || ev.type == EV_DROP) {
            drag_files(e, ev.type);
        } else if (ev.type == EV_MOUSE_DOWN && editing && ev.y >= TEXT_H) {
            click_panel(e, ev.x, ev.y);
        } else if ((ev.type == EV_MOUSE_DOWN || ev.type == EV_MOUSE_MOVE) && editing) {
            mouse_edit(e, &ev);
        } else if (ev.type == EV_CONTEXT && editing && ev.y < TEXT_H) {
            show_menu(e, ev.x, ev.y);
        } else if (ev.type == EV_MENU) {
            menu_command(e, ev.key);
        } else if (ev.type == EV_MOUSE_DOWN && e->mode == MODE_OPEN) {
            click_open(e, ev.x, ev.y);
        }
    }

    window_destroy(e->window);
    textedit_free(&e->edit);
    kfree(e->items);
    kfree(e);
}
