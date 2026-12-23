/*
 * Dateien: der Dateimanager. Zeigt einen Ordner oder den Papierkorb als Liste;
 * Öffnen, Anlegen, Umbenennen, Kopieren, Verschieben (auch durch Ziehen mit
 * der Maus), Löschen, Zurückholen - einzeln oder mehreres auf einmal.
 *
 * Markiert wird wie unter Windows: Klick, Strg und Umschalt mit Klick oder
 * Pfeiltasten, oder ein Rahmen mit der Maus. Zwei Dinge sind dabei zu
 * unterscheiden: was markiert ist (marks) und die eine Zeile, von der aus sich
 * die Pfeiltasten bewegen (selected). Meist ist es dieselbe.
 *
 * Gezogen wird mit Hilfe der Oberfläche (window_start_drag() in gui.h), auch
 * innerhalb des Fensters: Was hier losgelassen wird, kommt immer als EV_DROP
 * an, gleich aus welchem Fenster es stammt.
 *
 * Die Liste ist eine Kopie der Dateiverwaltung (fs.h). Ändert ein anderes
 * Programm etwas, fällt das an fs_generation() auf und sie wird neu gelesen.
 */
#include "apps.h"
#include "clipboard.h"
#include "console.h"
#include "font.h"
#include "fs.h"
#include "gui.h"
#include "input.h"
#include "listing.h"
#include "memory.h"
#include "settings.h"
#include "sound.h"
#include "storage.h"
#include "string.h"

#define WIDTH        780
#define HEIGHT       470
#define MIN_W        640
#define MIN_H        300
#define TOOLBAR_H    46
#define PATH_H       34
#define TOP_H        (TOOLBAR_H + PATH_H)
#define SIDEBAR_W    184
#define PLACE_ROW    32          /* Zeilenhöhe in der Seitenleiste */
#define HEADER_H     28
#define ROW_H        28
#define STATUS_H     28
#define SCROLL_W     14
#define TYPE_W       116
#define SIZE_W       92
#define STATE_W      112
#define WIDE_LIST    540         /* ab hier ist Platz für die Spalte "Art" */
#define DRAG_START   6           /* erst ab so vielen Pixeln wird aus einem Klick ein Ziehen */
#define PLACES_MAX   24          /* so viele Ordner kennt die Seitenleiste höchstens */
#define CRUMBS_MAX   12
#define OPEN_MAX     8           /* so viele Dateien öffnen sich höchstens auf einmal */
#define EDGE_MS      60          /* Takt, in dem die Liste beim Ziehen an den Rand rollt */

#define C_BACKGROUND RGB(255, 255, 255)
#define C_PANEL      RGB(244, 246, 250)
#define C_LINE       RGB(216, 221, 230)
#define C_TEXT       RGB(34, 38, 48)
#define C_MUTED      RGB(110, 116, 130)
#define C_DISABLED   RGB(176, 182, 194)
#define C_SELECTED   RGB(204, 224, 252)
#define C_HOVER      RGB(234, 241, 252)
#define C_FOCUS      RGB(130, 168, 222)
#define C_ACCENT     RGB(48, 104, 196)
#define C_ERROR      RGB(188, 44, 44)

typedef enum { MODE_LIST, MODE_RENAME, MODE_CONFIRM } explorer_mode_t;

/* Nummern für Knöpfe, Kontextmenü und Tasten */
enum {
    CMD_NONE, CMD_OPEN, CMD_OPEN_WINDOW, CMD_EDIT, CMD_WALLPAPER, CMD_NEW, CMD_NEW_FOLDER,
    CMD_RENAME, CMD_CUT, CMD_COPY, CMD_PASTE, CMD_DUPLICATE, CMD_TRASH, CMD_PURGE,
    CMD_RESTORE, CMD_EMPTY, CMD_UP, CMD_ALL,
};

/* Was aus einer gedrückten Maustaste in der Liste wird, sobald sich der Zeiger bewegt */
typedef enum { PRESS_NONE, PRESS_DRAG, PRESS_FRAME } press_t;
/* ... und was beim Loslassen geschieht, wenn er sich nicht bewegt hat */
typedef enum { THEN_NOTHING, THEN_ONLY_THIS, THEN_UNMARK } then_t;

typedef struct {
    window_t *window;
    int width, height;
    bool trash;                         /* gezeigt wird der Papierkorb */
    char folder[FS_PATH_MAX];           /* sonst dieser Ordner */
    listed_t *items;                    /* FS_MAX_FILES Plätze */
    int count, trash_count;
    char places[PLACES_MAX][FS_NAME_MAX];       /* Ordner der obersten Ebene, für die Seitenleiste */
    int place_count;
    uint32_t generation;                /* Stand, den die Liste zeigt */
    int selected;                       /* von hier aus bewegen sich die Pfeiltasten; -1: nirgends */
    int anchor;                         /* das andere Ende beim Markieren mit Umschalt */
    bool marks[FS_MAX_FILES];           /* welche Zeilen markiert sind ... */
    int mark_count;                     /* ... und wie viele das sind */
    int top;                            /* erste sichtbare Zeile */
    int hover;                          /* Zeile unter dem Zeiger, -1: keine */
    sort_t sort;
    bool descending;
    bool scrolling;                     /* der Rollbalken wird gezogen */
    press_t press;                      /* die Maustaste ist in der Liste gedrückt */
    then_t then;
    bool dragging;                      /* ... und bewegt: Der Rahmen wird gezogen */
    int press_x, press_y, drag_x, drag_y;
    int frame_y;                        /* wo der Rahmen beginnt, vom Anfang der ganzen Liste aus */
    bool before[FS_MAX_FILES];          /* was vor dem Rahmen schon markiert war (mit Strg) */
    drag_t *over;                       /* Dateien, die gerade über das Fenster gezogen werden ... */
    bool over_copy;                     /* ... mit Strg: Loslassen kopiert */

    explorer_mode_t mode;
    int confirm;                        /* worum es bei der Rückfrage geht: CMD_PURGE, CMD_EMPTY */
    char input[FS_NAME_MAX];            /* neuer Name beim Umbenennen */
    int input_len, cursor;
    int input_marked;                   /* so viele Bytes am Anfang ersetzt das nächste Zeichen */

    char message[200];
    bool warning;
} explorer_t;

static void draw(const explorer_t *e);

static void say(explorer_t *e, bool warning, const char *text)
{
    strlcpy(e->message, text, sizeof(e->message));
    e->warning = warning;
    if (warning)
        sound_play(SOUND_ERROR);
}

static void say_error(explorer_t *e, const char *what, int error)
{
    char text[128];
    ksnprintf(text, sizeof(text), "%s: %s", what, fs_error_text(error));
    say(e, true, text);
}

/* Vor etwas, das bei großen Ordnern dauern kann */
static void say_busy(explorer_t *e, const char *text)
{
    say(e, false, text);
    draw(e);
}

/* --- Liste ------------------------------------------------------------------------- */

static int list_rows(const explorer_t *e)
{
    int rows = (e->height - TOP_H - HEADER_H - STATUS_H) / ROW_H;
    return rows < 1 ? 1 : rows;
}

static void clamp_top(explorer_t *e)
{
    int max = e->count - list_rows(e);
    if (e->top > max)
        e->top = max;
    if (e->top < 0)
        e->top = 0;
}

static void reveal(explorer_t *e)
{
    if (e->selected >= 0 && e->selected < e->top)
        e->top = e->selected;
    if (e->selected >= e->top + list_rows(e))
        e->top = e->selected - list_rows(e) + 1;
    clamp_top(e);
}

/* --- Markieren ----------------------------------------------------------------------- */

static void mark(explorer_t *e, int i, bool on)
{
    if (i < 0 || i >= e->count || e->marks[i] == on)
        return;
    e->marks[i] = on;
    e->mark_count += on ? 1 : -1;
}

static void mark_none(explorer_t *e)
{
    memset(e->marks, 0, sizeof(e->marks));
    e->mark_count = 0;
}

/* Nur diese Zeile (-1: gar nichts) */
static void mark_only(explorer_t *e, int i)
{
    mark_none(e);
    mark(e, i, true);
    e->selected = e->anchor = i;
}

/* Alles vom Anker bis hierher */
static void mark_to(explorer_t *e, int i)
{
    int from = e->anchor < 0 || e->anchor >= e->count ? i : e->anchor;
    mark_none(e);
    for (int k = from < i ? from : i; k <= (from < i ? i : from); k++)
        mark(e, k, true);
    e->anchor = from;
    e->selected = i;
}

static void mark_all(explorer_t *e)
{
    for (int i = 0; i < e->count; i++)
        mark(e, i, true);
}

/* Die erste markierte Zeile ab i, oder -1 */
static int next_marked(const explorer_t *e, int i)
{
    while (i < e->count && !e->marks[i])
        i++;
    return i < e->count ? i : -1;
}

static void select_name(explorer_t *e, const char *name)
{
    int found = -1;
    for (int i = 0; i < e->count; i++) {
        if (strcmp(e->items[i].name, name) == 0)
            found = i;
    }
    mark_only(e, found);
    reveal(e);
}

/*
 * Markiert, was in diesen Pfaden (hinter jedem ein '\n') genannt ist und in
 * der Liste steht; nur der Name zählt.
 */
static void mark_paths(explorer_t *e, const char *paths)
{
    mark_only(e, -1);
    while (*paths) {
        const char *name = paths, *end = paths;
        for (; *end && *end != '\n'; end++) {
            if (*end == '/')
                name = end + 1;
        }
        size_t n = (size_t)(end - name);
        for (int i = 0; i < e->count; i++) {
            if (strlen(e->items[i].name) == n && memcmp(e->items[i].name, name, n) == 0)
                mark(e, i, true);
        }
        paths = *end ? end + 1 : end;
    }
    e->selected = e->anchor = next_marked(e, 0);
    reveal(e);
}

/*
 * Die Pfade von allem, was markiert ist - so, wie es die Zwischenablage will.
 * NULL, wenn nichts markiert ist oder der Speicher nicht reicht. Im Papierkorb
 * sind es die Namen dort.
 */
static char *marked_paths(const explorer_t *e)
{
    char path[FS_PATH_MAX];
    size_t size = 1, n = 0;
    const char *folder = e->trash ? "" : e->folder;
    for (int i = next_marked(e, 0); i >= 0; i = next_marked(e, i + 1))
        size += strlen(folder) + strlen(e->items[i].name) + 2;
    char *paths = e->mark_count > 0 ? kmalloc(size) : NULL;
    if (!paths)
        return NULL;
    for (int i = next_marked(e, 0); i >= 0; i = next_marked(e, i + 1)) {
        if (!fs_join(folder, e->items[i].name, path))
            continue;
        size_t length = strlen(path);
        memcpy(paths + n, path, length);
        n += length;
        paths[n++] = '\n';
    }
    paths[n] = '\0';
    return paths;
}

static void set_title(const explorer_t *e)
{
    window_set_title(e->window, e->trash ? "Papierkorb" : *e->folder ? fs_base_name(e->folder)
                                                                     : "Dateien");
    window_set_icon(e->window, e->trash ? ICON_TRASH : ICON_FOLDER);
}

/*
 * Liest die Liste neu. Was markiert war, bleibt es; ist nichts davon mehr da,
 * trifft es die Zeile, die nachgerückt ist.
 */
static void refresh(explorer_t *e)
{
    char name[FS_NAME_MAX] = "";
    int before = next_marked(e, 0);
    char *marked = marked_paths(e);
    if (e->selected >= 0 && e->selected < e->count)
        strlcpy(name, e->items[e->selected].name, sizeof(name));

    e->generation = fs_generation();
    if (!e->trash && !fs_is_folder(e->folder)) {
        /* Der Ordner ist nicht mehr da: der nächste darüber, den es noch gibt */
        while (!fs_is_folder(e->folder))
            fs_parent(e->folder, e->folder);
        set_title(e);
        before = -1;
        name[0] = '\0';
    }

    /* Für die Seitenleiste zuerst die oberste Ebene - die Ordner stehen darin vorn. */
    int top = list_folder("", false, SORT_NAME, false, e->items, FS_MAX_FILES);
    e->place_count = 0;
    for (int i = 0; i < top && e->items[i].folder && i < PLACES_MAX; i++)
        strlcpy(e->places[e->place_count++], e->items[i].name, FS_NAME_MAX);
    e->trash_count = 0;
    for (int i = 0; i < FS_MAX_FILES; i++)
        e->trash_count += fs_trash_entry(i) != NULL;

    e->count = list_folder(e->trash ? "" : e->folder, e->trash, e->sort, e->descending,
                           e->items, FS_MAX_FILES);
    if (before >= 0)
        mark_paths(e, marked ? marked : "");
    else
        mark_only(e, -1);
    kfree(marked);
    for (int i = 0; i < e->count; i++) {
        if (*name && strcmp(e->items[i].name, name) == 0)
            e->selected = i;
    }
    if (before >= 0 && e->mark_count == 0)
        mark_only(e, before < e->count ? before : e->count - 1);
    e->anchor = e->selected;
    e->hover = -1;
    reveal(e);
}

/* Das eine, was markiert ist; NULL bei nichts oder mehrerem */
static const listed_t *current(const explorer_t *e)
{
    return e->mark_count == 1 ? &e->items[next_marked(e, 0)] : NULL;
}

/* Der ganze Pfad einer Zeile */
static bool path_of(const explorer_t *e, int i, char *out)
{
    out[0] = '\0';
    return i >= 0 && i < e->count && fs_join(e->trash ? "" : e->folder, e->items[i].name, out);
}

static void show_place(explorer_t *e, bool trash, const char *folder)
{
    char path[FS_PATH_MAX];
    strlcpy(path, folder, sizeof(path));        /* folder kann aus e selbst stammen */
    e->trash = trash;
    strlcpy(e->folder, path, sizeof(e->folder));
    mark_only(e, -1);
    e->top = 0;
    e->mode = MODE_LIST;
    say(e, false, "");
    refresh(e);
    set_title(e);
}

/* Eine Ebene höher; markiert ist dort der Ordner, aus dem man kommt. */
static void go_up(explorer_t *e)
{
    char from[FS_NAME_MAX], parent[FS_PATH_MAX];
    if (e->trash || !*e->folder)
        return;
    strlcpy(from, fs_base_name(e->folder), sizeof(from));
    fs_parent(e->folder, parent);
    show_place(e, false, parent);
    select_name(e, from);
}

/* --- Lage der Teile ------------------------------------------------------------------ */

typedef struct {
    const char *label;
    int command;
} tool_t;

static const tool_t own_tools[] = {
    { "Neuer Ordner", CMD_NEW_FOLDER }, { "Neue Datei", CMD_NEW }, { "Öffnen", CMD_OPEN },
    { "Umbenennen", CMD_RENAME }, { "Löschen", CMD_TRASH }, { NULL, 0 },
};
static const tool_t trash_tools[] = {
    { "Zurückholen", CMD_RESTORE }, { "Endgültig löschen", CMD_PURGE },
    { "Papierkorb leeren", CMD_EMPTY }, { NULL, 0 },
};

static const tool_t *tools(const explorer_t *e)
{
    return e->trash ? trash_tools : own_tools;
}

static rect_t tool_rect(const explorer_t *e, int i)
{
    int x = 10;
    for (int k = 0; k < i; k++)
        x += ui_text_width(tools(e)[k].label, false) + 24 + 6;
    return rect_make(x, 8, ui_text_width(tools(e)[i].label, false) + 24, TOOLBAR_H - 16);
}

static bool possible(const explorer_t *e, int command)
{
    if (command == CMD_NEW || command == CMD_NEW_FOLDER)
        return !e->trash;
    if (command == CMD_EMPTY)
        return e->trash_count > 0;
    if (command == CMD_PASTE)
        return !e->trash && clipboard_has_files();
    if (command == CMD_UP)
        return !e->trash && *e->folder;
    if (command == CMD_ALL)
        return e->count > 0;
    /* Diese gelten einem Einzelnen, alles andere geht auch mit mehreren. */
    if (command == CMD_RENAME || command == CMD_EDIT || command == CMD_OPEN_WINDOW ||
        command == CMD_WALLPAPER)
        return e->mark_count == 1;
    return e->mark_count > 0;
}

static rect_t up_rect(void)
{
    return rect_make(8, TOOLBAR_H + 4, 72, PATH_H - 8);
}

/*
 * Der Pfad als Reihe von Knöpfen, vom obersten Ordner bis zum gezeigten. Passt
 * nicht alles hin, fehlen Ordner am Anfang; "..." führt zum letzten davon.
 */
typedef struct {
    rect_t rect;
    size_t length;                      /* so viele Bytes von e->folder sind sein Pfad */
    char label[FS_NAME_MAX];
} crumb_t;

static int crumbs(const explorer_t *e, crumb_t out[CRUMBS_MAX])
{
    int left = up_rect().x + up_rect().w + 10, room = e->width - 12 - left, n = 0;
    size_t end = strlen(e->folder);
    for (bool more = true; more; ) {
        size_t start = end;
        crumb_t *c = &out[n];
        while (start > 0 && e->folder[start - 1] != '/')
            start--;
        c->length = end;
        if (end == 0) {
            strlcpy(c->label, "Eigene Dateien", sizeof(c->label));
        } else {
            memcpy(c->label, e->folder + start, end - start);
            c->label[end - start] = '\0';
        }
        int width = ui_text_width(c->label, false) + 16;
        width = width > 240 ? 240 : width;
        more = end > 0;
        if (n > 0 && (width + (more ? 54 : 0) > room || n == CRUMBS_MAX - 1)) {
            strlcpy(c->label, "...", sizeof(c->label));
            width = 34;
            more = false;
        }
        c->rect = rect_make(0, TOOLBAR_H + 4, width, PATH_H - 8);
        room -= width + 14;
        n++;
        end = start > 0 ? start - 1 : 0;
    }
    /* Gesammelt wurde von hinten nach vorn. */
    for (int i = 0, k = n - 1; i < k; i++, k--) {
        crumb_t swap = out[i];
        out[i] = out[k];
        out[k] = swap;
    }
    for (int i = 0; i < n; i++) {
        out[i].rect.x = left;
        left += out[i].rect.w + 14;
    }
    return n;
}

/* Seitenleiste: 0 sind die eigenen Dateien, dann ihre Ordner; ganz unten der Papierkorb. */
static rect_t trash_rect(const explorer_t *e)
{
    return rect_make(6, e->height - STATUS_H - PLACE_ROW - 6, SIDEBAR_W - 12, PLACE_ROW - 2);
}

static rect_t place_rect(int i)
{
    int indent = i > 0 ? 14 : 0;
    return rect_make(6 + indent, TOP_H + 8 + i * PLACE_ROW, SIDEBAR_W - 12 - indent, PLACE_ROW - 2);
}

static int places_shown(const explorer_t *e)
{
    int fit = (trash_rect(e).y - 6 - place_rect(0).y) / PLACE_ROW;
    return e->place_count + 1 < fit ? e->place_count + 1 : fit < 1 ? 1 : fit;
}

/* Der Bereich der Zeilen, ohne Rollbalken */
static rect_t list_rect(const explorer_t *e)
{
    int y = TOP_H + HEADER_H;
    return rect_make(SIDEBAR_W, y, e->width - SIDEBAR_W - SCROLL_W, e->height - STATUS_H - y);
}

static rect_t row_rect(const explorer_t *e, int i)
{
    rect_t l = list_rect(e);
    return rect_make(l.x, l.y + (i - e->top) * ROW_H, l.w, ROW_H);
}

static int row_at(const explorer_t *e, int x, int y)
{
    rect_t l = list_rect(e);
    if (!rect_contains(l, x, y))
        return -1;
    int i = e->top + (y - l.y) / ROW_H;
    return i < e->count ? i : -1;
}

/* Im schmalen Fenster fehlt die Spalte "Art" zugunsten der Namen - das Symbol
 * davor sagt dasselbe. Im Papierkorb ist wichtiger, woher etwas kam. */
static bool shows_type(const explorer_t *e)
{
    return !e->trash && list_rect(e).w >= WIDE_LIST;
}

/* Die letzte Spalte: der Stand der Sicherung, im Papierkorb die Herkunft */
static int state_width(const explorer_t *e)
{
    return !e->trash ? STATE_W : list_rect(e).w / 3;
}

/* Spalten: Name füllt, was die anderen übrig lassen. */
static int column_x(const explorer_t *e, sort_t column)
{
    rect_t l = list_rect(e);
    int size = l.x + l.w - state_width(e) - SIZE_W;
    return column == SORT_NAME                  ? l.x + 12
         : column == SORT_TYPE && shows_type(e) ? size - TYPE_W : size;
}

static rect_t scrollbar_rect(const explorer_t *e)
{
    rect_t l = list_rect(e);
    return rect_make(l.x + l.w, l.y, SCROLL_W, l.h);
}

static rect_t thumb_rect(const explorer_t *e)
{
    rect_t bar = scrollbar_rect(e);
    int rows = list_rows(e), max = e->count - rows;
    if (max <= 0)
        return rect_make(0, 0, 0, 0);
    int h = bar.h * rows / e->count;
    h = h < 24 ? 24 : h;
    return rect_make(bar.x + 3, bar.y + (bar.h - h) * e->top / max, bar.w - 6, h);
}

static rect_t confirm_rect(const explorer_t *e)
{
    return rect_make((e->width - 460) / 2, (e->height - 132) / 2, 460, 132);
}

static rect_t confirm_button(const explorer_t *e, bool yes)
{
    rect_t c = confirm_rect(e);
    return rect_make(c.x + c.w - (yes ? 268 : 124), c.y + c.h - 46, yes ? 134 : 108, 30);
}

/* --- Zeichnen ------------------------------------------------------------------------ */

/* Text in begrenzter Breite; was nicht passt, endet mit "...". */
static void clipped(surface_t *s, int x, int y, int width, const char *text, color_t color)
{
    char shorter[160];
    if (width <= 0)
        return;
    if (ui_text_width(text, false) > width) {
        strlcpy(shorter, text, sizeof(shorter) - 3);
        size_t n = strlen(shorter);
        do {
            while (n > 0 && (shorter[--n] & 0xC0) == 0x80)
                ;                       /* Umlaute ganz oder gar nicht */
            memcpy(shorter + n, "...", 4);
        } while (n > 0 && ui_text_width(shorter, false) > width);
        text = shorter;
    }
    gfx_set_clip(s, rect_make(x, y - 2, width, FONT_H + 4));
    ui_text(s, x, y, text, color, false);
    gfx_reset_clip(s);
}

/* Wohin kommt etwas, das hier losgelassen wird? where umreißt das Ziel. */
typedef enum { DROP_NONE, DROP_FOLDER, DROP_TRASH } drop_t;

static drop_t drop_at(const explorer_t *e, const drag_t *d, int x, int y, char *folder,
                      rect_t *where)
{
    char path[FS_PATH_MAX], parent[FS_PATH_MAX];
    const rect_t list = list_rect(e);
    const bool in_list = rect_contains(list, x, y);
    bool found = false;

    if (e->mode != MODE_LIST)
        return DROP_NONE;
    if (rect_contains(trash_rect(e), x, y) || (e->trash && in_list)) {
        *where = in_list ? list : trash_rect(e);
        return d->kind == DRAG_FILES ? DROP_TRASH : DROP_NONE;
    }
    for (int i = 0; i < places_shown(e); i++) {
        if (rect_contains(place_rect(i), x, y)) {
            strlcpy(folder, i ? e->places[i - 1] : "", FS_PATH_MAX);
            *where = place_rect(i);
            found = true;
        }
    }
    crumb_t steps[CRUMBS_MAX];
    int n = e->trash ? 0 : crumbs(e, steps);
    for (int i = 0; i < n; i++) {
        if (rect_contains(steps[i].rect, x, y)) {
            strlcpy(folder, e->folder, steps[i].length + 1);
            *where = steps[i].rect;
            found = true;
        }
    }
    if (in_list) {                      /* auf einen Ordner darin - oder in den gezeigten */
        int row = row_at(e, x, y);
        found = row >= 0 && e->items[row].folder && fs_join(e->folder, e->items[row].name, folder);
        *where = found ? row_rect(e, row) : list;
        if (!found)
            strlcpy(folder, e->folder, FS_PATH_MAX);
        found = true;
    }
    if (!found || d->kind != DRAG_FILES)
        return found ? DROP_FOLDER : DROP_NONE;

    /* Dorthin, wo es schon liegt, und in sich selbst hinein geht nicht. */
    bool there = true;
    for (const char *paths = d->paths; fs_next_path(&paths, path); ) {
        if (strcmp(folder, path) == 0 || fs_inside(folder, path))
            return DROP_NONE;
        fs_parent(path, parent);
        there = there && strcmp(folder, parent) == 0;
    }
    return there ? DROP_NONE : DROP_FOLDER;
}

static void draw_toolbar(const explorer_t *e, surface_t *s)
{
    gfx_fill(s, 0, 0, e->width, TOOLBAR_H, C_PANEL);
    gfx_fill(s, 0, TOOLBAR_H - 1, e->width, 1, C_LINE);
    for (int i = 0; tools(e)[i].label; i++) {
        rect_t r = tool_rect(e, i);
        bool on = possible(e, tools(e)[i].command);
        gfx_fill(s, r.x, r.y, r.w, r.h, on ? C_BACKGROUND : C_PANEL);
        gfx_frame(s, r.x, r.y, r.w, r.h, on ? RGB(186, 196, 214) : C_LINE);
        ui_text(s, r.x + 12, r.y + (r.h - FONT_H) / 2, tools(e)[i].label,
                on ? C_TEXT : C_DISABLED, false);
    }
}

static void draw_path(const explorer_t *e, surface_t *s)
{
    rect_t up = up_rect();
    color_t ink = possible(e, CMD_UP) ? C_TEXT : C_DISABLED;
    int y = TOOLBAR_H + (PATH_H - FONT_H) / 2;
    gfx_fill(s, 0, TOOLBAR_H, e->width, PATH_H, C_BACKGROUND);
    gfx_fill(s, 0, TOOLBAR_H + PATH_H - 1, e->width, 1, C_LINE);

    /* Pfeil nach oben */
    for (int k = 0; k < 6; k++)
        gfx_fill(s, up.x + 12 - k, up.y + 7 + k, 2 * k + 1, 1, ink);
    gfx_fill(s, up.x + 11, up.y + 13, 3, 6, ink);
    ui_text(s, up.x + 26, y, "Hoch", ink, false);
    gfx_fill(s, up.x + up.w + 3, up.y + 2, 1, up.h - 4, C_LINE);

    if (e->trash) {
        ui_text(s, up.x + up.w + 18, y, "Papierkorb", C_TEXT, false);
        return;
    }
    crumb_t path[CRUMBS_MAX];
    int n = crumbs(e, path);
    for (int i = 0; i < n; i++) {
        rect_t r = path[i].rect;
        clipped(s, r.x + 8, y, r.w - 14, path[i].label, i == n - 1 ? C_TEXT : C_ACCENT);
        for (int k = 0; i < n - 1 && k < 4; k++) {      /* kleiner Pfeil zum nächsten */
            gfx_fill(s, r.x + r.w + 4 + k, r.y + r.h / 2 - 3 + k, 2, 1, C_MUTED);
            gfx_fill(s, r.x + r.w + 4 + k, r.y + r.h / 2 + 3 - k, 2, 1, C_MUTED);
        }
    }
}

static void draw_place(const explorer_t *e, surface_t *s, rect_t r, const char *label, icon_t icon,
                       bool here)
{
    (void)e;
    if (here)
        gfx_fill(s, r.x, r.y, r.w, r.h, C_SELECTED);
    icon_draw(s, r.x + 6, r.y + 5, 20, icon);
    clipped(s, r.x + 33, r.y + (r.h - FONT_H) / 2, r.w - 38, label, C_TEXT);
}

static void draw_sidebar(const explorer_t *e, surface_t *s)
{
    gfx_fill(s, 0, TOP_H, SIDEBAR_W, e->height - TOP_H - STATUS_H, C_PANEL);
    gfx_fill(s, SIDEBAR_W - 1, TOP_H, 1, e->height - TOP_H - STATUS_H, C_LINE);
    for (int i = 0; i < places_shown(e); i++) {
        const char *name = i ? e->places[i - 1] : "";
        /* Hervorgehoben ist auch der oberste Ordner über dem, der gerade gezeigt wird. */
        bool here = !e->trash && (strcmp(e->folder, name) == 0 ||
                                  (i > 0 && fs_inside(e->folder, name)));
        draw_place(e, s, place_rect(i), i ? name : "Eigene Dateien", ICON_FOLDER, here);
    }

    rect_t r = trash_rect(e);
    char number[12];
    draw_place(e, s, r, "Papierkorb", e->trash_count ? ICON_TRASH_FULL : ICON_TRASH, e->trash);
    ksnprintf(number, sizeof(number), "%d", e->trash_count);
    if (e->trash_count)
        ui_text(s, r.x + r.w - 8 - ui_text_width(number, false), r.y + (r.h - FONT_H) / 2, number,
                C_MUTED, false);
}

static void draw_header(const explorer_t *e, surface_t *s)
{
    static const char *const labels[] = { "Name", "Art", "Größe" };
    rect_t l = list_rect(e);
    int y = TOP_H + 6;
    gfx_fill(s, l.x, TOP_H, e->width - l.x, HEADER_H, C_BACKGROUND);
    gfx_fill(s, l.x, TOP_H + HEADER_H - 1, e->width - l.x, 1, C_LINE);
    for (int i = SORT_NAME; i <= SORT_SIZE; i++) {
        if (i == SORT_TYPE && !shows_type(e))
            continue;
        int x = column_x(e, (sort_t)i) + (i == SORT_NAME ? 28 : 0);
        ui_text(s, x, y, labels[i], C_MUTED, false);
        if (e->sort == (sort_t)i) {     /* kleiner Pfeil: Richtung der Sortierung */
            int ax = x + ui_text_width(labels[i], false) + 8;
            for (int k = 0; k < 4; k++)
                gfx_fill(s, ax + (e->descending ? k : 3 - k), y + 6 + k,
                         e->descending ? 7 - 2 * k : 1 + 2 * k, 1, C_ACCENT);
        }
    }
    ui_text(s, l.x + l.w - state_width(e) + 6, y, e->trash ? "Herkunft" : "Stand", C_MUTED, false);
}

static rect_t input_rect(const explorer_t *e)
{
    rect_t r = row_rect(e, e->selected);
    return rect_make(r.x + 36, r.y + 2, column_x(e, SORT_TYPE) - r.x - 46, ROW_H - 4);
}

static void draw_input(const explorer_t *e, surface_t *s)
{
    rect_t r = input_rect(e);
    char before[FS_NAME_MAX];
    strlcpy(before, e->input, sizeof(before));
    before[e->cursor] = '\0';
    int caret = ui_text_width(before, false);
    int shift = caret > r.w - 12 ? caret - (r.w - 12) : 0;      /* langer Name: mitwandern */

    gfx_fill(s, r.x, r.y, r.w, r.h, C_BACKGROUND);
    gfx_frame(s, r.x, r.y, r.w, r.h, C_ACCENT);
    gfx_set_clip(s, rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2));
    if (e->input_marked > 0) {
        before[0] = '\0';
        strlcpy(before, e->input, (size_t)e->input_marked + 1);
        gfx_fill(s, r.x + 4 - shift, r.y + 4, ui_text_width(before, false), r.h - 8, C_SELECTED);
    }
    ui_text(s, r.x + 4 - shift, r.y + (r.h - FONT_H) / 2, e->input, C_TEXT, false);
    gfx_fill(s, r.x + 4 - shift + caret, r.y + 4, 1, r.h - 8, C_TEXT);
    gfx_reset_clip(s);
}

/* Ausgeschnitten und noch nicht eingefügt? */
static bool is_cut(const explorer_t *e, const listed_t *item)
{
    char path[FS_PATH_MAX];
    return !e->trash && fs_join(e->folder, item->name, path) && clipboard_is_cut(path);
}

static void draw_list(const explorer_t *e, surface_t *s)
{
    rect_t l = list_rect(e);
    gfx_fill(s, l.x, l.y, l.w + SCROLL_W, l.h, C_BACKGROUND);

    for (int i = e->top; i < e->count && i < e->top + list_rows(e) + 1; i++) {
        const listed_t *item = &e->items[i];
        rect_t r = row_rect(e, i);
        int y = r.y + (ROW_H - FONT_H) / 2, state_x = r.x + r.w - state_width(e) + 6;
        char size[24], path[FS_PATH_MAX];
        if (r.y + r.h > l.y + l.h)
            break;
        if (e->marks[i] || i == e->hover)
            gfx_fill(s, r.x + 4, r.y, r.w - 8, r.h, e->marks[i] ? C_SELECTED : C_HOVER);
        /* Wo die Pfeiltasten stehen, ist nur wichtig, wenn das nicht ohnehin zu sehen ist. */
        if (i == e->selected && (e->mark_count != 1 || !e->marks[i]))
            gfx_frame(s, r.x + 4, r.y, r.w - 8, r.h, C_FOCUS);
        icon_draw(s, r.x + 12, r.y + 4, 20, item->type->icon);
        if (!(e->mode == MODE_RENAME && i == e->selected))
            clipped(s, r.x + 40, y, column_x(e, SORT_TYPE) - r.x - 52, item->name,
                    is_cut(e, item) ? C_DISABLED : C_TEXT);
        if (shows_type(e))
            ui_text(s, column_x(e, SORT_TYPE), y, item->type->label, C_MUTED, false);
        if (!(e->trash && item->folder)) {
            format_listed_size(item, size, sizeof(size));
            ui_text(s, column_x(e, SORT_SIZE), y, size, C_MUTED, false);
        }
        if (e->trash) {
            char parent[FS_PATH_MAX];
            fs_trash_origin(item->index, path);
            fs_parent(path, parent);
            clipped(s, state_x, y, state_width(e) - 14, !*path    ? "unbekannt"
                                                        : *parent ? parent : "Eigene Dateien",
                    C_MUTED);
            continue;
        }
        ui_text(s, state_x, y,
                item->builtin ? "mitgeliefert" : item->saved ? "gesichert" : "nicht gesichert",
                item->saved || item->builtin ? C_MUTED : C_ERROR, false);
    }
    if (e->count == 0) {
        const char *text = e->trash     ? "Der Papierkorb ist leer."
                           : *e->folder ? "Dieser Ordner ist leer."
                                        : "Hier ist noch nichts - \"Neue Datei\" legt eine an.";
        ui_text(s, l.x + (l.w - ui_text_width(text, false)) / 2, l.y + 48, text, C_MUTED, false);
    }

    rect_t thumb = thumb_rect(e);
    if (!rect_empty(thumb)) {
        rect_t bar = scrollbar_rect(e);
        gfx_fill(s, bar.x, bar.y, bar.w, bar.h, C_PANEL);
        gfx_fill(s, thumb.x, thumb.y, thumb.w, thumb.h, RGB(178, 188, 206));
    }
    if (e->mode == MODE_RENAME)
        draw_input(e, s);
}

static void draw_status(const explorer_t *e, surface_t *s)
{
    int y = e->height - STATUS_H;
    char text[240], size[24];
    gfx_fill(s, 0, y, e->width, STATUS_H, C_PANEL);
    gfx_fill(s, 0, y, e->width, 1, C_LINE);

    /* Sind mehrere markiert, geht es um sie, sonst um alle. */
    size_t total = 0;
    const bool marked = e->mark_count > 1;
    int folders = 0, all = marked ? e->mark_count : e->count;
    for (int i = 0; i < e->count; i++) {
        if (marked && !e->marks[i])
            continue;
        folders += e->items[i].folder;
        total += e->items[i].folder ? 0 : e->items[i].size;
    }
    format_file_size(total, size, sizeof(size));
    if (e->message[0]) {
        strlcpy(text, e->message, sizeof(text));
    } else {
        int n = 0, unseen = marked ? 0 : fs_unseen(e->trash ? "" : e->folder, e->trash);
        text[0] = '\0';
        if (marked)
            n = ksnprintf(text, sizeof(text), "%d von %d markiert: ", all, e->count);
        if (folders)
            n += ksnprintf(text + n, sizeof(text) - (size_t)n, "%d Ordner%s", folders,
                           folders < all ? ", " : "");
        if (folders < all || !all)
            n += ksnprintf(text + n, sizeof(text) - (size_t)n, "%d %s, %s", all - folders,
                           all - folders == 1 ? "Datei" : "Dateien", size);
        if (unseen)
            ksnprintf(text + n, sizeof(text) - (size_t)n, "   (%d weitere nicht darstellbar)",
                      unseen);
    }

    bool internal;
    const char *home = storage_home_name(&internal) ? internal ? "Sicherung: interne Platte"
                                                               : "Sicherung: USB-Stick"
                                                    : "kein Datenträger zum Sichern";
    int home_x = e->width - 24 - ui_text_width(home, false);
    clipped(s, 12, y + 6, home_x - 28, text, e->message[0] && e->warning ? C_ERROR : C_TEXT);
    ui_text(s, home_x, y + 6, home, C_MUTED, false);
}

static void draw_confirm(const explorer_t *e, surface_t *s)
{
    rect_t c = confirm_rect(e);
    char text[FS_NAME_MAX + 80];
    const listed_t *item = current(e);
    bool folders = false;
    for (int i = next_marked(e, 0); i >= 0; i = next_marked(e, i + 1))
        folders = folders || e->items[i].folder;
    if (e->confirm == CMD_EMPTY)
        strlcpy(text, "Alles im Papierkorb endgültig löschen?", sizeof(text));
    else if (e->mark_count > 1)
        ksnprintf(text, sizeof(text), "%d Einträge%s endgültig löschen?", e->mark_count,
                  folders ? " mit allem in den Ordnern" : "");
    else
        ksnprintf(text, sizeof(text), item && item->folder
                      ? "\"%s\" mit allem darin endgültig löschen?" : "\"%s\" endgültig löschen?",
                  item ? item->name : "");
    gfx_darken(s, 0, 0, e->width, e->height, 25);
    gfx_fill(s, c.x, c.y, c.w, c.h, C_BACKGROUND);
    gfx_frame(s, c.x, c.y, c.w, c.h, C_ACCENT);
    clipped(s, c.x + 20, c.y + 22, c.w - 40, text, C_TEXT);
    ui_text(s, c.x + 20, c.y + 46, "Das lässt sich nicht rückgängig machen.", C_MUTED, false);
    ui_button(s, confirm_button(e, true), "Löschen (J)", true);
    ui_button(s, confirm_button(e, false), "Zurück (N)", false);
}

/* Umrandet, wohin das kommt, was gerade über dem Fenster schwebt. */
static void draw_target(const explorer_t *e, surface_t *s)
{
    char folder[FS_PATH_MAX];
    rect_t r;
    if (drop_at(e, e->over, e->drag_x, e->drag_y, folder, &r) == DROP_NONE)
        return;
    gfx_frame(s, r.x, r.y, r.w, r.h, C_ACCENT);
    gfx_frame(s, r.x + 1, r.y + 1, r.w - 2, r.h - 2, C_ACCENT);
}

/* Der Rahmen, mit dem markiert wird; was davon weggerollt ist, bleibt unsichtbar. */
static void draw_frame(const explorer_t *e, surface_t *s)
{
    rect_t l = list_rect(e);
    int y0 = l.y + e->frame_y - e->top * ROW_H, x0 = e->press_x;
    int x1 = e->drag_x, y1 = e->drag_y;
    rect_t r = rect_make(x0 < x1 ? x0 : x1, y0 < y1 ? y0 : y1, (x0 < x1 ? x1 - x0 : x0 - x1) + 1,
                         (y0 < y1 ? y1 - y0 : y0 - y1) + 1);
    gfx_set_clip(s, l);
    gfx_fill_alpha(s, r.x, r.y, r.w, r.h, C_ACCENT, 40);
    gfx_frame(s, r.x, r.y, r.w, r.h, C_ACCENT);
    gfx_reset_clip(s);
}

static void draw(const explorer_t *e)
{
    surface_t *s = window_surface(e->window);
    draw_toolbar(e, s);
    draw_path(e, s);
    draw_sidebar(e, s);
    draw_header(e, s);
    draw_list(e, s);
    draw_status(e, s);
    if (e->over)
        draw_target(e, s);
    if (e->dragging)
        draw_frame(e, s);
    if (e->mode == MODE_CONFIRM)
        draw_confirm(e, s);
    window_invalidate(e->window, 0, 0, e->width, e->height);
}

/* --- Umbenennen ------------------------------------------------------------------------ */

static void start_rename(explorer_t *e)
{
    const listed_t *item = current(e);
    if (!item || e->trash)
        return;
    strlcpy(e->input, item->name, sizeof(e->input));
    e->input_len = (int)strlen(e->input);
    /* Markiert ist der Name ohne Endung: Lostippen ersetzt ihn. */
    e->input_marked = e->input_len;
    for (int i = e->input_len - 1; i > 0 && !item->folder; i--) {
        if (e->input[i] == '.') {
            e->input_marked = i;
            break;
        }
    }
    e->cursor = e->input_marked;
    e->selected = next_marked(e, 0);
    e->mode = MODE_RENAME;
    reveal(e);
    say(e, false, "Neuen Namen tippen, dann Enter   (Esc: abbrechen)");
}

/* false: Der Name geht nicht, das Eingabefeld bleibt offen. */
static bool finish_rename(explorer_t *e)
{
    const listed_t *item = current(e);
    char from[FS_PATH_MAX], to[FS_PATH_MAX];
    if (e->mode != MODE_RENAME)
        return true;
    /* Leerzeichen am Rand sieht niemand - und unter Windows machen sie nur Ärger. */
    while (e->input_len > 0 && e->input[e->input_len - 1] == ' ')
        e->input[--e->input_len] = '\0';
    while (e->input[0] == ' ')
        memmove(e->input, e->input + 1, (size_t)e->input_len--);
    e->input_marked = 0;
    e->cursor = e->cursor > e->input_len ? e->input_len : e->cursor;
    if (!item || strcmp(item->name, e->input) == 0) {
        e->mode = MODE_LIST;
        say(e, false, "");
        return true;
    }
    path_of(e, e->selected, from);
    bool slash = false;                 /* er wäre ein Pfad und kein Name */
    for (const char *p = e->input; *p; p++)
        slash = slash || *p == '/';
    int err = slash ? FS_ERR_NAME : !fs_join(e->folder, e->input, to) ? FS_ERR_LONG
                                                                      : fs_move(from, to);
    if (err != FS_OK) {
        if (err == FS_ERR_NAME)
            say(e, true, "Der Name geht nicht: ohne / \\ : * ? \" < > | und ohne Punkt am Rand");
        else
            say_error(e, "Umbenennen geht nicht", err);
        return false;
    }
    e->mode = MODE_LIST;
    say(e, false, "");
    refresh(e);
    select_name(e, e->input);
    return true;
}

static bool continuation(char c)
{
    return ((uint8_t)c & 0xC0) == 0x80;
}

/* Nimmt die Bytes von from bis to heraus. */
static void cut(explorer_t *e, int from, int to)
{
    memmove(e->input + from, e->input + to, (size_t)(e->input_len - to) + 1);
    e->input_len -= to - from;
    e->cursor = from;
}

/* Fügt etwas an der Schreibmarke ein, sofern es noch hineinpasst. */
static void insert(explorer_t *e, const char *bytes, int n)
{
    if (e->input_marked > 0)
        cut(e, 0, e->input_marked);
    if (e->input_len + n < (int)sizeof(e->input)) {
        memmove(e->input + e->cursor + n, e->input + e->cursor,
                (size_t)(e->input_len - e->cursor) + 1);
        memcpy(e->input + e->cursor, bytes, (size_t)n);
        e->input_len += n;
        e->cursor += n;
    }
}

/* Strg+A, C, V und X im Namen; Kopieren nimmt das Markierte oder den ganzen Namen. */
static void rename_clipboard(explorer_t *e, int key)
{
    char text[FS_NAME_MAX];
    if (key == 1) {
        e->input_marked = e->cursor = e->input_len;
    } else if (key == 3 || key == 24) {
        int n = e->input_marked > 0 ? e->input_marked : e->input_len;
        if (n > 0 && clipboard_set_text(e->input, (size_t)n) && key == 24) {
            cut(e, 0, n);
            e->input_marked = 0;
        }
    } else if (key == 22) {
        size_t n = clipboard_line(text, sizeof(text));
        if (n > 0) {
            insert(e, text, (int)n);
            e->input_marked = 0;
        }
    }
}

static void rename_key(explorer_t *e, int key, int mods)
{
    if (key == '\n') {
        finish_rename(e);
        return;
    }
    if (key == 27) {
        e->mode = MODE_LIST;
        say(e, false, "");
        return;
    }

    if ((mods & MOD_CTRL) && key < ' ' && key != '\b') {
        rename_clipboard(e, key);
        return;
    }

    int left = e->cursor, right = e->cursor;    /* Nachbarn der Schreibmarke */
    if (left > 0)
        do left--; while (left > 0 && continuation(e->input[left]));
    if (right < e->input_len)
        do right++; while (continuation(e->input[right]));

    if (key == '\b' || key == KEY_DELETE) {
        if (e->input_marked > 0)
            cut(e, 0, e->input_marked);
        else if (key == '\b')
            cut(e, left, e->cursor);
        else
            cut(e, e->cursor, right);
    } else if (key == KEY_LEFT) {
        e->cursor = e->input_marked > 0 ? 0 : left;
    } else if (key == KEY_RIGHT) {
        e->cursor = e->input_marked > 0 ? e->input_marked : right;
    } else if (key == KEY_HOME) {
        e->cursor = 0;
    } else if (key == KEY_END) {
        e->cursor = e->input_len;
    } else if (key >= ' ' && key < 0x800 && key != 127 && !(mods & MOD_CTRL)) {
        char bytes[2];
        int n = 0;
        if (key < 0x80) {
            bytes[n++] = (char)key;
        } else {
            bytes[n++] = (char)(0xC0 | (key >> 6));
            bytes[n++] = (char)(0x80 | (key & 0x3F));
        }
        insert(e, bytes, n);
    } else {
        return;
    }
    e->input_marked = 0;
}

/* --- Befehle ----------------------------------------------------------------------------- */

/* Womit öffnet sich diese Datei? NULL: gar nicht, dann steht in der Statuszeile, warum. */
static const char *program_for(explorer_t *e, const listed_t *item, const char *path)
{
    if (item->type->app)
        return item->type->app;
    /* Unbekannte Endung: Sieht der Inhalt nach Text aus, nimmt ihn der Editor. */
    char *data;
    size_t size;
    bool text = true;
    int err = fs_read(path, &data, &size);
    if (err != FS_OK) {
        say_error(e, "Öffnen geht nicht", err);
        return NULL;
    }
    for (size_t i = 0; i < size && i < 4096; i++)
        text = text && data[i] != '\0';
    kfree(data);
    if (!text)
        say(e, true, "Für diese Art von Datei gibt es kein Programm.");
    return text ? "editor" : NULL;
}

/* Ein einzelner Ordner öffnet sich in diesem Fenster, mehrere jeder in einem eigenen. */
static void open_marked(explorer_t *e, bool in_editor)
{
    char path[FS_PATH_MAX], place[FS_PATH_MAX + 8];
    const listed_t *item = current(e);
    if (e->trash) {
        say(e, false, "Im Papierkorb lässt sich nichts öffnen - erst zurückholen.");
        return;
    }
    if (item && item->folder) {
        path_of(e, next_marked(e, 0), path);
        show_place(e, false, path);
        return;
    }
    if (e->mark_count > OPEN_MAX) {
        ksnprintf(place, sizeof(place), "Auf einmal öffnen sich höchstens %d.", OPEN_MAX);
        say(e, true, place);
        return;
    }
    for (int i = next_marked(e, 0); i >= 0; i = next_marked(e, i + 1)) {
        const char *app = "dateien";
        path_of(e, i, path);
        ksnprintf(place, sizeof(place), "%s%s", e->items[i].folder ? "ordner:" : "", path);
        if (!e->items[i].folder)
            app = in_editor ? "editor" : program_for(e, &e->items[i], path);
        if (app && !gui_launch_with(app, place))
            say(e, true, "Das Programm ließ sich nicht starten.");
    }
}

static void open_window(explorer_t *e)
{
    char place[FS_PATH_MAX + 8] = "ordner:";
    path_of(e, next_marked(e, 0), place + 7);
    if (!gui_launch_with("dateien", place))
        say(e, true, "Das Fenster ließ sich nicht öffnen.");
}

/* Legt etwas Neues in den gezeigten Ordner; der Name lässt sich gleich eintippen. */
static void create(explorer_t *e, bool folder)
{
    char wanted[FS_PATH_MAX], path[FS_PATH_MAX];
    int err = FS_ERR_LONG;
    if (fs_join(e->folder, folder ? "Neuer Ordner" : "Neue Datei.txt", wanted))
        err = !fs_unique_path(wanted, folder, path) ? FS_ERR_LONG
              : folder ? fs_make_folder(path) : fs_write(path, "", 0, false);
    if (err != FS_OK) {
        say_error(e, "Anlegen geht nicht", err);
        return;
    }
    refresh(e);
    select_name(e, fs_base_name(path));
    start_rename(e);
}

/*
 * Was bei einem Befehl für mehrere Dinge herauskam. Geht eines nicht, geht es
 * mit dem nächsten weiter; am Ende steht in der Statuszeile, was war.
 */
typedef struct {
    int total, done, failed;
    int error;                          /* der erste Fehler ... */
    char where[FS_NAME_MAX];            /* ... und woran er lag */
} outcome_t;

/* Zeigt vor jedem Schritt, wie weit es ist - bei vielen Dateien dauert es. */
static void say_step(explorer_t *e, const outcome_t *o, const char *what)
{
    char text[80];
    if (o->total == 1)
        ksnprintf(text, sizeof(text), "%s ...", what);
    else
        ksnprintf(text, sizeof(text), "%s ... %d von %d", what, o->done + o->failed + 1, o->total);
    say_busy(e, text);
}

static void count_step(outcome_t *o, int error, const char *path)
{
    if (error == FS_OK) {
        o->done++;
        return;
    }
    if (o->failed++ == 0) {
        o->error = error;
        strlcpy(o->where, fs_base_name(path), sizeof(o->where));
    }
}

/* Meldet Fehler; true: Es gab keine, und die Erfolgsmeldung ist noch zu machen. */
static bool all_done(explorer_t *e, const outcome_t *o, const char *what)
{
    char text[200];
    if (o->failed == 0)
        return true;
    if (o->total == 1) {
        say_error(e, what, o->error);
    } else {
        ksnprintf(text, sizeof(text), "%s bei %d von %d - %s: %s", what, o->failed, o->total,
                  o->where, fs_error_text(o->error));
        say(e, true, text);
    }
    return false;
}

/*
 * Kopiert oder verschiebt diese Pfade (hinter jedem ein '\n') in einen Ordner.
 * Gibt es einen Namen dort schon, bekommt das Neue einen anderen; überschrieben
 * wird nie etwas. Liefert, was sich nicht verschieben ließ (kfree), sonst NULL.
 */
static char *transfer(explorer_t *e, const char *paths, const char *folder, bool move)
{
    char from[FS_PATH_MAX], wanted[FS_PATH_MAX], path[FS_PATH_MAX], text[FS_PATH_MAX + 80];
    outcome_t o = { .total = fs_count_paths(paths) };
    /* Der Platz reicht: Ein neuer Pfad ist höchstens so lang wie der längste erlaubte. */
    char *fresh = kmalloc((size_t)o.total * FS_PATH_MAX + 1);
    char *left = kmalloc(strlen(paths) + 1);
    size_t fresh_len = 0, left_len = 0;

    while (fs_next_path(&paths, from)) {
        int err = FS_ERR_LONG;
        say_step(e, &o, move ? "Wird verschoben" : "Wird kopiert");
        if (!fs_find(from))
            err = FS_ERR_NOT_FOUND;
        else if (fs_join(folder, fs_base_name(from), wanted) &&
                 fs_unique_path(wanted, fs_is_folder(from), path))
            err = move ? fs_move(from, path) : fs_copy(from, path);
        count_step(&o, err, from);
        char *list = err == FS_OK ? fresh : left;
        size_t *len = err == FS_OK ? &fresh_len : &left_len;
        if (list)
            *len += (size_t)ksnprintf(list + *len, FS_PATH_MAX + 1, "%s\n",
                                      err == FS_OK ? path : from);
    }
    refresh(e);
    if (fresh && fresh_len > 0 && !e->trash && strcmp(folder, e->folder) == 0) {
        fresh[fresh_len] = '\0';
        mark_paths(e, fresh);
    }
    kfree(fresh);
    if (all_done(e, &o, move ? "Verschieben geht nicht" : "Kopieren geht nicht")) {
        const char *place = *folder ? folder : "Eigene Dateien";
        if (o.total > 1 && !move && strcmp(folder, e->folder) == 0)
            ksnprintf(text, sizeof(text), "%d Kopien angelegt", o.total);
        else if (o.total > 1)
            ksnprintf(text, sizeof(text), move ? "%d Einträge liegen jetzt in: %s"
                                               : "%d Einträge kopiert nach: %s", o.total, place);
        else if (move)
            ksnprintf(text, sizeof(text), "%s liegt jetzt in: %s", fs_base_name(path), place);
        else
            ksnprintf(text, sizeof(text), "Kopie angelegt: %s", fs_base_name(path));
        say(e, false, text);
    }
    if (left && left_len == 0) {
        kfree(left);
        left = NULL;
    }
    return left;
}

static void paste(explorer_t *e)
{
    char parent[FS_PATH_MAX], first[FS_PATH_MAX];
    bool move;
    char *paths = clipboard_files(&move);
    const char *p = paths;
    if (!paths || !fs_next_path(&p, first)) {
        kfree(paths);
        return;
    }
    fs_parent(first, parent);           /* (alle kommen aus demselben Ordner) */
    if (!move) {
        kfree(transfer(e, paths, e->folder, false));
    } else if (strcmp(parent, e->folder) == 0) {
        clipboard_clear();              /* liegt schon hier: Ausschneiden aufheben */
    } else {
        uint32_t before = clipboard_generation();
        char *left = transfer(e, paths, e->folder, true);
        /* Was sich nicht verschieben ließ, bleibt ausgeschnitten. */
        if (clipboard_generation() == before) {
            if (!left || !clipboard_set_files(left, strlen(left), true))
                clipboard_clear();
        }
        kfree(left);
    }
    kfree(paths);
}

/*
 * Ein Befehl für alle diese Pfade: in den Papierkorb, endgültig löschen oder
 * zurückholen. moved (oder NULL) nimmt auf, wo Zurückgeholtes jetzt liegt.
 */
static outcome_t for_paths(explorer_t *e, int command, const char *what, const char *paths,
                           char *moved)
{
    char path[FS_PATH_MAX], now[FS_PATH_MAX];
    outcome_t o = { .total = fs_count_paths(paths) };
    size_t len = 0;
    while (fs_next_path(&paths, path)) {
        say_step(e, &o, what);
        now[0] = '\0';
        int err = command == CMD_TRASH   ? fs_trash(path)
                  : command == CMD_RESTORE ? fs_restore(path, now)
                  : e->trash               ? fs_purge(path) : fs_remove_all(path);
        count_step(&o, err, path);
        if (moved && err == FS_OK)
            len += (size_t)ksnprintf(moved + len, FS_PATH_MAX + 1, "%s\n", now);
    }
    refresh(e);
    return o;
}

static void trash_paths(explorer_t *e, const char *paths)
{
    char text[FS_PATH_MAX + 40], path[FS_PATH_MAX] = "";
    const char *p = paths;
    fs_next_path(&p, path);
    outcome_t o = for_paths(e, CMD_TRASH, "Kommt in den Papierkorb", paths, NULL);
    if (o.total == 1)
        ksnprintf(text, sizeof(text), "Im Papierkorb: %s", fs_base_name(path));
    else
        ksnprintf(text, sizeof(text), "Im Papierkorb: %d Einträge", o.total);
    if (all_done(e, &o, "Löschen geht nicht"))
        say(e, false, text);
}

/* folder: auf einen bestimmten Ordner gezogen; NULL: dorthin, wo es herkam */
static void restore_paths(explorer_t *e, const char *paths, const char *folder)
{
    char parent[FS_PATH_MAX], path[FS_PATH_MAX], text[FS_PATH_MAX + 40];
    char *moved = kmalloc((size_t)fs_count_paths(paths) * FS_PATH_MAX + 1);
    if (!moved) {
        say(e, true, "Dafür reicht der Speicher nicht.");
        return;
    }
    moved[0] = '\0';
    outcome_t o = for_paths(e, CMD_RESTORE, "Wird zurückgeholt", paths, moved);
    if (all_done(e, &o, "Zurückholen geht nicht")) {
        const char *p = moved;
        fs_next_path(&p, path);
        if (o.total == 1)
            ksnprintf(text, sizeof(text), "Zurückgeholt: %s", path);
        else
            ksnprintf(text, sizeof(text), "Zurückgeholt: %d Einträge", o.total);
        say(e, false, text);
    }
    if (folder && o.done > 0) {
        /* Was ohnehin von dort kam, liegt schon richtig. */
        char *out = moved;
        const char *p = moved;
        while (fs_next_path(&p, path)) {
            fs_parent(path, parent);
            if (strcmp(folder, parent) != 0)
                out += ksnprintf(out, FS_PATH_MAX + 1, "%s\n", path);
        }
        *out = '\0';
        if (*moved && o.failed == 0)
            kfree(transfer(e, moved, folder, true));
    }
    kfree(moved);
}

static void purge_paths(explorer_t *e, const char *paths)
{
    char text[80];
    outcome_t o = for_paths(e, CMD_PURGE, "Wird gelöscht", paths, NULL);
    ksnprintf(text, sizeof(text), "Endgültig gelöscht: %d Einträge.", o.total);
    if (all_done(e, &o, "Löschen geht nicht"))
        say(e, false, o.total > 1 ? text : "Endgültig gelöscht.");
}

/* ... und dasselbe für alles, was markiert ist */
static void for_marked(explorer_t *e, int command)
{
    char *paths = marked_paths(e);
    if (!paths)
        say(e, true, "Dafür reicht der Speicher nicht.");
    else if (command == CMD_TRASH)
        trash_paths(e, paths);
    else if (command == CMD_RESTORE)
        restore_paths(e, paths, NULL);
    else if (command == CMD_PURGE)
        purge_paths(e, paths);
    else                                /* CMD_DUPLICATE */
        kfree(transfer(e, paths, e->folder, false));
    kfree(paths);
}

static void ask(explorer_t *e, int command)
{
    e->confirm = command;
    e->mode = MODE_CONFIRM;
    sound_play(SOUND_NOTIFY);
}

static void confirmed(explorer_t *e)
{
    char text[160];
    e->mode = MODE_LIST;
    if (e->confirm == CMD_EMPTY) {
        int left;
        say_busy(e, "Der Papierkorb wird geleert ...");
        fs_empty_trash(&left);
        if (left)
            ksnprintf(text, sizeof(text), "%d %s sich nicht löschen: darin liegt etwas, das HelloOS "
                      "nicht anzeigen kann", left, left == 1 ? "lässt" : "lassen");
        say(e, left > 0, left ? text : "Der Papierkorb ist geleert.");
        refresh(e);
    } else if (e->mark_count > 0) {
        for_marked(e, CMD_PURGE);
    }
}

/* Legt die Pfade des Markierten in die Zwischenablage. */
static void copy_marked(explorer_t *e, bool cut_out)
{
    char text[200], *paths = marked_paths(e);
    const listed_t *item = current(e);
    const char *what = cut_out ? "Ausgeschnitten" : "Kopiert";
    if (!paths || !clipboard_set_files(paths, strlen(paths), cut_out)) {
        say(e, true, "Dafür reicht der Speicher nicht.");
    } else {
        if (item)
            ksnprintf(text, sizeof(text), "%s: %s   (Strg+V fügt es ein)", what, item->name);
        else
            ksnprintf(text, sizeof(text), "%s: %d Einträge   (Strg+V fügt sie ein)", what,
                      e->mark_count);
        say(e, false, text);
    }
    kfree(paths);
}

static void run(explorer_t *e, int command)
{
    char path[FS_PATH_MAX];
    if (!finish_rename(e))
        return;
    say(e, false, "");
    if (!possible(e, command)) {
        if (command == CMD_RENAME && e->mark_count > 1 && !e->trash)
            say(e, true, "Umbenennen lässt sich immer nur eines auf einmal.");
        return;
    }

    switch (command) {
    case CMD_OPEN:
    case CMD_EDIT:
        open_marked(e, command == CMD_EDIT);
        break;
    case CMD_OPEN_WINDOW:
        open_window(e);
        break;
    case CMD_WALLPAPER:
        path_of(e, next_marked(e, 0), path);
        settings_use_picture(path);
        say(e, false, "Das Bild ist jetzt der Hintergrund des Desktops.");
        break;
    case CMD_UP:
        go_up(e);
        break;
    case CMD_NEW:
    case CMD_NEW_FOLDER:
        create(e, command == CMD_NEW_FOLDER);
        break;
    case CMD_RENAME:
        start_rename(e);
        break;
    case CMD_CUT:
    case CMD_COPY:
        if (!e->trash)
            copy_marked(e, command == CMD_CUT);
        break;
    case CMD_PASTE:
        paste(e);
        break;
    case CMD_DUPLICATE:
        if (!e->trash)
            for_marked(e, command);
        break;
    case CMD_TRASH:
        if (e->trash)
            ask(e, CMD_PURGE);
        else
            for_marked(e, command);
        break;
    case CMD_PURGE:
    case CMD_EMPTY:
        ask(e, command);
        break;
    case CMD_RESTORE:
        if (e->trash)
            for_marked(e, command);
        break;
    case CMD_ALL:
        mark_all(e);
        break;
    }
}

/* --- Eingaben ------------------------------------------------------------------------------- */

/* Mit Umschalt wächst die Markierung bis dorthin, mit Strg bleibt sie, wie sie ist. */
static void move_selection(explorer_t *e, int to, int mods)
{
    if (e->count == 0)
        return;
    to = to < 0 ? 0 : to >= e->count ? e->count - 1 : to;
    if (mods & MOD_SHIFT)
        mark_to(e, to);
    else if (mods & MOD_CTRL)
        e->selected = e->anchor = to;
    else
        mark_only(e, to);
    reveal(e);
}

/* Ein Buchstabe springt zur nächsten Datei, die so anfängt. */
static void jump_to(explorer_t *e, int key)
{
    char want = (char)(key >= 'A' && key <= 'Z' ? key + 32 : key);
    for (int n = 1; n <= e->count; n++) {
        int i = (e->selected + n + e->count) % e->count;
        char c = e->items[i].name[0];
        if ((c >= 'A' && c <= 'Z' ? c + 32 : c) == want) {
            move_selection(e, i, 0);
            return;
        }
    }
}

static void list_key(explorer_t *e, int key, int mods)
{
    int page = list_rows(e) - 1;
    say(e, false, "");
    if ((mods & MOD_CTRL) && key < KEY_UP) {
        if (key == 1)                   /* Strg+A */
            run(e, CMD_ALL);
        else if (key == ' ' && e->selected >= 0)
            mark(e, e->selected, !e->marks[e->selected]);
        else if (key == 'N')            /* Strg+Umschalt+N */
            run(e, CMD_NEW_FOLDER);
        else if (key == 24)             /* Strg+X */
            run(e, CMD_CUT);
        else if (key == 3)              /* Strg+C */
            run(e, CMD_COPY);
        else if (key == 22)             /* Strg+V */
            run(e, CMD_PASTE);
        else if (key == 14)             /* Strg+N */
            run(e, CMD_NEW);
        return;
    }
    if ((mods & MOD_ALT) && key == KEY_UP) {
        run(e, CMD_UP);
        return;
    }
    switch (key) {
    case '\b':          run(e, CMD_UP); break;
    case KEY_UP:        move_selection(e, e->selected - 1, mods); break;
    case KEY_DOWN:      move_selection(e, e->selected + 1, mods); break;
    case KEY_PAGE_UP:   move_selection(e, e->selected - page, mods); break;
    case KEY_PAGE_DOWN: move_selection(e, e->selected + page, mods); break;
    case KEY_HOME:      move_selection(e, 0, mods); break;
    case KEY_END:       move_selection(e, e->count - 1, mods); break;
    case 27:            mark_none(e); break;
    case '\n':          run(e, e->trash ? CMD_RESTORE : CMD_OPEN); break;
    case '\t':          show_place(e, !e->trash, ""); break;
    case KEY_F1 + 1:    run(e, CMD_RENAME); break;
    case KEY_DELETE:    run(e, (mods & MOD_SHIFT) ? CMD_PURGE : CMD_TRASH); break;
    default:
        if (key > ' ' && key < 127 && e->count > 0)
            jump_to(e, key);
    }
}

static void confirm_key(explorer_t *e, int key)
{
    if (key == 'j' || key == 'J' || key == '\n')
        confirmed(e);
    else if (key == 'n' || key == 'N' || key == 27)
        e->mode = MODE_LIST;
}

static void scroll_to(explorer_t *e, int y)
{
    rect_t bar = scrollbar_rect(e), thumb = thumb_rect(e);
    int range = bar.h - thumb.h, max = e->count - list_rows(e);
    if (max > 0 && range > 0)
        e->top = ((y - bar.y - thumb.h / 2) * max + range / 2) / range;
    clamp_top(e);
}

/* Die Maustaste in der Liste: markieren, öffnen - oder der Anfang vom Ziehen */
static void press_row(explorer_t *e, const event_t *ev)
{
    rect_t l = list_rect(e);
    const int i = row_at(e, ev->x, ev->y);
    const bool ctrl = ev->mods & MOD_CTRL, extend = ev->mods & MOD_SHIFT;
    const bool was = i >= 0 && e->marks[i];
    e->then = THEN_NOTHING;

    if (was && e->mark_count == 1 && ev->clicks == 2 && !ctrl && !extend) {
        run(e, e->trash ? CMD_RESTORE : CMD_OPEN);
        return;
    }
    /*
     * An einem Namen und an allem, was schon markiert ist, lässt sich ziehen;
     * daneben und unterhalb der letzten Zeile beginnt ein Rahmen.
     */
    e->press = was || (i >= 0 && ev->x < column_x(e, SORT_TYPE) - 12) ? PRESS_DRAG : PRESS_FRAME;
    e->press_x = e->drag_x = ev->x;
    e->press_y = e->drag_y = ev->y;
    e->frame_y = ev->y - l.y + e->top * ROW_H;

    if (i < 0) {
        if (!ctrl && !extend)
            mark_only(e, -1);
    } else if (extend) {
        mark_to(e, i);
    } else if (was) {
        /* Erst das Loslassen entscheidet: Vielleicht wird alles Markierte gezogen. */
        e->then = ctrl ? THEN_UNMARK : e->mark_count > 1 ? THEN_ONLY_THIS : THEN_NOTHING;
        e->selected = e->anchor = i;
    } else if (ctrl) {
        mark(e, i, true);
        e->selected = e->anchor = i;
    } else {
        mark_only(e, i);
    }
    memcpy(e->before, e->marks, sizeof(e->before));
    if (e->press == PRESS_FRAME && !ctrl && !extend)
        memset(e->before, 0, sizeof(e->before));
}

/* Markiert, was der Rahmen berührt - zu dem, was es vorher schon war. */
static void mark_frame(explorer_t *e)
{
    rect_t l = list_rect(e);
    int y = e->drag_y < l.y ? l.y : e->drag_y >= l.y + l.h ? l.y + l.h - 1 : e->drag_y;
    int a = e->frame_y, b = y - l.y + e->top * ROW_H;
    int from = a < b ? a : b, to = a < b ? b : a;
    mark_none(e);
    for (int i = 0; i < e->count; i++)
        mark(e, i, e->before[i] || (to >= i * ROW_H && from < (i + 1) * ROW_H));
    if (e->count > 0) {
        int row = b / ROW_H;
        e->selected = e->anchor = row < e->count ? row : e->count - 1;
    }
}

static void mouse_down(explorer_t *e, const event_t *ev)
{
    if (e->mode == MODE_CONFIRM) {
        if (rect_contains(confirm_button(e, true), ev->x, ev->y))
            confirmed(e);
        else if (rect_contains(confirm_button(e, false), ev->x, ev->y))
            e->mode = MODE_LIST;
        return;
    }
    if (e->mode == MODE_RENAME) {
        if (rect_contains(input_rect(e), ev->x, ev->y)) {
            e->input_marked = 0;
            return;
        }
        /* Ein Klick daneben übernimmt den Namen, wie unter Windows. */
        if (!finish_rename(e))
            return;
        draw(e);
    }
    say(e, false, "");
    for (int i = 0; tools(e)[i].label; i++) {
        if (rect_contains(tool_rect(e, i), ev->x, ev->y)) {
            run(e, tools(e)[i].command);
            return;
        }
    }
    if (rect_contains(up_rect(), ev->x, ev->y)) {
        run(e, CMD_UP);
        return;
    }
    crumb_t path[CRUMBS_MAX];
    int n = e->trash ? 0 : crumbs(e, path);
    for (int i = 0; i < n; i++) {
        if (rect_contains(path[i].rect, ev->x, ev->y)) {
            char folder[FS_PATH_MAX];
            strlcpy(folder, e->folder, path[i].length + 1);
            show_place(e, false, folder);
            return;
        }
    }
    for (int i = 0; i < places_shown(e); i++) {
        if (rect_contains(place_rect(i), ev->x, ev->y)) {
            show_place(e, false, i ? e->places[i - 1] : "");
            return;
        }
    }
    if (rect_contains(trash_rect(e), ev->x, ev->y)) {
        show_place(e, true, "");
        return;
    }
    if (rect_contains(scrollbar_rect(e), ev->x, ev->y)) {
        e->scrolling = true;
        scroll_to(e, ev->y);
        return;
    }
    if (ev->x >= SIDEBAR_W && ev->y >= TOP_H && ev->y < TOP_H + HEADER_H) {
        /* Spaltenkopf: danach sortieren, noch einmal: andersherum */
        sort_t column = ev->x >= column_x(e, SORT_SIZE)   ? SORT_SIZE
                        : ev->x >= column_x(e, SORT_TYPE) ? SORT_TYPE : SORT_NAME;
        e->descending = e->sort == column && !e->descending;
        e->sort = column;
        refresh(e);
        return;
    }
    if (rect_contains(list_rect(e), ev->x, ev->y))
        press_row(e, ev);
}

/* Steht der Zeiger beim Ziehen am oberen (-1) oder unteren (1) Rand der Liste? */
static int at_edge(const explorer_t *e)
{
    rect_t l = list_rect(e);
    if ((!e->dragging && !e->over) || e->mode != MODE_LIST || e->drag_x < l.x)
        return 0;
    if (e->drag_y < l.y + ROW_H / 2 && (e->dragging || e->drag_y >= l.y - ROW_H))
        return e->top > 0 ? -1 : 0;
    return e->drag_y >= l.y + l.h - ROW_H / 2 && e->top < e->count - list_rows(e) ? 1 : 0;
}

/* Gibt das Markierte an den Zeiger ab; wo es landet, meldet EV_DROP dem Ziel. */
static void start_drag(explorer_t *e)
{
    const int first = next_marked(e, 0);
    e->press = PRESS_NONE;
    if (first < 0)
        return;                         /* gerade eben von anderswo gelöscht */
    char *paths = marked_paths(e);
    if (!paths || !window_start_drag(e->window, e->trash ? DRAG_TRASH : DRAG_FILES, paths,
                                     e->items[first].type->icon))
        say(e, true, "Dafür reicht der Speicher nicht.");
    kfree(paths);
}

/* Die Maus bewegt sich mit gedrückter Taste. true: Das Bild ändert sich. */
static bool drag_move(explorer_t *e, const event_t *ev)
{
    int dx = ev->x - e->press_x, dy = ev->y - e->press_y;
    e->drag_x = ev->x;
    e->drag_y = ev->y;
    if (!e->dragging && dx * dx + dy * dy < DRAG_START * DRAG_START)
        return false;
    if (e->press == PRESS_DRAG) {
        start_drag(e);
        return true;
    }
    e->dragging = true;
    mark_frame(e);
    return true;
}

static void press_end(explorer_t *e)
{
    const bool clicked = e->press != PRESS_NONE && !e->dragging;
    e->press = PRESS_NONE;
    e->dragging = false;
    if (clicked && e->then == THEN_ONLY_THIS)
        mark_only(e, e->selected);
    else if (clicked && e->then == THEN_UNMARK)
        mark(e, e->selected, false);
}

/* --- Etwas wird über das Fenster gezogen, aus diesem oder einem anderen --- */

/* Sagt der Oberfläche, was beim Loslassen geschähe. */
static void answer_drag(explorer_t *e)
{
    char folder[FS_PATH_MAX], text[FS_PATH_MAX + 40];
    rect_t where;
    drop_t drop = drop_at(e, e->over, e->drag_x, e->drag_y, folder, &where);
    const char *what = e->over->kind == DRAG_TRASH     ? "Zurückholen nach"
                       : e->over->kind == DRAG_FOREIGN ? "Holen nach"
                       : e->over_copy                  ? "Kopieren nach" : "Verschieben nach";
    ksnprintf(text, sizeof(text), "%s: %s", what, drop == DROP_FOLDER && *folder
                                                      ? fs_base_name(folder) : "Eigene Dateien");
    window_answer_drag(e->window, drop == DROP_TRASH    ? "In den Papierkorb"
                                  : drop == DROP_FOLDER ? text : NULL);
}

static void drag_over(explorer_t *e, const event_t *ev)
{
    drag_release(e->over);
    e->over = ev->type == EV_DRAG ? window_drag(e->window) : NULL;
    e->hover = -1;
    if (!e->over)
        return;
    e->drag_x = ev->x;
    e->drag_y = ev->y;
    e->over_copy = ev->mods & MOD_CTRL;
    answer_drag(e);
}

/* Am Rand der Liste rollt sie im Takt mit. */
static void drag_scroll(explorer_t *e)
{
    e->top += at_edge(e);
    clamp_top(e);
    if (e->dragging)
        mark_frame(e);
    else
        answer_drag(e);
}

static void drop(explorer_t *e, const event_t *ev)
{
    char folder[FS_PATH_MAX];
    rect_t where;
    drag_t *d = window_take_drop(e->window);
    drag_release(e->over);
    e->over = NULL;
    if (!d)
        return;
    drop_t to = drop_at(e, d, ev->x, ev->y, folder, &where);
    if (to != DROP_NONE)
        say(e, false, "");
    if (to == DROP_TRASH) {
        trash_paths(e, d->paths);
    } else if (to == DROP_FOLDER && d->kind == DRAG_TRASH) {
        restore_paths(e, d->paths, folder);
    } else if (to == DROP_FOLDER && d->kind == DRAG_FILES) {
        kfree(transfer(e, d->paths, folder, !(ev->mods & MOD_CTRL)));
    } else if (to == DROP_FOLDER && !drag_deliver(d, folder)) {
        say(e, true, "Das Fenster, aus dem es kommt, antwortet nicht.");
    }
    drag_release(d);
}

/* Auf dem Papierkorb des Desktops losgelassen */
static void deliver(explorer_t *e)
{
    drag_t *d = window_take_delivery(e->window);
    if (d && d->to_trash)
        trash_paths(e, d->paths);
    drag_release(d);
}

static void context_menu(explorer_t *e, const event_t *ev)
{
    if (e->mode == MODE_CONFIRM || !finish_rename(e))
        return;
    if (!rect_contains(list_rect(e), ev->x, ev->y))
        return;
    /* Auf etwas Markiertem gilt das Menü allem, was markiert ist. */
    int row = row_at(e, ev->x, ev->y);
    if (row < 0 || !e->marks[row])
        mark_only(e, row);
    else
        e->selected = e->anchor = row;
    say(e, false, "");
    const listed_t *item = current(e);
    const bool none = e->mark_count == 0;

    if (e->trash) {
        const menu_item_t items[] = {
            { "Zurückholen", "Enter", CMD_RESTORE, none },
            { "Endgültig löschen ...", "Entf", CMD_PURGE, none },
            { NULL, NULL, 0, false },
            { "Alles markieren", "Strg+A", CMD_ALL, e->count == 0 },
            { "Papierkorb leeren ...", NULL, CMD_EMPTY, e->trash_count == 0 },
        };
        window_show_menu(e->window, ev->x, ev->y, items, 5);
    } else if (!item && !none) {
        const menu_item_t items[] = {
            { "Öffnen", "Enter", CMD_OPEN, false },
            { NULL, NULL, 0, false },
            { "Ausschneiden", "Strg+X", CMD_CUT, false },
            { "Kopieren", "Strg+C", CMD_COPY, false },
            { "Kopien anlegen", NULL, CMD_DUPLICATE, false },
            { NULL, NULL, 0, false },
            { "Löschen", "Entf", CMD_TRASH, false },
        };
        window_show_menu(e->window, ev->x, ev->y, items, 7);
    } else if (item) {
        bool picture = !item->folder && file_is_picture(item->name);
        menu_item_t items[MENU_ITEMS_MAX];
        int n = 0;
        items[n++] = (menu_item_t){ "Öffnen", "Enter", CMD_OPEN, false };
        if (item->folder)
            items[n++] = (menu_item_t){ "In neuem Fenster öffnen", NULL, CMD_OPEN_WINDOW, false };
        else if (picture)
            items[n++] = (menu_item_t){ "Als Hintergrund verwenden", NULL, CMD_WALLPAPER, false };
        else
            items[n++] = (menu_item_t){ "Im Texteditor öffnen", NULL, CMD_EDIT, false };
        items[n++] = (menu_item_t){ NULL, NULL, 0, false };
        items[n++] = (menu_item_t){ "Ausschneiden", "Strg+X", CMD_CUT, false };
        items[n++] = (menu_item_t){ "Kopieren", "Strg+C", CMD_COPY, false };
        items[n++] = (menu_item_t){ "Kopie anlegen", NULL, CMD_DUPLICATE, false };
        items[n++] = (menu_item_t){ "Umbenennen", "F2", CMD_RENAME, false };
        items[n++] = (menu_item_t){ NULL, NULL, 0, false };
        items[n++] = (menu_item_t){ "Löschen", "Entf", CMD_TRASH, false };
        window_show_menu(e->window, ev->x, ev->y, items, n);
    } else {
        const menu_item_t items[] = {
            { "Neuer Ordner", "Strg+Umschalt+N", CMD_NEW_FOLDER, false },
            { "Neue Datei", "Strg+N", CMD_NEW, false },
            { NULL, NULL, 0, false },
            { "Einfügen", "Strg+V", CMD_PASTE, !clipboard_has_files() },
            { "Alles markieren", "Strg+A", CMD_ALL, e->count == 0 },
            { "Eine Ebene höher", "Rücktaste", CMD_UP, !*e->folder },
        };
        window_show_menu(e->window, ev->x, ev->y, items, 6);
    }
}

void explorer_app(void *arg)
{
    char *place = arg;
    bool empty = place && strcmp(place, "leeren") == 0;
    bool trash = empty || (place && strcmp(place, "papierkorb") == 0);
    char folder[FS_PATH_MAX] = "";
    if (place && strlen(place) > 7 && memcmp(place, "ordner:", 7) == 0)
        fs_resolve("", place + 7, folder);
    kfree(place);

    explorer_t *e = kzalloc(sizeof(*e));
    if (e) {
        e->items = kmalloc(FS_MAX_FILES * sizeof(listed_t));
        e->width = WIDTH;
        e->height = HEIGHT;
        e->window = e->items ? window_create("Dateien", WIDTH, HEIGHT) : NULL;
    }
    if (!e || !e->window) {
        if (e)
            kfree(e->items);
        kfree(e);
        return;
    }
    window_set_resizable(e->window, MIN_W, MIN_H);
    window_track_pointer(e->window);
    window_accept_drops(e->window);
    window_own_key(e->window, KEY_F1 + 1);
    show_place(e, trash, folder);
    if (empty && e->trash_count > 0)
        ask(e, CMD_EMPTY);
    draw(e);

    for (;;) {
        event_t ev;
        if (!window_get_event(e->window, &ev, at_edge(e) ? EDGE_MS : 400)) {
            if (at_edge(e)) {
                drag_scroll(e);
                draw(e);
                continue;
            }
            /* Hat ein anderes Programm etwas geändert? (Nicht mitten in einer Eingabe.) */
            if (e->generation == fs_generation() || e->mode != MODE_LIST || e->press)
                continue;
            refresh(e);
            draw(e);
            continue;
        }
        if (ev.type == EV_CLOSE)
            break;
        if (ev.type == EV_MOUSE_MOVE && e->press) {
            if (!drag_move(e, &ev))
                continue;
            e->hover = -1;
        } else if (ev.type == EV_MOUSE_MOVE && !e->scrolling) {
            int row = e->mode == MODE_LIST ? row_at(e, ev.x, ev.y) : -1;
            if (row == e->hover)
                continue;               /* nichts Sichtbares hat sich geändert */
            e->hover = row;
        } else if (ev.type == EV_MOUSE_MOVE) {
            scroll_to(e, ev.y);
        } else if (ev.type == EV_MOUSE_UP) {
            e->scrolling = false;
            press_end(e);
        } else if (ev.type == EV_DRAG || ev.type == EV_DRAG_LEAVE) {
            drag_over(e, &ev);
        } else if (ev.type == EV_DROP) {
            drop(e, &ev);
        } else if (ev.type == EV_DELIVER) {
            deliver(e);
        } else if (ev.type == EV_RESIZE && window_resize(e->window, ev.x, ev.y)) {
            e->width = ev.x;
            e->height = ev.y;
            reveal(e);
        } else if (ev.type == EV_MOUSE_DOWN) {
            mouse_down(e, &ev);
        } else if (ev.type == EV_CONTEXT) {
            context_menu(e, &ev);
        } else if (ev.type == EV_MENU) {
            run(e, ev.key);
        } else if (ev.type == EV_SCROLL && e->mode == MODE_LIST) {
            e->top -= ev.y * 3;
            clamp_top(e);
            e->hover = -1;
            if (e->over)
                answer_drag(e);
        } else if (ev.type == EV_KEY && e->press) {
            if (ev.key == 27) {         /* doch nicht: alles bleibt, wo es ist */
                e->press = PRESS_NONE;
                e->dragging = false;
            }
        } else if (ev.type == EV_KEY && e->mode == MODE_CONFIRM) {
            confirm_key(e, ev.key);
        } else if (ev.type == EV_KEY && e->mode == MODE_RENAME) {
            rename_key(e, ev.key, ev.mods);
        } else if (ev.type == EV_KEY) {
            list_key(e, ev.key, ev.mods);
        }
        draw(e);
    }

    finish_rename(e);
    drag_release(e->over);
    window_destroy(e->window);
    kfree(e->items);
    kfree(e);
}
