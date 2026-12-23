/*
 * Texteditor: bearbeitet eine der eigenen Dateien (siehe fs.h).
 *
 * Alles, was mit dem Text selbst geschieht - Tippen, Markieren, Rückgängig -,
 * macht das Textfeld (textedit.h). Hier geht es um die Datei, das Öffnen, die
 * Statuszeile und das Suchfeld darin.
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
#define C_BACKGROUND RGB(252, 252, 250)
#define C_TEXT       RGB(34, 38, 48)
#define C_STATUS     RGB(44, 52, 70)
#define C_STATUS_TXT RGB(226, 230, 238)
#define C_WARN       RGB(255, 214, 102)
#define C_LINK       RGB(48, 104, 196)
#define C_MUTED      RGB(120, 124, 134)
#define C_SELECTED   RGB(210, 226, 250)
#define C_MARKED     RGB(74, 106, 160)

typedef enum {
    MODE_EDIT,
    MODE_FIND,                          /* wie MODE_EDIT; die Statuszeile ist ein Suchfeld */
    MODE_OPEN,                          /* Dateiname wird abgefragt */
    MODE_UNSAVED,                       /* Schließen trotz ungesicherter Änderungen? */
} edit_mode_t;

typedef struct {
    window_t *window;
    int width, text_height;             /* Fläche des Textfelds in Pixeln */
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

    char find[100];                     /* der gesuchte Text; bleibt für F3 stehen */
    size_t find_len;
    bool find_fresh;                    /* Tippen ersetzt ihn, statt ihn zu verlängern */

    bool dragging;                      /* mit der Maus wird markiert ... */
    int drag_x, drag_y;                 /* ... und hier steht der Zeiger */

    char message[200];
    bool warning;
} editor_t;

#define WIDTH   (e->width)
#define TEXT_H  (e->text_height)
#define HEIGHT  (TEXT_H + STATUS_H)
#define LINE_H  TEXTEDIT_LINE_H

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

/* Die Statuszeile beim Suchen: das Suchfeld, rechts, was dabei herauskam */
static void draw_find(editor_t *e, surface_t *s)
{
    const int y = TEXT_H + 5;
    const char *hint = e->message[0] ? e->message
                                     : "Enter weiter   Umschalt+Enter zurück   Esc fertig";
    int x = gfx_text(s, 8, y, "Suchen: ", C_STATUS_TXT, true);
    int width = gfx_text_width(e->find);
    if (e->find_fresh)
        gfx_fill(s, x, y, width, FONT_H, C_MARKED);
    gfx_text(s, x, y, e->find, C_STATUS_TXT, false);
    gfx_fill(s, x + width + 1, y, 2, FONT_H, C_STATUS_TXT);
    int hint_x = WIDTH - 8 - gfx_text_width(hint);
    if (hint_x > x + width + 16)
        gfx_text(s, hint_x, y, hint, e->warning ? C_WARN : C_STATUS_TXT, false);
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

static void draw(editor_t *e)
{
    surface_t *s = window_surface(e->window);
    char status[FS_PATH_MAX + 64], marked[48];

    if (e->mode == MODE_OPEN) {
        draw_open(e, s);
    } else {
        /* Das Textfeld füllt das Fenster nur auf ganze Zeichen genau. */
        gfx_fill(s, 0, 0, WIDTH, TEXT_H, C_BACKGROUND);
        textedit_draw(&e->edit, s, 0, 0, true);
    }

    gfx_fill(s, 0, TEXT_H, WIDTH, STATUS_H, C_STATUS);
    if (e->mode == MODE_UNSAVED) {
        ksnprintf(status, sizeof(status),
                  "Ungesicherte Änderungen:  S speichern   V verwerfen   Esc zurück");
        gfx_text(s, 8, TEXT_H + 5, status, C_WARN, true);
    } else if (e->mode == MODE_FIND) {
        draw_find(e, s);
    } else if (e->mode == MODE_OPEN) {
        gfx_text(s, 8, TEXT_H + 5,
                 e->message[0] ? e->message
                               : "Namen tippen, anklicken oder Pfeiltasten   Enter öffnen   Esc zurück",
                 e->message[0] && e->warning ? C_WARN : C_STATUS_TXT, false);
    } else {
        int line, column;
        textedit_position(&e->edit, &line, &column);
        ksnprintf(status, sizeof(status), "%s%s   Zeile %d, Spalte %d", e->path,
                  e->edit.modified ? " *" : "", line, column);
        int x = gfx_text(s, 8, TEXT_H + 5, status, C_STATUS_TXT, true);
        const char *hint = e->message[0] ? e->message
                                         : "Strg+S speichern   Strg+O öffnen   Strg+F suchen";
        int count = e->message[0] ? 0 : marked_characters(&e->edit);
        if (count > 0) {
            ksnprintf(marked, sizeof(marked), "%d Zeichen markiert", count);
            hint = marked;
        }
        int hint_x = WIDTH - 8 - gfx_text_width(hint);
        if (hint_x > x + 16)
            gfx_text(s, hint_x, TEXT_H + 5, hint,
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

/* --- Suchen ------------------------------------------------------------------------------- */

/* step wie bei textedit_find() */
static void find(editor_t *e, int step)
{
    find_t found = textedit_find(&e->edit, e->find, e->find_len, step);
    if (e->find_len == 0)
        set_message(e, false, "");
    else if (found == FIND_NOTHING)
        set_message(e, true, "Nicht gefunden");
    else if (found == FIND_WRAPPED && step)
        set_message(e, false, step > 0 ? "Am Ende angekommen - weiter von vorn"
                                       : "Am Anfang angekommen - weiter von hinten");
    else
        set_message(e, false, "");
}

/* Öffnet das Suchfeld; was markiert ist, wird gleich gesucht. */
static void start_find(editor_t *e)
{
    const textedit_t *t = &e->edit;
    size_t from, to;
    bool line = textedit_selection(t, &from, &to) && to - from < sizeof(e->find);
    for (size_t i = from; i < to && line; i++)
        line = t->text[i] != '\n';
    if (line) {
        memcpy(e->find, t->text + from, to - from);
        e->find_len = to - from;
        e->find[e->find_len] = '\0';
    }
    e->find_fresh = e->find_len > 0;
    e->mode = MODE_FIND;
    set_message(e, false, "");
}

/* false: Die Taste gehört nicht zum Suchfeld. */
static bool key_find(editor_t *e, int key, int mods)
{
    if (key == 27) {
        e->mode = MODE_EDIT;
        set_message(e, false, "");
        return true;
    }
    if (key == '\n' || key == KEY_F3) {
        e->find_fresh = false;
        find(e, mods & MOD_SHIFT ? -1 : 1);
        return true;
    }
    bool copy = (mods & MOD_CTRL) && key == 3;
    bool typed = key == '\b' || (key >= ' ' && key < 0x800 && !(mods & MOD_CTRL)) ||
                 ((mods & MOD_CTRL) && (key == 22 || key == 24));
    if (!copy && !typed)
        return false;
    if (typed && e->find_fresh && !((mods & MOD_CTRL) && key == 24)) {
        e->find_len = 0;
        e->find[0] = '\0';
    }
    textline_key(e->find, &e->find_len, sizeof(e->find), key, mods, 0);
    if (typed) {
        e->find_fresh = false;
        find(e, 0);                     /* gleich mitsuchen */
    }
    return true;
}

/* Zu wenig Speicher oder zu viel Text: Das soll niemand übersehen. */
static void check_refused(editor_t *e)
{
    if (!e->edit.refused)
        return;
    e->edit.refused = false;
    set_message(e, true, "Das ging nicht: zu viel Text oder zu wenig Speicher");
    sound_play(SOUND_ERROR);
}

static void key_edit(editor_t *e, int key, int mods)
{
    if (e->mode == MODE_FIND) {
        if (key_find(e, key, mods))
            return;
        e->mode = MODE_EDIT;            /* gilt dem Text: Das Suchen ist beendet */
    }
    set_message(e, false, "");
    if ((mods & MOD_CTRL) && key == 6) {                /* Strg+F */
        start_find(e);
    } else if (key == KEY_F3) {
        if (e->find_len == 0)
            start_find(e);
        else
            find(e, mods & MOD_SHIFT ? -1 : 1);
    } else if ((mods & MOD_CTRL) && key == 19) {        /* Strg+S */
        save_file(e);
    } else if ((mods & MOD_CTRL) && key == 15) {        /* Strg+O */
        if (e->edit.modified)
            set_message(e, true, "Erst speichern (Strg+S) - es gibt Änderungen");
        else
            start_open(e);
    } else {
        textedit_key(&e->edit, key, mods);
        check_refused(e);
    }
}

/* --- Maus und Menü ------------------------------------------------------------------------- */

/* Im Textfeld zählt x ab der ersten Spalte; links davon stehen die Zeilennummern. */
static int text_x(const editor_t *e, int x)
{
    return x - (textedit_width(&e->edit, true) - textedit_width(&e->edit, false));
}

static void mouse_edit(editor_t *e, const event_t *ev)
{
    if (ev->type == EV_MOUSE_DOWN && ev->y < TEXT_H) {
        e->mode = MODE_EDIT;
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

enum { CMD_FIND = 1, CMD_SAVE };

static void show_menu(editor_t *e, int x, int y)
{
    menu_item_t items[TEXTEDIT_MENU + 3];
    int n;
    e->mode = MODE_EDIT;
    set_message(e, false, "");
    textedit_context(&e->edit, text_x(e, x), y);
    n = textedit_menu(&e->edit, items);
    items[n++] = (menu_item_t){ NULL, NULL, 0, false };
    items[n++] = (menu_item_t){ "Suchen", "Strg+F", CMD_FIND, false };
    items[n++] = (menu_item_t){ "Speichern", "Strg+S", CMD_SAVE, false };
    window_show_menu(e->window, x, y, items, n);
}

static void menu_command(editor_t *e, int id)
{
    if (e->mode != MODE_EDIT)
        return;
    set_message(e, false, "");
    if (id == CMD_FIND)
        start_find(e);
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

void editor_app(void *arg)
{
    char *path = arg;                   /* Pfad der Datei (kmalloc) oder NULL */
    editor_t *e = kzalloc(sizeof(*e));
    if (e) {
        textedit_init(&e->edit, COLS, ROWS);
        e->width = textedit_width(&e->edit, true);
        e->text_height = textedit_height(&e->edit);
        e->window = window_create("Editor", WIDTH, HEIGHT);
    }
    if (e && e->window) {
        window_set_icon(e->window, ICON_EDITOR);
        window_set_resizable(e->window, 46 * FONT_W, 10 * LINE_H + STATUS_H);
        window_own_key(e->window, KEY_F3);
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
        const bool editing = e->mode == MODE_EDIT || e->mode == MODE_FIND;
        if (ev.type == EV_MOUSE_UP || ev.type == EV_KEY || ev.type == EV_CLOSE)
            e->dragging = false;
        if (ev.type == EV_RESIZE) {
            /* So viele Spalten und Zeilen, wie in die neue Fläche passen */
            int fixed = textedit_width(&e->edit, true) - e->edit.columns * FONT_W;
            if (window_resize(e->window, ev.x, ev.y)) {
                e->width = ev.x;
                e->text_height = ev.y - STATUS_H;
                textedit_resize(&e->edit, (ev.x - fixed) / FONT_W,
                                (e->text_height - 8) / LINE_H);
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
