/*
 * Dateien: der Dateimanager. Zeigt einen Ordner oder den Papierkorb als Liste;
 * Öffnen, Anlegen, Umbenennen, Kopieren, Verschieben (auch durch Ziehen mit
 * der Maus), Löschen, Zurückholen.
 *
 * Die Liste ist eine Kopie der Dateiverwaltung (fs.h). Ändert ein anderes
 * Programm etwas, fällt das an fs_generation() auf und sie wird neu gelesen.
 */
#include "apps.h"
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

#define C_BACKGROUND RGB(255, 255, 255)
#define C_PANEL      RGB(244, 246, 250)
#define C_LINE       RGB(216, 221, 230)
#define C_TEXT       RGB(34, 38, 48)
#define C_MUTED      RGB(110, 116, 130)
#define C_DISABLED   RGB(176, 182, 194)
#define C_SELECTED   RGB(204, 224, 252)
#define C_HOVER      RGB(234, 241, 252)
#define C_ACCENT     RGB(48, 104, 196)
#define C_ERROR      RGB(188, 44, 44)

typedef enum { MODE_LIST, MODE_RENAME, MODE_CONFIRM } explorer_mode_t;

/* Nummern für Knöpfe, Kontextmenü und Tasten */
enum {
    CMD_NONE, CMD_OPEN, CMD_OPEN_WINDOW, CMD_EDIT, CMD_WALLPAPER, CMD_NEW, CMD_NEW_FOLDER,
    CMD_RENAME, CMD_CUT, CMD_COPY, CMD_PASTE, CMD_DUPLICATE, CMD_TRASH, CMD_PURGE,
    CMD_RESTORE, CMD_EMPTY, CMD_UP,
};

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
    int selected;                       /* -1: nichts */
    int top;                            /* erste sichtbare Zeile */
    int hover;                          /* Zeile unter dem Zeiger, -1: keine */
    sort_t sort;
    bool descending;
    bool scrolling;                     /* der Rollbalken wird gezogen */
    bool pressed, dragging;             /* Maustaste auf einer Zeile gedrückt; Zeile wird gezogen */
    int press_x, press_y, drag_x, drag_y;

    explorer_mode_t mode;
    int confirm;                        /* worum es bei der Rückfrage geht: CMD_PURGE, CMD_EMPTY */
    char input[FS_NAME_MAX];            /* neuer Name beim Umbenennen */
    int input_len, cursor;
    int marked;                         /* so viele Bytes am Anfang ersetzt das nächste Zeichen */

    char message[200];
    bool warning;
} explorer_t;

/* Die Zwischenablage gilt für alle Dateifenster: der Pfad einer Datei oder eines Ordners. */
static char clipboard[FS_PATH_MAX];
static bool clipboard_cut;              /* ausgeschnitten: Einfügen verschiebt */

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

static void select_name(explorer_t *e, const char *name)
{
    e->selected = -1;
    for (int i = 0; i < e->count; i++) {
        if (strcmp(e->items[i].name, name) == 0)
            e->selected = i;
    }
    reveal(e);
}

static void set_title(const explorer_t *e)
{
    window_set_title(e->window, e->trash ? "Papierkorb" : *e->folder ? fs_base_name(e->folder)
                                                                     : "Dateien");
    window_set_icon(e->window, e->trash ? ICON_TRASH : ICON_FOLDER);
}

/* Liest die Liste neu; markiert bleibt dieselbe Datei - ist sie weg, ihre Nachbarin. */
static void refresh(explorer_t *e)
{
    char name[FS_NAME_MAX] = "";
    int before = e->selected;
    if (before >= 0 && before < e->count)
        strlcpy(name, e->items[before].name, sizeof(name));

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
    select_name(e, name);
    if (e->selected < 0 && before >= 0)
        e->selected = before < e->count ? before : e->count - 1;
    e->hover = -1;
    reveal(e);
}

static const listed_t *current(const explorer_t *e)
{
    return e->selected >= 0 && e->selected < e->count ? &e->items[e->selected] : NULL;
}

/* Der ganze Pfad dessen, was markiert ist (oder "") */
static void current_path(const explorer_t *e, char *out)
{
    const listed_t *item = current(e);
    out[0] = '\0';
    if (item)
        fs_join(e->trash ? "" : e->folder, item->name, out);
}

static void show_place(explorer_t *e, bool trash, const char *folder)
{
    char path[FS_PATH_MAX];
    strlcpy(path, folder, sizeof(path));        /* folder kann aus e selbst stammen */
    e->trash = trash;
    strlcpy(e->folder, path, sizeof(e->folder));
    e->selected = -1;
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
        return !e->trash && clipboard[0] != '\0';
    if (command == CMD_UP)
        return !e->trash && *e->folder;
    return current(e) != NULL;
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

/* Was liegt unter dem Zeiger, während etwas gezogen wird? */
typedef enum { DROP_NONE, DROP_FOLDER, DROP_TRASH } drop_t;

static drop_t drop_at(const explorer_t *e, int x, int y, char *folder, rect_t *where)
{
    char moved[FS_PATH_MAX], parent[FS_PATH_MAX];
    drop_t drop = DROP_NONE;
    const listed_t *item = current(e);

    if (!item)
        return DROP_NONE;
    if (rect_contains(trash_rect(e), x, y)) {
        *where = trash_rect(e);
        return e->trash ? DROP_NONE : DROP_TRASH;
    }
    for (int i = 0; i < places_shown(e); i++) {
        if (rect_contains(place_rect(i), x, y)) {
            strlcpy(folder, i ? e->places[i - 1] : "", FS_PATH_MAX);
            *where = place_rect(i);
            drop = DROP_FOLDER;
        }
    }
    if (e->trash)
        return drop;

    crumb_t path[CRUMBS_MAX];
    int n = crumbs(e, path);
    for (int i = 0; i < n; i++) {
        if (rect_contains(path[i].rect, x, y)) {
            strlcpy(folder, e->folder, path[i].length + 1);
            *where = path[i].rect;
            drop = DROP_FOLDER;
        }
    }
    int row = row_at(e, x, y);
    if (row >= 0 && e->items[row].folder && fs_join(e->folder, e->items[row].name, folder)) {
        *where = row_rect(e, row);
        drop = DROP_FOLDER;
    }
    /* Dorthin, wo es schon liegt, und in sich selbst hinein geht nicht. */
    current_path(e, moved);
    fs_parent(moved, parent);
    if (drop == DROP_FOLDER && (strcmp(folder, parent) == 0 || strcmp(folder, moved) == 0 ||
                                (item->folder && fs_inside(folder, moved))))
        drop = DROP_NONE;
    return drop;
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
    if (e->marked > 0) {
        before[0] = '\0';
        strlcpy(before, e->input, (size_t)e->marked + 1);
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
    return clipboard_cut && !e->trash && fs_join(e->folder, item->name, path) &&
           strcmp(path, clipboard) == 0;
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
        if (i == e->selected || i == e->hover)
            gfx_fill(s, r.x + 4, r.y, r.w - 8, r.h, i == e->selected ? C_SELECTED : C_HOVER);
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

    size_t total = 0;
    int folders = 0, all = e->count;
    for (int i = 0; i < all; i++) {
        folders += e->items[i].folder;
        total += e->items[i].folder ? 0 : e->items[i].size;
    }
    format_file_size(total, size, sizeof(size));
    if (e->message[0]) {
        strlcpy(text, e->message, sizeof(text));
    } else {
        int n = 0, unseen = fs_unseen(e->trash ? "" : e->folder, e->trash);
        text[0] = '\0';
        if (folders)
            n = ksnprintf(text, sizeof(text), "%d Ordner%s", folders, folders < all ? ", " : "");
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
    if (e->confirm == CMD_EMPTY)
        strlcpy(text, "Alles im Papierkorb endgültig löschen?", sizeof(text));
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

/* Was gerade gezogen wird, hängt am Zeiger; das Ziel darunter ist umrandet. */
static void draw_drag(const explorer_t *e, surface_t *s)
{
    char folder[FS_PATH_MAX];
    rect_t where;
    const listed_t *item = current(e);
    if (!item)
        return;
    if (drop_at(e, e->drag_x, e->drag_y, folder, &where) != DROP_NONE) {
        gfx_frame(s, where.x, where.y, where.w, where.h, C_ACCENT);
        gfx_frame(s, where.x + 1, where.y + 1, where.w - 2, where.h - 2, C_ACCENT);
    }
    int width = ui_text_width(item->name, false) + 42;
    width = width > 260 ? 260 : width;
    rect_t r = rect_make(e->drag_x + 12, e->drag_y + 8, width, 28);
    gfx_fill_alpha(s, r.x, r.y, r.w, r.h, C_SELECTED, 220);
    gfx_frame(s, r.x, r.y, r.w, r.h, C_ACCENT);
    icon_draw(s, r.x + 6, r.y + 4, 20, item->type->icon);
    clipped(s, r.x + 32, r.y + (r.h - FONT_H) / 2, r.w - 38, item->name, C_TEXT);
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
    if (e->dragging)
        draw_drag(e, s);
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
    e->marked = e->input_len;
    for (int i = e->input_len - 1; i > 0 && !item->folder; i--) {
        if (e->input[i] == '.') {
            e->marked = i;
            break;
        }
    }
    e->cursor = e->marked;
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
    e->marked = 0;
    e->cursor = e->cursor > e->input_len ? e->input_len : e->cursor;
    if (!item || strcmp(item->name, e->input) == 0) {
        e->mode = MODE_LIST;
        say(e, false, "");
        return true;
    }
    current_path(e, from);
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

    int left = e->cursor, right = e->cursor;    /* Nachbarn der Schreibmarke */
    if (left > 0)
        do left--; while (left > 0 && continuation(e->input[left]));
    if (right < e->input_len)
        do right++; while (continuation(e->input[right]));

    if (key == '\b' || key == KEY_DELETE) {
        if (e->marked > 0)
            cut(e, 0, e->marked);
        else if (key == '\b')
            cut(e, left, e->cursor);
        else
            cut(e, e->cursor, right);
    } else if (key == KEY_LEFT) {
        e->cursor = e->marked > 0 ? 0 : left;
    } else if (key == KEY_RIGHT) {
        e->cursor = e->marked > 0 ? e->marked : right;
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
        if (e->marked > 0)
            cut(e, 0, e->marked);
        if (e->input_len + n < (int)sizeof(e->input)) {
            memmove(e->input + e->cursor + n, e->input + e->cursor,
                    (size_t)(e->input_len - e->cursor) + 1);
            memcpy(e->input + e->cursor, bytes, (size_t)n);
            e->input_len += n;
            e->cursor += n;
        }
    } else {
        return;
    }
    e->marked = 0;
}

/* --- Befehle ----------------------------------------------------------------------------- */

static void open_item(explorer_t *e, bool in_editor)
{
    const listed_t *item = current(e);
    char path[FS_PATH_MAX];
    if (!item)
        return;
    if (e->trash) {
        say(e, false, "Im Papierkorb lässt sich nichts öffnen - erst zurückholen.");
        return;
    }
    current_path(e, path);
    if (item->folder) {
        show_place(e, false, path);
        return;
    }
    const char *app = in_editor ? "editor" : item->type->app;
    if (!app) {
        /* Unbekannte Endung: Sieht der Inhalt nach Text aus, nimmt ihn der Editor. */
        char *data;
        size_t size;
        int err = fs_read(path, &data, &size);
        if (err != FS_OK) {
            say_error(e, "Öffnen geht nicht", err);
            return;
        }
        app = "editor";
        for (size_t i = 0; i < size && i < 4096; i++) {
            if (data[i] == '\0')
                app = NULL;
        }
        kfree(data);
        if (!app) {
            say(e, true, "Für diese Art von Datei gibt es kein Programm.");
            return;
        }
    }
    if (!gui_launch_with(app, path))
        say(e, true, "Das Programm ließ sich nicht starten.");
}

static void open_window(explorer_t *e)
{
    char place[FS_PATH_MAX + 8] = "ordner:";
    current_path(e, place + 7);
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
 * Kopiert oder verschiebt etwas in einen Ordner. Gibt es den Namen dort schon,
 * bekommt das Neue einen anderen; überschrieben wird nie etwas.
 */
static bool transfer(explorer_t *e, const char *from, const char *folder, bool move)
{
    char wanted[FS_PATH_MAX], path[FS_PATH_MAX], text[200];
    int err = FS_ERR_LONG;
    say_busy(e, move ? "Wird verschoben ..." : "Wird kopiert ...");
    if (!fs_find(from))
        err = FS_ERR_NOT_FOUND;
    else if (fs_join(folder, fs_base_name(from), wanted) &&
             fs_unique_path(wanted, fs_is_folder(from), path))
        err = move ? fs_move(from, path) : fs_copy(from, path);
    if (err != FS_OK) {
        say_error(e, move ? "Verschieben geht nicht" : "Kopieren geht nicht", err);
        refresh(e);
        return false;
    }
    refresh(e);
    if (strcmp(folder, e->folder) == 0 && !e->trash)
        select_name(e, fs_base_name(path));
    if (move)
        ksnprintf(text, sizeof(text), "%s liegt jetzt in: %s", fs_base_name(path),
                  *folder ? folder : "Eigene Dateien");
    else
        ksnprintf(text, sizeof(text), "Kopie angelegt: %s", fs_base_name(path));
    say(e, false, text);
    return true;
}

static void paste(explorer_t *e)
{
    char from[FS_PATH_MAX], parent[FS_PATH_MAX];
    strlcpy(from, clipboard, sizeof(from));
    fs_parent(from, parent);
    if (clipboard_cut && strcmp(parent, e->folder) == 0) {
        clipboard_cut = false;          /* liegt schon hier: Ausschneiden aufheben */
        clipboard[0] = '\0';
        return;
    }
    if (transfer(e, from, e->folder, clipboard_cut) && clipboard_cut) {
        clipboard_cut = false;
        clipboard[0] = '\0';
    }
}

static void trash_item(explorer_t *e)
{
    char path[FS_PATH_MAX], text[200];
    current_path(e, path);
    ksnprintf(text, sizeof(text), "Im Papierkorb: %s", fs_base_name(path));
    int err = fs_trash(path);
    if (err == FS_OK)
        say(e, false, text);
    else
        say_error(e, "Löschen geht nicht", err);
    refresh(e);
}

static void restore_item(explorer_t *e, const char *folder)
{
    char path[FS_PATH_MAX], parent[FS_PATH_MAX], text[FS_PATH_MAX + 40];
    int err = fs_restore(current(e)->name, path);
    if (err != FS_OK) {
        say_error(e, "Zurückholen geht nicht", err);
        refresh(e);
        return;
    }
    fs_parent(path, parent);
    if (folder && strcmp(folder, parent) != 0) {
        transfer(e, path, folder, true);        /* auf einen bestimmten Ordner gezogen */
        return;
    }
    ksnprintf(text, sizeof(text), "Zurückgeholt: %s", path);
    say(e, false, text);
    refresh(e);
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
    } else if (current(e)) {
        char path[FS_PATH_MAX];
        current_path(e, path);
        say_busy(e, "Wird gelöscht ...");
        int err = e->trash ? fs_purge(path) : fs_remove_all(path);
        if (err != FS_OK)
            say_error(e, "Löschen geht nicht", err);
        else
            say(e, false, "Endgültig gelöscht.");
    }
    refresh(e);
}

static void run(explorer_t *e, int command)
{
    char text[200], path[FS_PATH_MAX];
    if (!finish_rename(e))
        return;
    say(e, false, "");
    if (!possible(e, command))
        return;
    const listed_t *item = current(e);
    current_path(e, path);

    switch (command) {
    case CMD_OPEN:
    case CMD_EDIT:
        open_item(e, command == CMD_EDIT);
        break;
    case CMD_OPEN_WINDOW:
        open_window(e);
        break;
    case CMD_WALLPAPER:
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
        if (e->trash)
            break;
        strlcpy(clipboard, path, sizeof(clipboard));
        clipboard_cut = command == CMD_CUT;
        ksnprintf(text, sizeof(text), "%s: %s   (Strg+V fügt es ein)",
                  clipboard_cut ? "Ausgeschnitten" : "Kopiert", item->name);
        say(e, false, text);
        break;
    case CMD_PASTE:
        paste(e);
        break;
    case CMD_DUPLICATE:
        if (!e->trash)
            transfer(e, path, e->folder, false);
        break;
    case CMD_TRASH:
        if (e->trash)
            ask(e, CMD_PURGE);
        else
            trash_item(e);
        break;
    case CMD_PURGE:
    case CMD_EMPTY:
        ask(e, command);
        break;
    case CMD_RESTORE:
        if (e->trash)
            restore_item(e, NULL);
        break;
    }
}

/* --- Eingaben ------------------------------------------------------------------------------- */

static void move_selection(explorer_t *e, int to)
{
    if (e->count == 0)
        return;
    e->selected = to < 0 ? 0 : to >= e->count ? e->count - 1 : to;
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
            move_selection(e, i);
            return;
        }
    }
}

static void list_key(explorer_t *e, int key, int mods)
{
    int page = list_rows(e) - 1;
    say(e, false, "");
    if (mods & MOD_CTRL) {
        if (key == 'N')                 /* Strg+Umschalt+N */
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
    case KEY_UP:        move_selection(e, e->selected - 1); break;
    case KEY_DOWN:      move_selection(e, e->selected + 1); break;
    case KEY_PAGE_UP:   move_selection(e, e->selected - page); break;
    case KEY_PAGE_DOWN: move_selection(e, e->selected + page); break;
    case KEY_HOME:      move_selection(e, 0); break;
    case KEY_END:       move_selection(e, e->count - 1); break;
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
            e->marked = 0;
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
    if (rect_contains(list_rect(e), ev->x, ev->y)) {
        int i = row_at(e, ev->x, ev->y);
        bool again = i >= 0 && i == e->selected && ev->clicks == 2;
        e->selected = i;
        if (again) {
            run(e, e->trash ? CMD_RESTORE : CMD_OPEN);
        } else if (i >= 0) {            /* vielleicht wird daraus ein Ziehen */
            e->pressed = true;
            e->press_x = ev->x;
            e->press_y = ev->y;
        }
    }
}

/* true: Es wird gezogen, das Bild ändert sich. */
static bool drag_move(explorer_t *e, const event_t *ev)
{
    int dx = ev->x - e->press_x, dy = ev->y - e->press_y;
    if (!e->pressed)
        return false;
    if (dx * dx + dy * dy >= DRAG_START * DRAG_START)
        e->dragging = true;
    e->drag_x = ev->x;
    e->drag_y = ev->y;
    if (e->dragging) {                  /* am Rand der Liste rollt sie mit */
        rect_t l = list_rect(e);
        if (ev->x >= l.x && ev->y >= l.y - ROW_H && ev->y < l.y + ROW_H / 2)
            e->top--;
        else if (ev->x >= l.x && ev->y >= l.y + l.h - ROW_H / 2)
            e->top++;
        clamp_top(e);
    }
    return e->dragging;
}

static void drag_end(explorer_t *e, const event_t *ev)
{
    char folder[FS_PATH_MAX], path[FS_PATH_MAX];
    rect_t where;
    bool dropped = e->dragging;
    e->pressed = e->dragging = false;
    if (!dropped)
        return;
    drop_t drop = drop_at(e, ev->x, ev->y, folder, &where);
    current_path(e, path);
    if (drop == DROP_TRASH)
        trash_item(e);
    else if (drop == DROP_FOLDER && e->trash)
        restore_item(e, folder);
    else if (drop == DROP_FOLDER)
        transfer(e, path, folder, true);
}

static void context_menu(explorer_t *e, const event_t *ev)
{
    if (e->mode == MODE_CONFIRM || !finish_rename(e))
        return;
    if (!rect_contains(list_rect(e), ev->x, ev->y))
        return;
    e->selected = row_at(e, ev->x, ev->y);
    const listed_t *item = current(e);

    if (e->trash) {
        const menu_item_t items[] = {
            { "Zurückholen", "Enter", CMD_RESTORE, !item },
            { "Endgültig löschen ...", "Entf", CMD_PURGE, !item },
            { NULL, NULL, 0, false },
            { "Papierkorb leeren ...", NULL, CMD_EMPTY, e->trash_count == 0 },
        };
        window_show_menu(e->window, ev->x, ev->y, items, 4);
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
            { "Einfügen", "Strg+V", CMD_PASTE, !clipboard[0] },
            { "Eine Ebene höher", "Rücktaste", CMD_UP, !*e->folder },
        };
        window_show_menu(e->window, ev->x, ev->y, items, 5);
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
    window_own_key(e->window, KEY_F1 + 1);
    show_place(e, trash, folder);
    if (empty && e->trash_count > 0)
        ask(e, CMD_EMPTY);
    draw(e);

    for (;;) {
        event_t ev;
        if (!window_get_event(e->window, &ev, 400)) {
            /* Hat ein anderes Programm etwas geändert? (Nicht mitten in einer Eingabe.) */
            if (e->generation == fs_generation() || e->mode != MODE_LIST || e->pressed)
                continue;
            refresh(e);
            draw(e);
            continue;
        }
        if (ev.type == EV_CLOSE)
            break;
        if (ev.type == EV_MOUSE_MOVE && e->pressed) {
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
            drag_end(e, &ev);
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
        } else if (ev.type == EV_KEY && e->pressed) {
            if (ev.key == 27)           /* doch nicht: alles bleibt, wo es ist */
                e->pressed = e->dragging = false;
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
    window_destroy(e->window);
    kfree(e->items);
    kfree(e);
}
