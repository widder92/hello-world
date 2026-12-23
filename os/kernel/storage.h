/*
 * Dauerhafter Speicher: der USB-Stick, von dem HelloOS gestartet wurde.
 *
 * Eigene Dateien liegen dort im Ordner DATEIEN (auch von Windows aus zu
 * sehen), Gelöschtes im Ordner PAPIERKORB, Einstellungen von HelloOS im
 * Ordner HELLOOS. Jeder Zugriff hängt das Dateisystem frisch ein und wieder
 * aus - der Stick darf also jederzeit abgezogen werden, ohne dass etwas
 * Halbgeschriebenes zurückbleibt.
 *
 * Wo hier ein Name verlangt wird, darf es auch ein Pfad mit Unterordnern
 * sein: storage_save(STORAGE_FILES, "Urlaub/liste.txt", ...).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define STORAGE_FILES    "DATEIEN"
#define STORAGE_TRASH    "PAPIERKORB"
#define STORAGE_SETTINGS "HELLOOS"

/* Wartet im Hintergrund auf den Stick und lädt dann die eigenen Dateien. */
void storage_init(void);

/* Wurde beim letzten Zugriff ein Stick gefunden? */
bool storage_available(void);

/* Schreibt eine Datei; fehlende Ordner auf dem Weg dorthin entstehen dabei. */
bool storage_save(const char *folder, const char *name, const void *data,
                  size_t size);
/* Legt einen Ordner an (gibt es ihn schon, ist das auch recht). */
bool storage_make_folder(const char *folder, const char *name);
/*
 * Löscht eine Datei oder (directory) einen Ordner samt Inhalt. Liegt dort das
 * jeweils andere, geschieht nichts; liegt dort gar nichts, gilt es als erledigt.
 */
bool storage_remove(const char *folder, const char *name, bool directory);
/* Benennt um oder verschiebt, auch ganze Ordner; überschreibt nie etwas. */
bool storage_move(const char *from_folder, const char *from, const char *to_folder,
                  const char *to);
/* Liegt dort schon etwas unter diesem Namen? (ohne Datenträger: false) */
bool storage_exists(const char *folder, const char *name);
/* Liest eine Datei in einen neuen Puffer (kfree); max begrenzt die Größe. */
bool storage_load(const char *folder, const char *name, size_t max, char **data,
                  size_t *size);

/* Liest eine Datei aus dem Hauptverzeichnis des HelloOS-Datenträgers (kfree). */
bool storage_load_root(const char *name, size_t max, char **data, size_t *size);

/*
 * Alles, was direkt auf Datenträger zugreift (auch das Update), hält
 * währenddessen diese Sperre.
 */
void storage_lock(void);
void storage_unlock(void);

/*
 * Hängt das Dateisystem ein, auf dem HelloOS zu Hause ist (nur mit gehaltener
 * Sperre aufrufen; danach fat_unmount()). Das ist der USB-Stick oder die
 * eigene Partition auf der internen Platte - erkannt an der HelloOS-Startdatei,
 * auf internen Platten zusätzlich am Namen der Partition. Nur dieser Bereich
 * wird je beschrieben.
 */
struct fat;
bool storage_mount_home(struct fat *fs);

/* Kennung, die in jeder HelloOS-Startdatei steht. */
#define HELLOOS_IMAGE_MARKER "HelloOS-Startdatei-Kennung-7f3a"
/* So muss die Partition auf einer internen Platte heißen. */
#define HELLOOS_VOLUME_LABEL "HELLOOS"

/* Für "disk": Wo HelloOS zu Hause ist (Name des Datenträgers) oder NULL. */
const char *storage_home_name(bool *internal);
/* Größe und freier Platz dieses Datenträgers in Bytes (kann einige Sekunden dauern) */
bool storage_space(uint64_t *total, uint64_t *unused);
