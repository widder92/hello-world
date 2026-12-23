/*
 * Einstellungen: links die Bereiche, rechts deren Seite.
 *
 * Die Seiten sind Funktionen, die ihre Bedienelemente jedes Mal neu aufzählen:
 * einmal, um eine Eingabe zu verarbeiten, und danach noch einmal zum Zeichnen.
 * Ein Element hat keine eigenen Daten, nur eine laufende Nummer - an ihr
 * hängt, welches gerade gedrückt ist und welches die Tastatur bedient.
 *
 * Tastatur: Tab und Pfeile wandern, Leertaste oder Enter lösen aus,
 * Bild auf/ab wechseln den Bereich, Esc führt zurück zu den Bereichen.
 */
#include "apps.h"
#include "background.h"
#include "console.h"
#include "filetype.h"
#include "font.h"
#include "fs.h"
#include "gui.h"
#include "input.h"
#include "listing.h"
#include "memory.h"
#include "net.h"
#include "settings.h"
#include "shell.h"
#include "sound.h"
#include "storage.h"
#include "string.h"
#include "task.h"
#include "time.h"
#include "update.h"

#define WIDTH    732
#define HEIGHT   476
#define NAV_W    196
#define NAV_ROW  40
#define LEFT     (NAV_W + 28)
#define CONTENT  (WIDTH - LEFT - 28)    /* nutzbare Breite einer Seite */
#define TOP      78                     /* hier beginnt der Inhalt */
#define LINE     20
#define ELEMENTS 48
#define LIST_ROWS 5
#define LIST_ROW 22

#define C_BACKGROUND RGB(255, 255, 255)
#define C_PANEL      RGB(240, 243, 249)
#define C_LINE       RGB(216, 221, 230)
#define C_TEXT       RGB(34, 38, 48)
#define C_MUTED      RGB(110, 116, 130)
#define C_ACCENT     RGB(48, 104, 196)
#define C_SELECTED   RGB(204, 224, 252)
#define C_FIELD      RGB(168, 176, 192)
#define C_ERROR      RGB(188, 44, 44)

enum { PAGE_DESKTOP, PAGE_SOUND, PAGE_MOUSE, PAGE_KEYBOARD, PAGE_CLOCK, PAGE_NETWORK,
       PAGE_STORAGE, PAGE_UPDATE, PAGE_COUNT };

typedef enum { IN_NONE, IN_PRESS, IN_DRAG, IN_RELEASE, IN_KEY, IN_WHEEL } input_t;

typedef struct {
    window_t *window;
    surface_t *s;
    int page;

    /* Die Eingabe, um die es in diesem Durchgang geht */
    input_t input;
    int x, y, clicks, steps;
    int key;                            /* 0, sobald sie jemand verarbeitet hat */

    int count;                          /* so viele Elemente kamen in diesem Durchgang schon */
    bool usable[ELEMENTS];
    int pressed, focus;                 /* Nummer des Elements oder -1 */
    bool keyboard;                      /* zuletzt per Tastatur bedient: Rahmen zeigen */

    /* Seite "Darstellung": alle Bilder unter den eigenen Dateien */
    char (*pictures)[FS_PATH_MAX];
    int picture_count, picture_top, picture_cursor;
    uint32_t generation;
    bool listed;

    char typed[48];                     /* Testfeld der Tastatur */
    bool folder_open;                   /* Testfeld für den Doppelklick */
} app_t;

/* --- Bausteine ------------------------------------------------------------------------- */

static void text(app_t *a, int x, int y, const char *line, color_t color)
{
    ui_text(a->s, x, y, line, color, false);
}

/* Fließtext, umbrochen auf die Breite w; liefert die Höhe darunter. */
static int paragraph(app_t *a, int x, int y, int w, const char *words, color_t color)
{
    char line[256];
    while (*words) {
        size_t fits = 0, n = 0;
        while (words[n] && n < sizeof(line) - 1) {
            size_t end = n;
            while (words[end] && words[end] != ' ' && end < sizeof(line) - 1)
                end++;
            memcpy(line, words, end);
            line[end] = '\0';
            if (fits && ui_text_width(line, false) > w)
                break;
            fits = end;
            n = end;
            while (words[n] == ' ')
                n++;
        }
        memcpy(line, words, fits);
        line[fits] = '\0';
        text(a, x, y, line, color);
        y += LINE;
        words += fits;
        while (*words == ' ')
            words++;
    }
    return y;
}

static void section(app_t *a, int y, const char *title)
{
    ui_text(a->s, LEFT, y, title, C_TEXT, true);
}

static void row(app_t *a, int y, const char *label, const char *value)
{
    text(a, LEFT, y, label, C_MUTED);
    text(a, LEFT + 146, y, value, C_TEXT);
}

/* Geglättete Kreisscheibe; (cx, cy) und r in halben Pixeln */
static void disc(app_t *a, int cx, int cy, int r, color_t color)
{
    for (int y = (cy - r) / 2; y <= (cy + r) / 2; y++) {
        for (int x = (cx - r) / 2; x <= (cx + r) / 2; x++) {
            int hits = 0;
            for (int i = 0; i < 16; i++) {
                int dx = 8 * x + 2 * (i % 4) + 1 - 4 * cx, dy = 8 * y + 2 * (i / 4) + 1 - 4 * cy;
                hits += dx * dx + dy * dy <= 16 * r * r;
            }
            gfx_fill_alpha(a->s, x, y, 1, 1, color, hits * 255 / 16);
        }
    }
}

/* Das nächste Bedienelement; liefert seine Nummer. */
static int element(app_t *a, rect_t r, bool usable)
{
    int id = a->count < ELEMENTS - 1 ? a->count++ : ELEMENTS - 1;
    a->usable[id] = usable;
    if (!usable)
        return id;
    if (a->input == IN_PRESS && rect_contains(r, a->x, a->y)) {
        a->pressed = a->focus = id;
        a->keyboard = false;
    }
    if (a->keyboard && a->focus == id)
        gfx_frame(a->s, r.x - 3, r.y - 3, r.w + 6, r.h + 6, C_ACCENT);
    return id;
}

/* Wurde es gerade ausgelöst - angeklickt oder mit Leertaste bzw. Enter? */
static bool fired(app_t *a, int id, rect_t r)
{
    if (!a->usable[id])
        return false;
    if (a->input == IN_RELEASE && a->pressed == id && rect_contains(r, a->x, a->y))
        return true;
    if (a->input == IN_KEY && a->focus == id && (a->key == '\n' || a->key == ' ')) {
        a->key = 0;
        return true;
    }
    return false;
}

/* Ein Knopf; *x rückt hinter ihn, damit der nächste folgen kann. */
static bool button(app_t *a, int *x, int y, const char *label, bool usable)
{
    rect_t r = rect_make(*x, y, ui_text_width(label, false) + 32, 30);
    int id = element(a, r, usable);
    if (usable) {
        ui_button(a->s, r, label, false);
    } else {
        gfx_fill(a->s, r.x, r.y, r.w, r.h, C_PANEL);
        gfx_frame(a->s, r.x, r.y, r.w, r.h, C_LINE);
        text(a, r.x + 16, r.y + 7, label, RGB(160, 166, 180));
    }
    *x += r.w + 8;
    return fired(a, id, r);
}

/* Ein Punkt zur Auswahl; true, wenn der Benutzer ihn gewählt hat. */
static bool choice(app_t *a, int x, int y, const char *label, bool selected)
{
    rect_t r = rect_make(x, y, 24 + ui_text_width(label, false) + 4, LINE);
    int id = element(a, r, true);
    disc(a, 2 * x + 17, 2 * y + 19, 16, selected ? C_ACCENT : C_FIELD);
    disc(a, 2 * x + 17, 2 * y + 19, selected ? 7 : 13, C_BACKGROUND);
    text(a, x + 24, y + 2, label, C_TEXT);
    return fired(a, id, r);
}

/* Ein Schalter; true, wenn er gerade umgelegt wurde. */
static bool toggle(app_t *a, int x, int y, const char *label, bool on)
{
    rect_t r = rect_make(x, y, 50 + ui_text_width(label, false) + 4, 22);
    int id = element(a, r, true);
    color_t color = on ? C_ACCENT : C_FIELD;
    disc(a, 2 * x + 20, 2 * y + 22, 20, color);
    disc(a, 2 * x + 60, 2 * y + 22, 20, color);
    gfx_fill(a->s, x + 10, y + 1, 20, 20, color);
    disc(a, 2 * x + (on ? 60 : 20), 2 * y + 22, 14, C_BACKGROUND);
    text(a, x + 50, y + 3, label, C_TEXT);
    return fired(a, id, r);
}

/* Ein Schieberegler; true, wenn sich *value geändert hat. */
static bool slider(app_t *a, int x, int y, int w, int min, int max, int step, int *value)
{
    rect_t r = rect_make(x - 8, y, w + 16, 24);
    int id = element(a, r, true), before = *value;
    if ((a->input == IN_PRESS || a->input == IN_DRAG) && a->pressed == id) {
        int at = a->x < x ? 0 : a->x > x + w ? w : a->x - x;
        *value = min + (at * (max - min) + w / 2) / w;
    } else if (a->input == IN_KEY && a->focus == id &&
               (a->key == KEY_LEFT || a->key == KEY_RIGHT)) {
        *value += a->key == KEY_RIGHT ? step : -step;
        *value = *value < min ? min : *value > max ? max : *value;
        a->key = 0;
    }
    int knob = (*value - min) * w / (max - min);
    gfx_fill(a->s, x, y + 10, w, 4, C_LINE);
    gfx_fill(a->s, x, y + 10, knob, 4, C_ACCENT);
    disc(a, 2 * (x + knob), 2 * y + 24, 17, C_ACCENT);
    disc(a, 2 * (x + knob), 2 * y + 24, 9, C_BACKGROUND);
    return *value != before;
}

/* --- Darstellung -------------------------------------------------------------------------- */

/* Sucht alle Bilder unter den eigenen Dateien, sortiert nach ihrem Pfad. */
static void find_pictures(app_t *a)
{
    if (a->listed && a->generation == fs_generation())
        return;
    a->generation = fs_generation();
    a->listed = true;
    kfree(a->pictures);
    a->picture_count = 0;

    int count = 0;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *f = fs_entry(i);
        count += f && !f->folder && file_is_picture(f->path);
    }
    a->pictures = count ? kmalloc((size_t)count * FS_PATH_MAX) : NULL;
    for (int i = 0; a->pictures && i < FS_MAX_FILES && a->picture_count < count; i++) {
        const file_t *f = fs_entry(i);
        if (!f || f->folder || !file_is_picture(f->path))
            continue;
        /* an der richtigen Stelle einfügen */
        int at = a->picture_count++;
        for (; at > 0 && file_name_compare(f->path, a->pictures[at - 1]) < 0; at--)
            memcpy(a->pictures[at], a->pictures[at - 1], FS_PATH_MAX);
        strlcpy(a->pictures[at], f->path, FS_PATH_MAX);
    }
    if (a->picture_cursor >= a->picture_count)
        a->picture_cursor = a->picture_count ? a->picture_count - 1 : 0;
}

static void scroll_pictures(app_t *a, int top)
{
    int last = a->picture_count - LIST_ROWS;
    a->picture_top = top > last ? last : top;
    if (a->picture_top < 0)
        a->picture_top = 0;
}

/* Die Liste der Bilder ist ein einziges Element mit einer eigenen Schreibmarke. */
static void picture_list(app_t *a, int y)
{
    rect_t r = rect_make(LEFT, y, CONTENT, LIST_ROWS * LIST_ROW + 2);
    int id = element(a, r, a->picture_count > 0);
    char active[FS_PATH_MAX] = "";
    if (setting(SET_PICTURE))
        settings_picture_name(active);

    int chosen = -1;
    if (a->input == IN_WHEEL) {
        scroll_pictures(a, a->picture_top - 2 * a->steps);
    } else if (a->input == IN_PRESS && a->pressed == id) {
        int at = a->picture_top + (a->y - y - 1) / LIST_ROW;
        if (at < a->picture_count)
            chosen = a->picture_cursor = at;
    } else if (a->input == IN_KEY && a->focus == id && a->picture_count > 0) {
        int step = a->key == KEY_DOWN ? 1 : a->key == KEY_UP ? -1 : 0;
        int next = a->picture_cursor + step;
        if (step && next >= 0 && next < a->picture_count) {
            a->picture_cursor = next;   /* an den Enden wandert die Marke aus der Liste hinaus */
            if (next < a->picture_top)
                scroll_pictures(a, next);
            else if (next >= a->picture_top + LIST_ROWS)
                scroll_pictures(a, next - LIST_ROWS + 1);
            a->key = 0;
        } else if (a->key == '\n' || a->key == ' ') {
            chosen = a->picture_cursor;
            a->key = 0;
        }
    }
    if (chosen >= 0)
        settings_use_picture(a->pictures[chosen]);
    scroll_pictures(a, a->picture_top);

    gfx_frame(a->s, r.x, r.y, r.w, r.h, C_LINE);
    if (a->picture_count == 0) {
        paragraph(a, r.x + 12, r.y + 12, r.w - 24,
                  "Unter den eigenen Dateien ist noch kein Bild (PNG, JPEG oder GIF). Lege eines unter "
                  "Windows in den Ordner DATEIEN des HelloOS-Datenträgers, oder öffne hier im Browser "
                  "die Adresse eines Bilds - dann wird es gespeichert.", C_MUTED);
        return;
    }
    rect_t clip = a->s->clip;
    gfx_set_clip(a->s, rect_make(r.x + 1, r.y + 1, r.w - 2, r.h - 2));
    for (int i = 0; i < LIST_ROWS && a->picture_top + i < a->picture_count; i++) {
        const char *path = a->pictures[a->picture_top + i];
        int line = r.y + 1 + i * LIST_ROW;
        bool current = *active && strcmp(path, active) == 0;
        if (current)
            gfx_fill(a->s, r.x + 1, line, r.w - 2, LIST_ROW, C_SELECTED);
        icon_draw(a->s, r.x + 8, line + 3, 16, ICON_PICTURE);
        text(a, r.x + 32, line + 3, path, C_TEXT);
        if (a->keyboard && a->focus == id && a->picture_top + i == a->picture_cursor)
            gfx_frame(a->s, r.x + 2, line, r.w - 4, LIST_ROW, C_ACCENT);
    }
    if (a->picture_count > LIST_ROWS) { /* wo in der Liste das ist */
        int track = r.h - 6, h = track * LIST_ROWS / a->picture_count;
        h = h < 16 ? 16 : h;
        int at = (track - h) * a->picture_top / (a->picture_count - LIST_ROWS);
        gfx_fill(a->s, r.x + r.w - 12, r.y + 1, 11, r.h - 2, C_PANEL);
        gfx_fill(a->s, r.x + r.w - 9, r.y + 3 + at, 5, h, C_FIELD);
    }
    gfx_set_clip(a->s, clip);
}

static void page_desktop(app_t *a)
{
    find_pictures(a);
    section(a, TOP, "Farbverlauf");
    int gap = 14, w = (CONTENT - 3 * gap) / 4;
    for (int i = 0; i < BACKDROP_COUNT; i++) {
        rect_t r = rect_make(LEFT + i % 4 * (w + gap), TOP + 26 + i / 4 * 84, w, 54);
        rect_t all = rect_make(r.x, r.y, r.w, r.h + 20);
        int id = element(a, all, true);
        bool current = !setting(SET_PICTURE) && setting(SET_BACKDROP) == i;
        if (current)
            gfx_fill(a->s, r.x - 3, r.y - 3, r.w + 6, r.h + 6, C_ACCENT);
        gfx_gradient(a->s, r.x, r.y, r.w, r.h, backdrops[i].top, backdrops[i].bottom);
        ui_text(a->s, r.x + (w - ui_text_width(backdrops[i].name, current)) / 2, r.y + r.h + 4,
                backdrops[i].name, current ? C_ACCENT : C_TEXT, current);
        if (fired(a, id, all))
            setting_set(SET_BACKDROP, i);
    }
    section(a, TOP + 200, "Eigenes Bild");
    picture_list(a, TOP + 226);

    char name[FS_PATH_MAX], line[FS_PATH_MAX + 40];
    const char *note = settings_picture_note();
    settings_picture_name(name);
    if (*note)
        text(a, LEFT, TOP + 348, note, C_TEXT);
    else if (setting(SET_PICTURE) && !fs_find(name)) {
        ksnprintf(line, sizeof(line), "Hintergrund ist eine Kopie von %s.", name);
        text(a, LEFT, TOP + 348, line, C_MUTED);
    }
}

/* --- Ton ------------------------------------------------------------------------------------ */

static void page_sound(app_t *a)
{
    char line[32];
    if (!sound_available()) {
        paragraph(a, LEFT, TOP, CONTENT,
                  "HelloOS hat keine Soundkarte gefunden, die es ansprechen kann. Unterstützt wird "
                  "Ton über Intel HD Audio - das steckt in den meisten PCs und Notebooks.", C_TEXT);
        return;
    }
    int volume = sound_volume();
    section(a, TOP, "Lautstärke");
    if (slider(a, LEFT + 8, TOP + 30, 340, 0, 100, 5, &volume)) {
        sound_set_volume(volume);
        gui_refresh_taskbar();
    }
    ksnprintf(line, sizeof(line), volume ? "%d %%" : "stumm", volume);
    text(a, LEFT + 376, TOP + 34, line, C_TEXT);
    int x = LEFT;
    if (button(a, &x, TOP + 72, "Klang ausprobieren", volume > 0))
        sound_play(SOUND_NOTIFY);

    section(a, TOP + 132, "Ausgabe");
    paragraph(a, LEFT, TOP + 158, CONTENT, sound_describe(), C_MUTED);
}

/* --- Maus -------------------------------------------------------------------------------------- */

static void page_mouse(app_t *a)
{
    static const struct {
        const char *label;
        int ms;
    } speeds[] = { { "gemütlich", 700 }, { "normal", 450 }, { "schnell", 300 } };

    int speed = setting(SET_MOUSE_SPEED);
    section(a, TOP, "Tempo des Mauszeigers");
    text(a, LEFT, TOP + 34, "langsam", C_MUTED);
    if (slider(a, LEFT + 76, TOP + 30, 260, 1, 9, 1, &speed))
        setting_set(SET_MOUSE_SPEED, speed);
    text(a, LEFT + 354, TOP + 34, "schnell", C_MUTED);

    section(a, TOP + 82, "Tasten");
    if (toggle(a, LEFT, TOP + 108, "Linke und rechte Maustaste vertauschen (für Linkshänder)",
               setting(SET_MOUSE_SWAP)))
        setting_set(SET_MOUSE_SWAP, !setting(SET_MOUSE_SWAP));

    section(a, TOP + 162, "Doppelklick");
    for (int i = 0; i < 3; i++) {
        if (choice(a, LEFT + i * 130, TOP + 190, speeds[i].label,
                   setting(SET_DOUBLE_CLICK) == speeds[i].ms))
            setting_set(SET_DOUBLE_CLICK, speeds[i].ms);
    }
    rect_t test = rect_make(LEFT, TOP + 226, 260, 84);
    gfx_fill(a->s, test.x, test.y, test.w, test.h, a->folder_open ? C_SELECTED : C_PANEL);
    gfx_frame(a->s, test.x, test.y, test.w, test.h, C_LINE);
    icon_draw(a->s, test.x + 18, test.y + 18, 48, a->folder_open ? ICON_TEXT : ICON_FOLDER);
    text(a, test.x + 84, test.y + 24, "Zum Ausprobieren", C_TEXT);
    text(a, test.x + 84, test.y + 44, "hier doppelt klicken", C_MUTED);
    if (a->input == IN_PRESS && a->clicks == 2 && rect_contains(test, a->x, a->y))
        a->folder_open = !a->folder_open;
}

/* --- Tastatur ---------------------------------------------------------------------------------- */

static void page_keyboard(app_t *a)
{
    section(a, TOP, "Belegung");
    if (choice(a, LEFT, TOP + 28, "Deutsch (QWERTZ)", setting(SET_KEYBOARD) == 0))
        setting_set(SET_KEYBOARD, 0);
    if (choice(a, LEFT, TOP + 56, "Englisch, USA (QWERTY)", setting(SET_KEYBOARD) == 1))
        setting_set(SET_KEYBOARD, 1);

    section(a, TOP + 106, "Zum Ausprobieren");
    rect_t field = rect_make(LEFT, TOP + 134, 340, 30);
    int id = element(a, field, true);
    size_t length = strlen(a->typed);
    if (a->input == IN_KEY && a->focus == id) {
        if (a->key == '\b' && length > 0) {
            do                          /* ein Zeichen kann aus mehreren Bytes bestehen */
                length--;
            while (length > 0 && ((uint8_t)a->typed[length] & 0xC0) == 0x80);
            a->typed[length] = '\0';
            a->key = 0;
        } else if (a->key >= ' ' && a->key < 0x800 && a->key != 127) {
            if (length + 2 < sizeof(a->typed) &&
                ui_text_width(a->typed, false) < field.w - 36) {
                if (a->key >= 0x80) {
                    a->typed[length++] = (char)(0xC0 | (a->key >> 6));
                    a->typed[length++] = (char)(0x80 | (a->key & 0x3F));
                } else {
                    a->typed[length++] = (char)a->key;
                }
                a->typed[length] = '\0';
            }
            a->key = 0;
        }
    }
    gfx_frame(a->s, field.x, field.y, field.w, field.h, a->focus == id ? C_ACCENT : C_FIELD);
    if (length || a->focus == id)
        text(a, field.x + 10, field.y + 7, a->typed, C_TEXT);
    else
        text(a, field.x + 10, field.y + 7, "Hier klicken und tippen", C_MUTED);
    if (a->focus == id)
        gfx_fill(a->s, field.x + 11 + ui_text_width(a->typed, false), field.y + 6, 1, 18, C_TEXT);

    paragraph(a, LEFT, TOP + 180, CONTENT,
              "Bei deutscher Belegung schreibt die rechte Alt-Taste (AltGr) die Zeichen "
              "@ { [ ] } \\ ~ | und µ.", C_MUTED);
}

/* --- Uhrzeit ------------------------------------------------------------------------------------ */

static void page_clock(app_t *a)
{
    static const char *const days[] = { "Donnerstag", "Freitag", "Samstag", "Sonntag", "Montag",
                                        "Dienstag", "Mittwoch" };
    static const struct {
        const char *label;
        int minutes;
    } steps[] = { { "- 1 Std.", -60 }, { "+ 1 Std.", 60 }, { "- 1 Min.", -1 }, { "+ 1 Min.", 1 } };
    char line[64];
    datetime_t now;
    time_now(&now);
    ksnprintf(line, sizeof(line), "%02u:%02u:%02u", now.hour, now.minute, now.second);
    if (font_available())
        font_draw(a->s, LEFT, TOP + 30, line, strlen(line), 34, FONT_BOLD, C_TEXT);
    else
        gfx_text_scaled(a->s, LEFT, TOP, line, C_TEXT, 2);
    ksnprintf(line, sizeof(line), "%s, %u.%u.%u", days[time_epoch_ms() / 86400000 % 7], now.day,
              now.month, now.year);
    text(a, LEFT, TOP + 44, line, C_MUTED);

    section(a, TOP + 84, "Die Uhr des Rechners läuft in ...");
    bool utc = setting(SET_CLOCK_UTC);
    if (choice(a, LEFT, TOP + 112, "Ortszeit - so stellt Windows sie", !utc))
        setting_set(SET_CLOCK_UTC, 0);
    if (choice(a, LEFT, TOP + 140, "Weltzeit - so halten es Linux und Macs", utc))
        setting_set(SET_CLOCK_UTC, 1);
    text(a, LEFT + 24, TOP + 164, "HelloOS rechnet dann die deutsche Zeit aus, samt Sommerzeit.",
         C_MUTED);

    int shift = setting(SET_CLOCK_SHIFT), size = shift < 0 ? -shift : shift, x = LEFT;
    section(a, TOP + 208, "Geht sie trotzdem falsch?");
    for (int i = 0; i < 4; i++) {
        if (button(a, &x, TOP + 234, steps[i].label, true))
            setting_set(SET_CLOCK_SHIFT, shift + steps[i].minutes);
    }
    if (button(a, &x, TOP + 234, "Zurücksetzen", shift != 0))
        setting_set(SET_CLOCK_SHIFT, 0);
    if (shift)
        ksnprintf(line, sizeof(line), "Korrektur: %s%d Std. %d Min.", shift < 0 ? "- " : "+ ",
                  size / 60, size % 60);
    else
        strlcpy(line, "Keine Korrektur eingestellt.", sizeof(line));
    text(a, LEFT, TOP + 280, line, C_TEXT);
    paragraph(a, LEFT, TOP + 306, CONTENT,
              "Die Uhr des Rechners selbst bleibt unverändert - andere Systeme auf diesem Rechner "
              "merken davon nichts.", C_MUTED);
}

/* --- Netzwerk ------------------------------------------------------------------------------------- */

static void page_network(app_t *a)
{
    net_info_t net;
    net_get_info(&net);
    if (!net.present) {
        paragraph(a, LEFT, TOP, CONTENT,
                  "HelloOS hat keine Netzwerkkarte gefunden, die es ansprechen kann. Unterstützt "
                  "werden Netzwerkkarten von Intel mit Kabel, aber kein WLAN.", C_TEXT);
        return;
    }
    section(a, TOP, !net.link ? "Kein Netzwerkkabel erkannt"
                  : net.configured ? "Verbunden" : "Warte auf eine Adresse vom Router ...");
    char line[64];
    int y = TOP + 34;
    row(a, y, "Netzwerkkarte", net.driver ? net.driver : "unbekannt");
    ksnprintf(line, sizeof(line), "%02x:%02x:%02x:%02x:%02x:%02x", net.mac[0], net.mac[1],
              net.mac[2], net.mac[3], net.mac[4], net.mac[5]);
    row(a, y += 24, "Hardware-Adresse", line);
    if (net.configured) {
        const struct {
            const char *label;
            ip4_t ip;
        } addresses[] = { { "IP-Adresse", net.ip }, { "Netzmaske", net.netmask },
                          { "Router", net.gateway }, { "Namensauflösung", net.dns } };
        for (int i = 0; i < 4; i++) {
            char address[16];
            ip4_format(addresses[i].ip, address);
            row(a, y += 24, addresses[i].label, address);
        }
    }
    ksnprintf(line, sizeof(line), "%llu empfangen, %llu gesendet", net.rx_packets, net.tx_packets);
    row(a, y += 24, "Pakete", line);
    paragraph(a, LEFT, y + 44, CONTENT,
              "Hier ist nichts einzustellen: Die Adresse teilt der Router zu (DHCP).", C_MUTED);
}

/* --- Speicher -------------------------------------------------------------------------------------- */

/* Wie viel Platz frei ist, rechnet ein eigener Task aus - bei großen Datenträgern dauert das. */
static struct {
    volatile bool busy, known;
    uint64_t total, unused;
    uint32_t generation;                /* Stand der Dateien, für den die Angabe gilt */
} space;

static void space_task(void *arg)
{
    (void)arg;
    uint64_t total, unused;
    uint32_t generation = fs_generation();
    if (storage_space(&total, &unused)) {
        space.total = total;
        space.unused = unused;
        space.known = true;
    }
    space.generation = generation;
    space.busy = false;
}

static void format_space(uint64_t bytes, char *out, size_t size)
{
    uint64_t tenths = bytes * 10 / (1024 * 1024);
    const char *unit = "MB";
    if (tenths >= 10240) {
        tenths /= 1024;
        unit = "GB";
    }
    ksnprintf(out, size, "%u,%u %s", (uint32_t)(tenths / 10), (uint32_t)(tenths % 10), unit);
}

static void page_storage(app_t *a)
{
    char line[96], number[24], other[24];
    bool internal = false;
    const char *name = storage_available() ? storage_home_name(&internal) : NULL;
    section(a, TOP, "Datenträger");
    int y = TOP + 28;
    if (!name) {
        y = paragraph(a, LEFT, y, CONTENT,
                      "HelloOS findet den USB-Stick nicht, von dem es gestartet wurde. Neue Dateien "
                      "und Einstellungen gehen beim Ausschalten verloren.", C_ERROR);
    } else {
        if (!space.busy && (!space.known || space.generation != fs_generation())) {
            space.busy = true;
            if (task_create("speicherplatz", space_task, NULL, NULL) < 0)
                space.busy = false;
        }
        ksnprintf(line, sizeof(line), "%s%s", name,
                  internal ? " (eigene Partition auf der internen Platte)" : " (USB-Stick)");
        row(a, y, "HelloOS liegt auf", line);
        y += 24;
        if (space.known) {
            uint64_t total = space.total ? space.total : 1, used = total - space.unused;
            format_space(space.unused, number, sizeof(number));
            format_space(total, other, sizeof(other));
            ksnprintf(line, sizeof(line), "%s von %s", number, other);
            row(a, y, "Frei", line);
            gfx_fill(a->s, LEFT, y + 28, CONTENT, 10, C_LINE);
            gfx_fill(a->s, LEFT, y + 28, (int)(used * CONTENT / total), 10, C_ACCENT);
        } else {
            row(a, y, "Frei", space.busy ? "wird berechnet ..." : "unbekannt");
        }
        y += 48;
    }

    int files = 0, folders = 0, trash = 0;
    size_t size = 0;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *f = fs_entry(i);
        if (f && !f->builtin) {
            files += !f->folder;
            folders += f->folder;
            size += f->size;
        }
        trash += fs_trash_entry(i) != NULL;
    }
    y += 12;
    section(a, y, "Eigene Dateien");
    format_file_size(size, number, sizeof(number));
    ksnprintf(line, sizeof(line), "%d, zusammen %s", files, number);
    row(a, y += 28, "Dateien", line);
    ksnprintf(line, sizeof(line), folders ? "%d" : "keine", folders);
    row(a, y += 24, "Ordner", line);
    ksnprintf(line, sizeof(line), trash ? "%d" : "leer", trash);
    row(a, y += 24, "Im Papierkorb", line);
    int x = LEFT;
    if (button(a, &x, y + 34, "Dateien öffnen", true))
        gui_launch("dateien");
    if (button(a, &x, y + 34, "Papierkorb leeren ...", trash > 0))
        gui_launch_with("dateien", "leeren");
}

/* --- Updates ----------------------------------------------------------------------------------------- */

static volatile bool searching;

static void search_task(void *arg)
{
    (void)arg;
    update_check(false);
    searching = false;
    gui_refresh_taskbar();
}

static void page_update(app_t *a)
{
    char line[192];
    update_info_t info;
    update_get_info(&info);
    section(a, TOP, OS_NAME " " OS_VERSION);
    ksnprintf(line, sizeof(line), "Build %u", info.build);
    text(a, LEFT, TOP + 22, line, C_MUTED);

    int x = LEFT;
    if (!info.enabled) {
        paragraph(a, LEFT, TOP + 64, CONTENT,
                  "Diese Fassung ist ohne Update-Schlüssel gebaut und kann sich nicht selbst "
                  "aktualisieren.", C_TEXT);
    } else {
        if (info.installed_build)
            ksnprintf(line, sizeof(line), "Build %u ist installiert und gilt ab dem nächsten Start.",
                      info.installed_build);
        else if (info.available_build)
            ksnprintf(line, sizeof(line), "Build %u liegt bereit.", info.available_build);
        else
            ksnprintf(line, sizeof(line), "Letzter Stand: %s",
                      searching ? "es wird gesucht ..." : info.state);
        paragraph(a, LEFT, TOP + 64, CONTENT, line, C_TEXT);
        if (button(a, &x, TOP + 112, "Jetzt suchen", !searching)) {
            searching = true;
            if (task_create("updatesuche", search_task, NULL, NULL) < 0)
                searching = false;
        }
        if (button(a, &x, TOP + 112,
                   info.installed_build ? "Neu starten ..." : "Ansehen und installieren ...",
                   info.available_build || info.installed_build))
            gui_launch("update");

        if (toggle(a, LEFT, TOP + 176, "Von selbst nach Updates suchen", setting(SET_AUTO_UPDATE)))
            setting_set(SET_AUTO_UPDATE, !setting(SET_AUTO_UPDATE));
        paragraph(a, LEFT + 50, TOP + 204, CONTENT - 50,
                  "Kurz nach dem Start und dann alle sechs Stunden. Installiert wird nie etwas ohne "
                  "deine Zustimmung.", C_MUTED);
    }
    x = LEFT;
    if (button(a, &x, TOP + 276, "Über HelloOS", true))
        gui_launch("info");
}

/* --- Fenster ------------------------------------------------------------------------------------------- */

static const struct {
    const char *title;
    const char *name;                   /* für gui_launch_with("einstellungen", ...) */
    icon_t icon;
    void (*page)(app_t *a);
    bool live;                          /* zeigt etwas, das sich von selbst ändert */
} pages[PAGE_COUNT] = {
    [PAGE_DESKTOP]  = { "Darstellung", "darstellung", ICON_PICTURE, page_desktop, true },
    [PAGE_SOUND]    = { "Ton", "ton", ICON_SOUND, page_sound, true },
    [PAGE_MOUSE]    = { "Maus", "maus", ICON_MOUSE, page_mouse, false },
    [PAGE_KEYBOARD] = { "Tastatur", "tastatur", ICON_KEYBOARD, page_keyboard, true },
    [PAGE_CLOCK]    = { "Uhrzeit", "uhrzeit", ICON_CLOCK, page_clock, true },
    [PAGE_NETWORK]  = { "Netzwerk", "netzwerk", ICON_NETWORK, page_network, true },
    [PAGE_STORAGE]  = { "Speicher", "speicher", ICON_DISK, page_storage, true },
    [PAGE_UPDATE]   = { "Updates", "updates", ICON_UPDATE, page_update, true },
};

static void open_page(app_t *a, int page)
{
    a->page = page;
    a->focus = page;
    a->folder_open = false;
}

/* Die ersten Elemente jedes Durchgangs sind die Bereiche: Element n öffnet Seite n. */
static void navigation(app_t *a)
{
    gfx_fill(a->s, 0, 0, NAV_W, HEIGHT, C_PANEL);
    gfx_fill(a->s, NAV_W, 0, 1, HEIGHT, C_LINE);
    int wanted = -1;
    for (int i = 0; i < PAGE_COUNT; i++) {
        rect_t r = rect_make(10, 16 + i * NAV_ROW, NAV_W - 20, NAV_ROW - 6);
        if (i == a->page) {
            gfx_fill(a->s, r.x, r.y, r.w, r.h, C_SELECTED);
            gfx_fill(a->s, r.x, r.y + 7, 3, r.h - 14, C_ACCENT);
        }
        element(a, r, true);
        icon_draw(a->s, r.x + 12, r.y + 6, 22, pages[i].icon);
        ui_text(a->s, r.x + 46, r.y + 9, pages[i].title, C_TEXT, i == a->page);
        if (a->input == IN_PRESS && a->pressed == i)
            wanted = i;
    }
    if (wanted >= 0 && wanted != a->page) {
        open_page(a, wanted);
        a->input = IN_NONE;             /* die neue Seite geht dieser Klick nichts an */
    }
}

/* Ein Durchgang: verarbeitet die Eingabe (falls es eine gibt) und zeichnet dabei. */
static void pass(app_t *a, input_t input)
{
    a->input = input;
    a->count = 0;
    gfx_fill(a->s, 0, 0, WIDTH, HEIGHT, C_BACKGROUND);
    navigation(a);
    const char *title = pages[a->page].title;
    if (font_available())
        font_draw(a->s, LEFT, 46, title, strlen(title), 24, FONT_BOLD, C_TEXT);
    else
        gfx_text_scaled(a->s, LEFT, 20, title, C_TEXT, 2);
    pages[a->page].page(a);
}

static void draw(app_t *a)
{
    pass(a, IN_NONE);
    window_invalidate(a->window, 0, 0, WIDTH, HEIGHT);
}

/* Tasten, die kein Element für sich wollte: von einem zum anderen wandern */
static void move_focus(app_t *a, int key, int mods)
{
    bool in_navigation = a->focus < PAGE_COUNT;
    a->keyboard = true;
    if (key == KEY_PAGE_UP || key == KEY_PAGE_DOWN) {
        open_page(a, (a->page + (key == KEY_PAGE_UP ? PAGE_COUNT - 1 : 1)) % PAGE_COUNT);
    } else if (key == 27 || (key == KEY_LEFT && !in_navigation)) {
        a->focus = a->page;
    } else if (in_navigation && (key == KEY_UP || key == KEY_DOWN)) {
        int next = a->page + (key == KEY_DOWN ? 1 : -1);
        if (next >= 0 && next < PAGE_COUNT)
            open_page(a, next);
    } else if (key == '\t' || key == KEY_UP || key == KEY_DOWN || key == KEY_RIGHT || key == '\n') {
        /* Die Bereiche zählen beim Weiterschalten als ein einziges Element. */
        int step = key == KEY_UP || (key == '\t' && (mods & MOD_SHIFT)) ? -1 : 1;
        int at = in_navigation ? (step > 0 ? PAGE_COUNT - 1 : a->count) : a->focus;
        for (at += step; at >= PAGE_COUNT && at < a->count && !a->usable[at]; at += step)
            ;
        a->focus = at < PAGE_COUNT || at >= a->count ? a->page : at;
    }
}

static bool handle(app_t *a, const event_t *ev)
{
    a->x = ev->x;
    a->y = ev->y;
    a->clicks = ev->clicks;
    a->key = 0;
    switch (ev->type) {
    case EV_CLOSE:
        return false;
    case EV_MOUSE_DOWN:
        a->pressed = -1;
        a->focus = a->focus < PAGE_COUNT ? a->page : a->focus;
        pass(a, IN_PRESS);
        break;
    case EV_MOUSE_MOVE:
        if (a->pressed < 0)
            return true;
        pass(a, IN_DRAG);
        break;
    case EV_MOUSE_UP:
        pass(a, IN_RELEASE);
        a->pressed = -1;
        break;
    case EV_SCROLL:
        a->steps = ev->y;
        pass(a, IN_WHEEL);
        break;
    case EV_KEY:
        if (ev->mods & (MOD_CTRL | MOD_ALT))
            return true;
        a->key = ev->key;
        pass(a, IN_KEY);
        if (a->key)
            move_focus(a, a->key, ev->mods);
        break;
    default:
        return true;
    }
    draw(a);
    return true;
}

void settings_app(void *arg)
{
    app_t *a = kzalloc(sizeof(*a));
    if (a)
        a->window = window_create("Einstellungen", WIDTH, HEIGHT);
    if (!a || !a->window) {
        kfree(a);
        kfree(arg);
        return;
    }
    window_set_icon(a->window, ICON_SETTINGS);
    a->s = window_surface(a->window);
    a->pressed = -1;
    for (int i = 0; arg && i < PAGE_COUNT; i++) {
        if (strcmp(arg, pages[i].name) == 0)
            a->page = i;
    }
    kfree(arg);
    open_page(a, a->page);
    draw(a);

    for (;;) {
        event_t ev;
        if (window_get_event(a->window, &ev, pages[a->page].live ? 500 : 0)) {
            if (!handle(a, &ev))
                break;
        } else {
            draw(a);
        }
    }
    window_destroy(a->window);
    kfree(a->pictures);
    kfree(a);
}
