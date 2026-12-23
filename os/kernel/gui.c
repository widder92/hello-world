#include "gui.h"
#include "apps.h"
#include "background.h"
#include "bootinfo.h"
#include "console.h"
#include "cpu.h"
#include "font.h"
#include "fs.h"
#include "input.h"
#include "memory.h"
#include "serial.h"
#include "settings.h"
#include "sound.h"
#include "shell.h"
#include "string.h"
#include "task.h"
#include "usb.h"
#include "time.h"
#include "update.h"

#define MAX_WINDOWS   16
#define MAX_DIRTY     16
#define RETIRED_MAX   4
#define GRIP          16                /* Griff zum Ziehen in der rechten unteren Ecke */
#define EDGE_OUT      5                 /* so weit außerhalb lässt sich eine Kante greifen */
#define EDGE_TOP      3                 /* ... und so weit innerhalb der Titelleiste */
#define EDGE_CORNER   14                /* Länge der Ecken, die in beide Richtungen ziehen */
#define CARRY_REST_MS 600               /* so lange über der Taskleiste, bis das Fenster kommt */
#define DRAG_START    4                 /* erst ab so vielen Pixeln wird ein Klick zum Ziehen */
#define EVENT_QUEUE   64
#define RAW_QUEUE     256

#define TITLE_H       30
#define CAPTION_W     42                /* Knöpfe in der Titelleiste */
#define BORDER        1
#define SHADOW        5
#define TASKBAR_H     42
#define BUTTON_H      32
#define PEEK_W        8                 /* Streifen ganz rechts: "Desktop anzeigen" */

/* Farben der Oberfläche */
#define C_TASKBAR        RGB(22, 26, 34)
#define C_TASKBAR_LINE   RGB(60, 68, 84)
#define C_BUTTON         RGB(44, 52, 68)
#define C_BUTTON_ACTIVE  RGB(58, 106, 190)
#define C_BUTTON_BORDER  RGB(78, 88, 108)
#define C_TEXT_LIGHT     RGB(228, 232, 240)
#define C_BORDER         RGB(64, 104, 176)
#define C_BORDER_OFF     RGB(130, 138, 152)
#define C_TITLE          RGB(240, 244, 251)
#define C_TITLE_OFF      RGB(222, 226, 233)
#define C_TITLE_TEXT     RGB(26, 32, 44)
#define C_TITLE_TEXT_OFF RGB(118, 126, 140)
#define C_CAPTION_HOVER  RGB(208, 217, 233)
#define C_CLOSE_HOVER    RGB(214, 48, 58)
#define C_ACCENT_TOP     RGB(64, 118, 208)
#define C_ACCENT_BOTTOM  RGB(40, 82, 160)

/* Wo ein Fenster liegt: frei - oder den ganzen Bildschirm bzw. eine Hälfte füllend */
typedef enum { PLACE_FREE, PLACE_MAXIMIZED, PLACE_LEFT, PLACE_RIGHT } place_t;

/* Knöpfe in der Titelleiste */
enum { CAPTION_NONE, CAPTION_MINIMIZE, CAPTION_MAXIMIZE, CAPTION_CLOSE };

/* Kanten eines Fensters, an denen gezogen wird */
enum { EDGE_L = 1, EDGE_R = 2, EDGE_T = 4, EDGE_B = 8 };

struct window {
    int id;
    char title[40];
    int x, y;                           /* Rahmen: linke obere Ecke */
    surface_t *surface;                 /* Inhalt */
    uint32_t owner;                     /* PID der Anwendung */
    int refs;
    bool close_requested;
    bool auto_release;                  /* Referenz des Erzeugers verfällt,
                                           wenn dessen Task endet */

    bool resizable;
    bool track_pointer;                 /* will Bewegungen des Zeigers auch ohne gedrückte Taste erfahren */
    int min_width, min_height;
    surface_t *retired[RETIRED_MAX];    /* abgelöste Flächen; gibt der Compositor frei */
    icon_t icon;
    uint16_t own_keys;                  /* Funktionstasten, die das Fenster selbst will (Bit 0: F1) */
    bool minimized;
    bool hidden_by_desktop;             /* durch "Desktop anzeigen" verkleinert */
    place_t place;
    rect_t restore;                     /* Lage und Inhaltsgröße, bevor es einen festen Platz bekam */
    bool move_pending;                  /* neue Lage, die mit der neuen Größe gilt */
    int pending_x, pending_y;

    event_t events[EVENT_QUEUE];
    unsigned ev_head, ev_tail;
    uint32_t waiter;                    /* Task, der auf Ereignisse wartet */

    bool accepts_drops;
    drag_t *over;                       /* schwebt gerade über dem Inhalt */
    drag_t *dropped;                    /* losgelassen und noch nicht abgeholt */
    drag_t *delivery;                   /* Auftrag an die Quelle, noch nicht abgeholt */
};

/* Rohdaten der Eingabegeräte, bevor die Fensterverwaltung sie verteilt */
typedef struct {
    enum { RAW_KEY, RAW_MOUSE, RAW_POINTER, RAW_WHEEL } type;
    int a, b, c;
} raw_event_t;

static surface_t screen;                /* der echte Bildspeicher */
static surface_t back;                  /* hier entsteht jedes Bild zuerst */
static bool screen_bgr;
static bool running;

static window_t *zorder[MAX_WINDOWS];   /* von hinten nach vorn */
static int window_count;
static int next_window_id = 1;

static rect_t dirty[MAX_DIRTY];
static int dirty_count;

static raw_event_t raw[RAW_QUEUE];
static unsigned raw_head, raw_tail;

static uint32_t gui_pid;
static int mouse_x, mouse_y, mouse_buttons;
static uint64_t click_time;             /* letzter Druck auf die linke Taste, für den Doppelklick */
static int click_x, click_y, click_count, click_run;

static window_t *drag_win;              /* Fenster wird gerade verschoben */
static int drag_dx, drag_dy;
static bool drag_moved;                 /* die Maus hat sich dabei wirklich bewegt */
static rect_t drag_restore;             /* Lage und Größe vor dem Ziehen */
static place_t drag_target;             /* hier dockt es beim Loslassen an */

static window_t *capture_win;           /* Fenster, in dem die Maus gedrückt wurde */
static window_t *pointer_win;           /* Fenster, über dessen Inhalt der Zeiger zuletzt stand (und das es wissen will) */
static window_t *hover_win;             /* Fenster, über dessen Titelknöpfen der Zeiger steht */
static int hover_caption, pressed_caption;

/* Dateien am Zeiger, unterwegs von einem Fenster zum anderen */
static drag_t *carried;                 /* NULL: Der Zeiger trägt nichts */
static drag_t *carry_wanted;            /* hier beginnt gleich ein Ziehen (von einer Anwendung) */
static window_t *carry_win;             /* schwebt über diesem Fenster, das Dateien annimmt */
static int carry_icon = -1;             /* ... oder über diesem Symbol des Desktops */
static int carry_mods;
static bool carry_asked;                /* das Fenster hat noch nicht geantwortet */
static char carry_hint[100];            /* was beim Loslassen geschähe; leer: nichts */
static bool carry_answered;             /* die Antwort des Fensters ist neu */
static rect_t carry_box;                /* hier steht die Beschriftung im Bild */
static const void *carry_spot;          /* Knopf der Taskleiste, über dem es verweilt ... */
static uint64_t carry_since;            /* ... seit wann */
static window_t *late_win;              /* hier endete zuletzt ein Druck auf die Maustaste ... */
static int late_x, late_y, late_mods;   /* ... und zwar an dieser Stelle */

static window_t *resize_win;            /* Fenster, dessen Größe gerade gezogen wird */
static int resize_edges;                /* an diesen Kanten */
static rect_t resize_start, resize_now; /* Ecke des Rahmens, Größe des Inhalts */
static int resize_mouse_x, resize_mouse_y;

/* Nach einem Klick auf den Desktop gehört die Tastatur ihm und keinem Fenster. */
static bool desktop_focused;

static char clock_text[16], date_text[16];

/* --- Mauszeiger ----------------------------------------------------------------- */

/* Formen: '#' schwarz, '.' weiß. Der Pfeil zeigt mit seiner Ecke, die anderen mit der Mitte. */
static const char *const cursor_arrow[] = {
    "#           ",
    "##          ",
    "#.#         ",
    "#..#        ",
    "#...#       ",
    "#....#      ",
    "#.....#     ",
    "#......#    ",
    "#.......#   ",
    "#........#  ",
    "#.........# ",
    "#..........#",
    "#......#####",
    "#...#..#    ",
    "#..# #..#   ",
    "#.#  #..#   ",
    "##    #..#  ",
    "#     #..#  ",
    "       ##   ",
};

static const char *const cursor_horizontal[] = {
    "    ##     ##    ",
    "   #.#     #.#   ",
    "  #..#     #..#  ",
    " #...#######...# ",
    "#...............#",
    " #...#######...# ",
    "  #..#     #..#  ",
    "   #.#     #.#   ",
    "    ##     ##    ",
};

static const char *const cursor_diagonal[] = {
    "#######      ",
    "#.....#      ",
    "#....#       ",
    "#...#        ",
    "#..#.#       ",
    "#.# #.#      ",
    "##   #.#   ##",
    "      #.# #.#",
    "       #.#..#",
    "        #...#",
    "       #....#",
    "      #.....#",
    "      #######",
};

typedef enum {
    CURSOR_ARROW, CURSOR_WIDTH, CURSOR_HEIGHT,
    CURSOR_FALLING,                     /* von links oben nach rechts unten */
    CURSOR_RISING,
} cursor_t;
static cursor_t cursor;

#define ROWS_OF(shape) ((int)(sizeof(shape) / sizeof((shape)[0])))

static void draw_cursor(void)
{
    const char *const *shape = cursor_arrow;
    int rows = ROWS_OF(cursor_arrow);
    if (cursor == CURSOR_WIDTH || cursor == CURSOR_HEIGHT) {
        shape = cursor_horizontal;
        rows = ROWS_OF(cursor_horizontal);
    } else if (cursor != CURSOR_ARROW) {
        shape = cursor_diagonal;
        rows = ROWS_OF(cursor_diagonal);
    }
    int columns = (int)strlen(shape[0]);

    for (int row = 0; row < rows; row++) {
        for (int column = 0; column < columns; column++) {
            char c = shape[row][column];
            if (c == ' ')
                continue;
            int x = column, y = row;
            if (cursor != CURSOR_ARROW) {
                x -= columns / 2;
                y -= rows / 2;
            }
            if (cursor == CURSOR_HEIGHT) {
                int swap = x;
                x = y;
                y = swap;
            } else if (cursor == CURSOR_RISING) {
                x = -x;
            }
            gfx_fill(&back, mouse_x + x, mouse_y + y, 1, 1,
                     c == '#' ? RGB(0, 0, 0) : RGB(255, 255, 255));
        }
    }
}

/* Ein Bereich, in den jede der Formen passt */
static rect_t cursor_rect(void)
{
    return rect_make(mouse_x - 9, mouse_y - 9, 22, 29);
}

/* --- Geänderte Bereiche ---------------------------------------------------------- */

static void wake_gui(void)
{
    if (gui_pid)
        task_wake(gui_pid);
}

static void add_dirty(rect_t r)
{
    r = rect_intersect(r, rect_make(0, 0, screen.width, screen.height));
    if (rect_empty(r))
        return;

    uint64_t flags = irq_save();
    bool merged = false;
    for (int i = 0; i < dirty_count && !merged; i++) {
        /* Überlappende oder fast benachbarte Bereiche zusammenfassen */
        rect_t grown = rect_make(dirty[i].x - 8, dirty[i].y - 8,
                                 dirty[i].w + 16, dirty[i].h + 16);
        if (!rect_empty(rect_intersect(grown, r))) {
            dirty[i] = rect_union(dirty[i], r);
            merged = true;
        }
    }
    if (!merged) {
        if (dirty_count < MAX_DIRTY) {
            dirty[dirty_count++] = r;
        } else {
            for (int i = 1; i < dirty_count; i++)
                dirty[0] = rect_union(dirty[0], dirty[i]);
            dirty[0] = rect_union(dirty[0], r);
            dirty_count = 1;
        }
    }
    irq_restore(flags);
    wake_gui();
}

/* --- Fenster ---------------------------------------------------------------------- */

#define ICON_COLUMN 104                 /* Breite der Spalte mit den Symbolen auf dem Desktop */

static rect_t frame_rect(const window_t *w)
{
    return rect_make(w->x, w->y, w->surface->width + 2 * BORDER,
                     w->surface->height + TITLE_H + 2 * BORDER);
}

/* Rahmen samt Schatten - der Bereich, der beim Verschieben neu entsteht. */
static rect_t damage_rect(const window_t *w)
{
    rect_t r = frame_rect(w);
    r.w += SHADOW;
    r.h += SHADOW;
    return r;
}

static rect_t client_rect(const window_t *w)
{
    return rect_make(w->x + BORDER, w->y + BORDER + TITLE_H, w->surface->width,
                     w->surface->height);
}

/* Welche Knöpfe hat die Titelleiste? Maximieren nur bei veränderbarer Größe. */
static rect_t caption_rect(const window_t *w, int which)
{
    rect_t f = frame_rect(w);
    int slot = which == CAPTION_CLOSE ? 1 : which == CAPTION_MAXIMIZE || !w->resizable ? 2 : 3;
    return rect_make(f.x + f.w - BORDER - slot * CAPTION_W, f.y + BORDER, CAPTION_W, TITLE_H);
}

static int caption_at(const window_t *w, int x, int y)
{
    for (int which = CAPTION_MINIMIZE; which <= CAPTION_CLOSE; which++) {
        if ((which != CAPTION_MAXIMIZE || w->resizable) &&
            rect_contains(caption_rect(w, which), x, y))
            return which;
    }
    return CAPTION_NONE;
}

static rect_t title_rect(const window_t *w)
{
    rect_t f = frame_rect(w);
    return rect_make(f.x, f.y, f.w, BORDER + TITLE_H);
}

static rect_t grip_rect(const window_t *w)
{
    rect_t f = frame_rect(w);
    return rect_make(f.x + f.w - GRIP, f.y + f.h - GRIP, GRIP, GRIP);
}

/* An welchen Kanten würde man das Fenster an dieser Stelle greifen? (0: an keiner) */
static int edges_at(const window_t *w, int x, int y)
{
    rect_t f = frame_rect(w);
    if (!w->resizable || w->place == PLACE_MAXIMIZED ||
        !rect_contains(rect_make(f.x - EDGE_OUT, f.y - EDGE_OUT, f.w + 2 * EDGE_OUT,
                                 f.h + 2 * EDGE_OUT), x, y))
        return 0;
    if (rect_contains(grip_rect(w), x, y))
        return EDGE_R | EDGE_B;

    bool left = x < f.x + BORDER, right = x >= f.x + f.w - BORDER;
    bool top = y < f.y + EDGE_TOP, bottom = y >= f.y + f.h - BORDER;
    if (!left && !right && !top && !bottom)
        return 0;
    /* Nahe an einer Ecke zählt auch die andere Kante. */
    return (x < f.x + EDGE_CORNER && (left || top || bottom) ? EDGE_L : 0) |
           (x >= f.x + f.w - EDGE_CORNER && (right || top || bottom) ? EDGE_R : 0) |
           (y < f.y + EDGE_CORNER && (top || left || right) ? EDGE_T : 0) |
           (y >= f.y + f.h - EDGE_CORNER && (bottom || left || right) ? EDGE_B : 0);
}

/* Das vorderste Fenster an dieser Stelle; der schmale Streifen zum Greifen der Kanten zählt mit. */
static window_t *window_at(int x, int y)
{
    for (int i = window_count - 1; i >= 0; i--) {
        window_t *w = zorder[i];
        if (!w->minimized && (rect_contains(frame_rect(w), x, y) || edges_at(w, x, y)))
            return w;
    }
    return NULL;
}

/* Das vorderste sichtbare Fenster */
static window_t *top_window(void)
{
    uint64_t flags = irq_save();
    window_t *top = NULL;
    for (int i = window_count - 1; i >= 0 && !top; i--) {
        if (!zorder[i]->minimized)
            top = zorder[i];
    }
    irq_restore(flags);
    return top;
}

/* Das Fenster, dem die Tastatur gehört */
static window_t *focused_window(void)
{
    return desktop_focused ? NULL : top_window();
}

/* Der Rahmen, der beim Ziehen die künftige Größe anzeigt */
static rect_t outline_rect(void)
{
    return rect_make(resize_now.x, resize_now.y, resize_now.w + 2 * BORDER,
                     resize_now.h + TITLE_H + 2 * BORDER);
}

/* Meldet nur die vier Kanten eines Rechtecks als geändert. */
static void add_dirty_outline(rect_t r)
{
    add_dirty(rect_make(r.x, r.y, r.w, 3));
    add_dirty(rect_make(r.x, r.y + r.h - 3, r.w, 3));
    add_dirty(rect_make(r.x, r.y, 3, r.h));
    add_dirty(rect_make(r.x + r.w - 3, r.y, 3, r.h));
}

void window_track_pointer(window_t *win)
{
    win->track_pointer = true;
}

void window_set_title(window_t *win, const char *title)
{
    uint64_t flags = irq_save();
    size_t n = strlen(title);
    if (n >= sizeof(win->title)) {
        n = sizeof(win->title) - 1;
        while (n > 0 && ((uint8_t)title[n] & 0xC0) == 0x80)
            n--;                        /* kein Zeichen in der Mitte teilen */
    }
    memcpy(win->title, title, n);
    win->title[n] = '\0';
    irq_restore(flags);
    add_dirty(title_rect(win));
    gui_refresh_taskbar();
}

void window_set_icon(window_t *win, icon_t icon)
{
    win->icon = icon;
    add_dirty(title_rect(win));
    gui_refresh_taskbar();
}

void window_own_key(window_t *win, int key)
{
    if (key >= KEY_F1 && key <= KEY_F12)
        win->own_keys |= (uint16_t)(1u << (key - KEY_F1));
}

void window_set_resizable(window_t *win, int min_width, int min_height)
{
    win->min_width = min_width;
    win->min_height = min_height;
    win->resizable = true;
    add_dirty(damage_rect(win));
}

surface_t *window_resize(window_t *win, int width, int height)
{
    if (width < 1 || height < 1 || width > screen.width || height > screen.height)
        return NULL;
    surface_t *fresh = surface_create(width, height);
    if (!fresh)
        return NULL;

    uint64_t flags = irq_save();
    int slot = 0;
    while (slot < RETIRED_MAX && win->retired[slot])
        slot++;
    if (slot == RETIRED_MAX || win->close_requested) {
        irq_restore(flags);
        surface_free(fresh);
        return NULL;
    }
    rect_t before = damage_rect(win);
    /* Die alte Fläche kann gerade auf den Bildschirm kopiert werden - freigeben
     * darf sie deshalb nur der Compositor selbst, wenn er damit fertig ist. */
    win->retired[slot] = win->surface;
    win->surface = fresh;
    if (win->move_pending) {
        win->x = win->pending_x;
        win->y = win->pending_y;
        win->move_pending = false;
    }
    rect_t after = damage_rect(win);
    irq_restore(flags);

    add_dirty(before);
    add_dirty(after);
    return fresh;
}

static void free_retired(void)
{
    for (int i = 0; i < window_count; i++) {
        window_t *w = zorder[i];
        for (int slot = 0; slot < RETIRED_MAX; slot++) {
            uint64_t flags = irq_save();
            surface_t *old = w->retired[slot];
            w->retired[slot] = NULL;
            irq_restore(flags);
            surface_free(old);
        }
    }
}

window_t *window_create(const char *title, int width, int height)
{
    if (!running)
        return NULL;

    window_t *w = kzalloc(sizeof(*w));
    surface_t *surface = surface_create(width, height);
    if (!w || !surface) {
        kfree(w);
        surface_free(surface);
        return NULL;
    }
    w->surface = surface;
    w->owner = task_current_pid();
    w->refs = 2;                        /* Erzeuger + Fensterliste */
    w->auto_release = true;
    w->icon = ICON_APP;
    strlcpy(w->title, title, sizeof(w->title));

    uint64_t flags = irq_save();
    if (window_count == MAX_WINDOWS) {
        irq_restore(flags);
        surface_free(surface);
        kfree(w);
        return NULL;
    }
    w->id = next_window_id++;

    /* Neue Fenster versetzt anordnen, damit sie sich nicht verdecken - und wenn
     * es geht, neben den Symbolen auf dem Desktop */
    rect_t f = frame_rect(w);
    int left = screen.width - f.w >= ICON_COLUMN + 48 ? ICON_COLUMN + 16 : 24;
    int room_x = screen.width - f.w - left - 32;
    int room_y = screen.height - TASKBAR_H - f.h - 48;
    int step = w->id - 1;
    w->x = left + (room_x > 0 ? step * 190 % room_x : 0);
    w->y = 24 + (room_y > 0 ? step * 64 % room_y : 0);
    if (w->x + f.w > screen.width)
        w->x = screen.width > f.w ? screen.width - f.w : 0;
    if (w->y + f.h > screen.height - TASKBAR_H)
        w->y = screen.height - TASKBAR_H > f.h ? screen.height - TASKBAR_H - f.h : 0;

    window_t *top = top_window();
    rect_t previous = top ? damage_rect(top) : rect_make(0, 0, 0, 0);
    zorder[window_count++] = w;         /* ganz nach vorn */
    desktop_focused = false;
    irq_restore(flags);

    add_dirty(previous);                /* dessen Titelleiste wird inaktiv */
    add_dirty(damage_rect(w));
    add_dirty(rect_make(0, screen.height - TASKBAR_H, screen.width, TASKBAR_H));
    return w;
}

surface_t *window_surface(window_t *win)
{
    return win->surface;
}

void window_close(window_t *win)
{
    win->close_requested = true;
    wake_gui();
}

void window_unref(window_t *win)
{
    uint64_t flags = irq_save();
    bool last = --win->refs == 0;
    irq_restore(flags);
    if (last) {
        for (int slot = 0; slot < RETIRED_MAX; slot++)
            surface_free(win->retired[slot]);
        surface_free(win->surface);
        drag_release(win->over);
        drag_release(win->dropped);
        drag_release(win->delivery);
        kfree(win);
    }
}

void window_keep(window_t *win)
{
    win->auto_release = false;
}

void window_destroy(window_t *win)
{
    win->auto_release = false;
    window_close(win);
    window_unref(win);
}

void window_invalidate(window_t *win, int x, int y, int w, int h)
{
    uint64_t flags = irq_save();
    rect_t r = rect_make(0, 0, 0, 0);
    if (!win->close_requested && !win->minimized) {
        rect_t c = client_rect(win);
        r = rect_intersect(rect_make(c.x + x, c.y + y, w, h), c);
    }
    irq_restore(flags);
    add_dirty(r);
}

/* false: Die Anwendung holt ihre Ereignisse nicht ab, und dieses geht verloren. */
static bool post_event(window_t *w, const event_t *ev)
{
    uint64_t flags = irq_save();
    unsigned next = (w->ev_head + 1) % EVENT_QUEUE;
    bool posted = true;

    /* Aufeinanderfolgende Mausbewegungen zu einer zusammenfassen */
    unsigned last = (w->ev_head + EVENT_QUEUE - 1) % EVENT_QUEUE;
    if ((ev->type == EV_MOUSE_MOVE || ev->type == EV_DRAG) && w->ev_head != w->ev_tail &&
        w->events[last].type == ev->type) {
        w->events[last] = *ev;
    } else if (next != w->ev_tail) {
        w->events[w->ev_head] = *ev;
        w->ev_head = next;
    } else {
        posted = false;
    }
    if (w->waiter) {
        task_wake(w->waiter);
        w->waiter = 0;
    }
    irq_restore(flags);
    return posted;
}

bool window_get_event(window_t *win, event_t *ev, uint32_t timeout_ms)
{
    uint64_t deadline = time_ms() + timeout_ms;
    for (;;) {
        uint64_t flags = irq_save();
        if (win->ev_head != win->ev_tail) {
            *ev = win->events[win->ev_tail];
            win->ev_tail = (win->ev_tail + 1) % EVENT_QUEUE;
            irq_restore(flags);
            return true;
        }
        uint64_t now = time_ms();
        if (timeout_ms && now >= deadline) {
            irq_restore(flags);
            return false;
        }
        win->waiter = task_current_pid();
        task_block(timeout_ms ? (uint32_t)(deadline - now) : 0);
        irq_restore(flags);
    }
}

/* --- Ziehen von Fenster zu Fenster: die Seite der Anwendungen ------------------------ */

static drag_t *drag_hold(drag_t *drag)
{
    uint64_t flags = irq_save();
    drag->refs++;
    irq_restore(flags);
    return drag;
}

void drag_release(drag_t *drag)
{
    if (!drag)
        return;
    uint64_t flags = irq_save();
    bool last = --drag->refs == 0;
    irq_restore(flags);
    if (last) {
        kfree(drag->folder);
        kfree(drag);
    }
}

/* Legt etwas an diesem Platz ab und gibt frei, was dort war; von drag wird der Besitz übernommen. */
static void drag_put(drag_t **place, drag_t *drag)
{
    uint64_t flags = irq_save();
    drag_t *old = *place;
    *place = drag;
    irq_restore(flags);
    drag_release(old);
}

static drag_t *drag_take(drag_t **place)
{
    uint64_t flags = irq_save();
    drag_t *drag = *place;
    *place = NULL;
    irq_restore(flags);
    return drag;
}

bool window_start_drag(window_t *win, drag_kind_t kind, const char *paths, icon_t icon)
{
    size_t size = strlen(paths) + 1;
    drag_t *drag = kzalloc(sizeof(*drag) + size);
    if (!drag)
        return false;
    memcpy(drag->paths, paths, size);
    drag->kind = kind;
    drag->count = fs_count_paths(paths);
    drag->icon = icon;
    drag->source = win->id;
    drag->refs = 1;
    drag_put(&carry_wanted, drag);
    wake_gui();
    return true;
}

void window_accept_drops(window_t *win)
{
    win->accepts_drops = true;
}

drag_t *window_drag(window_t *win)
{
    uint64_t flags = irq_save();
    drag_t *drag = win->over ? drag_hold(win->over) : NULL;
    irq_restore(flags);
    return drag;
}

void window_answer_drag(window_t *win, const char *what)
{
    uint64_t flags = irq_save();
    if (carry_win == win && (carry_asked || strcmp(carry_hint, what ? what : "") != 0)) {
        strlcpy(carry_hint, what ? what : "", sizeof(carry_hint));
        carry_asked = false;
        carry_answered = true;
    }
    irq_restore(flags);
    wake_gui();
}

drag_t *window_take_drop(window_t *win)
{
    return drag_take(&win->dropped);
}

drag_t *window_take_delivery(window_t *win)
{
    return drag_take(&win->delivery);
}

/* Ein Fenster kann inzwischen geschlossen sein, seine Nummer gehört aber nie einem anderen. */
static window_t *window_by_id(int id)
{
    window_t *found = NULL;
    uint64_t flags = irq_save();
    for (int i = 0; i < window_count; i++) {
        if (zorder[i]->id == id && !zorder[i]->close_requested)
            found = zorder[i];
    }
    irq_restore(flags);
    return found;
}

/* Bittet das Fenster, aus dem es kommt, es ans Ziel zu bringen. */
static bool deliver(drag_t *drag)
{
    const event_t ev = { .type = EV_DELIVER };
    uint64_t flags = irq_save();
    window_t *source = window_by_id(drag->source);
    bool sent = source && !source->delivery && post_event(source, &ev);
    if (sent)
        source->delivery = drag_hold(drag);
    irq_restore(flags);
    return sent;
}

bool drag_deliver(drag_t *drag, const char *folder)
{
    size_t size = strlen(folder) + 1;
    char *copy = kmalloc(size);
    if (!copy)
        return false;
    memcpy(copy, folder, size);
    kfree(drag->folder);
    drag->folder = copy;
    return deliver(drag);
}

/* --- Bedienelemente ---------------------------------------------------------------- */

void ui_button(surface_t *s, rect_t r, const char *label, bool highlighted)
{
    gfx_fill(s, r.x, r.y, r.w, r.h, highlighted ? C_BUTTON_ACTIVE : C_BUTTON);
    gfx_frame(s, r.x, r.y, r.w, r.h, C_BUTTON_BORDER);
    int tx = r.x + (r.w - ui_text_width(label, false)) / 2;
    int ty = r.y + (r.h - FONT_H) / 2;
    ui_text(s, tx, ty, label, C_TEXT_LIGHT, false);
}

/* --- Taskleiste ---------------------------------------------------------------------- */

/* Die Programme; die Reihenfolge bestimmt die Funktionstasten F1, F2, ... */
static const struct {
    const char *label;                  /* im Startmenü */
    const char *app;
    icon_t icon;
} launchers[] = {
    { "Terminal", "terminal", ICON_TERMINAL },
    { "Systemmonitor", "monitor", ICON_MONITOR },
    { "Malen", "malen", ICON_PAINT },
    { "Über HelloOS", "info", ICON_INFO },
    { "Claude", "claude", ICON_CLAUDE },
    { "Texteditor", "editor", ICON_EDITOR },
    { "Dateien übertragen", "transfer", ICON_TRANSFER },
    { "Browser", "browser", ICON_BROWSER },
    { "Dateien", "dateien", ICON_FOLDER },
    { "Einstellungen", "einstellungen", ICON_SETTINGS },
};
#define LAUNCHER_COUNT ((int)(sizeof(launchers) / sizeof(launchers[0])))

/* Reihenfolge im Startmenü: das Wichtigste oben */
static const int menu_order[] = { 8, 7, 5, 6, 0, 4, 2, 1, 9, 3 };

#define WINDOW_BUTTON_MAX 168           /* so breit sind die Knöpfe der Fenster höchstens ... */
#define WINDOW_BUTTON_MIN 34            /* ... und so schmal, wenn es viele sind (nur das Symbol) */

static rect_t taskbar_rect(void)
{
    return rect_make(0, screen.height - TASKBAR_H, screen.width, TASKBAR_H);
}

static rect_t start_rect(void)
{
    return rect_make(6, screen.height - TASKBAR_H + (TASKBAR_H - BUTTON_H) / 2,
                     ui_text_width("Start", true) + 48, BUTTON_H);
}

/* Der Streifen in der Ecke: alle Fenster weg, noch einmal: alle wieder da */
static rect_t peek_rect(void)
{
    return rect_make(screen.width - PEEK_W, screen.height - TASKBAR_H, PEEK_W, TASKBAR_H);
}

static rect_t power_rect(void)
{
    return rect_make(screen.width - PEEK_W - 6 - 36,
                     screen.height - TASKBAR_H + (TASKBAR_H - BUTTON_H) / 2, 36,
                     BUTTON_H);
}

static rect_t clock_rect(void)
{
    rect_t p = power_rect();
    return rect_make(p.x - 6 - 84, screen.height - TASKBAR_H + 1, 84, TASKBAR_H - 1);
}

/* Solange ein geprüftes Update auf Zustimmung wartet, gibt es einen Knopf. */
#define UPDATE_LABEL "Update verfügbar"

static bool update_waiting(void)
{
    update_info_t info;
    update_get_info(&info);
    return info.available_build != 0;
}

/* Lautstärke: ein Knopf, der bei jedem Klick eine Stufe weiterschaltet (ohne Soundkarte: nichts) */
static rect_t volume_rect(void)
{
    rect_t clock = clock_rect();
    int w = sound_available() ? 9 * FONT_W + 16 : 0;
    return rect_make(clock.x - (w ? 8 + w : 0), start_rect().y, w, BUTTON_H);
}

static rect_t update_rect(void)
{
    rect_t volume = volume_rect();
    int w = ui_text_width(UPDATE_LABEL, false) + 20;
    return rect_make(volume.x - 8 - w, volume.y, w, BUTTON_H);
}

/* Fenster in der Reihenfolge, in der sie geöffnet wurden. */
static int windows_by_age(window_t **out)
{
    uint64_t flags = irq_save();
    int n = window_count;
    for (int i = 0; i < n; i++) {
        window_t *w = zorder[i];
        int k = i;
        for (; k > 0 && out[k - 1]->id > w->id; k--)
            out[k] = out[k - 1];
        out[k] = w;
    }
    irq_restore(flags);
    return n;
}

/* Knopf Nummer i von n; je mehr Fenster, desto schmaler - damit alle Platz haben. */
static rect_t window_button_rect(int i, int n)
{
    rect_t start = start_rect();
    int left = start.x + start.w + 18;
    int limit = update_waiting() ? update_rect().x : volume_rect().x;
    int w = n ? (limit - 8 - left) / n - 4 : 0;
    w = w > WINDOW_BUTTON_MAX ? WINDOW_BUTTON_MAX : w < WINDOW_BUTTON_MIN ? WINDOW_BUTTON_MIN : w;
    return rect_make(left + i * (w + 4), start.y, w, BUTTON_H);
}

static window_t *window_button_at(int x, int y)
{
    window_t *list[MAX_WINDOWS];
    int n = windows_by_age(list);
    for (int i = 0; i < n; i++) {
        if (rect_contains(window_button_rect(i, n), x, y))
            return list[i];
    }
    return NULL;
}

/* Text, der höchstens width Pixel breit wird; was darüber hinausgeht, fällt weg. */
static void text_clipped(int x, int y, int width, const char *text, color_t color, bool bold)
{
    rect_t clip = back.clip;
    back.clip = rect_intersect(clip, rect_make(x, y - 2, width, FONT_H + 4));
    if (!rect_empty(back.clip))
        ui_text(&back, x, y, text, color, bold);
    back.clip = clip;
}

/* --- Startmenü ----------------------------------------------------------------------- */

#define MENU_W       292
#define MENU_HEADER  44
#define MENU_ROW     34
#define MENU_GAP     9                  /* Trennlinie vor "Update" und "Ausschalten" */
#define C_MENU       RGB(30, 35, 46)
#define C_MENU_MUTED RGB(140, 148, 164)

static bool menu_open;
static int menu_selected = -1;          /* Zeile unter Maus oder Tastatur, -1: keine */

/* Zeilen: erst die Programme, dann (falls vorhanden) das Update, zuletzt Ausschalten. */
static int menu_rows(void)
{
    return LAUNCHER_COUNT + (update_waiting() ? 1 : 0) + 1;
}

/* Die Fläche des Menüs - mit Platz für die Update-Zeile, ob sie da ist oder nicht. */
static rect_t menu_rect(void)
{
    int h = MENU_HEADER + (LAUNCHER_COUNT + 2) * MENU_ROW + MENU_GAP + 6;
    return rect_make(4, screen.height - TASKBAR_H - h - 2, MENU_W, h);
}

static rect_t menu_row_rect(int row)
{
    rect_t m = menu_rect();
    int y = m.y + m.h - 6 - (menu_rows() - row) * MENU_ROW;
    if (row < LAUNCHER_COUNT)
        y -= MENU_GAP;
    return rect_make(m.x + 4, y, m.w - 8, MENU_ROW);
}

static int menu_row_at(int x, int y)
{
    for (int row = 0; row < menu_rows(); row++) {
        if (rect_contains(menu_row_rect(row), x, y))
            return row;
    }
    return -1;
}

static void menu_set_open(bool open)
{
    if (menu_open == open)
        return;
    menu_open = open;
    menu_selected = -1;
    add_dirty(menu_rect());
    add_dirty(taskbar_rect());
}

static void menu_select(int row)
{
    if (row != menu_selected) {
        menu_selected = row;
        add_dirty(menu_rect());
    }
}

static void menu_activate(int row)
{
    menu_set_open(false);
    if (row < 0)
        return;
    if (row < LAUNCHER_COUNT)
        gui_launch(launchers[menu_order[row]].app);
    else if (row == menu_rows() - 1)
        gui_launch("aus");
    else
        gui_launch("update");
}

static void draw_menu_row(int row, const char *label, const char *hint, icon_t icon)
{
    rect_t r = menu_row_rect(row);
    int y = r.y + (r.h - FONT_H) / 2;
    if (row == menu_selected)
        gfx_fill(&back, r.x, r.y, r.w, r.h, C_BUTTON_ACTIVE);
    icon_draw(&back, r.x + 8, r.y + (r.h - 24) / 2, 24, icon);
    ui_text(&back, r.x + 44, y, label, C_TEXT_LIGHT, false);
    ui_text(&back, r.x + r.w - 8 - ui_text_width(hint, false), y, hint,
             row == menu_selected ? C_TEXT_LIGHT : C_MENU_MUTED, false);
}

static void draw_start_menu(void)
{
    rect_t m = menu_rect();
    if (!menu_open || rect_empty(rect_intersect(m, back.clip)))
        return;

    /* Ohne die Update-Zeile ist das Menü eine Zeile niedriger. */
    int rows = menu_rows();
    int top = menu_row_rect(0).y - MENU_HEADER;
    gfx_fill(&back, m.x, top, m.w, m.y + m.h - top, C_MENU);
    gfx_frame(&back, m.x, top, m.w, m.y + m.h - top, C_BUTTON_BORDER);
    gfx_gradient(&back, m.x + 1, top + 1, m.w - 2, MENU_HEADER - 6, C_ACCENT_TOP,
                 C_ACCENT_BOTTOM);
    ui_text(&back, m.x + 14, top + 12, OS_NAME " " OS_VERSION, RGB(255, 255, 255),
             true);

    for (int row = 0; row < LAUNCHER_COUNT; row++) {
        int index = menu_order[row];
        char hint[8];
        ksnprintf(hint, sizeof(hint), "F%d", index + 1);
        draw_menu_row(row, launchers[index].label, hint, launchers[index].icon);
    }
    rect_t line = menu_row_rect(LAUNCHER_COUNT);
    gfx_fill(&back, m.x + 10, line.y - MENU_GAP / 2 - 1, m.w - 20, 1, C_TASKBAR_LINE);
    if (rows == LAUNCHER_COUNT + 2)
        draw_menu_row(LAUNCHER_COUNT, "Update installieren", "", ICON_UPDATE);
    draw_menu_row(rows - 1, "Ausschalten ...", "", ICON_POWER);
}

static void draw_taskbar(void)
{
    rect_t bar = taskbar_rect();
    if (rect_empty(rect_intersect(bar, back.clip)))
        return;

    gfx_fill(&back, bar.x, bar.y, bar.w, bar.h, C_TASKBAR);
    gfx_fill(&back, bar.x, bar.y, bar.w, 1, C_TASKBAR_LINE);

    /* Der Start-Knopf mit einem kleinen Fenster-Symbol aus vier Kacheln */
    rect_t start = start_rect();
    gfx_fill(&back, start.x, start.y, start.w, start.h,
             menu_open ? C_BUTTON_ACTIVE : C_BUTTON);
    gfx_frame(&back, start.x, start.y, start.w, start.h, C_BUTTON_BORDER);
    for (int i = 0; i < 4; i++)
        gfx_fill(&back, start.x + 11 + (i % 2) * 9, start.y + 8 + (i / 2) * 9, 7, 7,
                 RGB(120, 190, 255));
    ui_text(&back, start.x + 36, start.y + (BUTTON_H - FONT_H) / 2, "Start",
             C_TEXT_LIGHT, true);
    gfx_fill(&back, start.x + start.w + 9, bar.y + 9, 1, bar.h - 18, C_TASKBAR_LINE);

    /* Fenster: Symbol und Titel; ein Strich darunter zeigt, welche offen sind */
    window_t *list[MAX_WINDOWS];
    int n = windows_by_age(list);
    window_t *focused = focused_window();
    int limit = update_waiting() ? update_rect().x : volume_rect().x;
    for (int i = 0; i < n; i++) {
        const window_t *w = list[i];
        rect_t r = window_button_rect(i, n);
        if (r.x + r.w > limit)
            break;                      /* so viele passen beim besten Willen nicht */
        if (w == focused)
            gfx_fill(&back, r.x, r.y, r.w, r.h, RGB(62, 72, 94));
        else if (!w->minimized)
            gfx_fill(&back, r.x, r.y, r.w, r.h, RGB(36, 42, 56));
        icon_draw(&back, r.x + 8, r.y + (r.h - 18) / 2, 18, w->icon);
        text_clipped(r.x + 33, r.y + (r.h - FONT_H) / 2 - 1, r.w - 38, w->title,
                     w->minimized ? C_MENU_MUTED : C_TEXT_LIGHT, false);
        if (w == focused)
            gfx_fill(&back, r.x, r.y + r.h - 2, r.w, 2, RGB(120, 190, 255));
        else
            gfx_fill(&back, r.x + 8, r.y + r.h - 2, r.w - 16, 2,
                     w->minimized ? RGB(70, 80, 100) : RGB(92, 130, 180));
    }

    if (update_waiting())
        ui_button(&back, update_rect(), UPDATE_LABEL, true);
    if (sound_available()) {
        char label[16];
        if (sound_volume())
            ksnprintf(label, sizeof(label), "Ton %d%%", sound_volume());
        else
            strlcpy(label, "Ton aus", sizeof(label));
        ui_button(&back, volume_rect(), label, false);
    }
    rect_t clock = clock_rect();
    ui_text(&back, clock.x + (clock.w - ui_text_width(clock_text, false)) / 2, clock.y + 4,
            clock_text, C_TEXT_LIGHT, false);
    ui_text(&back, clock.x + (clock.w - ui_text_width(date_text, false)) / 2, clock.y + 20,
            date_text, C_TEXT_LIGHT, false);
    rect_t power = power_rect();
    icon_draw(&back, power.x + (power.w - 22) / 2, power.y + (power.h - 22) / 2, 22, ICON_POWER);
    rect_t peek = peek_rect();
    gfx_fill(&back, peek.x, peek.y + 6, 1, peek.h - 12, C_BUTTON_BORDER);
}

/* --- Kontextmenüs ------------------------------------------------------------------- */

#define POPUP_ROW 28
#define POPUP_GAP 9                     /* Höhe einer Trennlinie */

typedef enum { FOR_APP, FOR_WINDOW, FOR_DESKTOP } popup_kind_t;

static struct {
    bool open;
    popup_kind_t kind;                  /* wer erfährt, was gewählt wurde */
    window_t *win;
    rect_t rect;
    int count, selected;
    struct {
        char label[48], hint[16];       /* leeres label: Trennlinie */
        int id;
        bool disabled;
    } items[MENU_ITEMS_MAX];
} popup;

static void popup_close(void)
{
    if (!popup.open)
        return;
    popup.open = false;
    add_dirty(popup.rect);
}

/* Öffnet ein Menü mit der Ecke bei (x, y) - so verschoben, dass es auf den Bildschirm passt. */
static void popup_show(popup_kind_t kind, window_t *win, int x, int y,
                       const menu_item_t *items, int count)
{
    if (count > MENU_ITEMS_MAX)
        count = MENU_ITEMS_MAX;
    int w = 150, h = 8;
    for (int i = 0; i < count; i++) {
        h += items[i].label ? POPUP_ROW : POPUP_GAP;
        if (!items[i].label)
            continue;
        int need = 16 + ui_text_width(items[i].label, false) + 16 +
                   (items[i].hint ? 24 + ui_text_width(items[i].hint, false) : 0);
        if (need > w)
            w = need;
    }
    if (x + w > screen.width)
        x = x > w ? x - w : 0;
    if (y + h > screen.height - TASKBAR_H)
        y = screen.height - TASKBAR_H - h;

    popup_close();
    menu_set_open(false);
    uint64_t flags = irq_save();
    popup.kind = kind;
    popup.win = win;
    popup.rect = rect_make(x, y < 0 ? 0 : y, w, h);
    popup.count = count;
    popup.selected = -1;
    for (int i = 0; i < count; i++) {
        strlcpy(popup.items[i].label, items[i].label ? items[i].label : "",
                sizeof(popup.items[i].label));
        strlcpy(popup.items[i].hint, items[i].hint ? items[i].hint : "",
                sizeof(popup.items[i].hint));
        popup.items[i].id = items[i].id;
        popup.items[i].disabled = items[i].disabled;
    }
    popup.open = !(win && win->close_requested);
    irq_restore(flags);
    add_dirty(popup.rect);
}

void window_show_menu(window_t *win, int x, int y, const menu_item_t *items, int count)
{
    rect_t c = client_rect(win);
    popup_show(FOR_APP, win, c.x + x, c.y + y, items, count);
}

static rect_t popup_row_rect(int row)
{
    int y = popup.rect.y + 4;
    for (int i = 0; i < row; i++)
        y += popup.items[i].label[0] ? POPUP_ROW : POPUP_GAP;
    return rect_make(popup.rect.x + 4, y, popup.rect.w - 8,
                     popup.items[row].label[0] ? POPUP_ROW : POPUP_GAP);
}

static bool popup_selectable(int row)
{
    return popup.items[row].label[0] && !popup.items[row].disabled;
}

/* Der wählbare Eintrag an dieser Stelle oder -1 */
static int popup_row_at(int x, int y)
{
    for (int i = 0; i < popup.count; i++) {
        if (rect_contains(popup_row_rect(i), x, y))
            return popup_selectable(i) ? i : -1;
    }
    return -1;
}

static void popup_select(int row)
{
    if (row != popup.selected) {
        popup.selected = row;
        add_dirty(popup.rect);
    }
}

/* Pfeiltasten: zum nächsten wählbaren Eintrag, am Ende wieder von vorn */
static void popup_step(int direction)
{
    int row = popup.selected < 0 && direction < 0 ? 0 : popup.selected;
    for (int i = 0; i < popup.count; i++) {
        row = (row + direction + popup.count) % popup.count;
        if (popup_selectable(row)) {
            popup_select(row);
            return;
        }
    }
}

static void draw_popup(void)
{
    rect_t r = popup.rect;
    if (!popup.open || rect_empty(rect_intersect(r, back.clip)))
        return;
    gfx_fill(&back, r.x, r.y, r.w, r.h, RGB(248, 250, 253));
    gfx_frame(&back, r.x, r.y, r.w, r.h, RGB(150, 160, 180));
    for (int i = 0; i < popup.count; i++) {
        rect_t row = popup_row_rect(i);
        if (!popup.items[i].label[0]) {
            gfx_fill(&back, row.x + 6, row.y + POPUP_GAP / 2, row.w - 12, 1, RGB(212, 218, 228));
            continue;
        }
        if (i == popup.selected)
            gfx_fill(&back, row.x, row.y, row.w, row.h, RGB(210, 225, 250));
        color_t color = popup.items[i].disabled ? RGB(164, 170, 182) : C_TITLE_TEXT;
        int y = row.y + (row.h - FONT_H) / 2;
        ui_text(&back, row.x + 12, y, popup.items[i].label, color, false);
        ui_text(&back, row.x + row.w - 12 - ui_text_width(popup.items[i].hint, false), y,
                popup.items[i].hint, C_TITLE_TEXT_OFF, false);
    }
}

/* Liegt hier etwas, das zur Oberfläche gehört und Fenster verdeckt? */
static bool shell_at(int x, int y)
{
    return rect_contains(taskbar_rect(), x, y) ||
           (menu_open && rect_contains(menu_rect(), x, y)) ||
           (popup.open && rect_contains(popup.rect, x, y));
}

/* --- Desktop -------------------------------------------------------------------------- */

static const struct {
    const char *label, *app, *argument;
    icon_t icon;
} shortcuts[] = {
    { "Dateien", "dateien", NULL, ICON_FOLDER },
    { "Papierkorb", "dateien", "papierkorb", ICON_TRASH },
    { "Browser", "browser", NULL, ICON_BROWSER },
    { "Texteditor", "editor", NULL, ICON_EDITOR },
    { "Malen", "malen", NULL, ICON_PAINT },
    { "Claude", "claude", NULL, ICON_CLAUDE },
    { "Terminal", "terminal", NULL, ICON_TERMINAL },
};
#define SHORTCUT_COUNT ((int)(sizeof(shortcuts) / sizeof(shortcuts[0])))
#define SHORTCUT_TRASH 1
#define SHORTCUT_EDITOR 3
#define SHORTCUT_H     92

static int desktop_selected = -1;       /* markiertes Symbol, -1: keines */
static bool trash_filled;               /* liegt etwas im Papierkorb? */

static int shortcut_rows(void)
{
    int rows = (screen.height - TASKBAR_H - 16) / SHORTCUT_H;
    return rows < 1 ? 1 : rows;
}

static rect_t shortcut_rect(int i)
{
    int rows = shortcut_rows();
    return rect_make(8 + (i / rows) * ICON_COLUMN, 12 + (i % rows) * SHORTCUT_H,
                     ICON_COLUMN - 8, SHORTCUT_H - 8);
}

static int shortcut_at(int x, int y)
{
    for (int i = 0; i < SHORTCUT_COUNT; i++) {
        if (rect_contains(shortcut_rect(i), x, y))
            return i;
    }
    return -1;
}

static void desktop_select(int i)
{
    if (i == desktop_selected)
        return;
    if (desktop_selected >= 0)
        add_dirty(shortcut_rect(desktop_selected));
    if (i >= 0)
        add_dirty(shortcut_rect(i));
    desktop_selected = i;
}

static void desktop_open(int i)
{
    if (i >= 0)
        gui_launch_with(shortcuts[i].app, shortcuts[i].argument);
}

/* Der Desktop bekommt die Tastatur (und kein Fenster mehr). */
static void desktop_focus(void)
{
    window_t *top = focused_window();
    desktop_focused = true;
    if (top)
        add_dirty(title_rect(top));
    add_dirty(taskbar_rect());
}

static void update_trash_icon(void)
{
    static uint32_t seen;
    if (seen == fs_generation())
        return;
    seen = fs_generation();
    bool filled = false;
    for (int i = 0; i < FS_MAX_FILES && !filled; i++)
        filled = fs_trash_entry(i) != NULL;
    if (filled != trash_filled) {
        trash_filled = filled;
        add_dirty(shortcut_rect(SHORTCUT_TRASH));
    }
}

static void draw_shortcut(int i)
{
    rect_t r = shortcut_rect(i);
    if (rect_empty(rect_intersect(r, back.clip)))
        return;
    if (i == desktop_selected) {
        gfx_fill_alpha(&back, r.x, r.y, r.w, r.h, RGB(150, 200, 255), 70);
        gfx_frame(&back, r.x, r.y, r.w, r.h, RGB(130, 180, 232));
    }
    icon_t icon = i == SHORTCUT_TRASH && trash_filled ? ICON_TRASH_FULL : shortcuts[i].icon;
    icon_draw(&back, r.x + (r.w - 48) / 2, r.y + 8, 48, icon);
    int x = r.x + (r.w - ui_text_width(shortcuts[i].label, false)) / 2;
    /* dunkel umrandet: Das bleibt auch auf hellen Bildern lesbar */
    for (int edge = 0; edge < 9; edge++) {
        if (edge != 4)
            ui_text(&back, x + edge % 3 - 1, r.y + 59 + edge / 3, shortcuts[i].label,
                    RGB(10, 20, 36), false);
    }
    ui_text(&back, x, r.y + 60, shortcuts[i].label, RGB(255, 255, 255), false);
}

/* --- Bild zusammensetzen ---------------------------------------------------------- */

/* Das eigene Hintergrundbild gehört dem Oberflächen-Task; ein neues wartet, bis er es abholt. */
static image_t *picture, *next_picture;
static volatile bool picture_waiting;

static void take_picture(void)
{
    if (!picture_waiting)
        return;
    image_t *old = picture;
    uint64_t flags = irq_save();
    picture = next_picture;
    next_picture = NULL;
    picture_waiting = false;
    irq_restore(flags);
    image_free(old);
    add_dirty(rect_make(0, 0, screen.width, screen.height));
}

static void draw_desktop(void)
{
    if (picture) {
        surface_t image;
        surface_init(&image, picture->pixels, picture->width, picture->height, picture->width);
        gfx_blit(&back, 0, 0, &image);
        return;
    }
    const backdrop_t *drop = &backdrops[setting(SET_BACKDROP)];
    gfx_gradient(&back, 0, 0, screen.width, screen.height - TASKBAR_H, drop->top, drop->bottom);

    const char *mark = OS_NAME;
    if (font_available()) {
        const int size = 64;
        int w = font_width(mark, strlen(mark), size, FONT_BOLD);
        rect_t r = rect_make(screen.width - w - 32, screen.height - TASKBAR_H - size - 20,
                             w + 8, size + 16);
        if (!rect_empty(rect_intersect(r, back.clip)))
            font_draw(&back, r.x, r.y + size, mark, strlen(mark), size, FONT_BOLD,
                      drop->mark);
        return;
    }
    int scale = 4;
    int w = gfx_text_width(mark) * scale;
    rect_t r = rect_make(screen.width - w - 28,
                         screen.height - TASKBAR_H - FONT_H * scale - 16, w,
                         FONT_H * scale);
    if (!rect_empty(rect_intersect(r, back.clip)))
        gfx_text_scaled(&back, r.x, r.y, mark, drop->mark, scale);
}

static void draw_window(const window_t *w, bool active)
{
    rect_t f = frame_rect(w);
    if (rect_empty(rect_intersect(damage_rect(w), back.clip)))
        return;

    /* Schatten rechts und unten */
    gfx_darken(&back, f.x + f.w, f.y + SHADOW, SHADOW, f.h, 35);
    gfx_darken(&back, f.x + SHADOW, f.y + f.h, f.w - SHADOW, SHADOW, 35);

    color_t title = active ? C_TITLE : C_TITLE_OFF;
    color_t ink = active ? C_TITLE_TEXT : C_TITLE_TEXT_OFF;
    gfx_frame(&back, f.x, f.y, f.w, f.h, active ? C_BORDER : C_BORDER_OFF);
    gfx_fill(&back, f.x + BORDER, f.y + BORDER, f.w - 2 * BORDER, TITLE_H, title);
    icon_draw(&back, f.x + 9, f.y + BORDER + (TITLE_H - 18) / 2, 18, w->icon);
    int text_x = f.x + 35;
    text_clipped(text_x, f.y + BORDER + (TITLE_H - FONT_H) / 2,
                 caption_rect(w, CAPTION_MINIMIZE).x - text_x - 6, w->title, ink, false);

    for (int which = CAPTION_MINIMIZE; which <= CAPTION_CLOSE; which++) {
        if (which == CAPTION_MAXIMIZE && !w->resizable)
            continue;
        rect_t c = caption_rect(w, which);
        bool hover = hover_win == w && hover_caption == which;
        color_t line = ink;
        if (hover) {
            gfx_fill(&back, c.x, c.y, c.w, c.h,
                     which == CAPTION_CLOSE ? C_CLOSE_HOVER : C_CAPTION_HOVER);
            line = which == CAPTION_CLOSE ? RGB(255, 255, 255) : C_TITLE_TEXT;
        }
        int x = c.x + (c.w - 10) / 2, y = c.y + (c.h - 10) / 2;
        if (which == CAPTION_MINIMIZE) {
            gfx_fill(&back, x, y + 5, 10, 1, line);
        } else if (which == CAPTION_CLOSE) {
            for (int i = 0; i < 10; i++) {
                gfx_fill(&back, x + i, y + i, i < 9 ? 2 : 1, 1, line);
                gfx_fill(&back, x + 9 - i, y + i, i > 0 ? 2 : 1, 1, line);
            }
        } else if (w->place == PLACE_MAXIMIZED) {       /* zwei Rechtecke: "wiederherstellen" */
            gfx_frame(&back, x + 2, y, 8, 8, line);
            gfx_fill(&back, x, y + 2, 8, 8, hover ? C_CAPTION_HOVER : title);
            gfx_frame(&back, x, y + 2, 8, 8, line);
        } else {
            gfx_frame(&back, x, y, 10, 10, line);
        }
    }

    rect_t content = client_rect(w);
    gfx_blit(&back, content.x, content.y, w->surface);

    if (w->resizable && w->place != PLACE_MAXIMIZED) {
        /* Griff: drei schräge Striche in der Ecke */
        rect_t g = grip_rect(w);
        for (int i = 0; i < 3; i++)
            gfx_line(&back, g.x + g.w - 3, g.y + 4 + i * 4, g.x + 4 + i * 4,
                     g.y + g.h - 3, 1, RGB(120, 126, 138));
    }
}

/*
 * Was am Zeiger hängt: oben Symbol und Name, darunter, was beim Loslassen
 * geschieht. Über dem Fenster, aus dem es kommt, fehlt das Nein - dort
 * beginnt jedes Ziehen auf einer Stelle, an der nichts geschieht.
 */
static void carry_label(char *name, size_t size, const char **hint)
{
    char path[FS_PATH_MAX] = "";
    const char *paths = carried->paths;
    fs_next_path(&paths, path);
    if (carried->count == 1)
        strlcpy(name, fs_base_name(path), size);
    else
        ksnprintf(name, size, "%d Einträge", carried->count);
    window_t *under = window_at(mouse_x, mouse_y);
    const bool home = under && under->id == carried->source && !shell_at(mouse_x, mouse_y);
    *hint = carry_hint[0] ? carry_hint : home || carry_asked ? NULL : "Hier geht das nicht";
}

static rect_t carry_rect(void)
{
    char name[FS_NAME_MAX];
    const char *hint;
    carry_label(name, sizeof(name), &hint);
    int w = ui_text_width(name, false) + 42, h = 28;
    if (hint) {
        int wide = ui_text_width(hint, false) + 42;
        w = wide > w ? wide : w;
        h += 18;
    }
    w = w > 340 ? 340 : w;
    /* Am Rand des Bildschirms rückt die Beschriftung herein. */
    int x = mouse_x + 14, y = mouse_y + 12;
    x = x + w + 5 > screen.width ? screen.width - w - 5 : x;
    y = y + h + 5 > screen.height ? screen.height - h - 5 : y;
    return rect_make(x, y, w, h);
}

static void draw_carried(void)
{
    char name[FS_NAME_MAX];
    const char *hint;
    rect_t r = carry_rect();
    if (rect_empty(rect_intersect(rect_make(r.x, r.y, r.w + 5, r.h + 5), back.clip)))
        return;
    carry_label(name, sizeof(name), &hint);
    if (carried->count > 1) {           /* ein Blatt dahinter: mehrere */
        gfx_fill(&back, r.x + 4, r.y + 4, r.w, r.h, RGB(206, 222, 248));
        gfx_frame(&back, r.x + 4, r.y + 4, r.w, r.h, C_BORDER);
    }
    gfx_fill(&back, r.x, r.y, r.w, r.h, RGB(238, 244, 254));
    gfx_frame(&back, r.x, r.y, r.w, r.h, C_BORDER);
    icon_draw(&back, r.x + 6, r.y + 4, 20, carried->icon);
    text_clipped(r.x + 32, r.y + 6, r.w - 38, name, C_TITLE_TEXT, false);
    if (hint)
        text_clipped(r.x + 32, r.y + 25, r.w - 38, hint,
                     carry_hint[0] ? C_ACCENT_BOTTOM : C_TITLE_TEXT_OFF, false);
}

/* Kopiert einen fertigen Bereich in den Bildspeicher. */
static void present(rect_t r)
{
    for (int y = r.y; y < r.y + r.h; y++) {
        const uint32_t *src = back.pixels + (size_t)y * back.stride + r.x;
        uint32_t *dst = screen.pixels + (size_t)y * screen.stride + r.x;
        if (screen_bgr) {
            memcpy(dst, src, (size_t)r.w * sizeof(uint32_t));
        } else {
            for (int i = 0; i < r.w; i++) {     /* Rot und Blau tauschen */
                uint32_t p = src[i];
                dst[i] = ((p & 0xFF) << 16) | (p & 0xFF00) | ((p >> 16) & 0xFF);
            }
        }
    }
}

/* Der Rahmen, den ein Fenster an diesem Platz bekommt */
static rect_t place_area(place_t place)
{
    int w = screen.width, h = screen.height - TASKBAR_H, half = w / 2;
    switch (place) {
    case PLACE_MAXIMIZED: return rect_make(0, 0, w, h);
    case PLACE_LEFT:      return rect_make(0, 0, half, h);
    case PLACE_RIGHT:     return rect_make(half, 0, w - half, h);
    default:              return rect_make(0, 0, 0, 0);
    }
}

static void compose(rect_t area)
{
    window_t *list[MAX_WINDOWS];
    uint64_t flags = irq_save();
    int n = window_count;
    memcpy(list, zorder, sizeof(list));
    irq_restore(flags);
    window_t *focused = focused_window();

    gfx_set_clip(&back, area);
    draw_desktop();
    for (int i = 0; i < SHORTCUT_COUNT; i++)
        draw_shortcut(i);
    for (int i = 0; i < n; i++) {
        if (list[i] == drag_win && drag_target != PLACE_FREE) {
            /* Vorschau hinter dem gezogenen Fenster: Hier dockt es an */
            rect_t p = place_area(drag_target);
            gfx_fill_alpha(&back, p.x + 6, p.y + 6, p.w - 12, p.h - 12, RGB(130, 180, 250), 110);
            gfx_frame(&back, p.x + 6, p.y + 6, p.w - 12, p.h - 12, RGB(190, 216, 255));
        }
        if (!list[i]->minimized)
            draw_window(list[i], list[i] == focused);
    }
    draw_taskbar();
    draw_start_menu();
    draw_popup();
    if (resize_win) {                   /* künftige Größe als Rahmen */
        rect_t o = outline_rect();
        gfx_frame(&back, o.x, o.y, o.w, o.h, RGB(255, 255, 255));
        gfx_frame(&back, o.x + 1, o.y + 1, o.w - 2, o.h - 2, RGB(40, 82, 160));
        gfx_frame(&back, o.x + 2, o.y + 2, o.w - 4, o.h - 4, RGB(255, 255, 255));
    }
    if (carried)
        draw_carried();
    draw_cursor();
    present(back.clip);
}

/* --- Fensterverwaltung --------------------------------------------------------------- */

/* Nach vorn holen - auch aus der Taskleiste zurück - und die Tastatur geben */
static void raise_window(window_t *w)
{
    window_t *previous = focused_window();
    uint64_t flags = irq_save();
    int i = 0;
    while (i < window_count && zorder[i] != w)
        i++;
    if (i == window_count) {            /* gibt es nicht mehr */
        irq_restore(flags);
        return;
    }
    bool changed = previous != w || i < window_count - 1;
    for (; i < window_count - 1; i++)
        zorder[i] = zorder[i + 1];
    zorder[window_count - 1] = w;
    w->minimized = false;
    w->hidden_by_desktop = false;
    desktop_focused = false;
    irq_restore(flags);
    if (!changed)
        return;

    desktop_select(-1);
    if (previous)
        add_dirty(damage_rect(previous));
    add_dirty(damage_rect(w));
    add_dirty(taskbar_rect());
}

static void send_mouse(window_t *w, event_type_t type);
static void carry_leave(void);
static void carry_end(void);

/* Was die Maus mit diesem Fenster gerade tut, ist vorbei. */
static void forget_window(window_t *w)
{
    if (carry_win == w)
        carry_leave();
    if (late_win == w)
        late_win = NULL;
    if (drag_win == w) {
        if (drag_target != PLACE_FREE)
            add_dirty(place_area(drag_target));
        drag_win = NULL;
        drag_target = PLACE_FREE;
    }
    if (capture_win == w)
        capture_win = NULL;
    if (pointer_win == w)
        pointer_win = NULL;
    if (hover_win == w) {
        hover_win = NULL;
        hover_caption = CAPTION_NONE;
    }
    if (resize_win == w) {
        add_dirty_outline(outline_rect());
        resize_win = NULL;
    }
    if (popup.open && popup.win == w)
        popup_close();
}

static void minimize_window(window_t *w, bool by_desktop)
{
    if (w->minimized)
        return;
    if (capture_win == w)
        send_mouse(w, EV_MOUSE_UP);     /* die gedrückte Taste gilt als losgelassen */
    forget_window(w);
    pressed_caption = CAPTION_NONE;

    uint64_t flags = irq_save();
    w->minimized = true;
    w->hidden_by_desktop = by_desktop;
    if (!by_desktop) {                  /* nach ganz hinten, damit das nächste nach vorn rückt */
        int i = 0;
        while (i < window_count - 1 && zorder[i] != w)
            i++;
        for (; i > 0; i--)
            zorder[i] = zorder[i - 1];
        zorder[0] = w;
    }
    irq_restore(flags);

    add_dirty(damage_rect(w));
    add_dirty(taskbar_rect());
    window_t *next = focused_window();
    if (next)
        add_dirty(damage_rect(next));
}

/* Alle Fenster aus dem Weg - oder, wenn schon alle weg sind, diese wieder zurück */
static void show_desktop(void)
{
    window_t *list[MAX_WINDOWS];
    int n = windows_by_age(list);
    if (top_window()) {
        for (int i = 0; i < n; i++)
            minimize_window(list[i], true);
        return;
    }
    for (int i = 0; i < n; i++) {
        if (list[i]->hidden_by_desktop) {
            list[i]->minimized = false;
            list[i]->hidden_by_desktop = false;
            add_dirty(damage_rect(list[i]));
        }
    }
    desktop_focused = false;
    desktop_select(-1);
    add_dirty(taskbar_rect());
}

static void remove_window(window_t *w)
{
    rect_t area = damage_rect(w);

    uint64_t flags = irq_save();
    int i = 0;
    while (i < window_count && zorder[i] != w)
        i++;
    for (; i < window_count - 1; i++)
        zorder[i] = zorder[i + 1];
    window_count--;
    bool release_owner = w->auto_release && !task_alive(w->owner);
    w->auto_release = false;
    irq_restore(flags);

    forget_window(w);
    if (carried && carried->source == w->id)
        carry_end();                    /* die Quelle gibt es nicht mehr */
    add_dirty(area);
    add_dirty(taskbar_rect());
    window_t *next = focused_window();
    if (next)
        add_dirty(damage_rect(next));

    if (release_owner)
        window_unref(w);                /* den Erzeuger gibt es nicht mehr */
    window_unref(w);                    /* Referenz der Fensterliste */
}

/* Fenster schließen, die es wünschen oder deren Anwendung beendet wurde. */
static void collect_closed_windows(void)
{
    for (int i = window_count - 1; i >= 0; i--) {
        window_t *w = zorder[i];
        if (w->close_requested || !task_alive(w->owner)) {
            w->close_requested = true;
            remove_window(w);
        }
    }
}

static void send_mouse(window_t *w, event_type_t type)
{
    rect_t c = client_rect(w);
    event_t ev = {
        .type = type,
        .mods = keyboard_modifiers(),
        .x = mouse_x - c.x,
        .y = mouse_y - c.y,
        .buttons = mouse_buttons,
        .clicks = type == EV_MOUSE_DOWN ? click_count : 0,
        .run = type == EV_MOUSE_DOWN ? click_run : 0,
    };
    post_event(w, &ev);
}

static void ask_to_close(window_t *w)
{
    event_t ev = { .type = EV_CLOSE };
    post_event(w, &ev);
}

/* Bittet die Anwendung um eine neue Größe (und gegebenenfalls Lage). */
static void request_size(window_t *w, int x, int y, int width, int height)
{
    uint64_t flags = irq_save();
    w->pending_x = x;
    w->pending_y = y;
    w->move_pending = true;
    irq_restore(flags);
    event_t ev = { .type = EV_RESIZE, .x = width, .y = height };
    post_event(w, &ev);
}

static void move_window(window_t *w, int x, int y)
{
    rect_t before = damage_rect(w);
    uint64_t flags = irq_save();
    w->x = x;
    w->y = y;
    if (w->move_pending) {              /* die neue Größe gilt dann auch hier */
        w->pending_x = x;
        w->pending_y = y;
    }
    irq_restore(flags);
    add_dirty(before);
    add_dirty(damage_rect(w));
}

/* Gibt dem Fenster einen festen Platz oder (PLACE_FREE) seinen vorigen zurück. */
static void place_window(window_t *w, place_t place)
{
    if (!w->resizable || place == w->place)
        return;
    if (w->place == PLACE_FREE)
        w->restore = rect_make(w->x, w->y, w->surface->width, w->surface->height);

    rect_t to = w->restore;
    if (place != PLACE_FREE) {
        rect_t area = place_area(place);
        to = rect_make(area.x, area.y, area.w - 2 * BORDER, area.h - TITLE_H - 2 * BORDER);
        if (to.w < w->min_width) {
            if (place == PLACE_RIGHT)
                to.x = screen.width - 2 * BORDER - w->min_width;
            to.w = w->min_width;
        }
        if (to.h < w->min_height)
            to.h = w->min_height;
    }
    w->place = place;
    if (to.w == w->surface->width && to.h == w->surface->height && !w->move_pending)
        move_window(w, to.x, to.y);     /* nur woandershin, etwa von links nach rechts */
    else
        request_size(w, to.x, to.y, to.w, to.h);
    add_dirty(title_rect(w));
}

static void toggle_maximize(window_t *w)
{
    place_window(w, w->place == PLACE_MAXIMIZED ? PLACE_FREE : PLACE_MAXIMIZED);
}

static void caption_command(window_t *w, int which)
{
    if (which == CAPTION_CLOSE)
        ask_to_close(w);
    else if (which == CAPTION_MAXIMIZE)
        toggle_maximize(w);
    else if (which == CAPTION_MINIMIZE)
        minimize_window(w, false);
}

/* --- Kontextmenüs von Fenstern und Desktop --- */

enum { WINDOW_RESTORE = 1, WINDOW_MINIMIZE, WINDOW_MAXIMIZE, WINDOW_CLOSE };
enum { DESKTOP_OPEN = 1, DESKTOP_EMPTY_TRASH, DESKTOP_FILES, DESKTOP_EDITOR, DESKTOP_TERMINAL,
       DESKTOP_SHOW, DESKTOP_MONITOR, DESKTOP_ABOUT, DESKTOP_BACKDROP, DESKTOP_SETTINGS };

static void show_window_menu(window_t *w)
{
    const menu_item_t items[] = {
        { "Wiederherstellen", NULL, WINDOW_RESTORE, !w->minimized && w->place == PLACE_FREE },
        { "Minimieren", NULL, WINDOW_MINIMIZE, w->minimized },
        { "Maximieren", "Alt+F10", WINDOW_MAXIMIZE,
          !w->resizable || (w->place == PLACE_MAXIMIZED && !w->minimized) },
        { NULL, NULL, 0, false },
        { "Schließen", "Alt+F4", WINDOW_CLOSE, false },
    };
    popup_show(FOR_WINDOW, w, mouse_x, mouse_y, items, 5);
}

static void window_command(window_t *w, int id)
{
    bool was_minimized = w->minimized;
    switch (id) {
    case WINDOW_RESTORE:
        raise_window(w);
        if (!was_minimized)
            place_window(w, PLACE_FREE);
        break;
    case WINDOW_MINIMIZE:
        minimize_window(w, false);
        break;
    case WINDOW_MAXIMIZE:
        raise_window(w);
        place_window(w, PLACE_MAXIMIZED);
        break;
    case WINDOW_CLOSE:
        raise_window(w);                /* es kann noch eine Rückfrage kommen */
        ask_to_close(w);
        break;
    }
}

static void show_desktop_menu(void)
{
    if (desktop_selected >= 0) {
        const menu_item_t items[] = {
            { "Öffnen", "Enter", DESKTOP_OPEN, false },
            { "Papierkorb leeren ...", NULL, DESKTOP_EMPTY_TRASH, !trash_filled },
        };
        popup_show(FOR_DESKTOP, NULL, mouse_x, mouse_y, items,
                   desktop_selected == SHORTCUT_TRASH ? 2 : 1);
        return;
    }
    const menu_item_t items[] = {
        { "Dateien", "Win+E", DESKTOP_FILES, false },
        { "Neuer Text", NULL, DESKTOP_EDITOR, false },
        { "Terminal", "F1", DESKTOP_TERMINAL, false },
        { NULL, NULL, 0, false },
        { top_window() ? "Desktop anzeigen" : "Fenster wieder anzeigen", "Win+D", DESKTOP_SHOW,
          window_count == 0 },
        { NULL, NULL, 0, false },
        { "Hintergrund ändern", NULL, DESKTOP_BACKDROP, false },
        { "Einstellungen", "Win+I", DESKTOP_SETTINGS, false },
        { NULL, NULL, 0, false },
        { "Systemmonitor", "F2", DESKTOP_MONITOR, false },
        { "Über HelloOS", "F4", DESKTOP_ABOUT, false },
    };
    popup_show(FOR_DESKTOP, NULL, mouse_x, mouse_y, items,
               (int)(sizeof(items) / sizeof(items[0])));
}

static void desktop_command(int id)
{
    switch (id) {
    case DESKTOP_OPEN:        desktop_open(desktop_selected); break;
    case DESKTOP_EMPTY_TRASH: gui_launch_with("dateien", "leeren"); break;
    case DESKTOP_FILES:       gui_launch("dateien"); break;
    case DESKTOP_EDITOR:      gui_launch("editor"); break;
    case DESKTOP_TERMINAL:    gui_launch("terminal"); break;
    case DESKTOP_SHOW:        show_desktop(); break;
    case DESKTOP_MONITOR:     gui_launch("monitor"); break;
    case DESKTOP_ABOUT:       gui_launch("info"); break;
    case DESKTOP_BACKDROP:    gui_launch_with("einstellungen", "darstellung"); break;
    case DESKTOP_SETTINGS:    gui_launch("einstellungen"); break;
    }
}

static void popup_activate(int row)
{
    if (row < 0 || row >= popup.count || !popup_selectable(row))
        return;
    int id = popup.items[row].id;
    window_t *w = popup.win;
    popup_close();
    if (popup.kind == FOR_DESKTOP) {
        desktop_command(id);
    } else if (popup.kind == FOR_WINDOW) {
        window_command(w, id);
    } else {
        event_t ev = { .type = EV_MENU, .key = id };
        post_event(w, &ev);
    }
}

/* --- Maus --- */

static cursor_t cursor_for(int edges)
{
    if (edges == (EDGE_L | EDGE_T) || edges == (EDGE_R | EDGE_B))
        return CURSOR_FALLING;
    if (edges == (EDGE_R | EDGE_T) || edges == (EDGE_L | EDGE_B))
        return CURSOR_RISING;
    return edges & (EDGE_L | EDGE_R) ? CURSOR_WIDTH : edges ? CURSOR_HEIGHT : CURSOR_ARROW;
}

/* Form des Zeigers und der hervorgehobene Knopf in einer Titelleiste */
static void update_hover(void)
{
    window_t *w = NULL;
    int caption = CAPTION_NONE;
    cursor_t shape = CURSOR_ARROW;

    if (resize_win) {
        shape = cursor_for(resize_edges);
    } else if (!drag_win && !capture_win && !carried && !shell_at(mouse_x, mouse_y)) {
        w = window_at(mouse_x, mouse_y);
        int edges = w ? edges_at(w, mouse_x, mouse_y) : 0;
        shape = cursor_for(edges);
        if (w && !edges)
            caption = caption_at(w, mouse_x, mouse_y);
        if (!caption)
            w = NULL;
    }
    if (w != hover_win || caption != hover_caption) {
        if (hover_win)
            add_dirty(title_rect(hover_win));
        if (w)
            add_dirty(title_rect(w));
        hover_win = w;
        hover_caption = caption;
    }
    if (shape != cursor) {
        cursor = shape;
        add_dirty(cursor_rect());
    }
}

/* --- Dateien am Zeiger --- */

/* Die Beschriftung hat sich bewegt oder geändert: der alte und der neue Platz */
static void carry_redraw(void)
{
    add_dirty(carry_box);
    carry_box = rect_make(0, 0, 0, 0);
    if (carried) {
        carry_box = carry_rect();
        carry_box.w += 5;
        carry_box.h += 5;
    }
    add_dirty(carry_box);
}

/* Was beim Loslassen geschähe; asked: Das weiß erst das Fenster darunter. */
static void carry_say(const char *hint, bool asked)
{
    uint64_t flags = irq_save();
    strlcpy(carry_hint, hint, sizeof(carry_hint));
    carry_asked = asked;
    irq_restore(flags);
}

static bool send_carried(window_t *w, event_type_t type, int x, int y, int mods)
{
    rect_t c = client_rect(w);
    const event_t ev = { .type = type, .mods = mods, .x = x - c.x, .y = y - c.y };
    return post_event(w, &ev);
}

/* Das Fenster darunter verliert es aus den Augen. */
static void carry_leave(void)
{
    window_t *w = carry_win;
    if (!w)
        return;
    uint64_t flags = irq_save();
    carry_win = NULL;
    irq_restore(flags);
    carry_say("", false);
    drag_put(&w->over, NULL);
    send_carried(w, EV_DRAG_LEAVE, 0, 0, 0);
}

static void carry_end(void)
{
    carry_leave();
    if (carry_icon >= 0)
        desktop_select(-1);
    carry_icon = -1;
    carry_spot = NULL;
    drag_put(&carried, NULL);
    carry_redraw();
}

/* Dieses Fenster nimmt Dateien an, und die Stelle liegt auf seinem Inhalt - oder NULL. */
static window_t *carry_target(int x, int y)
{
    window_t *w = shell_at(x, y) ? NULL : window_at(x, y);
    return w && w->accepts_drops && !w->dropped && !w->close_requested &&
           rect_contains(client_rect(w), x, y) ? w : NULL;
}

/* Was geschieht mit dem Gezogenen auf diesem Symbol des Desktops? NULL: nichts */
static const char *shortcut_hint(int i)
{
    char path[FS_PATH_MAX];
    const char *paths = carried->paths;
    if (i < 0 || carried->kind != DRAG_FILES || !fs_next_path(&paths, path))
        return NULL;
    if (i == SHORTCUT_TRASH)
        return "In den Papierkorb";
    if (i == SHORTCUT_EDITOR && carried->count == 1 && !fs_is_folder(path))
        return "Im Texteditor öffnen";
    return NULL;
}

/* Der Zeiger steht hier: Wer ist jetzt zuständig? */
static void carry_move(int x, int y, int mods)
{
    window_t *w = carry_target(x, y);
    carry_mods = mods;
    if (w != carry_win) {
        carry_leave();
        carry_say("", w != NULL);
        if (w) {
            drag_put(&w->over, drag_hold(carried));
            carry_win = w;
        }
    }
    if (w)
        send_carried(w, EV_DRAG, x, y, mods);

    int icon = shell_at(x, y) || window_at(x, y) ? -1 : shortcut_at(x, y);
    const char *hint = shortcut_hint(icon);
    icon = hint ? icon : -1;
    if (icon != carry_icon) {
        desktop_select(icon);
        carry_icon = icon;
        if (!w)
            carry_say(hint ? hint : "", false);
    }
    carry_redraw();
}

static void carry_drop(int x, int y, int mods)
{
    carry_move(x, y, mods);
    window_t *w = carry_win;
    const int icon = carry_icon;
    drag_t *drag = drag_hold(carried);
    if (w) {
        uint64_t flags = irq_save();
        carry_win = NULL;               /* EV_DROP statt EV_DRAG_LEAVE */
        irq_restore(flags);
        drag_put(&w->over, NULL);
    }
    carry_end();

    char path[FS_PATH_MAX];
    const char *paths = drag->paths;
    if (w) {
        /* Fremdes bringt die Quelle: Sie zeigt den Fortschritt und fragt vielleicht nach. */
        window_t *front = drag->kind == DRAG_FOREIGN ? window_by_id(drag->source) : w;
        if (front)
            raise_window(front);
        w->dropped = drag_hold(drag);
        if (!send_carried(w, EV_DROP, x, y, mods))
            drag_put(&w->dropped, NULL);
    } else if (icon == SHORTCUT_TRASH) {
        drag->to_trash = true;
        if (!deliver(drag))
            sound_play(SOUND_ERROR);
    } else if (icon == SHORTCUT_EDITOR && fs_next_path(&paths, path)) {
        gui_launch_with(shortcuts[icon].app, path);
    }
    drag_release(drag);
}

/*
 * Verweilt es über einem Knopf der Taskleiste, kommt dessen Fenster nach
 * vorn; über "Desktop anzeigen" gehen alle aus dem Weg.
 */
static void carry_rest(void)
{
    static const char desktop;
    const void *spot = rect_contains(peek_rect(), mouse_x, mouse_y) ? (const void *)&desktop
                       : rect_contains(taskbar_rect(), mouse_x, mouse_y)
                           ? (const void *)window_button_at(mouse_x, mouse_y) : NULL;
    if (spot != carry_spot) {
        carry_spot = spot;
        carry_since = time_ms();
    } else if (spot && carry_since && time_ms() - carry_since >= CARRY_REST_MS) {
        carry_since = 0;
        if (spot != &desktop)
            raise_window((window_t *)spot);
        else if (top_window())
            show_desktop();
    }
}

/* Bei jedem Durchgang: Beginnt ein Ziehen, hat sich unter dem Zeiger etwas geändert? */
static void update_carry(void)
{
    drag_t *wanted = drag_take(&carry_wanted);
    if (wanted && !carried && capture_win && capture_win->id == wanted->source) {
        capture_win = NULL;
        carried = wanted;
        carry_say("", false);
        carry_move(mouse_x, mouse_y, keyboard_modifiers());
    } else if (wanted && !carried && late_win && late_win->id == wanted->source) {
        /* Die Anwendung kam nicht hinterher: Die Taste ist schon wieder oben. */
        carried = wanted;
        carry_say("", false);
        carry_drop(late_x, late_y, late_mods);
        late_win = NULL;
    } else {
        drag_release(wanted);
    }
    if (!carried)
        return;
    carry_rest();
    if (carry_target(mouse_x, mouse_y) != carry_win || keyboard_modifiers() != carry_mods)
        carry_move(mouse_x, mouse_y, keyboard_modifiers());
    if (carry_answered) {
        carry_answered = false;
        carry_redraw();
    }
}

static void taskbar_click(void)
{
    if (rect_contains(start_rect(), mouse_x, mouse_y)) {
        menu_set_open(true);
        return;
    }
    if (rect_contains(peek_rect(), mouse_x, mouse_y)) {
        show_desktop();
        return;
    }
    if (rect_contains(power_rect(), mouse_x, mouse_y)) {
        gui_launch("aus");
        return;
    }
    if (update_waiting() && rect_contains(update_rect(), mouse_x, mouse_y)) {
        gui_launch("update");
        return;
    }
    if (sound_available() && rect_contains(volume_rect(), mouse_x, mouse_y)) {
        /* 100 -> 75 -> 50 -> 25 -> aus -> 100; der Hinweiston zeigt die neue Lautstärke */
        int now = sound_volume();
        sound_set_volume(now > 75 ? 75 : now > 50 ? 50 : now > 25 ? 25 : now > 0 ? 0 : 100);
        sound_play(SOUND_NOTIFY);
        add_dirty(taskbar_rect());
        return;
    }
    if (rect_contains(clock_rect(), mouse_x, mouse_y)) {
        gui_launch_with("einstellungen", "uhrzeit");
        return;
    }
    window_t *w = window_button_at(mouse_x, mouse_y);
    if (w && w == focused_window())
        minimize_window(w, false);      /* liegt schon vorn: weglegen */
    else if (w)
        raise_window(w);
}

/* Menüs, die offen sind, bekommen den Klick zuerst; true: Er ist damit erledigt. */
static bool click_in_menus(void)
{
    if (popup.open) {
        if (rect_contains(popup.rect, mouse_x, mouse_y)) {
            popup_activate(popup_row_at(mouse_x, mouse_y));
            return true;
        }
        popup_close();                  /* daneben: Menü zu, der Klick gilt trotzdem */
    }
    if (menu_open) {
        /* Ein Klick wählt aus dem Menü - oder schließt es, wenn er daneben geht. */
        bool on_start = rect_contains(start_rect(), mouse_x, mouse_y);
        bool inside = rect_contains(menu_rect(), mouse_x, mouse_y) &&
                      mouse_y >= menu_row_rect(0).y - MENU_HEADER;
        int row = menu_row_at(mouse_x, mouse_y);
        if (inside && row < 0)
            return true;                /* Kopf oder Trennlinie */
        menu_activate(row);
        if (inside || on_start)
            return true;
    }
    return false;
}

/* Der wievielte Klick kurz hintereinander an derselben Stelle ist das? (1 oder 2) */
static void count_click(void)
{
    uint64_t now = time_ms();
    int dx = mouse_x - click_x, dy = mouse_y - click_y;
    bool again = click_time && now - click_time < (uint64_t)setting(SET_DOUBLE_CLICK) && dx * dx + dy * dy <= 25;
    click_count = again ? click_count % 2 + 1 : 1;
    click_run = again ? click_run + 1 : 1;
    click_time = now;
    click_x = mouse_x;
    click_y = mouse_y;
}

static void mouse_pressed(void)
{
    late_win = NULL;
    count_click();
    if (click_in_menus()) {
        click_time = 0;                 /* gehört zu keinem Doppelklick */
        return;
    }
    if (rect_contains(taskbar_rect(), mouse_x, mouse_y)) {
        taskbar_click();
        return;
    }
    window_t *w = window_at(mouse_x, mouse_y);
    if (!w) {
        int i = shortcut_at(mouse_x, mouse_y);
        desktop_focus();
        desktop_select(i);
        if (click_count == 2)
            desktop_open(i);
        return;
    }
    raise_window(w);

    int edges = edges_at(w, mouse_x, mouse_y);
    if (edges) {                        /* Kante oder Ecke: Größe ziehen */
        resize_win = w;
        resize_edges = edges;
        resize_start = rect_make(w->x, w->y, w->surface->width, w->surface->height);
        resize_now = resize_start;
        resize_mouse_x = mouse_x;
        resize_mouse_y = mouse_y;
        add_dirty_outline(outline_rect());
    } else if ((pressed_caption = caption_at(w, mouse_x, mouse_y)) != CAPTION_NONE) {
        hover_win = w;                  /* es zählt erst das Loslassen auf dem Knopf */
        hover_caption = pressed_caption;
        add_dirty(title_rect(w));
    } else if (rect_contains(client_rect(w), mouse_x, mouse_y)) {
        capture_win = w;
        send_mouse(w, EV_MOUSE_DOWN);
    } else if (click_count == 2 && w->resizable) {
        toggle_maximize(w);             /* Doppelklick auf die Titelleiste */
    } else {
        drag_win = w;                   /* Titelleiste: verschieben */
        drag_dx = mouse_x - w->x;
        drag_dy = mouse_y - w->y;
        drag_moved = false;
        drag_target = PLACE_FREE;
        drag_restore = w->place == PLACE_FREE
                           ? rect_make(w->x, w->y, w->surface->width, w->surface->height)
                           : w->restore;
    }
}

static void right_pressed(void)
{
    if (drag_win || resize_win || capture_win || carried)
        return;
    popup_close();
    menu_set_open(false);
    if (rect_contains(taskbar_rect(), mouse_x, mouse_y)) {
        window_t *w = window_button_at(mouse_x, mouse_y);
        if (w)
            show_window_menu(w);
        else if (rect_contains(volume_rect(), mouse_x, mouse_y))
            gui_launch_with("einstellungen", "ton");
        return;
    }
    window_t *w = window_at(mouse_x, mouse_y);
    if (!w) {
        desktop_focus();
        desktop_select(shortcut_at(mouse_x, mouse_y));
        show_desktop_menu();
        return;
    }
    raise_window(w);
    if (rect_contains(client_rect(w), mouse_x, mouse_y))
        send_mouse(w, EV_CONTEXT);
    else if (rect_contains(title_rect(w), mouse_x, mouse_y))
        show_window_menu(w);
}

static int clamp(int value, int low, int high)
{
    return value > high ? (high < low ? low : high) : value < low ? low : value;
}

static void drag_resize(void)
{
    window_t *w = resize_win;
    const rect_t s = resize_start;
    int dx = mouse_x - resize_mouse_x, dy = mouse_y - resize_mouse_y;
    rect_t r = s;

    /* Die gegenüberliegende Kante bleibt stehen; hinaus über den Bildschirm geht es nicht. */
    if (resize_edges & EDGE_R)
        r.w = clamp(s.w + dx, w->min_width, screen.width - s.x - 2 * BORDER);
    if (resize_edges & EDGE_L) {
        r.w = clamp(s.w - dx, w->min_width, s.x > 0 ? s.x + s.w : s.w);
        r.x = s.x + s.w - r.w;
    }
    if (resize_edges & EDGE_B)
        r.h = clamp(s.h + dy, w->min_height,
                    screen.height - TASKBAR_H - s.y - TITLE_H - 2 * BORDER);
    if (resize_edges & EDGE_T) {
        r.h = clamp(s.h - dy, w->min_height, s.y + s.h);
        r.y = s.y + s.h - r.h;
    }
    add_dirty_outline(outline_rect());
    resize_now = r;
    add_dirty_outline(outline_rect());
}

static void drag_move(void)
{
    window_t *w = drag_win;
    if (!drag_moved) {
        int dx = mouse_x - w->x - drag_dx, dy = mouse_y - w->y - drag_dy;
        if (dx > -DRAG_START && dx < DRAG_START && dy > -DRAG_START && dy < DRAG_START)
            return;
        drag_moved = true;
        if (w->place != PLACE_FREE) {
            /* Losreißen: Es bekommt seine alte Größe und bleibt unter dem Zeiger. */
            drag_dx = drag_dx * w->restore.w / w->surface->width;
            w->place = PLACE_FREE;
            request_size(w, mouse_x - drag_dx, mouse_y - drag_dy, w->restore.w, w->restore.h);
        }
    }
    int max_y = screen.height - TASKBAR_H - TITLE_H;
    move_window(w, mouse_x - drag_dx, clamp(mouse_y - drag_dy, 0, max_y));

    place_t target = !w->resizable ? PLACE_FREE
                     : mouse_y <= 1 ? PLACE_MAXIMIZED
                     : mouse_x <= 1 ? PLACE_LEFT
                     : mouse_x >= screen.width - 2 ? PLACE_RIGHT : PLACE_FREE;
    if (target != drag_target) {
        add_dirty(place_area(drag_target));
        add_dirty(place_area(target));
        drag_target = target;
    }
}

static void mouse_released(void)
{
    if (carried)
        carry_drop(mouse_x, mouse_y, keyboard_modifiers());
    if (capture_win) {
        send_mouse(capture_win, EV_MOUSE_UP);
        late_win = capture_win;
        late_x = mouse_x;
        late_y = mouse_y;
        late_mods = keyboard_modifiers();
    }
    capture_win = NULL;

    if (drag_win) {
        window_t *w = drag_win;
        place_t target = drag_target;
        drag_win = NULL;
        drag_target = PLACE_FREE;
        if (target != PLACE_FREE) {
            add_dirty(place_area(target));
            place_window(w, target);
            w->restore = drag_restore;  /* zurück geht es dorthin, wo das Ziehen begann */
        }
    }
    if (resize_win) {                   /* losgelassen: die Anwendung um die Größe bitten */
        window_t *w = resize_win;
        add_dirty_outline(outline_rect());
        resize_win = NULL;
        if (resize_now.w != w->surface->width || resize_now.h != w->surface->height) {
            w->place = PLACE_FREE;
            request_size(w, resize_now.x, resize_now.y, resize_now.w, resize_now.h);
        }
    }
    if (pressed_caption != CAPTION_NONE) {
        int which = pressed_caption;
        pressed_caption = CAPTION_NONE;
        if (hover_win && hover_caption == which &&
            rect_contains(caption_rect(hover_win, which), mouse_x, mouse_y))
            caption_command(hover_win, which);
    }
}

static void handle_mouse(int dx, int dy, int buttons)
{
    int old_buttons = mouse_buttons;
    rect_t old_cursor = cursor_rect();

    mouse_x = clamp(mouse_x + dx, 0, screen.width - 1);
    mouse_y = clamp(mouse_y + dy, 0, screen.height - 1);
    mouse_buttons = buttons;

    if (dx || dy) {
        add_dirty(old_cursor);
        add_dirty(cursor_rect());
        if (menu_open && rect_contains(menu_rect(), mouse_x, mouse_y))
            menu_select(menu_row_at(mouse_x, mouse_y));
        if (popup.open && rect_contains(popup.rect, mouse_x, mouse_y))
            popup_select(popup_row_at(mouse_x, mouse_y));

        if (resize_win) {
            drag_resize();
        } else if (drag_win) {
            drag_move();
        } else if (carried) {
            carry_move(mouse_x, mouse_y, keyboard_modifiers());
        } else if (capture_win) {
            send_mouse(capture_win, EV_MOUSE_MOVE);
        } else {
            /* der bloße Zeiger: Das oberste Fenster darunter erfährt davon, wenn es das wünscht */
            window_t *w = shell_at(mouse_x, mouse_y) || menu_open || popup.open
                              ? NULL : window_at(mouse_x, mouse_y);
            if (w && (!w->track_pointer || !rect_contains(client_rect(w), mouse_x, mouse_y)))
                w = NULL;
            if (pointer_win && pointer_win != w) {
                /* ein letztes Mal: Der Zeiger ist jetzt außerhalb (auch wenn ein anderes Fenster darüber liegt) */
                event_t left = { .type = EV_MOUSE_MOVE, .x = -1, .y = -1, .buttons = mouse_buttons };
                post_event(pointer_win, &left);
            }
            pointer_win = w;
            if (w)
                send_mouse(w, EV_MOUSE_MOVE);
        }
    }

    bool was_down = old_buttons & MOUSE_LEFT;
    bool is_down = buttons & MOUSE_LEFT;
    if (is_down && !was_down)
        mouse_pressed();
    else if (!is_down && was_down)
        mouse_released();
    if ((buttons & MOUSE_RIGHT) && !(old_buttons & MOUSE_RIGHT))
        right_pressed();
    update_hover();
}

/* Das eingestellte Tempo; Bruchteile eines Pixels gehen nicht verloren. */
static int at_speed(int delta, int *rest)
{
    static const int percent[] = { 25, 40, 60, 80, 100, 130, 170, 230, 300 };
    int total = delta * percent[setting(SET_MOUSE_SPEED) - 1] + *rest;
    *rest = total % 100;
    return total / 100;
}

/* Vertauschte Maustasten - umgestellt wird nie, während eine gedrückt ist. */
static int user_buttons(int pressed)
{
    static int before;
    static bool swapped;
    if (!before)
        swapped = setting(SET_MOUSE_SWAP);
    before = pressed;
    if (!swapped)
        return pressed;
    return (pressed & ~(MOUSE_LEFT | MOUSE_RIGHT)) | (pressed & MOUSE_LEFT ? MOUSE_RIGHT : 0) |
           (pressed & MOUSE_RIGHT ? MOUSE_LEFT : 0);
}

/* --- Tastatur --- */

static void desktop_key(int key)
{
    int rows = shortcut_rows(), i = desktop_selected;
    if (key == '\n')
        desktop_open(i);
    else if (key == 27)
        desktop_select(-1);
    else if (key >= KEY_UP && key <= KEY_RIGHT && i < 0)
        desktop_select(0);
    else if (key == KEY_UP && i > 0)
        desktop_select(i - 1);
    else if (key == KEY_DOWN && i < SHORTCUT_COUNT - 1)
        desktop_select(i + 1);
    else if (key == KEY_LEFT && i >= rows)
        desktop_select(i - rows);
    else if (key == KEY_RIGHT && i + rows < SHORTCUT_COUNT)
        desktop_select(i + rows);
}

/* Kürzel mit der Windows-Taste */
static void super_key(int key)
{
    window_t *w = focused_window();
    if (key == 'd' || key == 'D')
        show_desktop();
    else if (key == 'e' || key == 'E')
        gui_launch("dateien");
    else if (key == 'i' || key == 'I')
        gui_launch("einstellungen");
    else if (w && key == KEY_UP)
        place_window(w, PLACE_MAXIMIZED);
    else if (w && key == KEY_DOWN && w->place != PLACE_FREE)
        place_window(w, PLACE_FREE);
    else if (w && key == KEY_DOWN)
        minimize_window(w, false);
    else if (w && key == KEY_LEFT)
        place_window(w, w->place == PLACE_RIGHT ? PLACE_FREE : PLACE_LEFT);
    else if (w && key == KEY_RIGHT)
        place_window(w, w->place == PLACE_LEFT ? PLACE_FREE : PLACE_RIGHT);
}

static void handle_key(int key, int mods)
{
    if (carried) {
        /* Mit etwas am Zeiger geht nur: abbrechen, Fenster wechseln, alle aus dem Weg. */
        if (key == 27)
            carry_end();
        if (!((mods & MOD_ALT) && key == '\t') &&
            !((mods & MOD_SUPER) && (key == 'd' || key == 'D')))
            return;
    }
    if (popup.open) {
        if (key == KEY_DOWN || key == KEY_UP)
            popup_step(key == KEY_DOWN ? 1 : -1);
        else if (key == '\n' && popup.selected >= 0)
            popup_activate(popup.selected);
        else
            popup_close();
        if (key != KEY_SUPER)
            return;
    }

    /* Startmenü: Windows-Taste oder Strg+Esc; darin Pfeile, Enter, Esc */
    if (key == KEY_SUPER || ((mods & MOD_CTRL) && key == 27)) {
        menu_set_open(!menu_open);
        if (menu_open)
            menu_select(0);
        return;
    }
    if (menu_open) {
        int rows = menu_rows();
        if (key == KEY_DOWN)
            menu_select(menu_selected < 0 ? 0 : (menu_selected + 1) % rows);
        else if (key == KEY_UP)
            menu_select(menu_selected <= 0 ? rows - 1 : menu_selected - 1);
        else if (key == '\n' && menu_selected >= 0)
            menu_activate(menu_selected);
        else if (key == 27 || key < KEY_UP)
            menu_set_open(false);
        if (key < KEY_F1 || key > KEY_F12)
            return;
        menu_set_open(false);           /* Funktionstasten starten wie immer */
    }

    /* Tastenkürzel der Oberfläche */
    window_t *focused = focused_window();
    if (mods & MOD_SUPER) {
        super_key(key);
        return;
    }
    if ((mods & MOD_ALT) && key == '\t') {
        /* vom Desktop zurück zum vordersten, sonst das hinterste Fenster nach vorn */
        window_t *top = top_window();
        if (window_count)
            raise_window(!focused && top ? top : zorder[0]);
        return;
    }
    if ((mods & MOD_ALT) && key == KEY_F1 + 3) {
        if (focused)
            ask_to_close(focused);
        return;
    }
    if ((mods & MOD_ALT) && key == KEY_F1 + 9) {        /* Alt+F10: maximieren und zurück */
        if (focused)
            toggle_maximize(focused);
        return;
    }
    if (!mods && key >= KEY_F1 && key < KEY_F1 + LAUNCHER_COUNT &&
        !(focused && (focused->own_keys & (1u << (key - KEY_F1))))) {
        gui_launch(launchers[key - KEY_F1].app);
        return;
    }

    if (focused) {
        event_t ev = { .type = EV_KEY, .key = key, .mods = mods };
        post_event(focused, &ev);
    } else {
        desktop_key(key);
    }
}

static void update_clock(void)
{
    char text[sizeof(clock_text)], date[sizeof(date_text)];
    datetime_t now;
    time_now(&now);
    ksnprintf(text, sizeof(text), "%02u:%02u", now.hour, now.minute);
    ksnprintf(date, sizeof(date), "%02u.%02u.%u", now.day, now.month, now.year);
    if (strcmp(text, clock_text) != 0 || strcmp(date, date_text) != 0) {
        strlcpy(clock_text, text, sizeof(clock_text));
        strlcpy(date_text, date, sizeof(date_text));
        add_dirty(clock_rect());
    }
}

static bool pop_raw(raw_event_t *out)
{
    uint64_t flags = irq_save();
    bool have = raw_head != raw_tail;
    if (have) {
        *out = raw[raw_tail];
        raw_tail = (raw_tail + 1) % RAW_QUEUE;
    }
    irq_restore(flags);
    return have;
}

/* Das Mausrad gilt dem Fenster unter dem Zeiger. */
static void handle_wheel(int steps)
{
    window_t *w = shell_at(mouse_x, mouse_y) ? NULL : window_at(mouse_x, mouse_y);
    if (!w || steps == 0 || popup.open || menu_open)
        return;
    event_t ev = { .type = EV_SCROLL, .x = mouse_x, .y = steps, .buttons = mouse_buttons };
    post_event(w, &ev);
}

/* Kam seit dem Start irgendeine Eingabe an? (für die Diagnose) */
static volatile bool input_seen;

static void gui_task(void *arg)
{
    (void)arg;
    add_dirty(rect_make(0, 0, screen.width, screen.height));

    /*
     * Ohne Tastatur und Maus lässt sich nichts bedienen. Ist nach einer
     * Weile kein Eingabegerät da, zeigt ein Fenster von selbst, was die
     * Treiber gemeldet haben.
     */
    uint64_t diagnose_at = time_ms() + 15000;

    for (;;) {
        if (diagnose_at && time_ms() >= diagnose_at) {
            diagnose_at = 0;
            if (!input_seen && usb_input_devices() == 0)
                gui_launch_with("diagnose", "auto");
        }

        raw_event_t ev;
        while (pop_raw(&ev)) {
            if (ev.type == RAW_KEY) {
                handle_key(ev.a, ev.b);
            } else if (ev.type == RAW_MOUSE) {
                static int rest_x, rest_y;
                handle_mouse(at_speed(ev.a, &rest_x), at_speed(ev.b, &rest_y),
                             user_buttons(ev.c));
            } else if (ev.type == RAW_POINTER) {
                /* feste Position: als Bewegung vom jetzigen Ort dorthin */
                int x = (int)((int64_t)ev.a * (screen.width - 1) / 65535);
                int y = (int)((int64_t)ev.b * (screen.height - 1) / 65535);
                handle_mouse(x - mouse_x, y - mouse_y, user_buttons(ev.c));
            } else {
                handle_wheel(ev.a);
            }
        }
        update_carry();
        collect_closed_windows();
        free_retired();
        update_clock();
        update_trash_icon();
        take_picture();

        /* Geänderte Bereiche übernehmen und neu zeichnen */
        rect_t todo[MAX_DIRTY];
        uint64_t flags = irq_save();
        int n = dirty_count;
        memcpy(todo, dirty, sizeof(todo));
        dirty_count = 0;
        irq_restore(flags);
        for (int i = 0; i < n; i++)
            compose(todo[i]);

        /* Schlafen, bis wieder etwas passiert (spätestens für die Uhr) */
        flags = irq_save();
        if (raw_head == raw_tail && dirty_count == 0)
            task_block(carried ? 50 : 200);
        irq_restore(flags);
    }
}

/* --- Schnittstelle für Treiber ------------------------------------------------------ */

static void push_raw(raw_event_t ev)
{
    if (!running)
        return;
    uint64_t flags = irq_save();

    /* Mausbewegungen ohne Tastenwechsel aufsummieren */
    unsigned last = (raw_head + RAW_QUEUE - 1) % RAW_QUEUE;
    if (ev.type == RAW_MOUSE && raw_head != raw_tail &&
        raw[last].type == RAW_MOUSE && raw[last].c == ev.c) {
        raw[last].a += ev.a;
        raw[last].b += ev.b;
    } else {
        unsigned next = (raw_head + 1) % RAW_QUEUE;
        if (next != raw_tail) {
            raw[raw_head] = ev;
            raw_head = next;
        }
    }
    irq_restore(flags);
    wake_gui();
}

void gui_post_key(int key, int mods)
{
    input_seen = true;
    push_raw((raw_event_t){ RAW_KEY, key, mods, 0 });
}

void gui_post_mouse(int dx, int dy, int buttons)
{
    input_seen = true;
    push_raw((raw_event_t){ RAW_MOUSE, dx, dy, buttons });
}

void gui_post_pointer(int x, int y, int buttons)
{
    input_seen = true;
    push_raw((raw_event_t){ RAW_POINTER, x, y, buttons });
}

void gui_post_wheel(int steps)
{
    input_seen = true;
    push_raw((raw_event_t){ RAW_WHEEL, steps, 0, 0 });
}

/* --- Anwendungen starten ------------------------------------------------------------ */

bool gui_launch(const char *app)
{
    return gui_launch_with(app, NULL);
}

bool gui_launch_with(const char *app, const char *argument)
{
    static const struct {
        const char *name;
        const char *task_name;
        void (*entry)(void *);
    } apps[] = {
        { "terminal", "terminal", terminal_app },
        { "monitor", "monitor", monitor_app },
        { "malen", "malen", paint_app },
        { "info", "info", about_app },
        { "aus", "ausschalten", power_app },
        { "update", "update", update_app },
        { "claude", "claude", claude_app },
        { "editor", "editor", editor_app },
        { "transfer", "transfer", transfer_app },
        { "browser", "browser", browser_app },
        { "diagnose", "diagnose", diagnose_app },
        { "dateien", "explorer", explorer_app },
        { "bilder", "bilder", viewer_app },
        { "einstellungen", "einstellungen", settings_app },
    };

    if (!running)
        return false;
    for (unsigned i = 0; i < sizeof(apps) / sizeof(apps[0]); i++) {
        if (strcmp(apps[i].name, app) != 0)
            continue;
        /* Die Angabe wandert als eigene Kopie zur Anwendung, die sie freigibt. */
        char *copy = NULL;
        if (argument) {
            size_t size = strlen(argument) + 1;
            copy = kmalloc(size);
            if (!copy)
                return false;
            memcpy(copy, argument, size);
        }
        if (task_create(apps[i].task_name, apps[i].entry, copy,
                        serial_console()) >= 0)
            return true;
        kfree(copy);
        return false;
    }
    return false;
}

/* --- Start, Startprotokoll und Panic ------------------------------------------------- */

/* Farbe in die Bytefolge des Bildspeichers bringen (für direktes Zeichnen). */
static color_t native(color_t c)
{
    if (screen_bgr)
        return c;
    return ((c & 0xFF) << 16) | (c & 0xFF00) | ((c >> 16) & 0xFF);
}

static int log_x, log_y;

static void boot_screen_write(const char *text)
{
    uint32_t cp;
    while ((cp = utf8_next(&text)) != 0) {
        if (cp == '\n') {
            log_x = 0;
            log_y++;
            continue;
        }
        if (24 + log_x * FONT_W + FONT_W > screen.width ||
            72 + log_y * FONT_H + FONT_H > screen.height)
            continue;
        gfx_glyph(&screen, 24 + log_x * FONT_W, 72 + log_y * FONT_H, cp,
                  native(RGB(200, 206, 216)), false);
        log_x++;
    }
}

void gui_init(void)
{
    if (!boot_info.fb_base)
        return;

    uint64_t bytes = (uint64_t)boot_info.fb_stride * boot_info.fb_height * 4;
    vmm_map_framebuffer(boot_info.fb_base, bytes);
    surface_init(&screen, (uint32_t *)boot_info.fb_base, (int)boot_info.fb_width,
                 (int)boot_info.fb_height, (int)boot_info.fb_stride);
    screen_bgr = boot_info.fb_bgr;

    gfx_fill(&screen, 0, 0, screen.width, screen.height, native(RGB(14, 18, 28)));
    gfx_text_scaled(&screen, 24, 20, OS_NAME " " OS_VERSION,
                    native(RGB(110, 190, 230)), 2);
    klog_set_screen(boot_screen_write);
}

void gui_refresh_taskbar(void)
{
    if (running)
        add_dirty(taskbar_rect());
}

void gui_refresh_desktop(void)
{
    if (running)
        add_dirty(rect_make(0, 0, screen.width, screen.height));
}

void gui_set_picture(image_t *image)
{
    if (!running) {
        image_free(image);
        return;
    }
    uint64_t flags = irq_save();
    image_t *unused = next_picture;     /* das vorige wurde nicht einmal abgeholt */
    next_picture = image;
    picture_waiting = true;
    irq_restore(flags);
    image_free(unused);
    wake_gui();
}

bool gui_available(void)
{
    return screen.pixels != NULL;
}

void gui_screen_size(int *width, int *height)
{
    *width = screen.width;
    *height = screen.height;
}

void gui_start(void)
{
    if (!gui_available())
        return;

    uint32_t *pixels = kmalloc((size_t)screen.width * screen.height * 4);
    if (!pixels) {
        klog("Oberfläche: nicht genug Speicher für das Bild.\n");
        return;
    }
    surface_init(&back, pixels, screen.width, screen.height, screen.width);
    mouse_x = screen.width / 2;
    mouse_y = screen.height / 2;

    klog_set_screen(NULL);
    running = true;
    int pid = task_create("oberflaeche", gui_task, NULL, NULL);
    if (pid < 0) {
        running = false;
        return;
    }
    gui_pid = (uint32_t)pid;
}

void gui_panic_screen(const char *text)
{
    if (!gui_available())
        return;

    int lines = 1;
    for (const char *p = text; *p; p++)
        lines += *p == '\n';
    int w = screen.width < 720 ? screen.width : 720;
    int h = (lines + 5) * FONT_H + 24;

    gfx_reset_clip(&screen);
    gfx_fill(&screen, 0, 0, w, h, native(RGB(150, 24, 24)));
    gfx_frame(&screen, 0, 0, w, h, native(RGB(255, 255, 255)));
    gfx_text(&screen, 16, 12, "*** KERNEL PANIC ***", native(RGB(255, 255, 255)),
             true);

    int x = 16, y = 12 + 2 * FONT_H;
    uint32_t cp;
    while ((cp = utf8_next(&text)) != 0) {
        if (cp == '\n') {
            x = 16;
            y += FONT_H;
            continue;
        }
        gfx_glyph(&screen, x, y, cp, native(RGB(255, 255, 255)), false);
        x += FONT_W;
    }
    gfx_text(&screen, 16, y + 2 * FONT_H, "System angehalten.",
             native(RGB(255, 255, 255)), true);
}
