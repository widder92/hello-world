/*
 * Grafische Oberfläche: Fenster, Ereignisse und der Compositor, der alles
 * zu einem Bild zusammensetzt.
 *
 * Jede Anwendung ist ein Task, der in die Fläche seines Fensters zeichnet,
 * geänderte Bereiche mit window_invalidate() meldet und mit
 * window_get_event() auf Eingaben wartet.
 */
#pragma once

#include "gfx.h"
#include "icons.h"
#include "image.h"

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    EV_NONE,
    EV_KEY,                             /* key = Zeichen oder KEY_*, mods (die auch bei der Maus) */
    EV_MOUSE_DOWN,                      /* x, y relativ zum Fensterinhalt */
    EV_MOUSE_UP,
    EV_MOUSE_MOVE,                      /* nur bei gedrückter Maustaste */
    EV_CLOSE,                           /* Schließen-Knopf angeklickt */
    EV_RESIZE,                          /* neue Größe gewünscht: x = Breite, y = Höhe */
    EV_SCROLL,                          /* Mausrad: y = Schritte, positiv = nach oben */
    EV_CONTEXT,                         /* rechte Maustaste: x, y wie bei EV_MOUSE_DOWN */
    EV_MENU,                            /* aus window_show_menu() gewählt: key = Nummer */
    /* Ziehen von Fenster zu Fenster, siehe unten */
    EV_DRAG,                            /* etwas wird über den Inhalt gezogen: x, y, mods */
    EV_DRAG_LEAVE,                      /* ... und ist wieder weg */
    EV_DROP,                            /* ... und wurde hier losgelassen: x, y, mods */
    EV_DELIVER,                         /* an die Quelle: bringe es selbst ans Ziel */
} event_type_t;

typedef struct {
    event_type_t type;
    int key, mods;
    int x, y, buttons;
    int clicks;                         /* EV_MOUSE_DOWN: 2 beim Doppelklick, sonst 1 */
    int run;                            /* EV_MOUSE_DOWN: der wievielte schnell nacheinander */
} event_t;

typedef struct window window_t;

/* --- Für den Kernel ----------------------------------------------------------- */

/* Bildschirm übernehmen; ab jetzt erscheinen klog()-Meldungen dort. */
void gui_init(void);
bool gui_available(void);

/* Den Oberflächen-Task starten (Desktop, Taskleiste, Fensterverwaltung). */
void gui_start(void);

void gui_screen_size(int *width, int *height);

/* Taskleiste neu zeichnen (z. B. wenn ein Update bereitliegt). */
void gui_refresh_taskbar(void);

/* Den Desktop neu zeichnen - der Farbverlauf ist ein anderer. */
void gui_refresh_desktop(void);
/*
 * Ein Bild in der Größe des Bildschirms als Hintergrund; es gehört danach der
 * Oberfläche. NULL: wieder der Farbverlauf aus den Einstellungen.
 */
void gui_set_picture(image_t *image);

/* Fehlermeldung direkt auf den Bildschirm - funktioniert auch ohne Tasks. */
void gui_panic_screen(const char *text);

/* --- Für Gerätetreiber --------------------------------------------------------- */

void gui_post_key(int key, int mods);
void gui_post_mouse(int dx, int dy, int buttons);
/* Zeigegerät mit festen Positionen: x und y jeweils 0..65535 über den ganzen Bildschirm */
void gui_post_pointer(int x, int y, int buttons);
/* Mausrad: positive Werte = vom Benutzer weg (Inhalt nach oben blättern) */
void gui_post_wheel(int steps);

/* --- Für Anwendungen ----------------------------------------------------------- */

/* Startet eine Anwendung: "terminal", "monitor", "malen", "info", "editor" ... */
bool gui_launch(const char *app);
/* Wie gui_launch(), reicht der Anwendung aber eine Angabe mit (z. B. einen Dateinamen). */
bool gui_launch_with(const char *app, const char *argument);

/* Neues Fenster mit einer Inhaltsfläche der angegebenen Größe (oder NULL). */
window_t *window_create(const char *title, int width, int height);
surface_t *window_surface(window_t *win);

/* Fenster vom Bildschirm nehmen. Die Fläche bleibt gültig, bis die letzte
 * Referenz mit window_unref() abgegeben ist. */
void window_close(window_t *win);
void window_unref(window_t *win);

/* Kurzform für den Normalfall: schließen und eigene Referenz abgeben. */
void window_destroy(window_t *win);

/*
 * Normalerweise verfällt die Referenz des Erzeugers, wenn dessen Task endet.
 * Nach window_keep() bleibt sie bestehen, bis jemand window_unref() aufruft.
 */
void window_keep(window_t *win);

/*
 * Größe ändern: Nach window_set_resizable() kann der Benutzer das Fenster an
 * den Kanten ziehen oder maximieren. Die Anwendung bekommt dann
 * EV_RESIZE und antwortet mit window_resize(): Das legt die neue Fläche an
 * (leer - der Inhalt ist neu zu zeichnen) und liefert sie, oder NULL, wenn es
 * nicht geht. Ohne diese Antwort bleibt alles beim Alten.
 */
/* (Dasselbe gilt für das Andocken an den Bildschirmrand.) */
void window_set_resizable(window_t *win, int min_width, int min_height);
surface_t *window_resize(window_t *win, int width, int height);

/*
 * Den Mauszeiger verfolgen: Danach bekommt das Fenster EV_MOUSE_MOVE auch,
 * wenn keine Taste gedrückt ist - solange der Zeiger über seinem Inhalt
 * steht, und ein letztes Mal, wenn er ihn verlässt (dann mit einer Lage
 * außerhalb). Ohne das kommen Bewegungen nur bei gedrückter Taste an.
 */
void window_track_pointer(window_t *win);

/* Beschriftung und Symbol in Titelleiste und Taskleiste */
void window_set_title(window_t *win, const char *title);
void window_set_icon(window_t *win, icon_t icon);

/*
 * Funktionstasten starten normalerweise Programme. Eine hier genannte
 * (KEY_F1 ...) bekommt stattdessen das Fenster, solange es vorn liegt.
 */
void window_own_key(window_t *win, int key);

/*
 * Öffnet ein Menü an der Stelle (x, y) des Inhalts, etwa nach EV_CONTEXT.
 * Wählt der Benutzer etwas, kommt EV_MENU mit der Nummer (id) des Eintrags;
 * schließt er das Menü, kommt nichts. label NULL ergibt eine Trennlinie.
 */
typedef struct {
    const char *label;
    const char *hint;                   /* Tastenkürzel am rechten Rand oder NULL */
    int id;
    bool disabled;
} menu_item_t;
#define MENU_ITEMS_MAX 14
void window_show_menu(window_t *win, int x, int y, const menu_item_t *items, int count);

/*
 * Dateien von einem Fenster ins andere ziehen
 *
 * Quelle: Bewegt sich der Zeiger mit gedrückter Taste auf etwas, das sich
 * ziehen lässt, ruft das Fenster window_start_drag() auf und vergisst die
 * gedrückte Taste. Alles Weitere macht die Oberfläche: Sie zeichnet, was am
 * Zeiger hängt, und Esc bricht ab.
 *
 * Ziel: Ein Fenster, das window_accept_drops() aufgerufen hat, bekommt
 * EV_DRAG, solange etwas über seinem Inhalt schwebt (auch das eigene), sieht
 * mit window_drag() nach, was es ist, und antwortet mit window_answer_drag(),
 * was beim Loslassen an dieser Stelle geschähe. Bei EV_DROP holt es das
 * Gezogene mit window_take_drop() ab und tut es - oder nichts, wenn es dort
 * nicht passt. Verlassen des Fensters und Abbruch meldet EV_DRAG_LEAVE.
 *
 * Kann nur die Quelle es ans Ziel bringen (DRAG_FOREIGN, oder losgelassen auf
 * dem Papierkorb des Desktops), bekommt sie EV_DELIVER und holt sich den
 * Auftrag mit window_take_delivery().
 */
typedef enum {
    DRAG_FILES,                         /* eigene Dateien und Ordner: Pfade */
    DRAG_TRASH,                         /* aus dem Papierkorb: Namen dort */
    DRAG_FOREIGN,                       /* von anderswo, etwa einem Server: nur Namen */
} drag_kind_t;

typedef struct {
    drag_kind_t kind;
    int count;                          /* so viele sind es */
    icon_t icon;
    int source;                         /* für gui.c: Nummer des Fensters, Zahl der Besitzer */
    int refs;
    bool to_trash;                      /* Auftrag an die Quelle: in den Papierkorb ... */
    char *folder;                       /* ... oder in diesen eigenen Ordner */
    char paths[];                       /* hinter jedem ein '\n', siehe fs_next_path() */
} drag_t;

/* false: Dafür reicht der Speicher nicht. */
bool window_start_drag(window_t *win, drag_kind_t kind, const char *paths, icon_t icon);
void window_accept_drops(window_t *win);
/* Was gerade über dem Fenster schwebt, oder NULL; danach drag_release(). */
drag_t *window_drag(window_t *win);
/* what: etwa "Verschieben nach: Fotos"; NULL: An dieser Stelle geht nichts. */
void window_answer_drag(window_t *win, const char *what);
/* Zu EV_DROP und EV_DELIVER; NULL: schon abgeholt. Danach drag_release(). */
drag_t *window_take_drop(window_t *win);
drag_t *window_take_delivery(window_t *win);
/* Bittet die Quelle, es in diesen Ordner zu bringen; false: Es gibt sie nicht mehr. */
bool drag_deliver(drag_t *drag, const char *folder);
void drag_release(drag_t *drag);

/* Meldet einen geänderten Bereich des Inhalts (Koordinaten im Fenster). */
void window_invalidate(window_t *win, int x, int y, int w, int h);

/*
 * Wartet auf das nächste Ereignis. Liefert false, wenn bis zum Ablauf der
 * Frist nichts passiert ist (timeout_ms 0 = unbegrenzt warten).
 */
bool window_get_event(window_t *win, event_t *ev, uint32_t timeout_ms);

/* Zeichnet einen Knopf mit zentrierter Beschriftung. */
void ui_button(surface_t *s, rect_t r, const char *label, bool highlighted);
