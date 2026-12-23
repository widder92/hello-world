/*
 * Einstellungen des Benutzers: Hintergrund, Maus, Tastatur, Uhr, Updates.
 *
 * Eine Änderung wirkt sofort und wird kurz darauf auf dem Datenträger
 * gesichert (HELLOOS/einstellungen.txt, eine Zeile je Angabe). Die Lautstärke
 * merkt sich sound.c selbst.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    SET_BACKDROP,                       /* Farbverlauf des Desktops: Nummer in backdrops[] */
    SET_PICTURE,                        /* 1: ein eigenes Bild statt des Farbverlaufs */
    SET_MOUSE_SPEED,                    /* 1 bis 9, normal ist 5 */
    SET_MOUSE_SWAP,                     /* 1: linke und rechte Taste vertauscht */
    SET_DOUBLE_CLICK,                   /* so schnell müssen die Klicks folgen, in ms */
    SET_KEYBOARD,                       /* 0: "de", 1: "us" */
    SET_CLOCK_UTC,                      /* 1: Die Uhr des Rechners läuft in Weltzeit */
    SET_CLOCK_SHIFT,                    /* Korrektur der Uhrzeit in Minuten */
    SET_AUTO_UPDATE,                    /* 1: von selbst nach Updates sehen */
    SETTING_COUNT,
} setting_t;

#define CLOCK_SHIFT_MAX (7 * 24 * 60)

/* Startet den Task, der die Einstellungen lädt und sichert. */
void settings_init(void);

int setting(setting_t id);
/* Ändert eine Einstellung; Werte außerhalb des Erlaubten werden begrenzt. */
void setting_set(setting_t id, int value);
/* Ebenso mit dem Namen eines Werts, etwa "us"; false, wenn es ihn nicht gibt. */
bool setting_set_name(setting_t id, const char *name);

/*
 * Nimmt ein eigenes Bild als Hintergrund des Desktops. HelloOS merkt sich eine
 * Kopie davon: Die Datei darf danach verschoben oder gelöscht werden.
 */
void settings_use_picture(const char *path);
/* Woher das Bild kam, das gerade der Hintergrund ist (out: FS_PATH_MAX Bytes) */
void settings_picture_name(char *out);
/* Was es dazu zu sagen gibt ("wird vorbereitet", ein Fehler) oder "". */
const char *settings_picture_note(void);

/* Wartet, bis die gesicherten Einstellungen gelten - ohne Datenträger bis zum Ablauf der Frist. */
void settings_wait_loaded(uint32_t timeout_ms);
/* Vor dem Ausschalten: Noch nicht Gesichertes auf den Datenträger bringen. */
void settings_flush(void);

/* Für settings.c und den Test: der Inhalt der Datei */
void settings_parse(char *text);
size_t settings_format(char *out, size_t size);
