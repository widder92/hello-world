/*
 * Dateien: der Dateimanager. Zeigt die eigenen Dateien oder den Papierkorb
 * als Liste; Öffnen, Anlegen, Umbenennen, Kopieren, Löschen, Zurückholen.
 *
 * Die Liste ist eine Kopie der Dateiverwaltung (fs.h). Ändert ein anderes
 * Programm etwas, fällt das an fs_generation() auf und sie wird neu gelesen.
 */
#include "apps.h"
#include "console.h"
#include "filetype.h"
#include "font.h"
#include "fs.h"
#include "gui.h"
#include "input.h"
#include "memory.h"
#include "sound.h"
#include "storage.h"
#include "string.h"

#define WIDTH        780
#define HEIGHT       470
#define MIN_W        640
#define MIN_H        300
#define TOOLBAR_H    46
#define SIDEBAR_W    176
#define HEADER_H     28
#define ROW_H        28
#define STATUS_H     28
#define SCROLL_W     14
#define TYPE_W       116
#define SIZE_W       92
#define STATE_W      112
#define WIDE_LIST    540         /* ab hier ist Platz für die Spalte "Art" */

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
typedef enum { SORT_NAME, SORT_TYPE, SORT_SIZE } sort_t;

/* Nummern für Knöpfe, Kontextmenü und Tasten */
enum {
    CMD_NONE, CMD_OPEN, CMD_EDIT, CMD_NEW, CMD_RENAME, CMD_COPY, CMD_PASTE, CMD_DUPLICATE,
    CMD_TRASH, CMD_PURGE, CMD_RESTORE, CMD_EMPTY,
};

typedef struct {
    char name[FS_NAME_MAX];
    size_t size;
    bool saved, builtin;
    const file_type_t *type;
} item_t;

typedef struct {
    window_t *window;
    int width, height;
    bool trash;                         /* gezeigt wird der Papierkorb */
    item_t *items;                      /* FS_MAX_FILES Plätze */
    int count, own_count, trash_count;
    uint32_t generation;                /* Stand, den die Liste zeigt */
    int selected;                       /* -1: nichts */
    int top;                            /* erste sichtbare Zeile */
    int hover;                          /* Zeile unter dem Zeiger, -1: keine */
    sort_t sort;
    bool descending;
    bool scrolling;                     /* der Rollbalken wird gezogen */

    explorer_mode_t mode;
    int confirm;                        /* worum es bei der Rückfrage geht: CMD_PURGE, CMD_EMPTY */
    char input[FS_NAME_MAX];            /* neuer Name beim Umbenennen */
    int input_len, cursor;
    int marked;                         /* so viele Bytes am Anfang ersetzt das nächste Zeichen */

    char message[128];
    bool warning;
} explorer_t;

/* Die Zwischenablage gilt für alle Dateifenster; Inhalt ist der Name einer Datei. */
static char clipboard[FS_NAME_MAX];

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

/* --- Liste ------------------------------------------------------------------------- */

static int compare(const explorer_t *e, const item_t *a, const item_t *b)
{
    int order = 0;
    if (e->sort == SORT_SIZE)
        order = a->size < b->size ? -1 : a->size > b->size;
    else if (e->sort == SORT_TYPE)
        order = strcmp(a->type->label, b->type->label);
    if (order == 0)
        order = file_name_compare(a->name, b->name);
    return e->descending ? -order : order;
}

static int list_rows(const explorer_t *e)
{
    int rows = (e->height - TOOLBAR_H - HEADER_H - STATUS_H) / ROW_H;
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

/* Liest die Liste neu; markiert bleibt dieselbe Datei - ist sie weg, ihre Nachbarin. */
static void refresh(explorer_t *e)
{
    char name[FS_NAME_MAX] = "";
    int before = e->selected;
    if (before >= 0 && before < e->count)
        strlcpy(name, e->items[before].name, sizeof(name));

    e->generation = fs_generation();
    e->count = e->own_count = e->trash_count = 0;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *own = fs_entry(i), *gone = fs_trash_entry(i);
        e->own_count += own != NULL;
        e->trash_count += gone != NULL;
        const file_t *f = e->trash ? gone : own;
        if (!f)
            continue;
        item_t item = { .size = f->size, .saved = f->saved, .builtin = f->builtin };
        strlcpy(item.name, f->name, sizeof(item.name));
        item.type = file_type(item.name);
        int k = e->count++;
        for (; k > 0 && compare(e, &e->items[k - 1], &item) > 0; k--)
            e->items[k] = e->items[k - 1];
        e->items[k] = item;
    }

    select_name(e, name);
    if (e->selected < 0 && before >= 0)
        e->selected = before < e->count ? before : e->count - 1;
    e->hover = -1;
    reveal(e);
}

static const item_t *current(const explorer_t *e)
{
    return e->selected >= 0 && e->selected < e->count ? &e->items[e->selected] : NULL;
}

static void show_folder(explorer_t *e, bool trash)
{
    e->trash = trash;
    e->selected = -1;
    e->top = 0;
    e->mode = MODE_LIST;
    say(e, false, "");
    refresh(e);
    window_set_title(e->window, trash ? "Papierkorb" : "Dateien");
    window_set_icon(e->window, trash ? ICON_TRASH : ICON_FOLDER);
}

/* --- Lage der Teile ------------------------------------------------------------------ */

typedef struct {
    const char *label;
    int command;
} tool_t;

static const tool_t own_tools[] = {
    { "Neu", CMD_NEW }, { "Öffnen", CMD_OPEN }, { "Umbenennen", CMD_RENAME },
    { "Kopie anlegen", CMD_DUPLICATE }, { "Löschen", CMD_TRASH }, { NULL, 0 },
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
    if (command == CMD_NEW)
        return true;
    if (command == CMD_EMPTY)
        return e->trash_count > 0;
    if (command == CMD_PASTE)
        return clipboard[0] != '\0';
    return current(e) != NULL;
}

static rect_t folder_rect(int i)
{
    return rect_make(6, TOOLBAR_H + 8 + i * 34, SIDEBAR_W - 12, 32);
}

/* Der Bereich der Zeilen, ohne Rollbalken */
static rect_t list_rect(const explorer_t *e)
{
    int y = TOOLBAR_H + HEADER_H;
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
 * davor sagt dasselbe. */
static bool shows_type(const explorer_t *e)
{
    return list_rect(e).w >= WIDE_LIST;
}

/* Spalten: Name füllt, was die anderen übrig lassen. */
static int column_x(const explorer_t *e, sort_t column)
{
    rect_t l = list_rect(e);
    int size = l.x + l.w - STATE_W - SIZE_W;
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

static void format_size(size_t size, char *out, size_t n)
{
    if (size < 1024)
        ksnprintf(out, n, "%u B", (uint32_t)size);
    else if (size < 1024 * 1024)
        ksnprintf(out, n, "%u,%u KB", (uint32_t)(size / 1024), (uint32_t)(size % 1024 * 10 / 1024));
    else
        ksnprintf(out, n, "%u,%u MB", (uint32_t)(size >> 20),
                  (uint32_t)((size & 0xFFFFF) * 10 >> 20));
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

static void draw_sidebar(const explorer_t *e, surface_t *s)
{
    gfx_fill(s, 0, TOOLBAR_H, SIDEBAR_W, e->height - TOOLBAR_H - STATUS_H, C_PANEL);
    gfx_fill(s, SIDEBAR_W - 1, TOOLBAR_H, 1, e->height - TOOLBAR_H - STATUS_H, C_LINE);
    for (int i = 0; i < 2; i++) {
        rect_t r = folder_rect(i);
        int count = i ? e->trash_count : e->own_count;
        char number[12];
        if (e->trash == (i == 1))
            gfx_fill(s, r.x, r.y, r.w, r.h, C_SELECTED);
        icon_draw(s, r.x + 6, r.y + 6, 20, i == 0 ? ICON_FOLDER : count ? ICON_TRASH_FULL
                                                                        : ICON_TRASH);
        ui_text(s, r.x + 34, r.y + 8, i ? "Papierkorb" : "Eigene Dateien", C_TEXT, false);
        ksnprintf(number, sizeof(number), "%d", count);
        ui_text(s, r.x + r.w - 6 - ui_text_width(number, false), r.y + 8, number, C_MUTED, false);
    }
}

static void draw_header(const explorer_t *e, surface_t *s)
{
    static const char *const labels[] = { "Name", "Art", "Größe" };
    rect_t l = list_rect(e);
    int y = TOOLBAR_H + 6;
    gfx_fill(s, l.x, TOOLBAR_H, e->width - l.x, HEADER_H, C_BACKGROUND);
    gfx_fill(s, l.x, TOOLBAR_H + HEADER_H - 1, e->width - l.x, 1, C_LINE);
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
    ui_text(s, l.x + l.w - STATE_W + 6, y, "Stand", C_MUTED, false);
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

static void draw_list(const explorer_t *e, surface_t *s)
{
    rect_t l = list_rect(e);
    gfx_fill(s, l.x, l.y, l.w + SCROLL_W, l.h, C_BACKGROUND);

    for (int i = e->top; i < e->count && i < e->top + list_rows(e) + 1; i++) {
        const item_t *item = &e->items[i];
        rect_t r = row_rect(e, i);
        int y = r.y + (ROW_H - FONT_H) / 2;
        char size[24];
        if (r.y + r.h > l.y + l.h)
            break;
        if (i == e->selected || i == e->hover)
            gfx_fill(s, r.x + 4, r.y, r.w - 8, r.h, i == e->selected ? C_SELECTED : C_HOVER);
        icon_draw(s, r.x + 12, r.y + 4, 20, item->type->icon);
        if (!(e->mode == MODE_RENAME && i == e->selected))
            clipped(s, r.x + 40, y, column_x(e, SORT_TYPE) - r.x - 52, item->name, C_TEXT);
        if (shows_type(e))
            ui_text(s, column_x(e, SORT_TYPE), y, item->type->label, C_MUTED, false);
        format_size(item->size, size, sizeof(size));
        ui_text(s, column_x(e, SORT_SIZE), y, size, C_MUTED, false);
        ui_text(s, r.x + r.w - STATE_W + 6, y,
                item->builtin ? "mitgeliefert" : item->saved ? "gesichert" : "nicht gesichert",
                item->saved || item->builtin ? C_MUTED : C_ERROR, false);
    }
    if (e->count == 0) {
        const char *text = e->trash ? "Der Papierkorb ist leer."
                                    : "Hier ist noch nichts - \"Neu\" legt eine Datei an.";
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
    char text[160], size[24];
    gfx_fill(s, 0, y, e->width, STATUS_H, C_PANEL);
    gfx_fill(s, 0, y, e->width, 1, C_LINE);

    size_t total = 0;
    for (int i = 0; i < e->count; i++)
        total += e->items[i].size;
    format_size(total, size, sizeof(size));
    if (e->message[0])
        strlcpy(text, e->message, sizeof(text));
    else
        ksnprintf(text, sizeof(text), "%d %s, %s", e->count, e->count == 1 ? "Datei" : "Dateien",
                  size);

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
    char text[128];
    if (e->confirm == CMD_EMPTY)
        ksnprintf(text, sizeof(text), e->trash_count == 1 ? "Die Datei im Papierkorb endgültig löschen?"
                                                          : "Alle %d Dateien im Papierkorb endgültig löschen?",
                  e->trash_count);
    else
        ksnprintf(text, sizeof(text), "\"%s\" endgültig löschen?",
                  current(e) ? current(e)->name : "");
    gfx_darken(s, 0, 0, e->width, e->height, 25);
    gfx_fill(s, c.x, c.y, c.w, c.h, C_BACKGROUND);
    gfx_frame(s, c.x, c.y, c.w, c.h, C_ACCENT);
    clipped(s, c.x + 20, c.y + 22, c.w - 40, text, C_TEXT);
    ui_text(s, c.x + 20, c.y + 46, "Das lässt sich nicht rückgängig machen.", C_MUTED, false);
    ui_button(s, confirm_button(e, true), "Löschen (J)", true);
    ui_button(s, confirm_button(e, false), "Zurück (N)", false);
}

static void draw(const explorer_t *e)
{
    surface_t *s = window_surface(e->window);
    draw_toolbar(e, s);
    draw_sidebar(e, s);
    draw_header(e, s);
    draw_list(e, s);
    draw_status(e, s);
    if (e->mode == MODE_CONFIRM)
        draw_confirm(e, s);
    window_invalidate(e->window, 0, 0, e->width, e->height);
}

/* --- Umbenennen ------------------------------------------------------------------------ */

static void start_rename(explorer_t *e)
{
    const item_t *item = current(e);
    if (!item || e->trash)
        return;
    strlcpy(e->input, item->name, sizeof(e->input));
    e->input_len = (int)strlen(e->input);
    /* Markiert ist der Name ohne Endung: Lostippen ersetzt ihn. */
    e->marked = e->input_len;
    for (int i = e->input_len - 1; i > 0; i--) {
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
    const item_t *item = current(e);
    if (e->mode != MODE_RENAME)
        return true;
    if (!item || strcmp(item->name, e->input) == 0) {
        e->mode = MODE_LIST;
        say(e, false, "");
        return true;
    }
    int err = fs_rename(item->name, e->input);
    if (err != FS_OK) {
        if (err == FS_ERR_NAME)
            say(e, true, "Der Name geht nicht - erlaubt sind Buchstaben, Ziffern, Punkt, - und _");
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
        /* Leerzeichen gehen in Dateinamen hier nicht; ein Bindestrich schon. */
        if (key == ' ')
            key = '-';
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
    const item_t *item = current(e);
    if (!item)
        return;
    if (e->trash) {
        say(e, false, "Im Papierkorb lässt sich nichts öffnen - erst zurückholen.");
        return;
    }
    const char *app = in_editor ? "editor" : item->type->app;
    if (!app) {
        /* Unbekannte Endung: Sieht der Inhalt nach Text aus, nimmt ihn der Editor. */
        char *data;
        size_t size;
        int err = fs_read(item->name, &data, &size);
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
    if (!gui_launch_with(app, item->name))
        say(e, true, "Das Programm ließ sich nicht starten.");
}

static void new_file(explorer_t *e)
{
    char name[FS_NAME_MAX];
    int err = fs_unique_name("neu.txt", name) ? fs_write(name, "", 0, false) : FS_ERR_FULL;
    if (err != FS_OK) {
        say_error(e, "Anlegen geht nicht", err);
        return;
    }
    refresh(e);
    select_name(e, name);
    start_rename(e);
}

static void copy_file(explorer_t *e, const char *source)
{
    char *data, name[FS_NAME_MAX], text[128];
    size_t size;
    int err = fs_read(source, &data, &size);
    if (err == FS_OK) {
        err = fs_unique_name(source, name) ? fs_write(name, data, size, false) : FS_ERR_FULL;
        kfree(data);
    }
    if (err != FS_OK) {
        say_error(e, "Kopieren geht nicht", err);
        return;
    }
    refresh(e);
    select_name(e, name);
    ksnprintf(text, sizeof(text), "Kopie angelegt: %s", name);
    say(e, false, text);
}

static void ask(explorer_t *e, int command)
{
    e->confirm = command;
    e->mode = MODE_CONFIRM;
    sound_play(SOUND_NOTIFY);
}

static void confirmed(explorer_t *e)
{
    char text[128];
    e->mode = MODE_LIST;
    if (e->confirm == CMD_EMPTY) {
        ksnprintf(text, sizeof(text), "Papierkorb geleert (%d)", fs_empty_trash());
        say(e, false, text);
    } else if (current(e)) {
        const char *name = current(e)->name;
        int err = e->trash ? fs_purge(name) : fs_remove(name);
        if (err != FS_OK)
            say_error(e, "Löschen geht nicht", err);
        else
            say(e, false, "Endgültig gelöscht.");
    }
    refresh(e);
}

static void run(explorer_t *e, int command)
{
    char text[128], name[FS_NAME_MAX];
    int err;
    if (!finish_rename(e))
        return;
    say(e, false, "");
    if (!possible(e, command))
        return;
    const item_t *item = current(e);

    switch (command) {
    case CMD_OPEN:
    case CMD_EDIT:
        open_item(e, command == CMD_EDIT);
        break;
    case CMD_NEW:
        if (!e->trash)
            new_file(e);
        break;
    case CMD_RENAME:
        start_rename(e);
        break;
    case CMD_COPY:
        if (e->trash)
            break;
        strlcpy(clipboard, item->name, sizeof(clipboard));
        ksnprintf(text, sizeof(text), "Kopiert: %s   (Strg+V fügt sie ein)", item->name);
        say(e, false, text);
        break;
    case CMD_PASTE:
        if (!e->trash)
            copy_file(e, clipboard);
        break;
    case CMD_DUPLICATE:
        if (!e->trash)
            copy_file(e, item->name);
        break;
    case CMD_TRASH:
        if (e->trash) {
            ask(e, CMD_PURGE);
            break;
        }
        ksnprintf(text, sizeof(text), "Im Papierkorb: %s", item->name);
        err = fs_trash(item->name);
        if (err == FS_OK)
            say(e, false, text);
        else
            say_error(e, "Löschen geht nicht", err);
        refresh(e);
        break;
    case CMD_PURGE:
    case CMD_EMPTY:
        ask(e, command);
        break;
    case CMD_RESTORE:
        if (!e->trash)
            break;
        err = fs_restore(item->name, name);
        if (err == FS_OK) {
            ksnprintf(text, sizeof(text), "Zurückgeholt: %s", name);
            say(e, false, text);
        } else {
            say_error(e, "Zurückholen geht nicht", err);
        }
        refresh(e);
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
        if (key == 3)                   /* Strg+C */
            run(e, CMD_COPY);
        else if (key == 22)             /* Strg+V */
            run(e, CMD_PASTE);
        else if (key == 14)             /* Strg+N */
            run(e, CMD_NEW);
        return;
    }
    switch (key) {
    case KEY_UP:        move_selection(e, e->selected - 1); break;
    case KEY_DOWN:      move_selection(e, e->selected + 1); break;
    case KEY_PAGE_UP:   move_selection(e, e->selected - page); break;
    case KEY_PAGE_DOWN: move_selection(e, e->selected + page); break;
    case KEY_HOME:      move_selection(e, 0); break;
    case KEY_END:       move_selection(e, e->count - 1); break;
    case '\n':          run(e, e->trash ? CMD_RESTORE : CMD_OPEN); break;
    case '\t':          show_folder(e, !e->trash); break;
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
    for (int i = 0; i < 2; i++) {
        if (rect_contains(folder_rect(i), ev->x, ev->y)) {
            show_folder(e, i == 1);
            return;
        }
    }
    if (rect_contains(scrollbar_rect(e), ev->x, ev->y)) {
        e->scrolling = true;
        scroll_to(e, ev->y);
        return;
    }
    if (ev->x >= SIDEBAR_W && ev->y >= TOOLBAR_H && ev->y < TOOLBAR_H + HEADER_H) {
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
        if (again)
            run(e, e->trash ? CMD_RESTORE : CMD_OPEN);
    }
}

static void context_menu(explorer_t *e, const event_t *ev)
{
    if (e->mode == MODE_CONFIRM || !finish_rename(e))
        return;
    if (!rect_contains(list_rect(e), ev->x, ev->y))
        return;
    e->selected = row_at(e, ev->x, ev->y);
    const item_t *item = current(e);

    if (e->trash) {
        const menu_item_t items[] = {
            { "Zurückholen", "Enter", CMD_RESTORE, !item },
            { "Endgültig löschen ...", "Entf", CMD_PURGE, !item },
            { NULL, NULL, 0, false },
            { "Papierkorb leeren ...", NULL, CMD_EMPTY, e->trash_count == 0 },
        };
        window_show_menu(e->window, ev->x, ev->y, items, 4);
    } else if (item) {
        const menu_item_t items[] = {
            { "Öffnen", "Enter", CMD_OPEN, false },
            { "Im Texteditor öffnen", NULL, CMD_EDIT, file_is_picture(item->name) },
            { NULL, NULL, 0, false },
            { "Kopieren", "Strg+C", CMD_COPY, false },
            { "Kopie anlegen", NULL, CMD_DUPLICATE, false },
            { "Umbenennen", "F2", CMD_RENAME, false },
            { NULL, NULL, 0, false },
            { "Löschen", "Entf", CMD_TRASH, false },
        };
        window_show_menu(e->window, ev->x, ev->y, items, 8);
    } else {
        const menu_item_t items[] = {
            { "Neue Datei", "Strg+N", CMD_NEW, false },
            { "Einfügen", "Strg+V", CMD_PASTE, !clipboard[0] },
        };
        window_show_menu(e->window, ev->x, ev->y, items, 2);
    }
}

void explorer_app(void *arg)
{
    char *place = arg;
    bool empty = place && strcmp(place, "leeren") == 0;
    bool trash = empty || (place && strcmp(place, "papierkorb") == 0);
    kfree(place);

    explorer_t *e = kzalloc(sizeof(*e));
    if (e) {
        e->items = kmalloc(FS_MAX_FILES * sizeof(item_t));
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
    show_folder(e, trash);
    if (empty && e->trash_count > 0)
        ask(e, CMD_EMPTY);
    draw(e);

    for (;;) {
        event_t ev;
        if (!window_get_event(e->window, &ev, 400)) {
            /* Hat ein anderes Programm etwas geändert? (Nicht mitten in einer Eingabe.) */
            if (e->generation == fs_generation() || e->mode != MODE_LIST)
                continue;
            refresh(e);
            draw(e);
            continue;
        }
        if (ev.type == EV_CLOSE)
            break;
        if (ev.type == EV_MOUSE_MOVE && !e->scrolling) {
            int row = e->mode == MODE_LIST ? row_at(e, ev.x, ev.y) : -1;
            if (row == e->hover)
                continue;               /* nichts Sichtbares hat sich geändert */
            e->hover = row;
        } else if (ev.type == EV_MOUSE_MOVE) {
            scroll_to(e, ev.y);
        } else if (ev.type == EV_MOUSE_UP) {
            e->scrolling = false;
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
