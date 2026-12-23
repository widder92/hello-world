/*
 * Symbole für Desktop, Taskleiste, Startmenü und Dateilisten. Sie bestehen
 * aus wenigen Grundformen und werden in jeder Größe geglättet gezeichnet;
 * fertige Symbole bleiben in einem Zwischenspeicher.
 */
#pragma once

#include "gfx.h"

typedef enum {
    ICON_APP,                           /* irgendein Programm */
    ICON_FOLDER,
    ICON_TRASH,
    ICON_TRASH_FULL,
    ICON_FILE,                          /* unbekannte Datei */
    ICON_TEXT,
    ICON_PICTURE,
    ICON_BROWSER,
    ICON_EDITOR,
    ICON_TERMINAL,
    ICON_CLAUDE,
    ICON_MONITOR,
    ICON_PAINT,
    ICON_INFO,
    ICON_TRANSFER,
    ICON_UPDATE,
    ICON_POWER,
    ICON_SETTINGS,
    /* Seiten der Einstellungen */
    ICON_SOUND,
    ICON_MOUSE,
    ICON_KEYBOARD,
    ICON_CLOCK,
    ICON_NETWORK,
    ICON_DISK,
    ICON_COUNT,
} icon_t;

/* Zeichnet das Symbol als Quadrat mit size Pixeln Kantenlänge. */
void icon_draw(surface_t *s, int x, int y, int size, icon_t icon);
