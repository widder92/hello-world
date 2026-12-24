#include "sftp_tree.h"
#include "console.h"
#include "fat.h"
#include "fs.h"
#include "memory.h"
#include "storage.h"
#include "string.h"

typedef struct {
    tree_t *t;
    sftp_t *s;
    tree_watch_t watch;
    void *ctx;
} work_t;

static bool go_on(const work_t *w)
{
    if (!w->watch(w->ctx, w->t))
        w->t->cancelled = true;
    return !w->t->cancelled;
}

/* --- Zusammenstellen ---------------------------------------------------------------------- */

/* Hängt "Name: Grund" an eine Liste; ist sie voll, endet sie mit "...". */
static void note(char *list, size_t size, const char *name, const char *why)
{
    const size_t used = strlen(list), end = size - sizeof("; ...");
    const char *between = used ? "; " : "";
    if (used && used + strlen(name) + strlen(why) + 4 > end) {
        if (strcmp(list + used - 3, "...") != 0)
            strlcpy(list + used, "; ...", size - used);
        return;
    }
    ksnprintf(list + used, size - used, "%s%s: %s", between, *name ? name : "/", why);
}

static void leave_out(tree_t *t, const char *name, const char *why)
{
    t->left_out++;
    note(t->left_out_why, sizeof(t->left_out_why), name, why);
}

static char *copy(const char *text)
{
    size_t size = strlen(text) + 1;
    char *out = kmalloc(size);
    if (out)
        memcpy(out, text, size);
    return out;
}

/* Fügt etwas an; false: kein Speicher. */
static bool add(tree_t *t, const char *here, const char *there, int parent, bool folder,
                bool exists, uint64_t size)
{
    if (t->count == t->capacity) {
        int capacity = t->capacity ? t->capacity * 2 : 32;
        tree_item_t *items = kmalloc((size_t)capacity * sizeof(*items));
        if (!items)
            return false;
        if (t->count)
            memcpy(items, t->items, (size_t)t->count * sizeof(*items));
        kfree(t->items);
        t->items = items;
        t->capacity = capacity;
    }
    tree_item_t *item = &t->items[t->count];
    memset(item, 0, sizeof(*item));
    item->here = here ? copy(here) : NULL;
    item->there = copy(there);
    item->parent = parent;
    item->folder = folder;
    item->exists = exists;
    item->size = folder ? 0 : size;
    t->count++;                         /* auch halb: tree_free() räumt es weg */
    if ((here && !item->here) || !item->there)
        return false;
    t->fresh += !exists;
    if (!folder) {
        t->files++;
        t->bytes += size;
        t->existing += exists;
    }
    return true;
}

/* Gibt es am Ziel etwas unter diesem Namen, muss beides ein Ordner oder beides eine Datei sein. */
static bool fits(tree_t *t, const char *name, bool folder, bool exists, bool there_is_folder)
{
    if (!exists || folder == there_is_folder)
        return true;
    leave_out(t, name, there_is_folder ? "am Ziel heißt schon ein Ordner so"
                                       : "am Ziel heißt schon eine Datei so");
    return false;
}

/* --- Vom Server --- */

/* Kommt unter diesem Pfad schon etwas anderes? "A.txt" und "a.txt" sind hier dasselbe. */
static bool taken(const tree_t *t, int parent, const char *here)
{
    for (int i = t->count - 1; i >= 0 && t->items[i].parent == parent; i--) {
        if (fat_same_name(t->items[i].here, here))
            return true;
    }
    return false;
}

/*
 * Nimmt etwas vom Server in die Liste auf: Es liegt dort unter there und soll
 * in den eigenen Ordner folder. false: Es ist kein Platz mehr.
 */
static bool add_remote(tree_t *t, const sftp_entry_t *e, const char *name, const char *there,
                       const char *folder, int parent)
{
    char here[FS_PATH_MAX];
    if (e->special) {
        leave_out(t, name, "das ist weder Datei noch Ordner");
    } else if (fs_is_litter(name)) {
        leave_out(t, name, "eine Hilfsdatei von macOS");
    } else if (!fs_valid_name(name)) {
        leave_out(t, name, "so darf hier nichts heißen");
    } else if (!fs_join(folder, name, here)) {
        leave_out(t, name, fs_error_text(FS_ERR_LONG));
    } else if (taken(t, parent, here)) {
        leave_out(t, name, "den Namen gibt es zweimal, nur anders geschrieben");
    } else if (!e->directory && e->size > FS_FILE_MAX) {
        leave_out(t, name, "über 32 MB");
    } else {
        const file_t *f = fs_find(here);
        if (!fits(t, name, e->directory, f != NULL, f && f->folder))
            return true;
        t->crowded = !f && t->fresh >= fs_free_entries();
        return !t->crowded && add(t, here, there, parent, e->directory, f != NULL, e->size);
    }
    return true;
}

/* Nimmt den Inhalt des Ordners index auf. */
static bool expand_remote(const work_t *w, int index, const char **why)
{
    tree_t *t = w->t;
    char there[1024];
    sftp_entry_t *entries;
    int count;
    if (!sftp_list(w->s, t->items[index].there, &entries, &count)) {
        leave_out(t, fs_base_name(t->items[index].there), sftp_error(w->s));
        *why = sftp_error(w->s);
        return sftp_alive(w->s);
    }
    bool ok = true;
    for (int i = 0; ok && i < count; i++) {
        const sftp_entry_t *e = &entries[i];
        if (e->link && e->directory) {  /* könnte im Kreis führen */
            leave_out(t, e->name, "eine Verknüpfung mit einem Ordner");
            continue;
        }
        sftp_join(t->items[index].there, e->name, there, sizeof(there));
        if (strlen(there) + 1 == sizeof(there))
            leave_out(t, e->name, fs_error_text(FS_ERR_LONG));
        else
            ok = add_remote(t, e, e->name, there, t->items[index].here, index);
    }
    kfree(entries);
    return ok;
}

/* --- Zum Server --- */

static bool add_own(tree_t *t, const file_t *f, const char *folder, const char *name, int parent,
                    const sftp_entry_t *existing)
{
    char there[1024];
    sftp_join(folder, name, there, sizeof(there));
    if (strlen(there) + 1 == sizeof(there)) {
        leave_out(t, name, fs_error_text(FS_ERR_LONG));
        return true;
    }
    if (!fits(t, name, f->folder, existing != NULL, existing && existing->directory))
        return true;
    return add(t, f->path, there, parent, f->folder, existing != NULL, f->size);
}

static const sftp_entry_t *entry_named(const sftp_entry_t *entries, int count, const char *name)
{
    for (int i = 0; i < count; i++) {
        if (strcmp(entries[i].name, name) == 0)
            return &entries[i];
    }
    return NULL;
}

static bool expand_own(const work_t *w, int index, const char **why)
{
    tree_t *t = w->t;
    const char *here = t->items[index].here;
    sftp_entry_t *entries = NULL;
    int count = 0;
    if (t->items[index].exists && !sftp_list(w->s, t->items[index].there, &entries, &count)) {
        leave_out(t, fs_base_name(here), sftp_error(w->s));
        *why = sftp_error(w->s);
        return sftp_alive(w->s);
    }
    bool ok = true;
    for (int i = 0; ok && i < FS_MAX_FILES; i++) {
        const file_t *f = fs_entry(i);
        const char *name = f ? fs_child(f, here) : NULL;
        if (name)
            ok = add_own(t, f, t->items[index].there, name, index,
                         entry_named(entries, count, name));
    }
    for (int n = fs_unseen(here, false); n > 0; n--)
        leave_out(t, fs_base_name(here), "darin liegt etwas, das HelloOS nicht anzeigen kann");
    kfree(entries);
    return ok;
}

/* --- Beides --- */

/* Das, was der Benutzer genannt hat; was davon fehlt, zählt als nicht übertragbar. */
static bool add_roots(const work_t *w, const char *names, const char *here, const char *folder,
                      const char *as, const char **why)
{
    tree_t *t = w->t;
    char name[FS_PATH_MAX], there[1024];
    sftp_entry_t *entries = NULL, info;
    int count = 0;
    bool ok = true;

    /* Beim Hochladen genügt ein Blick in den Zielordner für alles zusammen. */
    if (t->upload && !as && !sftp_list(w->s, folder, &entries, &count)) {
        *why = sftp_error(w->s);
        return false;
    }
    while (ok && fs_next_path(&names, name)) {
        if (!go_on(w))
            break;
        if (t->upload) {
            const file_t *f = fs_find(name);
            const char *base = fs_base_name(name);
            const sftp_entry_t *existing = entry_named(entries, count, base);
            if (as) {
                sftp_join(folder, as, there, sizeof(there));
                existing = sftp_stat(w->s, there, &info) ? &info : NULL;
            }
            if (!f)
                leave_out(t, base, fs_error_text(FS_ERR_NOT_FOUND));
            else
                ok = add_own(t, f, folder, as ? as : base, -1, existing);
        } else {
            sftp_join(folder, name, there, sizeof(there));
            if (sftp_stat(w->s, there, &info)) {
                /* Der neue Name darf auch ein Pfad sein: "Bilder/neu.jpg". */
                char target[FS_PATH_MAX], into[FS_PATH_MAX];
                if (!as) {
                    ok = add_remote(t, &info, fs_base_name(name), there, here, -1);
                } else if (!fs_resolve(here, as, target)) {
                    leave_out(t, name, fs_error_text(FS_ERR_LONG));
                } else {
                    fs_parent(target, into);
                    ok = add_remote(t, &info, fs_base_name(target), there, into, -1);
                }
            } else {
                leave_out(t, name, sftp_error(w->s));
            }
        }
        if (!sftp_alive(w->s)) {
            *why = sftp_error(w->s);
            ok = false;
        }
    }
    kfree(entries);
    return ok;
}

bool tree_plan(tree_t *t, sftp_t *s, bool upload, const char *names, const char *here,
               const char *there, const char *as, tree_watch_t watch, void *ctx,
               char *error, size_t error_size)
{
    const work_t w = { t, s, watch, ctx };
    const char *why = "Nicht genug Speicher";

    memset(t, 0, sizeof(*t));
    t->upload = upload;
    bool ok = add_roots(&w, names, here, there, as, &why);
    for (int i = 0; ok && i < t->count && go_on(&w); i++) {
        if (t->items[i].folder)
            ok = upload ? expand_own(&w, i, &why) : expand_remote(&w, i, &why);
    }
    if (t->crowded) {
        ksnprintf(error, error_size, "Zu viele Dateien: Hier ist nur noch Platz für %d Dateien "
                  "und Ordner", fs_free_entries());
        return false;
    }
    if (ok && t->cancelled) {
        ok = false;
        why = "Abgebrochen";
    } else if (ok && t->count == 0) {
        ok = false;
        why = t->left_out ? t->left_out_why : "Es gibt nichts zu übertragen";
    }
    if (!ok)
        strlcpy(error, why, error_size);
    return ok;
}

void tree_free(tree_t *t)
{
    for (int i = 0; i < t->count; i++) {
        kfree(t->items[i].here);
        kfree(t->items[i].there);
    }
    kfree(t->items);
    t->items = NULL;
    t->count = t->capacity = 0;
}

/* --- Übertragen ------------------------------------------------------------------------------ */

typedef struct {
    const work_t *w;
    const tree_item_t *item;
    uint64_t before;                    /* so viel war vor dieser Datei schon fertig */
} transfer_t;

static bool on_progress(void *ctx, uint64_t done, uint64_t total)
{
    const transfer_t *now = ctx;
    tree_t *t = now->w->t;
    (void)total;
    /* Wächst die Datei währenddessen, soll die Anzeige nicht über das Ende hinauslaufen. */
    t->bytes_done = now->before + (done < now->item->size ? done : now->item->size);
    /* Was gerade überschrieben wird, muss ganz ankommen - sonst wäre es zerstört. */
    return go_on(now->w) || (t->upload && now->item->exists);
}

/* So heißt etwas dort, wo es herkommt. */
static const char *source_name(const tree_t *t, const tree_item_t *item)
{
    return fs_base_name(t->upload ? item->here : item->there);
}

/* Hält fest, warum es mit t->now nicht ging. */
static bool problem(tree_t *t, const char *why)
{
    note(t->failed_why, sizeof(t->failed_why), source_name(t, t->now), why);
    return false;
}

/* Dasselbe für die eigenen Dateien: Manche Fehler träfen auch die nächste. */
static bool own_problem(tree_t *t, int err)
{
    t->stopped = err == FS_ERR_FULL || err == FS_ERR_STORAGE || err == FS_ERR_MEMORY;
    return problem(t, fs_error_text(err));
}

static bool make_folder(const work_t *w, const tree_item_t *item)
{
    sftp_entry_t info;
    if (item->exists)
        return true;
    if (!w->t->upload) {
        int err = fs_make_folder(item->here);
        return err == FS_OK || (err == FS_ERR_EXISTS && fs_is_folder(item->here)) ||
               own_problem(w->t, err);
    }
    if (sftp_mkdir(w->s, item->there))
        return true;
    char why[200];
    strlcpy(why, sftp_error(w->s), sizeof(why));
    /* Hat ihn inzwischen jemand anders angelegt? Dann ist es gut. */
    return (sftp_alive(w->s) && sftp_stat(w->s, item->there, &info) && info.directory) ||
           problem(w->t, why);
}

static bool transfer(const work_t *w, const tree_item_t *item)
{
    tree_t *t = w->t;
    transfer_t now = { w, item, t->bytes_done };
    char *data;
    size_t size;

    if (t->upload) {
        int err = fs_read(item->here, &data, &size);
        if (err != FS_OK)
            return own_problem(t, err);
        bool ok = sftp_upload(w->s, item->there, data, size, !item->exists, on_progress, &now);
        kfree(data);
        return ok || problem(t, sftp_error(w->s));
    }
    if (!sftp_download(w->s, item->there, FS_FILE_MAX, &data, &size, on_progress, &now))
        return problem(t, sftp_error(w->s));
    int err = fs_write(item->here, data, size, false);
    kfree(data);
    if (err != FS_OK)
        return own_problem(t, err);
    const file_t *f = fs_find(item->here);
    if (f && !f->saved && storage_available())
        return own_problem(t, FS_ERR_STORAGE);          /* wohl voll: Sie bleibt im Arbeitsspeicher */
    t->unsaved = t->unsaved || (f && !f->saved);
    return true;
}

void tree_run(tree_t *t, sftp_t *s, bool replace, tree_watch_t watch, void *ctx)
{
    const work_t w = { t, s, watch, ctx };
    for (int i = 0; i < t->count && !replace; i++)      /* so viel fällt weg */
        t->bytes -= t->items[i].exists ? t->items[i].size : 0;

    for (int i = 0; i < t->count && !t->stopped; i++) {
        tree_item_t *item = &t->items[i];
        if (item->exists && !item->folder && !replace) {
            t->kept++;
            continue;
        }
        t->now = item;
        if (!go_on(&w))
            return;
        if (item->parent >= 0 && t->items[item->parent].failed) {
            item->failed = true;        /* sein Ordner ließ sich nicht anlegen */
        } else if (item->folder) {
            item->failed = !make_folder(&w, item);
        } else {
            const uint64_t before = t->bytes_done;
            item->failed = !transfer(&w, item);
            t->bytes_done = before + item->size;
            if (item->failed && t->cancelled)
                return;
            t->done += !item->failed;
        }
        t->failed += item->failed;
        t->stopped = t->stopped || !sftp_alive(s);
    }
    t->cancelled = false;               /* zu spät: Es war schon alles fertig */
}

/* --- Löschen ------------------------------------------------------------------------------------ */

static bool expand_doomed(const work_t *w, int index)
{
    tree_t *t = w->t;
    char there[1024];
    sftp_entry_t *entries;
    int count;
    if (!sftp_list(w->s, t->items[index].there, &entries, &count)) {
        /* Ist er leer, geht er trotzdem weg; sonst scheitert er später. */
        leave_out(t, fs_base_name(t->items[index].there), sftp_error(w->s));
        return sftp_alive(w->s);
    }
    bool ok = true;
    for (int i = 0; ok && i < count; i++) {
        const sftp_entry_t *e = &entries[i];
        sftp_join(t->items[index].there, e->name, there, sizeof(there));
        if (strlen(there) + 1 == sizeof(there))
            leave_out(t, e->name, fs_error_text(FS_ERR_LONG));
        else
            ok = add(t, NULL, there, index, e->directory && !e->link, true, e->link ? 0 : e->size);
    }
    kfree(entries);
    return ok;
}

/* Nimmt auf, was ausgewählt ist. false: Speicher oder Verbindung sind am Ende. */
static bool add_doomed(const work_t *w, const char *names, const char *folder)
{
    tree_t *t = w->t;
    char name[256], there[1024];
    sftp_entry_t info;
    while (*names && go_on(w)) {
        size_t n = 0;
        for (; *names && *names != '/'; names++) {
            if (n + 1 < sizeof(name))
                name[n++] = *names;
        }
        name[n] = '\0';
        names += *names == '/';
        if (!n || strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
            continue;                   /* nie der Ordner, in dem das alles liegt */
        sftp_join(folder, name, there, sizeof(there));
        if (strlen(there) + 1 == sizeof(there)) {
            leave_out(t, name, fs_error_text(FS_ERR_LONG));
        } else if (!sftp_lstat(w->s, there, &info)) {
            leave_out(t, name, sftp_error(w->s));
        } else {
            t->link = t->link || info.link;
            t->roots++;
            if (!add(t, NULL, there, -1, info.directory, true, info.link ? 0 : info.size))
                return false;
        }
        if (!sftp_alive(w->s))
            return false;
    }
    return true;
}

bool tree_plan_delete(tree_t *t, sftp_t *s, const char *names, const char *there,
                      tree_watch_t watch, void *ctx, char *error, size_t error_size)
{
    const work_t w = { t, s, watch, ctx };
    memset(t, 0, sizeof(*t));
    t->deleting = true;
    bool ok = add_doomed(&w, names, there);
    for (int i = 0; ok && i < t->count && go_on(&w); i++)
        ok = !t->items[i].folder || expand_doomed(&w, i);
    if (ok && !t->cancelled && t->count > 0)
        return true;
    strlcpy(error, t->cancelled ? "Abgebrochen" : !sftp_alive(s) ? sftp_error(s)
                   : !ok ? "Nicht genug Speicher" : t->left_out ? t->left_out_why
                                                                : "Es gibt nichts zu löschen",
            error_size);
    return false;
}

void tree_delete(tree_t *t, sftp_t *s, tree_watch_t watch, void *ctx)
{
    const work_t w = { t, s, watch, ctx };
    /* Von hinten: So ist jeder Ordner leer, wenn er an die Reihe kommt. */
    for (int i = t->count - 1; i >= 0 && !t->stopped; i--) {
        tree_item_t *item = &t->items[i];
        t->now = item;
        if (!go_on(&w))
            return;
        if (!item->failed) {
            item->failed = !(item->folder ? sftp_rmdir(s, item->there) : sftp_remove(s, item->there));
            if (item->failed)
                problem(t, sftp_error(s));
        }
        if (item->failed && item->parent >= 0)
            t->items[item->parent].failed = true;       /* der Ordner wird nicht mehr leer */
        t->failed += item->failed;
        t->done += !item->failed;
        t->stopped = !sftp_alive(s);
    }
}

/* --- Meldungen --------------------------------------------------------------------------------- */

void tree_conflicts(const tree_t *t, char *out, size_t size)
{
    const char *where = t->upload ? "auf dem Server" : "hier";
    const char *name = "";
    for (int i = 0; i < t->count && !*name; i++) {
        if (t->items[i].exists && !t->items[i].folder)
            name = fs_base_name(t->upload ? t->items[i].there : t->items[i].here);
    }
    if (t->existing == 1 && t->files == 1)
        ksnprintf(out, size, "%s gibt es %s schon.", name, where);
    else if (t->existing == 1)
        ksnprintf(out, size, "Eine von %d Dateien gibt es %s schon: %s", t->files, where, name);
    else if (t->existing == t->files)
        ksnprintf(out, size, "Alle %d Dateien gibt es %s schon, etwa %s", t->files, where, name);
    else
        ksnprintf(out, size, "%d von %d Dateien gibt es %s schon, etwa %s", t->existing, t->files,
                  where, name);
}

static void format_bytes(uint64_t bytes, char *out, size_t size)
{
    if (bytes < 10000)
        ksnprintf(out, size, "%llu Bytes", bytes);
    else if (bytes < 10 * 1024 * 1024)
        ksnprintf(out, size, "%llu KB", bytes / 1024);
    else
        ksnprintf(out, size, "%llu MB", bytes / (1024 * 1024));
}

bool tree_result(const tree_t *t, char *out, size_t size)
{
    const char *verb = t->upload ? "hochgeladen" : "geholt";
    const char *name = t->count ? source_name(t, &t->items[0]) : "";
    const int missing = t->failed + t->left_out;
    char amount[32];
    uint64_t bytes = 0;
    for (int i = 0; i < t->count; i++)
        bytes += t->items[i].size;
    format_bytes(bytes, amount, sizeof(amount));

    if (t->cancelled) {
        ksnprintf(out, size, t->files > 1 ? "Abgebrochen - %d von %d Dateien %s" : "Abgebrochen",
                  t->done, t->files, verb);
        return false;
    }
    if (missing == 1 && t->done == 0 && t->kept == 0) {
        ksnprintf(out, size, "%s%s", t->failed_why, t->left_out_why);
        return false;
    }
    int n;
    if (t->files == 0)
        n = ksnprintf(out, size, "%s %s, darin sind keine Dateien", name, verb);
    else if (t->count == 1)
        n = ksnprintf(out, size, "%s %s (%s)", name, verb, amount);
    else if (t->kept > 0 && t->done == 0)
        n = ksnprintf(out, size, "Nichts %s, %d %s gab es schon", verb, t->kept,
                      t->kept == 1 ? "Datei" : "Dateien");
    else if (t->kept > 0)
        n = ksnprintf(out, size, "%d %s %s, %d gab es schon", t->done,
                      t->done == 1 ? "Datei" : "Dateien", verb, t->kept);
    else if (t->failed > 0 || t->stopped)
        n = ksnprintf(out, size, "%d von %d Dateien %s", t->done, t->files, verb);
    else
        n = ksnprintf(out, size, "%d %s %s (%s)", t->done, t->done == 1 ? "Datei" : "Dateien", verb,
                      amount);
    if (n < 0 || (size_t)n >= size)
        return missing == 0;
    if (missing > 0)
        ksnprintf(out + n, size - (size_t)n, ", %d nicht - %s%s%s", missing, t->failed_why,
                  t->failed && t->left_out ? "; " : "", t->left_out_why);
    else if (t->unsaved)
        ksnprintf(out + n, size - (size_t)n, " - aber nur im Arbeitsspeicher, kein Datenträger");
    return missing == 0 && !t->unsaved;
}

/* "8 Dateien und 1 Ordner" - geht es nur um einen Ordner, dann ohne ihn */
static void contents(const tree_t *t, char *out, size_t size)
{
    const int files = t->files, folders = t->count - t->files - (t->roots == 1);
    int n = 0;
    out[0] = '\0';
    if (files > 0)
        n = ksnprintf(out, size, "%d %s", files, files == 1 ? "Datei" : "Dateien");
    if (folders > 0)
        ksnprintf(out + n, size - (size_t)n, "%s%d Ordner", n ? " und " : "", folders);
}

void tree_delete_question(const tree_t *t, char *what, size_t what_size, char *meaning,
                          size_t meaning_size)
{
    char inside[64], amount[32];
    const tree_item_t *root = &t->items[0];
    contents(t, inside, sizeof(inside));
    format_bytes(t->bytes, amount, sizeof(amount));
    if (t->roots > 1) {
        ksnprintf(what, what_size, t->roots == 2 ? "%s und %d weiteren Eintrag auf dem Server löschen?"
                                                 : "%s und %d weitere Einträge auf dem Server löschen?",
                  fs_base_name(root->there), t->roots - 1);
        if (t->link && !t->left_out)
            ksnprintf(meaning, meaning_size,
                      "Endgültig weg: %s. Die Ziele von Verknüpfungen bleiben.", inside);
        else
            ksnprintf(meaning, meaning_size, "Damit sind %s endgültig weg (%s).%s%s", inside, amount,
                      t->left_out ? " Nicht ganz zu sehen - " : "", t->left_out_why);
        return;
    }
    ksnprintf(what, what_size, "%s %s auf dem Server löschen?",
              t->link ? "Verknüpfung" : root->folder ? "Ordner" : "Datei", fs_base_name(root->there));
    if (t->link)
        strlcpy(meaning, "Worauf sie zeigt, bleibt erhalten.", meaning_size);
    else if (!root->folder)
        strlcpy(meaning, "Das lässt sich nicht rückgängig machen.", meaning_size);
    else if (t->count > 1)
        ksnprintf(meaning, meaning_size, "%s darin %s damit endgültig weg (%s).%s%s", inside,
                  t->count == 2 ? "ist" : "sind", amount, t->left_out ? " Nicht ganz zu sehen - " : "",
                  t->left_out_why);
    else
        ksnprintf(meaning, meaning_size, t->left_out ? "Was darin ist, ließ sich nicht nachsehen - %s"
                                                     : "Er ist leer.", t->left_out_why);
}

bool tree_delete_result(const tree_t *t, char *out, size_t size)
{
    const char *name = fs_base_name(t->items[0].there);
    char inside[64];
    if (t->count == 1 && (t->cancelled || t->failed))
        strlcpy(out, t->cancelled ? "Abgebrochen" : t->failed_why, size);
    else if (t->cancelled)
        ksnprintf(out, size, "Abgebrochen - %d von %d gelöscht", t->done, t->count);
    else if (t->failed)
        ksnprintf(out, size, "%d von %d gelöscht, %d nicht - %s", t->done, t->count,
                  t->count - t->done, t->failed_why);
    else if (t->roots > 1) {
        contents(t, inside, sizeof(inside));
        ksnprintf(out, size, "%d Einträge auf dem Server gelöscht, zusammen %s", t->roots, inside);
    } else {
        contents(t, inside, sizeof(inside));
        ksnprintf(out, size, t->count > 1 ? "%s auf dem Server gelöscht, darin %s"
                                          : "%s auf dem Server gelöscht", name, inside);
    }
    return !t->cancelled && !t->failed;
}
