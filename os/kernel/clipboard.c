#include "clipboard.h"
#include "cpu.h"
#include "memory.h"
#include "string.h"

/*
 * Ein Inhalt ändert sich nie; Neues kommt in einen neuen Block. Wer ihn gerade
 * liest, hält ihn mit refs fest - so genügt zum Austauschen ein Augenblick
 * ohne Unterbrechung, auch bei langen Texten.
 */
typedef struct {
    int refs;
    bool files, cut;
    size_t len;
    char data[];
} content_t;

static content_t *content;              /* NULL: leer */
static uint32_t generation;

static content_t *hold(void)
{
    uint64_t flags = irq_save();
    content_t *c = content;
    if (c)
        c->refs++;
    irq_restore(flags);
    return c;
}

static void release(content_t *c)
{
    if (!c)
        return;
    uint64_t flags = irq_save();
    bool last = --c->refs == 0;
    irq_restore(flags);
    if (last)
        kfree(c);
}

static void replace(content_t *c)
{
    uint64_t flags = irq_save();
    content_t *old = content;
    content = c;
    generation++;
    irq_restore(flags);
    release(old);
}

static bool set(const char *data, size_t len, bool files, bool cut)
{
    content_t *c = kmalloc(sizeof(*c) + len + 1);
    if (!c)
        return false;
    c->refs = 1;
    c->files = files;
    c->cut = cut;
    c->len = len;
    memcpy(c->data, data, len);
    c->data[len] = '\0';
    replace(c);
    return true;
}

static bool has(bool files)
{
    content_t *c = hold();
    bool yes = c && c->files == files && c->len > 0;
    release(c);
    return yes;
}

static char *copy_of(bool files, size_t *len, bool *cut)
{
    content_t *c = hold();
    char *copy = c && c->files == files && c->len > 0 ? kmalloc(c->len + 1) : NULL;
    if (copy) {
        memcpy(copy, c->data, c->len + 1);
        if (len)
            *len = c->len;
        if (cut)
            *cut = c->cut;
    }
    release(c);
    return copy;
}

bool clipboard_set_text(const char *text, size_t len)
{
    return set(text, len, false, false);
}

bool clipboard_has_text(void)
{
    return has(false);
}

char *clipboard_text(size_t *len)
{
    return copy_of(false, len, NULL);
}

size_t clipboard_line(char *out, size_t size)
{
    content_t *c = hold();
    size_t n = 0;
    if (size == 0) {
        release(c);
        return 0;
    }
    if (c && !c->files) {
        size_t from = 0, to = c->len;
        while (from < to && (uint8_t)c->data[from] <= ' ')
            from++;
        while (to > from && (uint8_t)c->data[to - 1] <= ' ')
            to--;
        for (size_t i = from; i < to && n + 1 < size; i++) {
            uint8_t b = (uint8_t)c->data[i];
            if (b == '\r' && c->data[i + 1] == '\n')
                continue;
            out[n++] = b < ' ' || b == 127 ? ' ' : (char)b;
            /* Ist hier Schluss, darf kein Zeichen halb dastehen. */
            if (n + 1 == size && i + 1 < to && ((uint8_t)c->data[i + 1] & 0xC0) == 0x80) {
                while (n > 0 && ((uint8_t)out[n - 1] & 0xC0) == 0x80)
                    n--;
                n -= n > 0;
                break;
            }
        }
    }
    out[n] = '\0';
    release(c);
    return n;
}

bool clipboard_set_files(const char *paths, size_t len, bool cut)
{
    return set(paths, len, true, cut);
}

bool clipboard_has_files(void)
{
    return has(true);
}

char *clipboard_files(bool *cut)
{
    return copy_of(true, NULL, cut);
}

bool clipboard_is_cut(const char *path)
{
    content_t *c = hold();
    size_t n = strlen(path);
    bool found = false;
    if (c && c->files && c->cut) {
        for (size_t at = 0; at < c->len && !found; ) {
            size_t end = at;
            while (end < c->len && c->data[end] != '\n')
                end++;
            found = end - at == n && memcmp(c->data + at, path, n) == 0;
            at = end + 1;
        }
    }
    release(c);
    return found;
}

uint32_t clipboard_generation(void)
{
    return generation;
}

void clipboard_clear(void)
{
    replace(NULL);
}
