#include "listing.h"
#include "console.h"
#include "cpu.h"
#include "string.h"

static int compare(const listed_t *a, const listed_t *b, sort_t sort, bool descending)
{
    if (a->folder != b->folder)
        return a->folder ? -1 : 1;
    int order = 0;
    if (sort == SORT_SIZE)
        order = a->size < b->size ? -1 : a->size > b->size;
    else if (sort == SORT_TYPE)
        order = strcmp(a->type->label, b->type->label);
    if (order == 0)
        order = file_name_compare(a->name, b->name);
    return descending ? -order : order;
}

/* Wie viel liegt direkt in diesem Ordner? */
static size_t count_inside(const char *folder)
{
    size_t n = 0;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *f = fs_entry(i);
        n += f && fs_child(f, folder);
    }
    return n;
}

int list_folder(const char *folder, bool trash, sort_t sort, bool descending,
                listed_t *out, int max)
{
    int count = 0;
    for (int i = 0; i < FS_MAX_FILES && count < max; i++) {
        char path[FS_PATH_MAX];
        listed_t item = { .index = i };

        uint64_t flags = irq_save();    /* alles aus demselben Augenblick */
        const file_t *f = trash ? fs_trash_entry(i) : fs_entry(i);
        const char *name = f ? fs_child(f, folder) : NULL;
        if (name) {
            strlcpy(item.name, name, sizeof(item.name));
            strlcpy(path, f->path, sizeof(path));
            item.size = f->size;
            item.folder = f->folder;
            item.saved = f->saved;
            item.builtin = f->builtin;
        }
        irq_restore(flags);
        if (!name)
            continue;

        item.type = item.folder ? &file_type_folder : file_type(item.name);
        if (item.folder)
            item.size = trash ? 0 : count_inside(path);
        int k = count++;
        for (; k > 0 && compare(&out[k - 1], &item, sort, descending) > 0; k--)
            out[k] = out[k - 1];
        out[k] = item;
    }
    return count;
}

void format_file_size(size_t size, char *out, size_t n)
{
    if (size < 1024)
        ksnprintf(out, n, "%u B", (uint32_t)size);
    else if (size < 1024 * 1024)
        ksnprintf(out, n, "%u,%u KB", (uint32_t)(size / 1024), (uint32_t)(size % 1024 * 10 / 1024));
    else
        ksnprintf(out, n, "%u,%u MB", (uint32_t)(size >> 20),
                  (uint32_t)((size & 0xFFFFF) * 10 >> 20));
}

void format_listed_size(const listed_t *item, char *out, size_t n)
{
    if (!item->folder)
        format_file_size(item->size, out, n);
    else if (item->size == 0)
        strlcpy(out, "leer", n);
    else
        ksnprintf(out, n, item->size == 1 ? "1 Eintrag" : "%u Einträge", (uint32_t)item->size);
}

void paths_as_text(const char *paths, bool quotes, char *out, size_t size)
{
    char path[FS_PATH_MAX];
    size_t n = 0;
    out[0] = '\0';
    while (fs_next_path(&paths, path)) {
        bool quoted = quotes;
        for (const char *p = path; *p; p++)
            quoted = quoted || *p == ' ';
        if (n + strlen(path) + 5 > size)
            break;
        n += (size_t)ksnprintf(out + n, size - n, quoted ? "\"/%s\" " : "/%s ", path);
    }
}
