#include "icons.h"
#include "cpu.h"
#include "memory.h"

/*
 * Jedes Symbol ist auf einem Feld von 64 x 64 Einheiten entworfen, als Stapel
 * von Formen, die letzte liegt oben. Gezeichnet wird mit 4 x 4 Proben je
 * Pixel - das glättet die Kanten.
 */
enum { END, BOX, OVAL, POLY };

typedef struct {
    uint8_t kind;
    uint8_t count;                      /* POLY: Zahl der Ecken */
    color_t top, bottom;                /* Farbverlauf von oben nach unten */
    /*
     * BOX:  x, y, Breite, Höhe, Eckenradius
     * OVAL: Mitte x, y, Radius waagerecht, senkrecht, Strichstärke (0 = gefüllt)
     * POLY: x, y je Ecke
     */
    uint8_t v[14];
} shape_t;

#define MAX_SHAPES 12

#define WHITE RGB(255, 255, 255)
#define PAGE_SHAPES \
    { POLY, 5, RGB(150, 164, 190), RGB(136, 150, 178), { 10, 2, 39, 2, 54, 17, 54, 62, 10, 62 } }, \
    { POLY, 5, WHITE, RGB(232, 237, 246), { 12, 4, 38, 4, 52, 18, 52, 60, 12, 60 } }, \
    { POLY, 3, RGB(186, 198, 218), RGB(160, 174, 198), { 38, 4, 52, 18, 38, 18 } }

static const shape_t icons[ICON_COUNT][MAX_SHAPES] = {
    [ICON_APP] = {
        { BOX, 0, RGB(70, 130, 220), RGB(44, 92, 176), { 4, 8, 56, 48, 5 } },
        { BOX, 0, WHITE, RGB(228, 234, 244), { 8, 20, 48, 32, 2 } },
        { OVAL, 0, WHITE, WHITE, { 12, 14, 2, 2, 0 } },
        { OVAL, 0, WHITE, WHITE, { 19, 14, 2, 2, 0 } },
    },
    [ICON_FOLDER] = {
        { POLY, 6, RGB(226, 158, 34), RGB(208, 138, 22), { 4, 12, 24, 12, 30, 18, 60, 18, 60, 50, 4, 50 } },
        { BOX, 0, WHITE, RGB(236, 240, 246), { 10, 20, 44, 24, 2 } },
        { BOX, 0, RGB(255, 214, 98), RGB(246, 184, 52), { 4, 25, 56, 29, 4 } },
    },
    [ICON_TRASH] = {
        { BOX, 0, RGB(150, 164, 186), RGB(150, 164, 186), { 24, 4, 16, 8, 3 } },
        { BOX, 0, RGB(214, 224, 238), RGB(176, 190, 212), { 10, 9, 44, 8, 3 } },
        { POLY, 4, RGB(222, 231, 243), RGB(170, 186, 210), { 14, 20, 50, 20, 46, 60, 18, 60 } },
        { BOX, 0, RGB(130, 146, 172), RGB(130, 146, 172), { 23, 26, 3, 28, 1 } },
        { BOX, 0, RGB(130, 146, 172), RGB(130, 146, 172), { 31, 26, 3, 28, 1 } },
        { BOX, 0, RGB(130, 146, 172), RGB(130, 146, 172), { 39, 26, 3, 28, 1 } },
    },
    [ICON_TRASH_FULL] = {
        { POLY, 4, WHITE, RGB(226, 232, 242), { 16, 6, 34, 2, 38, 26, 20, 28 } },
        { POLY, 4, RGB(150, 200, 255), RGB(96, 160, 232), { 34, 8, 50, 12, 44, 30, 30, 26 } },
        { POLY, 4, RGB(222, 231, 243), RGB(170, 186, 210), { 12, 20, 52, 20, 47, 60, 17, 60 } },
        { BOX, 0, RGB(130, 146, 172), RGB(130, 146, 172), { 23, 26, 3, 28, 1 } },
        { BOX, 0, RGB(130, 146, 172), RGB(130, 146, 172), { 31, 26, 3, 28, 1 } },
        { BOX, 0, RGB(130, 146, 172), RGB(130, 146, 172), { 39, 26, 3, 28, 1 } },
    },
    [ICON_FILE] = { PAGE_SHAPES },
    [ICON_TEXT] = {
        PAGE_SHAPES,
        { BOX, 0, RGB(92, 128, 190), RGB(92, 128, 190), { 19, 25, 26, 4, 1 } },
        { BOX, 0, RGB(140, 154, 180), RGB(140, 154, 180), { 19, 34, 26, 4, 1 } },
        { BOX, 0, RGB(140, 154, 180), RGB(140, 154, 180), { 19, 43, 18, 4, 1 } },
    },
    [ICON_PICTURE] = {
        { BOX, 0, WHITE, RGB(228, 234, 244), { 4, 9, 56, 46, 4 } },
        { BOX, 0, RGB(96, 178, 246), RGB(190, 226, 252), { 9, 14, 46, 36, 1 } },
        { OVAL, 0, RGB(255, 220, 90), RGB(255, 196, 50), { 44, 23, 5, 5, 0 } },
        { POLY, 3, RGB(70, 150, 96), RGB(48, 120, 74), { 9, 50, 24, 26, 40, 50 } },
        { POLY, 3, RGB(104, 184, 116), RGB(74, 150, 88), { 28, 50, 42, 34, 55, 50 } },
    },
    [ICON_BROWSER] = {
        { OVAL, 0, RGB(74, 176, 232), RGB(28, 104, 186), { 32, 32, 28, 28, 0 } },
        { OVAL, 0, RGB(206, 234, 252), RGB(206, 234, 252), { 32, 32, 13, 28, 3 } },
        { BOX, 0, RGB(206, 234, 252), RGB(206, 234, 252), { 5, 31, 54, 3, 0 } },
        { BOX, 0, RGB(206, 234, 252), RGB(206, 234, 252), { 10, 17, 44, 3, 0 } },
        { BOX, 0, RGB(206, 234, 252), RGB(206, 234, 252), { 10, 45, 44, 3, 0 } },
        { OVAL, 0, RGB(20, 84, 156), RGB(20, 84, 156), { 32, 32, 28, 28, 3 } },
    },
    [ICON_EDITOR] = {
        PAGE_SHAPES,
        { BOX, 0, RGB(140, 154, 180), RGB(140, 154, 180), { 19, 24, 24, 4, 1 } },
        { BOX, 0, RGB(140, 154, 180), RGB(140, 154, 180), { 19, 33, 16, 4, 1 } },
        { POLY, 4, RGB(255, 190, 60), RGB(240, 150, 30), { 52, 22, 61, 31, 38, 54, 29, 45 } },
        { POLY, 3, RGB(70, 60, 56), RGB(70, 60, 56), { 29, 45, 38, 54, 26, 57 } },
    },
    [ICON_TERMINAL] = {
        { BOX, 0, RGB(120, 130, 150), RGB(96, 106, 126), { 4, 8, 56, 48, 5 } },
        { BOX, 0, RGB(30, 34, 46), RGB(16, 18, 26), { 7, 17, 50, 36, 2 } },
        { POLY, 6, RGB(110, 230, 150), RGB(110, 230, 150), { 13, 24, 18, 24, 27, 33, 18, 42, 13, 42, 22, 33 } },
        { BOX, 0, WHITE, WHITE, { 30, 39, 16, 4, 0 } },
    },
    [ICON_CLAUDE] = {
        { BOX, 0, RGB(222, 128, 90), RGB(190, 92, 58), { 4, 6, 56, 42, 11 } },
        { POLY, 3, RGB(194, 96, 62), RGB(190, 92, 58), { 16, 44, 32, 44, 16, 60 } },
        { OVAL, 0, WHITE, WHITE, { 19, 27, 4, 4, 0 } },
        { OVAL, 0, WHITE, WHITE, { 32, 27, 4, 4, 0 } },
        { OVAL, 0, WHITE, WHITE, { 45, 27, 4, 4, 0 } },
    },
    [ICON_MONITOR] = {
        { BOX, 0, RGB(58, 68, 90), RGB(36, 43, 60), { 4, 6, 56, 52, 6 } },
        { BOX, 0, RGB(92, 210, 140), RGB(46, 160, 96), { 12, 34, 9, 18, 1 } },
        { BOX, 0, RGB(120, 190, 255), RGB(66, 132, 214), { 27, 22, 9, 30, 1 } },
        { BOX, 0, RGB(255, 206, 100), RGB(236, 160, 50), { 42, 13, 9, 39, 1 } },
    },
    [ICON_PAINT] = {
        { OVAL, 0, RGB(244, 220, 178), RGB(222, 184, 130), { 32, 33, 28, 25, 0 } },
        { OVAL, 0, RGB(120, 90, 60), RGB(120, 90, 60), { 42, 44, 6, 5, 0 } },
        { OVAL, 0, RGB(232, 70, 70), RGB(208, 48, 48), { 17, 30, 6, 6, 0 } },
        { OVAL, 0, RGB(255, 205, 60), RGB(244, 176, 30), { 29, 19, 6, 6, 0 } },
        { OVAL, 0, RGB(84, 184, 104), RGB(52, 150, 76), { 44, 23, 6, 6, 0 } },
        { OVAL, 0, RGB(80, 140, 232), RGB(50, 104, 200), { 23, 45, 6, 6, 0 } },
    },
    [ICON_INFO] = {
        { OVAL, 0, RGB(96, 156, 240), RGB(46, 100, 196), { 32, 32, 28, 28, 0 } },
        { OVAL, 0, WHITE, WHITE, { 32, 18, 4, 4, 0 } },
        { BOX, 0, WHITE, WHITE, { 28, 27, 8, 22, 2 } },
    },
    [ICON_TRANSFER] = {
        { BOX, 0, RGB(168, 122, 210), RGB(122, 78, 166), { 4, 4, 56, 56, 9 } },
        { POLY, 7, WHITE, WHITE, { 22, 11, 33, 25, 26, 25, 26, 47, 18, 47, 18, 25, 11, 25 } },
        { POLY, 7, WHITE, WHITE, { 42, 53, 31, 39, 38, 39, 38, 17, 46, 17, 46, 39, 53, 39 } },
    },
    [ICON_UPDATE] = {
        { OVAL, 0, RGB(84, 190, 126), RGB(40, 136, 82), { 32, 32, 28, 28, 0 } },
        { POLY, 7, WHITE, WHITE, { 32, 46, 18, 31, 27, 31, 27, 14, 37, 14, 37, 31, 46, 31 } },
        { BOX, 0, WHITE, WHITE, { 20, 48, 24, 4, 1 } },
    },
    [ICON_POWER] = {
        { BOX, 0, RGB(232, 96, 96), RGB(192, 56, 56), { 4, 4, 56, 56, 11 } },
        { OVAL, 0, WHITE, WHITE, { 32, 34, 17, 17, 5 } },
        { BOX, 0, RGB(222, 87, 87), RGB(219, 84, 84), { 25, 12, 14, 14, 0 } },
        { BOX, 0, WHITE, WHITE, { 29, 11, 6, 21, 2 } },
    },
    [ICON_SETTINGS] = {                 /* Zahnrad */
        { BOX, 0, RGB(122, 136, 162), RGB(84, 98, 126), { 26, 3, 12, 58, 3 } },
        { BOX, 0, RGB(106, 120, 146), RGB(100, 114, 140), { 3, 26, 58, 12, 3 } },
        { POLY, 4, RGB(116, 130, 156), RGB(90, 104, 132), { 16, 8, 56, 48, 48, 56, 8, 16 } },
        { POLY, 4, RGB(116, 130, 156), RGB(90, 104, 132), { 48, 8, 56, 16, 16, 56, 8, 48 } },
        { OVAL, 0, RGB(130, 144, 170), RGB(82, 96, 124), { 32, 32, 22, 22, 0 } },
        { OVAL, 0, RGB(96, 110, 138), RGB(72, 86, 114), { 32, 32, 12, 12, 0 } },
        { OVAL, 0, WHITE, RGB(228, 234, 244), { 32, 32, 9, 9, 0 } },
    },
    [ICON_SOUND] = {                    /* Lautsprecher mit zwei Schallwellen */
        { POLY, 6, RGB(86, 100, 130), RGB(58, 70, 98), { 3, 23, 13, 23, 29, 9, 29, 55, 13, 41, 3, 41 } },
        { POLY, 6, RGB(92, 170, 236), RGB(52, 124, 204), { 35, 21, 40, 21, 46, 32, 40, 43, 35, 43, 41, 32 } },
        { POLY, 6, RGB(92, 170, 236), RGB(52, 124, 204), { 47, 12, 53, 12, 62, 32, 53, 52, 47, 52, 56, 32 } },
    },
    [ICON_MOUSE] = {
        { BOX, 0, RGB(138, 152, 178), RGB(104, 118, 146), { 14, 3, 36, 58, 18 } },
        { BOX, 0, WHITE, RGB(226, 232, 242), { 17, 6, 30, 52, 15 } },
        { BOX, 0, RGB(158, 170, 194), RGB(158, 170, 194), { 17, 28, 30, 2, 0 } },
        { BOX, 0, RGB(158, 170, 194), RGB(158, 170, 194), { 31, 6, 2, 22, 0 } },
        { BOX, 0, RGB(84, 146, 226), RGB(50, 108, 194), { 28, 12, 8, 14, 4 } },
    },
    [ICON_KEYBOARD] = {
        { BOX, 0, RGB(110, 124, 152), RGB(78, 92, 120), { 2, 14, 60, 36, 5 } },
        { BOX, 0, WHITE, WHITE, { 8, 20, 8, 7, 1 } },
        { BOX, 0, WHITE, WHITE, { 18, 20, 8, 7, 1 } },
        { BOX, 0, WHITE, WHITE, { 28, 20, 8, 7, 1 } },
        { BOX, 0, WHITE, WHITE, { 38, 20, 8, 7, 1 } },
        { BOX, 0, WHITE, WHITE, { 48, 20, 8, 7, 1 } },
        { BOX, 0, WHITE, WHITE, { 8, 29, 12, 7, 1 } },
        { BOX, 0, WHITE, WHITE, { 22, 29, 8, 7, 1 } },
        { BOX, 0, WHITE, WHITE, { 32, 29, 8, 7, 1 } },
        { BOX, 0, WHITE, WHITE, { 42, 29, 14, 7, 1 } },
        { BOX, 0, WHITE, WHITE, { 16, 38, 32, 7, 1 } },
    },
    [ICON_CLOCK] = {
        { OVAL, 0, RGB(96, 118, 160), RGB(62, 82, 122), { 32, 32, 28, 28, 0 } },
        { OVAL, 0, WHITE, RGB(230, 236, 246), { 32, 32, 23, 23, 0 } },
        { BOX, 0, RGB(52, 62, 86), RGB(52, 62, 86), { 30, 15, 4, 19, 1 } },
        { BOX, 0, RGB(52, 62, 86), RGB(52, 62, 86), { 30, 30, 15, 4, 1 } },
        { OVAL, 0, RGB(222, 84, 74), RGB(222, 84, 74), { 32, 32, 4, 4, 0 } },
    },
    [ICON_NETWORK] = {                  /* drei verbundene Rechner */
        { BOX, 0, RGB(120, 134, 162), RGB(120, 134, 162), { 30, 24, 4, 14, 0 } },
        { BOX, 0, RGB(120, 134, 162), RGB(120, 134, 162), { 14, 34, 36, 4, 0 } },
        { BOX, 0, RGB(120, 134, 162), RGB(120, 134, 162), { 14, 34, 4, 10, 0 } },
        { BOX, 0, RGB(120, 134, 162), RGB(120, 134, 162), { 46, 34, 4, 10, 0 } },
        { BOX, 0, RGB(84, 152, 232), RGB(48, 108, 196), { 19, 5, 26, 20, 3 } },
        { BOX, 0, RGB(96, 196, 138), RGB(48, 148, 92), { 3, 41, 26, 19, 3 } },
        { BOX, 0, RGB(96, 196, 138), RGB(48, 148, 92), { 35, 41, 26, 19, 3 } },
    },
    [ICON_DISK] = {
        { POLY, 4, RGB(206, 216, 232), RGB(176, 188, 210), { 13, 12, 51, 12, 60, 34, 4, 34 } },
        { BOX, 0, RGB(150, 164, 190), RGB(110, 124, 152), { 4, 32, 56, 21, 4 } },
        { BOX, 0, RGB(92, 104, 130), RGB(92, 104, 130), { 11, 41, 24, 4, 1 } },
        { OVAL, 0, RGB(110, 230, 150), RGB(84, 206, 124), { 50, 43, 4, 4, 0 } },
    },
};

/* Koordinaten der Proben in Sechzehnteln einer Einheit */
#define UNIT 16

static bool in_oval(int dx, int dy, int rx, int ry)
{
    if (rx <= 0 || ry <= 0)
        return false;
    int64_t a = (int64_t)dx * ry, b = (int64_t)dy * rx, r = (int64_t)rx * ry;
    return a * a + b * b <= r * r;
}

static bool in_shape(const shape_t *shape, int x, int y)
{
    const uint8_t *v = shape->v;
    if (shape->kind == BOX) {
        int left = v[0] * UNIT, top = v[1] * UNIT, r = v[4] * UNIT;
        int right = left + v[2] * UNIT, bottom = top + v[3] * UNIT;
        if (x < left || x >= right || y < top || y >= bottom)
            return false;
        int dx = x < left + r ? left + r - x : x > right - r ? x - (right - r) : 0;
        int dy = y < top + r ? top + r - y : y > bottom - r ? y - (bottom - r) : 0;
        return dx == 0 || dy == 0 || dx * dx + dy * dy <= r * r;
    }
    if (shape->kind == OVAL) {
        int dx = x - v[0] * UNIT, dy = y - v[1] * UNIT;
        int rx = v[2] * UNIT, ry = v[3] * UNIT, line = v[4] * UNIT;
        return in_oval(dx, dy, rx, ry) && !(line && in_oval(dx, dy, rx - line, ry - line));
    }

    /* Vieleck: Wie viele Kanten liegen rechts vom Punkt? */
    bool inside = false;
    for (int i = 0, k = shape->count - 1; i < shape->count; k = i++) {
        int xi = v[2 * i] * UNIT, yi = v[2 * i + 1] * UNIT;
        int xk = v[2 * k] * UNIT, yk = v[2 * k + 1] * UNIT;
        if ((yi > y) != (yk > y) && x < (xk - xi) * (y - yi) / (yk - yi) + xi)
            inside = !inside;
    }
    return inside;
}

/* Oberkante und Höhe einer Form (für den Farbverlauf) */
static void extent(const shape_t *shape, int *top, int *height)
{
    const uint8_t *v = shape->v;
    int low = 255, high = 0;
    if (shape->kind == BOX) {
        low = v[1];
        high = v[1] + v[3];
    } else if (shape->kind == OVAL) {
        low = v[1] - v[3];
        high = v[1] + v[3];
    } else {
        for (int i = 0; i < shape->count; i++) {
            if (v[2 * i + 1] < low)
                low = v[2 * i + 1];
            if (v[2 * i + 1] > high)
                high = v[2 * i + 1];
        }
    }
    *top = low * UNIT;
    *height = high > low ? (high - low) * UNIT : 1;
}

static int channel(color_t a, color_t b, int shift, int part, int whole)
{
    int from = (int)(a >> shift & 0xFF), to = (int)(b >> shift & 0xFF);
    return from + (to - from) * part / whole;
}

/* Ergebnis je Pixel: 0xAARRGGBB, die Farben schon mit AA malgenommen */
static uint32_t *render(int size, icon_t icon)
{
    uint32_t *pixels = kzalloc((size_t)size * size * sizeof(uint32_t));
    if (!pixels)
        return NULL;

    for (const shape_t *shape = icons[icon];
         shape < icons[icon] + MAX_SHAPES && shape->kind != END; shape++) {
        int top, height;
        extent(shape, &top, &height);
        for (int py = 0; py < size; py++) {
            int middle = (2 * py + 1) * 64 * UNIT / (2 * size) - top;
            middle = middle < 0 ? 0 : middle > height ? height : middle;
            int color[3];
            for (int c = 0; c < 3; c++)
                color[c] = channel(shape->top, shape->bottom, c * 8, middle, height);

            for (int px = 0; px < size; px++) {
                int hits = 0;
                for (int i = 0; i < 16; i++)
                    hits += in_shape(shape, (8 * px + 2 * (i % 4) + 1) * 64 * UNIT / (8 * size),
                                     (8 * py + 2 * (i / 4) + 1) * 64 * UNIT / (8 * size));
                if (!hits)
                    continue;
                unsigned alpha = (unsigned)hits * 255 / 16;
                uint32_t old = pixels[py * size + px], out = 0;
                for (int c = 0; c < 3; c++)
                    out |= (((unsigned)color[c] * alpha +
                             (old >> (c * 8) & 0xFF) * (255 - alpha)) / 255) << (c * 8);
                out |= (alpha + (old >> 24) * (255 - alpha) / 255) << 24;
                pixels[py * size + px] = out;
            }
        }
    }
    return pixels;
}

#define CACHED_SIZES 4

static struct {
    int size;
    uint32_t *pixels;
} cache[ICON_COUNT][CACHED_SIZES];

/* Liefert das fertige Symbol; *owned: Der Aufrufer muss es freigeben. */
static uint32_t *lookup(int size, icon_t icon, bool *owned)
{
    *owned = false;
    for (int i = 0; i < CACHED_SIZES; i++) {
        if (cache[icon][i].pixels && cache[icon][i].size == size)
            return cache[icon][i].pixels;
    }
    uint32_t *pixels = render(size, icon);
    if (!pixels)
        return NULL;

    /* Mehrere Tasks zeichnen gleichzeitig; einmal Abgelegtes bleibt für immer. */
    uint64_t flags = irq_save();
    *owned = true;
    for (int i = 0; i < CACHED_SIZES && *owned; i++) {
        if (!cache[icon][i].pixels) {
            cache[icon][i].size = size;
            cache[icon][i].pixels = pixels;
            *owned = false;
        }
    }
    irq_restore(flags);
    return pixels;
}

void icon_draw(surface_t *s, int x, int y, int size, icon_t icon)
{
    rect_t r = rect_intersect(rect_make(x, y, size, size), s->clip);
    if (rect_empty(r) || (unsigned)icon >= ICON_COUNT || size > 256)
        return;
    bool owned;
    uint32_t *pixels = lookup(size, icon, &owned);
    if (!pixels)
        return;
    for (int yy = r.y; yy < r.y + r.h; yy++) {
        const uint32_t *src = pixels + (yy - y) * size - x;
        uint32_t *dst = s->pixels + (size_t)yy * s->stride;
        for (int xx = r.x; xx < r.x + r.w; xx++) {
            uint32_t p = src[xx], rest = 255 - (p >> 24), under = dst[xx], out = 0;
            if (rest == 255)
                continue;
            for (int shift = 0; shift < 24; shift += 8)
                out |= ((p >> shift & 0xFF) + (under >> shift & 0xFF) * rest / 255) << shift;
            dst[xx] = out;
        }
    }
    if (owned)
        kfree(pixels);
}
