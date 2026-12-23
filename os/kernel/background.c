#include "background.h"
#include "string.h"

const backdrop_t backdrops[BACKDROP_COUNT] = {
    { "HelloOS",  RGB(22, 38, 70),   RGB(48, 112, 140),  RGB(66, 132, 158) },
    { "Nacht",    RGB(12, 14, 28),   RGB(44, 48, 88),    RGB(62, 68, 112) },
    { "Wald",     RGB(14, 46, 40),   RGB(76, 128, 84),   RGB(96, 150, 104) },
    { "Abendrot", RGB(58, 26, 74),   RGB(210, 108, 80),  RGB(226, 134, 104) },
    { "Himmel",   RGB(34, 96, 170),  RGB(140, 194, 232), RGB(166, 212, 242) },
    { "Beere",    RGB(52, 18, 58),   RGB(146, 60, 114),  RGB(168, 84, 136) },
    { "Schiefer", RGB(36, 42, 52),   RGB(96, 106, 122),  RGB(118, 128, 144) },
    { "Sand",     RGB(112, 84, 60),  RGB(206, 178, 138), RGB(222, 198, 160) },
};

/* Schneidet das Bild an Ort und Stelle auf das Seitenverhältnis width : height zu. */
static void crop(image_t *image, int width, int height)
{
    int w = image->width, h = image->height;
    if ((int64_t)w * height > (int64_t)h * width)
        w = (int)((int64_t)h * width / height);
    else
        h = (int)((int64_t)w * height / width);
    w = w < 1 ? 1 : w;
    h = h < 1 ? 1 : h;

    size_t left = (size_t)(image->width - w) / 2, top = (size_t)(image->height - h) / 2;
    for (size_t y = 0; y < (size_t)h; y++)
        memmove(image->pixels + y * (size_t)w,
                image->pixels + (top + y) * (size_t)image->width + left,
                (size_t)w * sizeof(uint32_t));
    image->width = w;
    image->height = h;
}

static uint32_t between(uint32_t a, uint32_t b, uint32_t part)
{
    uint32_t out = 0;
    for (int shift = 0; shift < 24; shift += 8)
        out |= (((a >> shift & 0xFF) * (256 - part) + (b >> shift & 0xFF) * part) >> 8) << shift;
    return out;
}

/* Lage eines Zielpunkts in der Quelle: der Punkt davor und wie weit es zum nächsten ist (0..255) */
static int locate(int i, int from, int to, uint32_t *part)
{
    int64_t at = ((2 * (int64_t)i + 1) * from * 256 / to - 256) / 2;
    if (at < 0)
        at = 0;
    if (at > ((int64_t)from - 1) * 256)
        at = ((int64_t)from - 1) * 256;
    *part = (uint32_t)(at & 0xFF);
    return (int)(at >> 8);
}

/* Vergrößert mit weichen Übergängen; image_scale() ergäbe dabei Klötzchen. */
static image_t *enlarge(const image_t *source, int width, int height)
{
    image_t *out = image_create(width, height);
    if (!out)
        return NULL;
    for (int y = 0; y < height; y++) {
        uint32_t down, right;
        int sy = locate(y, source->height, height, &down);
        const uint32_t *upper = source->pixels + (size_t)sy * (size_t)source->width;
        const uint32_t *lower = down ? upper + source->width : upper;
        for (int x = 0; x < width; x++) {
            int sx = locate(x, source->width, width, &right), next = right ? sx + 1 : sx;
            out->pixels[(size_t)y * (size_t)width + (size_t)x] =
                between(between(upper[sx], upper[next], right),
                        between(lower[sx], lower[next], right), down);
        }
    }
    return out;
}

image_t *background_fit(image_t *source, int width, int height)
{
    image_t *out;
    if (width < 1 || height < 1) {
        image_free(source);
        return NULL;
    }
    crop(source, width, height);
    if (source->width >= width) {
        out = image_scale(source, width, height, RGB(0, 0, 0));
    } else {
        /* erst den Untergrund einrechnen, dann vergrößern */
        image_t *flat = image_scale(source, source->width, source->height, RGB(0, 0, 0));
        out = flat ? enlarge(flat, width, height) : NULL;
        image_free(flat);
    }
    image_free(source);
    return out;
}
