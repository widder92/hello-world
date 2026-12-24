#include "fs.h"
#include "console.h"
#include "cpu.h"
#include "fat.h"
#include "memory.h"
#include "storage.h"
#include "string.h"
#include "task.h"

#define ORIGINS "papierkorb.txt"        /* im Ordner HELLOOS: woher das Gelöschte kam */

static file_t files[FS_MAX_FILES];
static volatile uint32_t generation;
static int top_unseen[2];               /* oberste Ebene: eigene Dateien, Papierkorb */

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

/* --- Pfade --------------------------------------------------------------------------- */

const char *fs_base_name(const char *path)
{
    const char *name = path;
    for (; *path; path++) {
        if (*path == '/')
            name = path + 1;
    }
    return name;
}

void fs_parent(const char *path, char *out)
{
    size_t len = (size_t)(fs_base_name(path) - path);
    len = len > 0 ? len - 1 : 0;
    if (len >= FS_PATH_MAX)
        len = 0;
    memmove(out, path, len);
    out[len] = '\0';
}

bool fs_join(const char *folder, const char *name, char *out)
{
    size_t a = strlen(folder), b = strlen(name);
    if (a + (a > 0) + b >= FS_PATH_MAX)
        return false;
    memmove(out + a + (a > 0), name, b + 1);
    if (a > 0) {
        memmove(out, folder, a);
        out[a] = '/';
    }
    return true;
}

static bool separator(char c)
{
    return c == '/' || c == '\\';
}

bool fs_resolve(const char *folder, const char *text, char *out)
{
    char path[FS_PATH_MAX] = "";
    if (!separator(*text))
        strlcpy(path, folder, sizeof(path));
    size_t len = strlen(path);

    while (*text) {
        size_t n = 0;
        while (text[n] && !separator(text[n]))
            n++;
        if (n == 2 && text[0] == '.' && text[1] == '.') {
            fs_parent(path, path);
            len = strlen(path);
        } else if (n > 0 && !(n == 1 && text[0] == '.')) {
            if (len + (len > 0) + n >= sizeof(path))
                return false;
            if (len > 0)
                path[len++] = '/';
            memcpy(path + len, text, n);
            len += n;
            path[len] = '\0';
        }
        text += n;
        while (separator(*text))
            text++;
    }
    strlcpy(out, path, FS_PATH_MAX);
    return true;
}

bool fs_inside(const char *path, const char *folder)
{
    size_t n = strlen(folder);
    return n == 0 || (strlen(path) > n && path[n] == '/' && memcmp(path, folder, n) == 0);
}

bool fs_next_path(const char **paths, char *out)
{
    size_t n = 0;
    const char *p = *paths;
    if (!*p)
        return false;
    for (; *p && *p != '\n'; p++) {
        if (n + 1 < FS_PATH_MAX)
            out[n++] = *p;
    }
    out[n] = '\0';
    *paths = *p ? p + 1 : p;
    return true;
}

int fs_count_paths(const char *paths)
{
    int n = 0;
    for (; *paths; paths++)
        n += *paths == '\n';
    return n;
}

const char *fs_child(const file_t *f, const char *folder)
{
    if (!fs_inside(f->path, folder))
        return NULL;
    const char *name = f->path + strlen(folder) + (*folder != '\0');
    for (const char *p = name; *p; p++) {
        if (*p == '/')
            return NULL;                /* liegt tiefer */
    }
    return name;
}

/* --- Suchen -------------------------------------------------------------------------- */

static file_t *find_in(const char *path, bool trashed)
{
    if (!*path)
        return NULL;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (files[i].used && files[i].trashed == trashed &&
            fat_same_name(files[i].path, path))
            return &files[i];
    }
    return NULL;
}

static file_t *find(const char *path)
{
    return find_in(path, false);
}

/* Der nächste Eintrag irgendwo in diesem Ordner; am Anfang ist *index 0. */
static file_t *next_inside(const char *folder, bool trashed, int *index)
{
    while (*index < FS_MAX_FILES) {
        file_t *f = &files[(*index)++];
        if (f->used && f->trashed == trashed && fs_inside(f->path, folder))
            return f;
    }
    return NULL;
}

bool fs_is_litter(const char *name)
{
    return (name[0] == '.' && name[1] == '_') || strcmp(name, ".DS_Store") == 0;
}

/* Erlaubt ist, was auch auf dem Stick (FAT32) und unter Windows geht. */
bool fs_valid_name(const char *name)
{
    size_t len = strlen(name);
    if (len == 0 || len >= FS_NAME_MAX || name[0] == ' ' || name[len - 1] == '.' ||
        name[len - 1] == ' ' || fs_is_litter(name))
        return false;                   /* damit auch nicht "." und ".." */
    for (; *name; name++) {
        unsigned char c = (unsigned char)*name;
        if (c < ' ' || c == 127 || c == '/' || c == '\\' || c == ':' ||
            c == '*' || c == '?' || c == '"' || c == '<' || c == '>' ||
            c == '|' || c >= 0xF0)
            return false;
    }
    return true;
}

/*
 * Prüft, ob an diesem Pfad etwas entstehen kann: Der Name muss gehen, sein
 * Ordner da sein. out bekommt den Pfad so, wie die Ordner geschrieben sind.
 */
static int place_for(const char *path, bool trashed, char *out)
{
    char folder[FS_PATH_MAX];
    const char *name = fs_base_name(path), *in = "";
    if (strlen(path) >= FS_PATH_MAX)
        return FS_ERR_LONG;
    if (!fs_valid_name(name))
        return FS_ERR_NAME;
    fs_parent(path, folder);
    if (name != path) {
        const file_t *parent = find_in(folder, trashed);
        if (!parent || !parent->folder)
            return FS_ERR_NO_FOLDER;
        in = parent->path;
    }
    return fs_join(in, name, out) ? FS_OK : FS_ERR_LONG;
}

const file_t *fs_find(const char *path)
{
    return find(path);
}

bool fs_is_folder(const char *path)
{
    const file_t *f = find(path);
    return !*path || (f && f->folder);
}

const file_t *fs_entry(int index)
{
    if (index < 0 || index >= FS_MAX_FILES || !files[index].used || files[index].trashed)
        return NULL;
    return &files[index];
}

const file_t *fs_trash_entry(int index)
{
    if (index < 0 || index >= FS_MAX_FILES || !files[index].used || !files[index].trashed ||
        !fs_child(&files[index], ""))
        return NULL;
    return &files[index];
}

void fs_trash_origin(int index, char *out)
{
    out[0] = '\0';
    uint64_t flags = irq_save();        /* sonst könnte der Text mittendrin frei werden */
    const file_t *f = fs_trash_entry(index);
    if (f && f->origin)
        strlcpy(out, f->origin, FS_PATH_MAX);
    irq_restore(flags);
}

int fs_free_entries(void)
{
    int n = 0;
    for (int i = 0; i < FS_MAX_FILES; i++)
        n += !files[i].used;
    return n;
}

int fs_unseen(const char *folder, bool trashed)
{
    if (!*folder)
        return top_unseen[trashed];
    const file_t *f = find_in(folder, trashed);
    return f ? f->unseen : 0;
}

const char *fs_error_text(int error)
{
    switch (error) {
    case FS_OK:             return "in Ordnung";
    case FS_ERR_NAME:       return "der Name ist nicht erlaubt";
    case FS_ERR_FULL:       return "zu viele Dateien";
    case FS_ERR_NOT_FOUND:  return "nicht gefunden";
    case FS_ERR_SIZE:       return "Datei zu groß";
    case FS_ERR_EXISTS:     return "den Namen gibt es schon";
    case FS_ERR_STORAGE:    return "der Datenträger nimmt es nicht an";
    case FS_ERR_NO_FOLDER:  return "den Ordner gibt es nicht";
    case FS_ERR_IS_FOLDER:  return "das ist ein Ordner";
    case FS_ERR_NOT_EMPTY:  return "der Ordner ist nicht leer";
    case FS_ERR_INSIDE:     return "ein Ordner passt nicht in sich selbst";
    case FS_ERR_READ:       return "vom Datenträger nicht lesbar";
    case FS_ERR_UNSEEN:     return "darin liegt etwas, das HelloOS nicht anzeigen kann";
    case FS_ERR_LONG:       return "der Pfad wird zu lang";
    default:                return "nicht genug Speicher";
    }
}

/* --- Bausteine (alle mit gehaltener Sperre) --------------------------------------------- */

static const char *place_of(bool trashed)
{
    return trashed ? STORAGE_TRASH : STORAGE_FILES;
}

/*
 * Ist der Pfad vergeben? Auf dem Datenträger kann mehr liegen, als hier in der
 * Liste steht - auch das soll niemand versehentlich überschreiben.
 */
static bool taken(const char *path, bool trashed)
{
    return find_in(path, trashed) || storage_exists(place_of(trashed), path);
}

static char *copy_text(const char *text)
{
    size_t size = strlen(text) + 1;
    char *copy = kmalloc(size);
    if (copy)
        memcpy(copy, text, size);
    return copy;
}

/* Belegt wird der Platz erst, wenn der Aufrufer used setzt. */
static file_t *new_entry(const char *path)
{
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (!files[i].used) {
            memset(&files[i], 0, sizeof(files[i]));
            strlcpy(files[i].path, path, FS_PATH_MAX);
            return &files[i];
        }
    }
    return NULL;
}

/* Gibt einem Eintrag neuen Inhalt (kmalloc); der alte wird frei. */
static void set_content(file_t *f, char *data, size_t size)
{
    uint64_t flags = irq_save();
    char *old = f->data;
    f->data = data;
    f->size = size;
    f->used = true;
    irq_restore(flags);
    kfree(old);
}

/*
 * Beim Sichern entstehen auf dem Datenträger auch die Ordner, in denen etwas
 * liegt - selbst dann, wenn für die Datei danach kein Platz mehr war.
 */
static void check_folders_above(const char *path, bool trashed)
{
    for (int i = 0; i < FS_MAX_FILES; i++) {
        file_t *f = &files[i];
        if (f->used && f->folder && !f->stored && f->trashed == trashed &&
            fs_inside(path, f->path))
            f->saved = f->stored = storage_exists(place_of(trashed), f->path);
    }
}

/* Sichert einen Eintrag auf dem Datenträger, wenn er dort noch nicht so liegt. */
static void save(file_t *f)
{
    if (f->saved || f->builtin)
        return;
    f->saved = f->folder ? storage_make_folder(place_of(f->trashed), f->path)
                         : storage_save(place_of(f->trashed), f->path, f->data, f->size);
    f->stored = f->stored || f->saved;
    check_folders_above(f->path, f->trashed);
    if (!f->saved)
        return;
    if (!f->folder && f->size > FS_KEEP_MAX)
        set_content(f, NULL, f->size);  /* Großes liest fs_read() bei Bedarf wieder */
}

/* Der Inhalt als neuer Puffer (kfree) mit Nullbyte dahinter - von dort, wo er gerade liegt. */
static int content_of(const file_t *f, char **data, size_t *size)
{
    *data = NULL;
    *size = 0;
    if (f->folder)
        return FS_ERR_IS_FOLDER;
    if (f->size > FS_FILE_MAX)
        return FS_ERR_SIZE;
    if (!f->data)
        return storage_load(place_of(f->trashed), f->path, FS_FILE_MAX, data, size) ? FS_OK
                                                                                    : FS_ERR_READ;
    *data = kmalloc(f->size + 1);
    if (!*data)
        return FS_ERR_MEMORY;
    memcpy(*data, f->data, f->size);
    (*data)[f->size] = '\0';
    *size = f->size;
    return FS_OK;
}

/* Legt eine Datei mit diesem Inhalt an (data gehört danach dem Eintrag). */
static int add_file(const char *path, char *data, size_t size)
{
    char place[FS_PATH_MAX];
    int result = place_for(path, false, place);
    if (result == FS_OK && taken(place, false))
        result = FS_ERR_EXISTS;
    file_t *f = result == FS_OK ? new_entry(place) : NULL;
    if (!f) {
        kfree(data);
        return result == FS_OK ? FS_ERR_FULL : result;
    }
    set_content(f, data, size);
    save(f);
    generation++;
    return FS_OK;
}

/* Legt einen Ordner an und, was darüber noch fehlt. */
static int add_folders(const char *path)
{
    char part[FS_PATH_MAX], place[FS_PATH_MAX];
    if (strlen(path) >= FS_PATH_MAX)
        return FS_ERR_LONG;
    for (size_t i = 0; ; i++) {
        if (path[i] && path[i] != '/')
            continue;
        memcpy(part, path, i);
        part[i] = '\0';
        file_t *f = find(part);
        if (f && !f->folder)
            return FS_ERR_EXISTS;
        if (!f) {
            int result = place_for(part, false, place);
            if (result != FS_OK)
                return result;
            if (taken(place, false))
                return FS_ERR_EXISTS;
            f = new_entry(place);
            if (!f)
                return FS_ERR_FULL;
            f->folder = true;
            f->used = true;
            save(f);
            generation++;
        }
        if (!path[i])
            return FS_OK;
    }
}

/* Nimmt einen Eintrag aus der Liste. */
static void forget(file_t *f)
{
    uint64_t flags = irq_save();
    char *data = f->data, *origin = f->origin;
    memset(f, 0, sizeof(*f));
    irq_restore(flags);
    kfree(data);
    kfree(origin);
}

/* Liegt in diesem Ordner (oder tiefer) etwas, das in der Liste fehlt? */
static bool hides_something(const file_t *folder)
{
    int index = 0;
    if (folder->unseen)
        return true;
    for (const file_t *f; (f = next_inside(folder->path, folder->trashed, &index)); ) {
        if (f->unseen)
            return true;
    }
    return false;
}

/* Löscht einen Eintrag endgültig, einen Ordner mit allem darin. */
static int erase(file_t *f)
{
    char path[FS_PATH_MAX];
    bool trashed = f->trashed, folder = f->folder;
    strlcpy(path, f->path, sizeof(path));

    /* Was niemand sehen konnte, soll auch nicht unbemerkt verschwinden. */
    if (folder && hides_something(f))
        return FS_ERR_UNSEEN;
    if (f->stored && !storage_remove(place_of(trashed), path, folder))
        return FS_ERR_STORAGE;

    forget(f);
    int index = 0;
    for (file_t *g; folder && (g = next_inside(path, trashed, &index)); )
        forget(g);
    generation++;
    return FS_OK;
}

/* Der erste freie Pfad nach dem Muster "name.txt", "name-2.txt", "name-3.txt" ... */
static bool free_path(const char *wanted, bool folder, bool trashed, char *out)
{
    const char *name = fs_base_name(wanted);
    size_t before = (size_t)(name - wanted), len = strlen(name), stem = len;
    size_t most = FS_PATH_MAX - before < FS_NAME_MAX ? FS_PATH_MAX - before : FS_NAME_MAX;
    if (before + len >= FS_PATH_MAX)
        return false;
    for (size_t i = len; !folder && i-- > 1; ) {
        if (name[i] == '.') {
            stem = i;                   /* die Endung bleibt am Ende stehen */
            break;
        }
    }
    strlcpy(out, wanted, FS_PATH_MAX);
    for (unsigned n = 2; taken(out, trashed); n++) {
        char number[12];
        int digits = ksnprintf(number, sizeof(number), "-%u", n);
        size_t ending = len - stem, keep = stem;
        if (n > FS_MAX_FILES + 1 || ending + (size_t)digits + 1 >= most)
            return false;
        if (keep + (size_t)digits + ending >= most)
            keep = most - 1 - (size_t)digits - ending;
        while (keep > 0 && ((uint8_t)name[keep] & 0xC0) == 0x80)
            keep--;                     /* kein Zeichen in der Mitte teilen */
        memcpy(out + before, name, keep);
        memcpy(out + before + keep, number, (size_t)digits);
        memcpy(out + before + keep + digits, name + stem, ending + 1);
    }
    return true;
}

/*
 * Gibt einem Eintrag einen neuen Platz: anderer Name, anderer Ordner, hinein
 * in den Papierkorb oder heraus. Ein Ordner nimmt alles mit, was in ihm liegt.
 * Auf dem Datenträger wandert nur der Name; geht dabei etwas schief, bleibt
 * alles, wie es war.
 */
static int relocate(file_t *f, const char *target, bool trashed)
{
    char old[FS_PATH_MAX], path[FS_PATH_MAX];
    bool old_trashed = f->trashed;
    strlcpy(old, f->path, sizeof(old));
    if (old_trashed == trashed && strcmp(old, target) == 0)
        return FS_OK;

    size_t old_len = strlen(old), new_len = strlen(target);
    int index = 0;
    for (const file_t *g; (g = next_inside(old, old_trashed, &index)); ) {
        if (strlen(g->path) - old_len + new_len >= FS_PATH_MAX)
            return FS_ERR_LONG;
    }

    /* Ändert sich nur Groß und klein, ist der neue Name natürlich schon da. */
    if (!(old_trashed == trashed && fat_same_name(old, target)) && taken(target, trashed))
        return FS_ERR_EXISTS;
    bool moved = !f->stored || storage_move(place_of(old_trashed), old, place_of(trashed), target);
    check_folders_above(target, trashed);
    if (!moved)
        return FS_ERR_STORAGE;

    index = 0;
    for (file_t *g = f; g; g = next_inside(old, old_trashed, &index)) {
        ksnprintf(path, sizeof(path), "%s%s", target, g->path + old_len);
        uint64_t flags = irq_save();
        strlcpy(g->path, path, FS_PATH_MAX);
        g->trashed = trashed;
        irq_restore(flags);
    }
    save(f);
    index = 0;
    for (file_t *g; (g = next_inside(target, trashed, &index)); )
        save(g);
    generation++;
    return FS_OK;
}

/* --- Anlegen, schreiben, lesen ------------------------------------------------------------ */

int fs_write(const char *path, const char *data, size_t len, bool append)
{
    lock();
    int result = FS_OK;
    file_t *f = find(path);
    char *old = NULL, *buf = NULL;
    size_t old_size = 0;

    if (f && f->folder)
        result = FS_ERR_IS_FOLDER;
    else if (f && append)
        result = content_of(f, &old, &old_size);
    if (result == FS_OK && old_size + len > FS_FILE_MAX)
        result = FS_ERR_SIZE;
    if (result == FS_OK && !(buf = kmalloc(old_size + len + 1)))
        result = FS_ERR_MEMORY;
    if (result == FS_OK) {
        /* Immer in einen neuen Puffer - der Eintrag zeigt nie auf halbfertige Daten. */
        if (old_size)
            memcpy(buf, old, old_size);
        memcpy(buf + old_size, data, len);
        buf[old_size + len] = '\0';
        if (f) {
            f->saved = f->builtin = false;
            set_content(f, buf, old_size + len);
            save(f);
            generation++;
        } else {
            result = add_file(path, buf, len);
        }
    }
    unlock();
    kfree(old);
    return result;
}

int fs_make_folder(const char *path)
{
    char place[FS_PATH_MAX];
    lock();
    int result = find(path) ? FS_ERR_EXISTS : place_for(path, false, place);
    if (result == FS_OK)
        result = add_folders(place);
    unlock();
    return result;
}

int fs_read(const char *path, char **data, size_t *size)
{
    *data = NULL;
    *size = 0;
    lock();
    const file_t *f = find(path);
    int result = f ? content_of(f, data, size) : FS_ERR_NOT_FOUND;
    unlock();
    return result;
}

static int remove_path(const char *path, bool contents_too)
{
    int index = 0;
    lock();
    file_t *f = find(path);
    int result = !f ? FS_ERR_NOT_FOUND
               : f->folder && !contents_too && next_inside(f->path, false, &index)
                   ? FS_ERR_NOT_EMPTY
                   : erase(f);
    unlock();
    return result;
}

int fs_remove(const char *path)
{
    return remove_path(path, false);
}

int fs_remove_all(const char *path)
{
    return remove_path(path, true);
}

bool fs_unique_path(const char *wanted, bool folder, char *out)
{
    char place[FS_PATH_MAX];
    lock();
    bool ok = place_for(wanted, false, place) == FS_OK && free_path(place, folder, false, out);
    unlock();
    return ok;
}

/* --- Verschieben und kopieren ---------------------------------------------------------------- */

int fs_move(const char *from, const char *to)
{
    char target[FS_PATH_MAX];
    lock();
    file_t *f = find(from);
    int result = f ? place_for(to, false, target) : FS_ERR_NOT_FOUND;
    if (result == FS_OK) {
        const file_t *other = find(target);
        if (other && other != f)
            result = FS_ERR_EXISTS;
        else if (f->folder && fs_inside(target, f->path))
            result = FS_ERR_INSIDE;
    }
    if (result == FS_OK) {
        /* Der mitgelieferte Text wird mit einem eigenen Namen zu einer eigenen Datei. */
        bool builtin = f->builtin;
        f->builtin = builtin && strcmp(f->path, target) == 0;
        result = relocate(f, target, false);
        if (result != FS_OK)
            f->builtin = builtin;
    }
    unlock();
    return result;
}

static int copy_file(const file_t *f, const char *target)
{
    char *data;
    size_t size;
    int result = content_of(f, &data, &size);
    return result == FS_OK ? add_file(target, data, size) : result;
}

static int copy_folder(const file_t *folder, const char *target)
{
    char path[FS_PATH_MAX], parent[FS_PATH_MAX];
    size_t len = strlen(folder->path);
    int index = 0;
    int result = hides_something(folder) ? FS_ERR_UNSEEN : add_folders(target);
    /* In der Liste kann etwas vor dem Ordner stehen, in dem es liegt. */
    for (const file_t *f; result == FS_OK && (f = next_inside(folder->path, false, &index)); ) {
        if (!fs_join(target, f->path + len + 1, path)) {
            result = FS_ERR_LONG;
        } else if (f->folder) {
            result = add_folders(path);
        } else {
            fs_parent(path, parent);
            result = add_folders(parent);
            if (result == FS_OK)
                result = copy_file(f, path);
        }
    }
    return result;
}

int fs_copy(const char *from, const char *to)
{
    char target[FS_PATH_MAX];
    lock();
    const file_t *f = find(from);
    int result = f ? place_for(to, false, target) : FS_ERR_NOT_FOUND;
    if (result == FS_OK && taken(target, false))
        result = FS_ERR_EXISTS;
    if (result == FS_OK && !f->folder) {
        result = copy_file(f, target);
    } else if (result == FS_OK && fs_inside(target, f->path)) {
        result = FS_ERR_INSIDE;
    } else if (result == FS_OK) {
        result = copy_folder(f, target);
        file_t *half = result == FS_OK ? NULL : find(target);
        if (half)
            erase(half);                /* keine halben Kopien stehen lassen */
    }
    unlock();
    return result;
}

/* --- Papierkorb ------------------------------------------------------------------------------- */

/*
 * Woher das Gelöschte kam, steht in einer kleinen Datei neben den anderen
 * Einstellungen, je Zeile: Name im Papierkorb, Tabulator, ursprünglicher Pfad.
 */
static bool origins_loaded;

static void save_origins(void)
{
    if (!origins_loaded)
        return;                         /* sonst ginge verloren, was dort schon steht */
    size_t size = 1, n = 0;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *f = fs_trash_entry(i);
        if (f && f->origin)
            size += strlen(f->path) + strlen(f->origin) + 2;
    }
    char *text = kmalloc(size);
    if (!text)
        return;
    text[0] = '\0';
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *f = fs_trash_entry(i);
        if (f && f->origin)
            n += (size_t)ksnprintf(text + n, size - n, "%s\t%s\n", f->path, f->origin);
    }
    storage_save(STORAGE_SETTINGS, ORIGINS, text, n);
    kfree(text);
}

static void load_origins(void)
{
    char *text;
    size_t size;
    if (!storage_load(STORAGE_SETTINGS, ORIGINS, 1024 * 1024, &text, &size))
        return;
    for (char *line = text; *line; ) {
        char *end = line, *tab = NULL;
        for (; *end && *end != '\n'; end++) {
            if (*end == '\t')
                tab = end;
        }
        char *next = *end ? end + 1 : end;
        *end = '\0';
        if (tab) {
            *tab = '\0';
            file_t *f = find_in(line, true);
            if (f && !f->origin && strlen(tab + 1) < FS_PATH_MAX)
                f->origin = copy_text(tab + 1);
        }
        line = next;
    }
    kfree(text);
}

int fs_trash(const char *path)
{
    char target[FS_PATH_MAX];
    lock();
    file_t *f = find(path);
    char *origin = f ? copy_text(f->path) : NULL;
    int result = !f ? FS_ERR_NOT_FOUND
               : !free_path(fs_base_name(f->path), f->folder, true, target) ? FS_ERR_FULL
               : relocate(f, target, true);
    if (result == FS_OK) {
        f->origin = origin;
        save_origins();
    } else {
        kfree(origin);
    }
    unlock();
    return result;
}

/* Etwas, das einzeln im Papierkorb liegt */
static file_t *find_trashed(const char *name)
{
    file_t *f = find_in(name, true);
    return f && fs_child(f, "") ? f : NULL;
}

int fs_restore(const char *trash_name, char *out)
{
    char wanted[FS_PATH_MAX], folder[FS_PATH_MAX], place[FS_PATH_MAX], target[FS_PATH_MAX];
    lock();
    file_t *f = find_trashed(trash_name);
    int result = f ? FS_OK : FS_ERR_NOT_FOUND;
    if (f) {
        /* Dorthin, wo es war - geht das nicht mehr, auf die oberste Ebene. */
        strlcpy(wanted, f->origin ? f->origin : f->path, sizeof(wanted));
        fs_parent(wanted, folder);
        if ((*folder && add_folders(folder) != FS_OK) ||
            place_for(wanted, false, place) != FS_OK)
            strlcpy(place, f->path, sizeof(place));
        result = free_path(place, f->folder, false, target) ? relocate(f, target, false)
                                                             : FS_ERR_FULL;
    }
    if (result == FS_OK) {
        kfree(f->origin);
        f->origin = NULL;
        save_origins();
        if (out)
            strlcpy(out, target, FS_PATH_MAX);
    }
    unlock();
    return result;
}

int fs_purge(const char *trash_name)
{
    lock();
    file_t *f = find_trashed(trash_name);
    int result = f ? erase(f) : FS_ERR_NOT_FOUND;
    if (result == FS_OK)
        save_origins();
    unlock();
    return result;
}

int fs_empty_trash(int *left)
{
    int count = 0, kept = 0;
    lock();
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (!fs_trash_entry(i))
            continue;
        if (erase(&files[i]) == FS_OK)
            count++;
        else
            kept++;
    }
    if (count)
        save_origins();
    unlock();
    if (left)
        *left = kept;
    return count;
}

/* --- Zusammenspiel mit dem Stick --------------------------------------------------------- */

int fs_adopt(const char *path, bool trashed, bool folder, char *data, size_t size, int unseen)
{
    char place[FS_PATH_MAX], parent[FS_PATH_MAX];
    lock();
    if (!*path) {
        top_unseen[trashed] += unseen;
        generation++;
        unlock();
        return FS_OK;
    }
    int result = place_for(path, trashed, place);
    file_t *f = find_in(path, trashed);

    /*
     * Liegt unter dem Namen inzwischen etwas Neues im Papierkorb, bekommt das
     * Neue einen anderen: Dort soll nie etwas überschrieben werden.
     */
    if (result == FS_OK && f && trashed && !f->saved) {
        char other[FS_PATH_MAX];
        result = free_path(f->path, f->folder, true, other) ? relocate(f, other, true)
                                                            : FS_ERR_FULL;
        f = NULL;
    }
    if (result == FS_OK && f && !f->builtin) {
        if (f->folder && folder) {      /* Ordner gibt es schon: Es ist derselbe. */
            f->saved = f->stored = true;
            f->unseen = (uint16_t)(f->unseen + unseen);
        } else if (f->folder == folder) {
            result = FS_ERR_EXISTS;     /* inzwischen neu geschrieben: Die neue Datei gilt. */
        } else {
            result = FS_ERR_IS_FOLDER;
        }
    } else if (result == FS_OK) {
        if (!f)
            f = new_entry(place);
        if (f) {
            f->saved = f->stored = true;
            f->builtin = false;
            f->folder = folder;
            f->trashed = trashed;
            f->unseen = (uint16_t)unseen;
            strlcpy(f->path, place, FS_PATH_MAX);
            set_content(f, data, size);
        } else {
            result = FS_ERR_FULL;
        }
    }
    if (result != FS_OK && result != FS_ERR_EXISTS) {
        /* Es fehlt in der Liste; sein Ordner merkt sich das. */
        fs_parent(path, parent);
        file_t *in = find_in(parent, trashed);
        if (in)
            in->unseen++;
        else if (!*parent)
            top_unseen[trashed]++;
    }
    generation++;
    unlock();
    return result;
}

void fs_storage_ready(void)
{
    lock();
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (files[i].used)
            save(&files[i]);
    }
    if (!origins_loaded) {
        load_origins();
        origins_loaded = true;
        save_origins();
    }
    generation++;
    unlock();
}

void fs_init(void)
{
    static const char welcome[] =
        "Willkommen bei HelloOS!\n"
        "\n"
        "Deine Dateien und Ordner werden auf dem Datenträger gesichert, von dem\n"
        "HelloOS gestartet wurde (dort im Ordner DATEIEN).\n"
        "Das Programm \"Dateien\" zeigt sie; ein Doppelklick öffnet sie.\n"
        "\n"
        "Probier mal:\n"
        "  - Rechtsklick auf eine Datei oder auf den Desktop\n"
        "  - in \"Dateien\" einen Ordner anlegen und Dateien hineinziehen\n"
        "  - ein Fenster an den linken oder rechten Bildschirmrand ziehen\n"
        "  - Windows-Taste: Startmenü, Windows+I: Einstellungen\n"
        "  - im Terminal: write notiz.txt Hallo Welt, dann ls\n";
    file_t *f = new_entry("willkommen.txt");
    char *data = kmalloc(sizeof(welcome));
    if (!data)
        return;
    memcpy(data, welcome, sizeof(welcome));
    f->builtin = true;
    set_content(f, data, sizeof(welcome) - 1);
}
