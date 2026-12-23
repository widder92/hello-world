/*
 * Bildanzeige: zeigt eine der eigenen Dateien (PNG, JPEG, GIF), in das
 * Fenster eingepasst; mit den Pfeiltasten geht es durch alle Bilder, die im
 * selben Ordner liegen. Auch ein Bild, das auf das Fenster gezogen wird,
 * erscheint darin.
 */
#include "apps.h"
#include "console.h"
#include "filetype.h"
#include "font.h"
#include "fs.h"
#include "gui.h"
#include "image.h"
#include "input.h"
#include "memory.h"
#include "settings.h"
#include "string.h"

#define BAR_H        40
#define MIN_W        420
#define MIN_H        260
#define C_BACKGROUND RGB(26, 30, 38)
#define C_BAR        RGB(44, 52, 70)
#define C_TEXT       RGB(228, 232, 240)
#define C_WARN       RGB(255, 214, 102)

typedef struct {
    window_t *window;
    int width, height;
    char path[FS_PATH_MAX];
    image_t *image;                     /* in voller Größe */
    image_t *shown;                     /* auf das Fenster verkleinert */
    char error[80];
    int index, count;                   /* das wievielte Bild von wie vielen */
} viewer_t;

static rect_t back_rect(const viewer_t *v)
{
    return rect_make(8, v->height - BAR_H + 6, 76, BAR_H - 12);
}

static rect_t next_rect(const viewer_t *v)
{
    return rect_make(v->width - 8 - 76, v->height - BAR_H + 6, 76, BAR_H - 12);
}

enum { CMD_WALLPAPER = 1, CMD_FILES };

/*
 * Sucht im selben Ordner das Nachbarbild in der sortierten Reihenfolge
 * (direction -1 oder 1, am Ende geht es von vorn los) und zählt dabei die
 * Bilder.
 */
static bool find_neighbor(viewer_t *v, int direction, char *out)
{
    char folder[FS_PATH_MAX];
    const char *best = NULL, *wrap = NULL, *own = fs_base_name(v->path);
    fs_parent(v->path, folder);
    v->count = 0;
    v->index = 1;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *f = fs_entry(i);
        const char *name = f && !f->folder ? fs_child(f, folder) : NULL;
        if (!name || !file_is_picture(name))
            continue;
        v->count++;
        int order = file_name_compare(name, own) * direction;
        if (file_name_compare(name, own) < 0)
            v->index++;
        if (order > 0 && (!best || file_name_compare(name, best) * direction < 0))
            best = name;
        if (order < 0 && (!wrap || file_name_compare(name, wrap) * direction < 0))
            wrap = name;
    }
    if (!best)
        best = wrap;
    return best && (!out || fs_join(folder, best, out));
}

/* Das erste Bild, das es überhaupt gibt - am liebsten eines auf der obersten Ebene */
static bool find_any(viewer_t *v, char *out)
{
    if (find_neighbor(v, 1, out))
        return true;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *f = fs_entry(i);
        if (f && !f->folder && file_is_picture(f->path)) {
            strlcpy(out, f->path, FS_PATH_MAX);
            return true;
        }
    }
    return false;
}

static void load(viewer_t *v, const char *path)
{
    char *data;
    size_t size;
    const char *error = NULL;

    image_free(v->image);
    image_free(v->shown);
    v->image = v->shown = NULL;
    v->error[0] = '\0';
    if (path != v->path)
        strlcpy(v->path, path, sizeof(v->path));

    int err = fs_read(v->path, &data, &size);
    if (err != FS_OK) {
        strlcpy(v->error, fs_error_text(err), sizeof(v->error));
    } else {
        v->image = image_decode((const uint8_t *)data, size, &error);
        if (!v->image)
            strlcpy(v->error, error ? error : "unbekanntes Format", sizeof(v->error));
        kfree(data);
    }
    find_neighbor(v, 1, NULL);
}

/* Größe, in der das Bild in eine Fläche passt; vergrößert wird nicht. */
static void fit(const image_t *image, int max_w, int max_h, int *w, int *h)
{
    *w = image->width;
    *h = image->height;
    if (*w > max_w) {
        *h = (int)((int64_t)image->height * max_w / image->width);
        *w = max_w;
    }
    if (*h > max_h) {
        *w = (int)((int64_t)image->width * max_h / image->height);
        *h = max_h;
    }
    *w = *w < 1 ? 1 : *w;
    *h = *h < 1 ? 1 : *h;
}

static void draw(viewer_t *v)
{
    surface_t *s = window_surface(v->window);
    int area_h = v->height - BAR_H;
    char text[160];

    gfx_fill(s, 0, 0, v->width, area_h, C_BACKGROUND);
    if (v->image) {
        int w, h;
        fit(v->image, v->width, area_h, &w, &h);
        if (!v->shown || v->shown->width != w || v->shown->height != h) {
            image_free(v->shown);
            v->shown = image_scale(v->image, w, h, RGB(255, 255, 255));
        }
        if (v->shown) {
            surface_t picture;
            surface_init(&picture, v->shown->pixels, w, h, w);
            gfx_blit(s, (v->width - w) / 2, (area_h - h) / 2, &picture);
        } else {
            ui_text(s, 20, 20, "Nicht genug Speicher für dieses Bild.", C_WARN, false);
        }
        ksnprintf(text, sizeof(text), "%d x %d Pixel   -   Bild %d von %d", v->image->width,
                  v->image->height, v->index, v->count);
    } else {
        if (v->path[0])
            ksnprintf(text, sizeof(text), "Das Bild lässt sich nicht anzeigen: %s.", v->error);
        else
            strlcpy(text, "Bei den eigenen Dateien liegt noch kein Bild.", sizeof(text));
        ui_text(s, (v->width - ui_text_width(text, false)) / 2, area_h / 2 - 8, text, C_WARN, false);
        text[0] = '\0';
        if (v->path[0])
            ksnprintf(text, sizeof(text), "Bild %d von %d", v->index, v->count);
    }

    gfx_fill(s, 0, area_h, v->width, BAR_H, C_BAR);
    ui_text(s, (v->width - ui_text_width(text, false)) / 2, area_h + 12, text, C_TEXT, false);
    if (v->count > 1) {
        ui_button(s, back_rect(v), "Zurück", false);
        ui_button(s, next_rect(v), "Weiter", false);
    }
    window_invalidate(v->window, 0, 0, v->width, v->height);
}

static void show(viewer_t *v, const char *path)
{
    load(v, path);
    window_set_title(v->window, fs_base_name(v->path));
    draw(v);
}

static void step(viewer_t *v, int direction)
{
    char path[FS_PATH_MAX];
    if (find_neighbor(v, direction, path))
        show(v, path);
}

static void command(viewer_t *v, int id)
{
    char place[FS_PATH_MAX + 8] = "ordner:";
    if (id == CMD_WALLPAPER) {
        settings_use_picture(v->path);
    } else if (id == CMD_FILES) {
        fs_parent(v->path, place + 7);
        gui_launch_with("dateien", place);
    }
}

/* Etwas wird über das Fenster gezogen (EV_DRAG) oder darauf losgelassen (EV_DROP). */
static void drag_files(viewer_t *v, event_type_t type)
{
    char path[FS_PATH_MAX];
    drag_t *d = type == EV_DRAG ? window_drag(v->window) : window_take_drop(v->window);
    const char *paths = d ? d->paths : "";
    const bool good = d && d->kind == DRAG_FILES && d->count == 1 && fs_next_path(&paths, path) &&
                      !fs_is_folder(path) && file_is_picture(path);
    if (type == EV_DRAG)
        window_answer_drag(v->window, good ? "Hier anzeigen" : NULL);
    else if (good)
        show(v, path);
    drag_release(d);
}

void viewer_app(void *arg)
{
    char *path = arg;
    char first[FS_PATH_MAX];
    viewer_t *v = kzalloc(sizeof(*v));
    if (!v) {
        kfree(path);
        return;
    }
    if (path && *path)
        load(v, path);
    else if (find_any(v, first))        /* ohne Angabe: das erste Bild */
        load(v, first);
    kfree(path);

    /* Das Fenster richtet sich nach dem ersten Bild, lässt aber Platz auf dem Schirm. */
    int screen_w, screen_h, w = MIN_W, h = MIN_H;
    gui_screen_size(&screen_w, &screen_h);
    if (v->image)
        fit(v->image, screen_w * 3 / 4, screen_h * 3 / 4 - BAR_H, &w, &h);
    v->width = w < MIN_W ? MIN_W : w;
    v->height = (h < MIN_H - BAR_H ? MIN_H - BAR_H : h) + BAR_H;

    v->window = window_create(v->path[0] ? fs_base_name(v->path) : "Bilder", v->width, v->height);
    if (v->window) {
        window_set_icon(v->window, ICON_PICTURE);
        window_set_resizable(v->window, MIN_W, MIN_H);
        window_accept_drops(v->window);
        draw(v);
    }
    while (v->window) {
        event_t ev;
        window_get_event(v->window, &ev, 0);
        if (ev.type == EV_CLOSE || (ev.type == EV_KEY && ev.key == 27))
            break;
        if (ev.type == EV_RESIZE && window_resize(v->window, ev.x, ev.y)) {
            v->width = ev.x;
            v->height = ev.y;
            draw(v);
        } else if (ev.type == EV_KEY && (ev.key == KEY_RIGHT || ev.key == ' ')) {
            step(v, 1);
        } else if (ev.type == EV_KEY && ev.key == KEY_LEFT) {
            step(v, -1);
        } else if (ev.type == EV_SCROLL && ev.y) {
            step(v, ev.y > 0 ? -1 : 1);
        } else if (ev.type == EV_CONTEXT && v->path[0]) {
            const menu_item_t items[] = {
                { "Als Hintergrund verwenden", NULL, CMD_WALLPAPER, !v->image },
                { "Ordner anzeigen", NULL, CMD_FILES, false },
            };
            window_show_menu(v->window, ev.x, ev.y, items, 2);
        } else if (ev.type == EV_MENU) {
            command(v, ev.key);
        } else if (ev.type == EV_DRAG || ev.type == EV_DROP) {
            drag_files(v, ev.type);
        } else if (ev.type == EV_MOUSE_DOWN && rect_contains(back_rect(v), ev.x, ev.y)) {
            step(v, -1);
        } else if (ev.type == EV_MOUSE_DOWN && rect_contains(next_rect(v), ev.x, ev.y)) {
            step(v, 1);
        }
    }
    if (v->window)
        window_destroy(v->window);
    image_free(v->image);
    image_free(v->shown);
    kfree(v);
}
