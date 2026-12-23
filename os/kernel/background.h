/* Der Hintergrund des Desktops: Farbverläufe zur Auswahl oder ein eigenes Bild */
#pragma once

#include "gfx.h"
#include "image.h"

typedef struct {
    const char *name;
    color_t top, bottom;
    color_t mark;                       /* der Schriftzug in der Ecke */
} backdrop_t;

#define BACKDROP_COUNT 8
extern const backdrop_t backdrops[BACKDROP_COUNT];

/*
 * Bringt ein Bild auf die Größe des Bildschirms: Es füllt ihn ganz aus, was
 * übersteht, fällt gleichmäßig weg. source wird dabei verbraucht; NULL, wenn
 * der Speicher nicht reicht.
 */
image_t *background_fit(image_t *source, int width, int height);
