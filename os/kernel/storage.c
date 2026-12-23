#include "storage.h"
#include "block.h"
#include "bootinfo.h"
#include "console.h"
#include "cpu.h"
#include "fat.h"
#include "fs.h"
#include "memory.h"
#include "string.h"
#include "task.h"
#include "time.h"

#define BOOT_FILE "EFI/BOOT/BOOTX64.EFI"

static bool available;

/* --- Sperre ------------------------------------------------------------------------- */

static bool locked;
static uint32_t lock_owner;

void storage_lock(void)
{
    for (;;) {
        uint64_t flags = irq_save();
        /* Wurde der Besitzer mittendrin beendet, gilt die Sperre als frei. */
        if (!locked || !task_alive(lock_owner)) {
            locked = true;
            lock_owner = task_current_pid();
            irq_restore(flags);
            return;
        }
        irq_restore(flags);
        task_sleep(5);
    }
}

void storage_unlock(void)
{
    locked = false;
}

/* --- Zugriff auf den Stick ------------------------------------------------------------ */

/*
 * Wo HelloOS zu Hause ist, wird einmal festgestellt und dann gemerkt - die
 * Prüfung liest die ganze Startdatei.
 */
static struct {
    block_device_t *dev;
    uint64_t start, device_sectors;
    bool valid;
} home;

static bool contains_marker(const uint8_t *data, size_t len)
{
    static const char marker[] = HELLOOS_IMAGE_MARKER;
    size_t n = sizeof(marker) - 1;
    for (size_t i = 0; i + n <= len; i++) {
        if (data[i] == (uint8_t)marker[0] && memcmp(data + i, marker, n) == 0)
            return true;
    }
    return false;
}

/* Ist dieses Dateisystem eines von HelloOS? */
static bool is_helloos_volume(fat_t *fs)
{
    fat_file_t boot;
    char label[12];

    if (fs->dev->internal) {
        /* Auf internen Platten zählt nur eine Partition, die auch so heißt. */
        fat_label(fs, label);
        if (!fat_same_name(label, HELLOOS_VOLUME_LABEL))
            return false;
    }
    if (!fat_find(fs, BOOT_FILE, &boot) || boot.directory || boot.size == 0 ||
        boot.size > 16 * 1024 * 1024)
        return false;
    uint8_t *image = kmalloc(boot.size);
    bool ours = image && fat_read(fs, &boot, image) && contains_marker(image, boot.size);
    kfree(image);
    return ours;
}

static void remember_home(fat_t *fs)
{
    home.dev = fs->dev;
    home.start = fs->start;
    home.device_sectors = fs->dev->sectors;
    home.valid = true;
    /* Auf einer internen Platte darf ab jetzt genau diese Partition beschrieben werden. */
    if (fs->dev->internal)
        block_allow_writes(fs->dev, fs->start, fs->sectors);
}

bool storage_mount_home(fat_t *fs)
{
    if (home.valid) {
        if (home.dev->present && home.dev->sectors == home.device_sectors &&
            fat_mount_at(fs, home.dev, home.start))
            return true;
        home.valid = false;             /* abgezogen oder ausgetauscht: neu suchen */
    }

    /*
     * Erst die Partition, von der gestartet wurde. Irgendeine andere passende
     * kommt nur in Frage, wenn die sich nach einigen Sekunden nicht gezeigt hat
     * (USB-Sticks melden sich spät) oder der Startweg unbekannt ist.
     */
    int last_pass = !boot_info.boot_known || time_ms() > 12000 ? 1 : 0;
    for (int pass = boot_info.boot_known ? 0 : 1; pass <= last_pass; pass++) {
        for (int i = 0; i < BLOCK_DEVICES_MAX; i++) {
            block_device_t *dev = block_get(i);
            for (int n = 0; dev && n < 16 && fat_mount_nth(fs, dev, n); n++) {
                bool wanted = pass == 1 ||
                              (fs->start == boot_info.boot_partition_start &&
                               dev->internal == boot_info.boot_internal);
                if (wanted && is_helloos_volume(fs)) {
                    remember_home(fs);
                    return true;
                }
                fat_unmount(fs);
            }
        }
    }
    return false;
}

const char *storage_home_name(bool *internal)
{
    if (!home.valid || !home.dev->present)
        return NULL;
    *internal = home.dev->internal;
    return home.dev->name;
}

/* Beendet einen Zugriff: Geschriebenes muss auf dem Datenträger angekommen sein. */
static void release(fat_t *fs, bool wrote)
{
    if (wrote)
        block_flush(fs->dev);
    fat_unmount(fs);
}

/* Sucht einen Ordner im Verzeichnis dir_cluster; mit create entsteht er notfalls. */
static bool open_folder(fat_t *fs, uint32_t dir_cluster, const char *name, bool create,
                        fat_file_t *out)
{
    if (fat_lookup(fs, dir_cluster, name, out))
        return out->directory;
    return create && fat_create(fs, dir_cluster, name, true, out);
}

/*
 * Geht einen Pfad bis zu dem Ordner entlang, in dem sein letzter Teil liegt
 * (oder liegen soll). Liefert diesen letzten Teil, sonst NULL.
 */
static const char *open_parent(fat_t *fs, const char *folder, const char *path, bool create,
                               fat_file_t *dir)
{
    char part[FAT_NAME_MAX];
    if (!open_folder(fs, fs->root_cluster, folder, create, dir))
        return NULL;
    for (;;) {
        size_t len = 0;
        while (path[len] && path[len] != '/')
            len++;
        if (len == 0 || len >= sizeof(part))
            return NULL;
        if (!path[len])
            return path;
        memcpy(part, path, len);
        part[len] = '\0';
        if (!open_folder(fs, dir->first_cluster, part, create, dir))
            return NULL;
        path += len + 1;
    }
}

bool storage_available(void)
{
    return available;
}

bool storage_save(const char *folder, const char *path, const void *data,
                  size_t size)
{
    fat_t fs;
    fat_file_t dir, file;
    bool ok = false;

    if (size > 0xFFFFFFFFu)
        return false;
    storage_lock();
    available = storage_mount_home(&fs);
    if (available) {
        const char *name = open_parent(&fs, folder, path, true, &dir);
        bool there = name && fat_lookup(&fs, dir.first_cluster, name, &file);
        if (there ? !file.directory
                  : name && fat_create(&fs, dir.first_cluster, name, false, &file)) {
            ok = fat_replace(&fs, &file, data, (uint32_t)size);
            if (!ok && !there)
                fat_delete(&fs, &file); /* keine leere Datei stehen lassen */
        }
        release(&fs, true);
    }
    storage_unlock();
    return ok;
}

bool storage_make_folder(const char *folder, const char *path)
{
    fat_t fs;
    fat_file_t dir;
    bool ok = false;

    storage_lock();
    available = storage_mount_home(&fs);
    if (available) {
        const char *name = open_parent(&fs, folder, path, true, &dir);
        ok = name && open_folder(&fs, dir.first_cluster, name, true, &dir);
        release(&fs, true);
    }
    storage_unlock();
    return ok;
}

bool storage_remove(const char *folder, const char *path, bool directory)
{
    fat_t fs;
    fat_file_t dir, file;
    bool ok = false;

    storage_lock();
    available = storage_mount_home(&fs);
    if (available) {
        const char *name = open_parent(&fs, folder, path, false, &dir);
        if (!name || !fat_lookup(&fs, dir.first_cluster, name, &file))
            ok = true;                  /* gibt es dort gar nicht */
        else if (file.directory == directory)
            ok = fat_delete_tree(&fs, &file);
        release(&fs, true);
    }
    storage_unlock();
    return ok;
}

bool storage_move(const char *from_folder, const char *from, const char *to_folder,
                  const char *to)
{
    fat_t fs;
    fat_file_t from_dir, to_dir, file, other;
    bool ok = false;

    storage_lock();
    available = storage_mount_home(&fs);
    if (available) {
        const char *old_name = open_parent(&fs, from_folder, from, false, &from_dir);
        if (old_name && fat_lookup(&fs, from_dir.first_cluster, old_name, &file)) {
            const char *new_name = open_parent(&fs, to_folder, to, true, &to_dir);
            /* Belegt ist der neue Name nicht, wenn nur Groß/klein sich ändert. */
            ok = new_name &&
                 (!fat_lookup(&fs, to_dir.first_cluster, new_name, &other) ||
                  (other.dir_cluster == file.dir_cluster &&
                   other.dir_offset == file.dir_offset)) &&
                 fat_move(&fs, &file, to_dir.first_cluster, new_name, &other);
        }
        release(&fs, true);
    }
    storage_unlock();
    return ok;
}

bool storage_exists(const char *folder, const char *path)
{
    fat_t fs;
    fat_file_t dir, file;
    bool found = false;

    storage_lock();
    available = storage_mount_home(&fs);
    if (available) {
        const char *name = open_parent(&fs, folder, path, false, &dir);
        found = name && fat_lookup(&fs, dir.first_cluster, name, &file);
        fat_unmount(&fs);
    }
    storage_unlock();
    return found;
}

/* Liest eine gefundene Datei in einen neuen Puffer, mit Nullbyte dahinter. */
static bool load_file(fat_t *fs, const fat_file_t *file, size_t max, char **data, size_t *size)
{
    if (file->directory || file->size > max)
        return false;
    *data = kmalloc((size_t)file->size + 1);
    if (*data && fat_read(fs, file, *data)) {
        (*data)[file->size] = '\0';
        *size = file->size;
        return true;
    }
    kfree(*data);
    *data = NULL;
    return false;
}

bool storage_load(const char *folder, const char *path, size_t max, char **data,
                  size_t *size)
{
    fat_t fs;
    fat_file_t dir, file;
    bool ok = false;

    *data = NULL;
    *size = 0;
    storage_lock();
    available = storage_mount_home(&fs);
    if (available) {
        const char *name = open_parent(&fs, folder, path, false, &dir);
        ok = name && fat_lookup(&fs, dir.first_cluster, name, &file) &&
             load_file(&fs, &file, max, data, size);
        fat_unmount(&fs);
    }
    storage_unlock();
    return ok;
}

bool storage_space(uint64_t *total, uint64_t *unused)
{
    fat_t fs;
    bool ok = false;
    storage_lock();
    available = storage_mount_home(&fs);
    if (available) {
        *total = (uint64_t)fs.cluster_count * fs.sectors_per_cluster * 512;
        ok = fat_free_space(&fs, unused);
        fat_unmount(&fs);
    }
    storage_unlock();
    return ok;
}

bool storage_load_root(const char *name, size_t max, char **data, size_t *size)
{
    fat_t fs;
    fat_file_t file;
    bool ok = false;

    *data = NULL;
    *size = 0;
    storage_lock();
    available = storage_mount_home(&fs);
    if (available) {
        ok = fat_lookup(&fs, fs.root_cluster, name, &file) &&
             load_file(&fs, &file, max, data, size);
        fat_unmount(&fs);
    }
    storage_unlock();
    return ok;
}

/* --- Beim Start: eigene Dateien kennenlernen ------------------------------------------- */

/*
 * Gelesen wird mit gehaltener Sperre in eine Liste; in die Dateiverwaltung
 * kommt alles erst danach. Sonst könnten sich dieser Task und einer, der
 * gerade eine Datei schreibt, gegenseitig blockieren.
 *
 * Die Liste wächst hinten, während sie vorn abgearbeitet wird: Zu jedem Ordner
 * darin wird sein Inhalt angehängt. So steht jeder Ordner vor dem, was in ihm
 * liegt, und tief verschachtelte Ordner brauchen keinen großen Stack.
 */
typedef struct loaded {
    struct loaded *next;
    uint32_t cluster, dir_cluster;
    bool folder, trashed;
    char *data;                         /* NULL: bleibt auf dem Datenträger */
    size_t size;
    int unseen;                         /* so viel darin lässt sich nicht zeigen */
    char path[FS_PATH_MAX];
} loaded_t;

typedef struct {
    fat_t *fs;
    loaded_t *first, **end;
    loaded_t *parent;                   /* dessen Inhalt gerade gelesen wird */
    uint32_t top[2];                    /* die beiden Ordner im Hauptverzeichnis */
    int count, skipped, doubled;
    size_t kept;                        /* so viel Inhalt liegt schon im Arbeitsspeicher */
} load_t;

static bool load_visit(void *ctx, const char *name, const fat_file_t *file)
{
    load_t *l = ctx;
    if (name[0] == '.')
        return true;                    /* Hilfsdateien anderer Systeme (.DS_Store ...) */

    /*
     * Zwei Einträge für denselben Inhalt: Beim Verschieben fiel der Strom aus.
     * Einer muss weg - würde man eine der "beiden" Dateien löschen, wäre sonst
     * auch der Inhalt der anderen verloren.
     */
    size_t bytes = file->directory ? 0 : file->size;
    bool usable = !file->first_cluster ||
                  (file->first_cluster != l->top[0] && file->first_cluster != l->top[1]);
    for (const loaded_t *other = l->first; other && file->first_cluster; other = other->next) {
        if (other->cluster != file->first_cluster)
            continue;
        if (other->folder == file->directory && other->size == bytes) {
            fat_unlink(l->fs, file);
            if (other->folder)
                fat_fix_parent(l->fs, other->cluster, other->dir_cluster);
            l->doubled++;
            return true;
        }
        usable = false;                 /* das kommt nicht vom Verschieben: Finger weg */
    }

    size_t before = strlen(l->parent->path);
    size_t need = before + (before > 0) + strlen(name) + 1;
    loaded_t *item = usable && need <= FS_PATH_MAX && l->count < FS_MAX_FILES
                         ? kzalloc(sizeof(*item)) : NULL;
    if (!item) {
        l->parent->unseen++;
        l->skipped++;
        return true;
    }
    ksnprintf(item->path, sizeof(item->path), "%s%s%s", l->parent->path, before ? "/" : "", name);
    item->cluster = file->first_cluster;
    item->dir_cluster = file->dir_cluster;
    item->folder = file->directory;
    item->trashed = l->parent->trashed;
    item->size = bytes;
    if (!item->folder && bytes <= FS_KEEP_MAX && l->kept + bytes <= FS_KEEP_TOTAL &&
        load_file(l->fs, file, FS_KEEP_MAX, &item->data, &item->size))
        l->kept += bytes;
    *l->end = item;
    l->end = &item->next;
    l->count++;
    return true;
}

/*
 * Liest einen der Ordner im Hauptverzeichnis mit allem, was darin ist. Liefert,
 * wie viel ganz oben darin sich nicht zeigen lässt.
 */
static int load_all(load_t *l, uint32_t cluster, bool trashed)
{
    loaded_t top = { .folder = true, .trashed = trashed };
    loaded_t **from = l->end;           /* hier beginnt gleich der erste Fund */
    if (!cluster)
        return 0;
    l->parent = &top;
    bool ok = fat_list(l->fs, cluster, load_visit, l);
    for (loaded_t *item = *from; item; item = item->next) {
        l->parent = item;
        if (item->folder && !fat_list(l->fs, item->cluster, load_visit, l))
            item->unseen++;             /* nicht lesbar: Was darin ist, weiß niemand */
    }
    return top.unseen + !ok;
}

static void storage_task(void *arg)
{
    (void)arg;
    /* Der USB-Stick meldet sich erst einige Zeit nach dem Start. */
    for (;;) {
        fat_t fs;
        fat_file_t dir;
        load_t l = { .fs = &fs };
        int unseen[2] = { 0, 0 };
        l.end = &l.first;

        storage_lock();
        bool found = storage_mount_home(&fs);
        if (found) {
            available = true;
            if (open_folder(&fs, fs.root_cluster, STORAGE_FILES, false, &dir))
                l.top[0] = dir.first_cluster;
            if (open_folder(&fs, fs.root_cluster, STORAGE_TRASH, false, &dir))
                l.top[1] = dir.first_cluster;
            unseen[0] = load_all(&l, l.top[0], false);
            unseen[1] = load_all(&l, l.top[1], true);
            release(&fs, l.doubled > 0);
        }
        storage_unlock();

        if (found) {
            int loaded = 0;
            for (loaded_t *item = l.first; item; ) {
                loaded_t *next = item->next;
                if (fs_adopt(item->path, item->trashed, item->folder, item->data, item->size,
                             item->unseen) == FS_OK) {
                    loaded += !item->trashed && !item->folder;
                } else {
                    kfree(item->data);
                    l.skipped++;
                }
                kfree(item);
                item = next;
            }
            for (int i = 0; i < 2; i++)
                fs_adopt("", i == 1, true, NULL, 0, unseen[i]);
            klog("Dateien: %d vom %s geladen (Ordner %s)\n", loaded,
                 home.valid && home.dev->internal ? "internen Datenträger" : "USB-Stick",
                 STORAGE_FILES);
            if (l.skipped)
                klog("Dateien: %d nicht angezeigt (zu viele oder Name nicht darstellbar)\n",
                     l.skipped);
            if (l.doubled)
                klog("Dateien: %d doppelte Einträge nach einem unterbrochenen Verschieben "
                     "entfernt\n", l.doubled);
            fs_storage_ready();
            return;
        }
        task_sleep(1000);
    }
}

void storage_init(void)
{
    task_create("dateien", storage_task, NULL, NULL);
}
