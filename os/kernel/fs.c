#include "fs.h"
#include "console.h"
#include "cpu.h"
#include "fat.h"
#include "memory.h"
#include "storage.h"
#include "string.h"
#include "task.h"

static file_t files[FS_MAX_FILES];
static volatile uint32_t generation;

uint32_t fs_generation(void)
{
    return generation;
}

/* --- Sperre: Änderungen laufen nacheinander ------------------------------------------- */

static bool locked;
static uint32_t lock_owner;

static void lock(void)
{
    for (;;) {
        uint64_t flags = irq_save();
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

static void unlock(void)
{
    locked = false;
}

/* --- Namen --------------------------------------------------------------------------- */

static file_t *find_in(const char *name, bool trashed)
{
    if (!*name)
        return NULL;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (files[i].used && files[i].trashed == trashed &&
            fat_same_name(files[i].name, name))
            return &files[i];
    }
    return NULL;
}

static file_t *find(const char *name)
{
    return find_in(name, false);
}

/* Erlaubt ist, was auch auf dem Stick (FAT32) und unter Windows geht. */
static bool valid_name(const char *name)
{
    size_t len = strlen(name);
    if (len == 0 || len >= FS_NAME_MAX || name[0] == '.' ||
        name[len - 1] == '.')
        return false;
    for (; *name; name++) {
        unsigned char c = (unsigned char)*name;
        if (c <= ' ' || c == 127 || c == '/' || c == '\\' || c == ':' ||
            c == '*' || c == '?' || c == '"' || c == '<' || c == '>' ||
            c == '|' || c >= 0xF0)
            return false;
    }
    return true;
}

const file_t *fs_find(const char *name)
{
    return find(name);
}

const file_t *fs_entry(int index)
{
    if (index < 0 || index >= FS_MAX_FILES || !files[index].used || files[index].trashed)
        return NULL;
    return &files[index];
}

const file_t *fs_trash_entry(int index)
{
    if (index < 0 || index >= FS_MAX_FILES || !files[index].used || !files[index].trashed)
        return NULL;
    return &files[index];
}

const char *fs_error_text(int error)
{
    switch (error) {
    case FS_OK:            return "in Ordnung";
    case FS_ERR_NAME:      return "ungültiger Dateiname";
    case FS_ERR_FULL:      return "zu viele Dateien";
    case FS_ERR_NOT_FOUND: return "Datei nicht gefunden";
    case FS_ERR_SIZE:      return "Datei zu groß";
    case FS_ERR_EXISTS:    return "den Namen gibt es schon";
    case FS_ERR_STORAGE:   return "der Datenträger nimmt es nicht an";
    default:               return "nicht genug Speicher";
    }
}

/* --- Ändern --------------------------------------------------------------------------- */

static file_t *new_entry(const char *name)
{
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (!files[i].used) {
            memset(&files[i], 0, sizeof(files[i]));
            strlcpy(files[i].name, name, FS_NAME_MAX);
            return &files[i];
        }
    }
    return NULL;
}

int fs_write(const char *name, const char *data, size_t len, bool append)
{
    if (!valid_name(name))
        return FS_ERR_NAME;

    lock();
    int result = FS_OK;
    file_t *f = find(name);
    size_t old_size = (f && append) ? f->size : 0;
    size_t new_size = old_size + len;

    /* Immer in einen neuen Puffer - der Eintrag zeigt nie auf halbfertige Daten. */
    char *buf = new_size <= FS_FILE_MAX ? kmalloc(new_size + 1) : NULL;
    if (new_size > FS_FILE_MAX)
        result = FS_ERR_SIZE;
    else if (!buf)
        result = FS_ERR_MEMORY;
    else if (!f && !(f = new_entry(name)))
        result = FS_ERR_FULL;

    if (result == FS_OK) {
        if (old_size)
            memcpy(buf, f->data, old_size);
        memcpy(buf + old_size, data, len);
        buf[new_size] = '\0';

        uint64_t flags = irq_save();
        char *old = f->data;
        f->data = buf;
        f->size = new_size;
        f->capacity = new_size + 1;
        f->used = true;
        f->builtin = false;
        irq_restore(flags);
        kfree(old);
        f->saved = storage_save(STORAGE_FILES, f->name, f->data, f->size);
        generation++;
    } else {
        kfree(buf);
    }
    unlock();
    return result;
}

static const char *folder_of(bool trashed)
{
    return trashed ? STORAGE_TRASH : STORAGE_FILES;
}

/* Löscht einen Eintrag endgültig (mit gehaltener Sperre). */
static void erase(file_t *f)
{
    char stored[FS_NAME_MAX];
    const char *folder = folder_of(f->trashed);
    bool on_stick = !f->builtin;
    strlcpy(stored, f->name, sizeof(stored));

    uint64_t flags = irq_save();
    char *data = f->data;
    memset(f, 0, sizeof(*f));
    irq_restore(flags);
    kfree(data);
    if (on_stick)
        storage_remove(folder, stored);
    generation++;
}

int fs_remove(const char *name)
{
    lock();
    file_t *f = find(name);
    if (f)
        erase(f);
    unlock();
    return f ? FS_OK : FS_ERR_NOT_FOUND;
}

/* --- Umbenennen und Papierkorb ----------------------------------------------------------- */

/* Der erste freie Name nach dem Muster "name.txt", "name-2.txt", "name-3.txt" ... */
static bool free_name(const char *wanted, bool trashed, char *out)
{
    size_t len = strlen(wanted), stem = len;
    for (size_t i = len; i-- > 1; ) {
        if (wanted[i] == '.') {
            stem = i;                   /* die Endung bleibt am Ende stehen */
            break;
        }
    }
    strlcpy(out, wanted, FS_NAME_MAX);
    for (unsigned n = 2; find_in(out, trashed); n++) {
        char number[12];
        int digits = ksnprintf(number, sizeof(number), "-%u", n);
        size_t ending = len - stem, keep = stem;
        if (n > FS_MAX_FILES + 1 || ending + (size_t)digits + 1 >= FS_NAME_MAX)
            return false;
        if (keep + (size_t)digits + ending >= FS_NAME_MAX)
            keep = FS_NAME_MAX - 1 - (size_t)digits - ending;
        while (keep > 0 && ((uint8_t)wanted[keep] & 0xC0) == 0x80)
            keep--;                     /* kein Zeichen in der Mitte teilen */
        memcpy(out, wanted, keep);
        memcpy(out + keep, number, (size_t)digits);
        memcpy(out + keep + digits, wanted + stem, ending + 1);
    }
    return true;
}

bool fs_unique_name(const char *wanted, char *out)
{
    if (!valid_name(wanted))
        return false;
    lock();
    bool ok = free_name(wanted, false, out);
    unlock();
    return ok;
}

/*
 * Gibt einem Eintrag einen neuen Platz: anderer Name, anderer Ordner oder
 * beides (mit gehaltener Sperre). Auf dem Datenträger entsteht erst die neue
 * Datei, dann verschwindet die alte - geht etwas schief, ist die alte noch da
 * und alles bleibt, wie es war.
 */
static int move(file_t *f, const char *name, bool trashed)
{
    char old_name[FS_NAME_MAX];
    bool old_trashed = f->trashed;
    bool same_file = old_trashed == trashed && fat_same_name(f->name, name);
    strlcpy(old_name, f->name, sizeof(old_name));

    if (!f->builtin && same_file && strcmp(f->name, name) != 0) {
        /*
         * Nur Groß- und Kleinschreibung ändert sich: Für den Datenträger ist
         * das derselbe Name, die alte Datei muss also zuerst weg. Scheitert
         * das Neuschreiben, liegt der Inhalt noch im Arbeitsspeicher.
         */
        if (f->saved && !storage_remove(folder_of(trashed), old_name))
            return FS_ERR_STORAGE;
        f->saved = storage_save(folder_of(trashed), name, f->data, f->size);
    } else if (!f->builtin && !same_file) {
        /*
         * Auf dem Datenträger kann mehr liegen, als hier in der Liste steht -
         * etwa eine Datei, die zum Laden zu groß war. Die wird nicht überschrieben.
         */
        if (storage_exists(folder_of(trashed), name))
            return FS_ERR_EXISTS;
        bool stored = storage_save(folder_of(trashed), name, f->data, f->size);
        if (!stored && f->saved) {
            storage_remove(folder_of(trashed), name);   /* Halbfertiges wegräumen */
            return FS_ERR_STORAGE;
        }
        if (f->saved)
            storage_remove(folder_of(old_trashed), old_name);
        f->saved = stored;
    }

    uint64_t flags = irq_save();
    strlcpy(f->name, name, FS_NAME_MAX);
    f->trashed = trashed;
    irq_restore(flags);
    generation++;
    return FS_OK;
}

int fs_rename(const char *old_name, const char *new_name)
{
    if (!valid_name(new_name))
        return FS_ERR_NAME;
    lock();
    file_t *f = find(old_name), *other = find(new_name);
    int result = !f ? FS_ERR_NOT_FOUND
               : other && other != f ? FS_ERR_EXISTS
               : FS_OK;
    if (result == FS_OK) {
        /* Der mitgelieferte Text wird mit einem eigenen Namen zu einer eigenen Datei. */
        bool builtin = f->builtin;
        f->builtin = false;
        result = move(f, new_name, false);
        if (result != FS_OK)
            f->builtin = builtin;
    }
    unlock();
    return result;
}

int fs_trash(const char *name)
{
    char target[FS_NAME_MAX];
    lock();
    file_t *f = find(name);
    int result = !f ? FS_ERR_NOT_FOUND
               : !free_name(f->name, true, target) ? FS_ERR_FULL
               : move(f, target, true);
    unlock();
    return result;
}

int fs_restore(const char *trash_name, char *out)
{
    char target[FS_NAME_MAX];
    lock();
    file_t *f = find_in(trash_name, true);
    int result = !f ? FS_ERR_NOT_FOUND
               : !free_name(f->name, false, target) ? FS_ERR_FULL
               : move(f, target, false);
    unlock();
    if (result == FS_OK && out)
        strlcpy(out, target, FS_NAME_MAX);
    return result;
}

int fs_purge(const char *trash_name)
{
    lock();
    file_t *f = find_in(trash_name, true);
    if (f)
        erase(f);
    unlock();
    return f ? FS_OK : FS_ERR_NOT_FOUND;
}

int fs_empty_trash(void)
{
    int count = 0;
    lock();
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (files[i].used && files[i].trashed) {
            erase(&files[i]);
            count++;
        }
    }
    unlock();
    return count;
}

int fs_read(const char *name, char **data, size_t *size)
{
    lock();
    const file_t *f = find(name);
    int result = f ? FS_OK : FS_ERR_NOT_FOUND;
    *data = NULL;
    *size = 0;
    if (f) {
        *data = kmalloc(f->size + 1);
        if (*data) {
            memcpy(*data, f->data, f->size);
            (*data)[f->size] = '\0';
            *size = f->size;
        } else {
            result = FS_ERR_MEMORY;
        }
    }
    unlock();
    return result;
}

/* --- Zusammenspiel mit dem Stick --------------------------------------------------------- */

int fs_adopt(const char *name, char *data, size_t size, bool trashed)
{
    if (!valid_name(name))
        return FS_ERR_NAME;

    lock();
    int result = FS_OK;
    file_t *f = find_in(name, trashed);
    if (f && !f->builtin) {
        result = FS_ERR_FULL;           /* inzwischen neu angelegt: die bleibt */
    } else if (!f && !(f = new_entry(name))) {
        result = FS_ERR_FULL;
    } else {
        data[size] = '\0';
        kfree(f->data);
        strlcpy(f->name, name, FS_NAME_MAX);
        f->data = data;
        f->size = size;
        f->capacity = size + 1;
        f->saved = true;
        f->builtin = false;
        f->trashed = trashed;
        f->used = true;
        generation++;
    }
    unlock();
    return result;
}

void fs_storage_ready(void)
{
    lock();
    for (int i = 0; i < FS_MAX_FILES; i++) {
        file_t *f = &files[i];
        if (f->used && !f->saved && !f->builtin)
            f->saved = storage_save(folder_of(f->trashed), f->name, f->data, f->size);
    }
    generation++;
    unlock();
}

void fs_init(void)
{
    static const char welcome[] =
        "Willkommen bei HelloOS!\n"
        "\n"
        "Deine Dateien liegen im Arbeitsspeicher und werden auf dem Datenträger\n"
        "gesichert, von dem HelloOS gestartet wurde (Ordner DATEIEN).\n"
        "Das Programm \"Dateien\" zeigt sie; ein Doppelklick öffnet sie.\n"
        "\n"
        "Probier mal:\n"
        "  - Rechtsklick auf eine Datei oder auf den Desktop\n"
        "  - ein Fenster an den linken oder rechten Bildschirmrand ziehen\n"
        "  - Windows-Taste: Startmenü, Windows+D: Desktop zeigen\n"
        "  - im Terminal: write notiz.txt Hallo Welt, dann ls\n";
    file_t *f = new_entry("willkommen.txt");
    f->data = kmalloc(sizeof(welcome));
    if (!f->data)
        return;
    memcpy(f->data, welcome, sizeof(welcome));
    f->size = sizeof(welcome) - 1;
    f->capacity = sizeof(welcome);
    f->used = true;
    f->builtin = true;
}
