/*
 * FAT32: das Dateisystem der EFI-Systempartition, von der HelloOS startet.
 * Für das Update: Dateien mit kurzen Namen (8.3) finden, lesen und ihren
 * Inhalt austauschen. Für eigene Dateien: Verzeichnisse auflisten, Dateien
 * und Ordner mit langen Namen anlegen, verschieben und löschen.
 */
#pragma once

#include "block.h"

#include <stddef.h>

typedef struct fat {
    block_device_t *dev;
    uint64_t start;                     /* erster Sektor der Partition */
    uint32_t sectors_per_cluster;
    uint32_t fat_start;                 /* relativ zur Partition */
    uint32_t fat_sectors;
    uint32_t fat_count;
    uint32_t data_start;
    uint32_t root_cluster;
    uint32_t cluster_count;
    uint32_t info_sector;
    uint64_t sectors;                   /* Größe des Dateisystems in Sektoren */

    /* Zwischenspeicher für einen Abschnitt der Zuordnungstabelle */
    uint8_t *cache;
    uint32_t cache_sector;              /* relativ zum Anfang der FAT */
    uint32_t cache_sectors;
    bool cache_dirty;
} fat_t;

typedef struct {
    uint32_t first_cluster;
    uint32_t size;
    bool directory;
    uint64_t entry_sector;              /* wo der Verzeichniseintrag steht */
    uint32_t entry_offset;
    /* Nur von fat_list()/fat_lookup()/fat_create() gefüllt: */
    uint32_t dir_cluster;               /* Verzeichnis, in dem der Eintrag steht */
    uint32_t dir_offset;                /* Position des Eintrags darin (Bytes) */
    uint32_t name_entries;              /* davor liegende Einträge des langen Namens */
} fat_file_t;

#define FAT_NAME_MAX 256                /* UTF-8, mit Nullbyte */

/* Sucht auf dem Datenträger eine FAT32-Partition (GPT, MBR oder ohne Tabelle). */
bool fat_mount(fat_t *fs, block_device_t *dev);
/* Wie fat_mount(), liefert aber die n-te FAT32-Partition (ab 0 gezählt). */
bool fat_mount_nth(fat_t *fs, block_device_t *dev, int n);
/* Hängt das Dateisystem ein, das genau bei diesem Sektor beginnt. */
bool fat_mount_at(fat_t *fs, block_device_t *dev, uint64_t start);
/* Name ("Label") des Dateisystems, wie ihn Windows anzeigt; out fasst 12 Bytes. */
void fat_label(fat_t *fs, char out[12]);
void fat_unmount(fat_t *fs);
/* Freier Platz in Bytes. Liest dafür die ganze Zuordnungstabelle - das kann dauern. */
bool fat_free_space(fat_t *fs, uint64_t *out);

/* Pfad mit '/' getrennt, Groß/Klein egal: "EFI/BOOT/BOOTX64.EFI". */
bool fat_find(fat_t *fs, const char *path, fat_file_t *out);

/* Liest die ganze Datei; buffer muss file->size Bytes fassen. */
bool fat_read(fat_t *fs, const fat_file_t *file, void *buffer);

/*
 * Ersetzt den Inhalt einer Datei. Der neue Inhalt wird zuerst vollständig in
 * freie Bereiche geschrieben; erst dann wird - mit einem einzigen
 * Sektor-Schreibzugriff - der Verzeichniseintrag umgehängt. Fällt mittendrin
 * der Strom aus, ist die Datei also entweder noch die alte oder schon die neue.
 */
bool fat_replace(fat_t *fs, fat_file_t *file, const void *data, uint32_t size);

/* --- Eigene Dateien: lange Namen (UTF-8), Groß/Klein egal ---------------------------- */

/* Wird für jeden Eintrag aufgerufen; false beendet die Auflistung. */
typedef bool (*fat_visit_t)(void *ctx, const char *name, const fat_file_t *file);

/* Listet ein Verzeichnis auf (dir_cluster: first_cluster des Verzeichnisses). */
bool fat_list(fat_t *fs, uint32_t dir_cluster, fat_visit_t visit, void *ctx);
bool fat_lookup(fat_t *fs, uint32_t dir_cluster, const char *name, fat_file_t *out);
/* Der Vergleich, der dabei gilt (UTF-8, ohne Rücksicht auf Groß/Klein). */
bool fat_same_name(const char *a, const char *b);

/* Legt eine leere Datei oder ein leeres Verzeichnis an; der Name darf noch
 * nicht vorkommen. Den Inhalt einer Datei schreibt danach fat_replace(). */
bool fat_create(fat_t *fs, uint32_t dir_cluster, const char *name, bool directory,
                fat_file_t *out);

/*
 * Gibt einer Datei oder einem Ordner einen neuen Namen, auch in einem anderen
 * Verzeichnis (dir_cluster); der Inhalt wird dabei nicht kopiert. Der Name
 * darf dort noch nicht vorkommen - außer als Eintrag dieser Datei selbst.
 * Fällt mittendrin der Strom aus, stehen beide Namen da und zeigen auf
 * denselben Inhalt; einen davon nimmt dann fat_unlink() weg.
 */
bool fat_move(fat_t *fs, const fat_file_t *file, uint32_t dir_cluster, const char *name,
              fat_file_t *out);
bool fat_unlink(fat_t *fs, const fat_file_t *file);
/* Trägt in einem Ordner (".." darin) ein, in welchem Verzeichnis er liegt. */
void fat_fix_parent(fat_t *fs, uint32_t folder_cluster, uint32_t dir_cluster);

/* Löscht eine Datei (kein Verzeichnis), die fat_list()/fat_lookup() geliefert hat. */
bool fat_delete(fat_t *fs, const fat_file_t *file);

/* Löscht eine Datei oder einen Ordner samt allem, was darin ist. */
#define FAT_DEPTH_MAX 128               /* so tief dürfen Ordner dabei verschachtelt sein */
bool fat_delete_tree(fat_t *fs, const fat_file_t *file);
