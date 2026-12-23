/*
 * Bildanzeige: zeigt eine der eigenen Dateien (PNG, JPEG, GIF), in das
 * Fenster eingepasst; mit den Pfeiltasten geht es durch alle Bilder.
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
    char name[FS_NAME_MAX];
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

/*
 * Sucht das Nachbarbild in der sortierten Reihenfolge (direction -1 oder 1,
 * am Ende geht es von vorn los) und zählt dabei die Bilder.
 */
static bool find_neighbor(viewer_t *v, int direction, char *out)
{
    const char *best = NULL, *wrap = NULL;
    v->count = 0;
    v->index = 1;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *f = fs_entry(i);
        if (!f || !file_is_picture(f->name))
            continue;
        v->count++;
        int order = file_name_compare(f->name, v->name) * direction;
        if (file_name_compare(f->name, v->name) < 0)
            v->index++;
        if (order > 0 && (!best || file_name_compare(f->name, best) * direction < 0))
            best = f->name;
        if (order < 0 && (!wrap || file_name_compare(f->name, wrap) * direction < 0))
            wrap = f->name;
    }
    if (!best)
        best = wrap;
    if (best && out)
        strlcpy(out, best, FS_NAME_MAX);
    return best != NULL;
}

static void load(viewer_t *v, const char *name)
{
    char *data;
    size_t size;
    const char *error = NULL;

    image_free(v->image);
    image_free(v->shown);
    v->image = v->shown = NULL;
    v->error[0] = '\0';
    if (name != v->name)
        strlcpy(v->name, name, sizeof(v->name));

    int err = fs_read(v->name, &data, &size);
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
        if (v->name[0])
            ksnprintf(text, sizeof(text), "Das Bild lässt sich nicht anzeigen: %s.", v->error);
        else
            strlcpy(text, "Bei den eigenen Dateien liegt noch kein Bild.", sizeof(text));
        ui_text(s, (v->width - ui_text_width(text, false)) / 2, area_h / 2 - 8, text, C_WARN, false);
        text[0] = '\0';
        if (v->name[0])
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

static void show(viewer_t *v, const char *name)
{
    load(v, name);
    window_set_title(v->window, v->name);
    draw(v);
}

static void step(viewer_t *v, int direction)
{
    char name[FS_NAME_MAX];
    if (find_neighbor(v, direction, name))
        show(v, name);
}

void viewer_app(void *arg)
{
    char *name = arg;
    char first[FS_NAME_MAX];
    viewer_t *v = kzalloc(sizeof(*v));
    if (!v) {
        kfree(name);
        return;
    }
    if (name && *name)
        load(v, name);
    else if (find_neighbor(v, 1, first))        /* ohne Angabe: das erste Bild */
        load(v, first);
    kfree(name);

    /* Das Fenster richtet sich nach dem ersten Bild, lässt aber Platz auf dem Schirm. */
    int screen_w, screen_h, w = MIN_W, h = MIN_H;
    gui_screen_size(&screen_w, &screen_h);
    if (v->image)
        fit(v->image, screen_w * 3 / 4, screen_h * 3 / 4 - BAR_H, &w, &h);
    v->width = w < MIN_W ? MIN_W : w;
    v->height = (h < MIN_H - BAR_H ? MIN_H - BAR_H : h) + BAR_H;

    v->window = window_create(v->name[0] ? v->name : "Bilder", v->width, v->height);
    if (v->window) {
        window_set_icon(v->window, ICON_PICTURE);
        window_set_resizable(v->window, MIN_W, MIN_H);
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
