/*
 * Test für die Dateiverwaltung (kernel/fs.c) auf dem Entwicklungsrechner:
 * Umbenennen, Papierkorb und freie Namen - mit einem nachgebildeten
 * Datenträger, der auch ausfallen kann. Geprüft wird vor allem, dass dabei
 * nie eine Datei verloren geht und dass Arbeitsspeicher und Datenträger
 * danach zusammenpassen.
 */
#include <stdio.h>
#include <stdlib.h>

/* Das Interrupt-Flag gibt es hier nicht. */
#define irq_save    kernel_irq_save
#define irq_restore kernel_irq_restore
#include "../kernel/cpu.h"
#undef irq_save
#undef irq_restore
static uint64_t irq_save(void) { return 0; }
static void irq_restore(uint64_t flags) { (void)flags; }

#include "../kernel/fs.c"

static int checks, failures;

#define CHECK(condition) do { \
    checks++; \
    if (!(condition)) { \
        failures++; \
        printf("FEHLER Zeile %d: %s\n", __LINE__, #condition); \
    } \
} while (0)

/* --- Ersatz für den übrigen Kernel --------------------------------------------- */

void *kmalloc(size_t size) { return malloc(size); }
void kfree(void *ptr) { free(ptr); }
void task_sleep(uint32_t ms) { (void)ms; printf("Sperre hängt\n"); exit(1); }
bool task_alive(uint32_t pid) { (void)pid; return true; }
uint32_t task_current_pid(void) { return 1; }

int ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, size, fmt, args);
    va_end(args);
    return n;
}

bool fat_same_name(const char *a, const char *b)
{
    for (;; a++, b++) {
        char x = *a >= 'A' && *a <= 'Z' ? (char)(*a + 32) : *a;
        char y = *b >= 'A' && *b <= 'Z' ? (char)(*b + 32) : *b;
        if (x != y)
            return false;
        if (!x)
            return true;
    }
}

/* Der Datenträger: zwei Ordner; wie bei FAT32 zählt Groß/klein nicht. */
#define DISK_MAX 600
static struct {
    bool used, trash;
    char name[FS_NAME_MAX];
    char *data;
    size_t size;
} disk[DISK_MAX];
static bool disk_present = true, disk_full;

static int disk_find(const char *folder, const char *name)
{
    bool trash = strcmp(folder, STORAGE_TRASH) == 0;
    for (int i = 0; i < DISK_MAX; i++) {
        if (disk[i].used && disk[i].trash == trash && fat_same_name(disk[i].name, name))
            return i;
    }
    return -1;
}

bool storage_save(const char *folder, const char *name, const void *data, size_t size)
{
    if (!disk_present || disk_full)
        return false;
    int i = disk_find(folder, name);
    if (i < 0) {
        for (i = 0; disk[i].used; i++)
            ;
        disk[i].used = true;
        disk[i].trash = strcmp(folder, STORAGE_TRASH) == 0;
        strlcpy(disk[i].name, name, FS_NAME_MAX);
        disk[i].data = NULL;
    }
    free(disk[i].data);
    disk[i].data = malloc(size + 1);
    memcpy(disk[i].data, data, size);
    disk[i].size = size;
    return true;
}

bool storage_remove(const char *folder, const char *name)
{
    if (!disk_present)
        return false;
    int i = disk_find(folder, name);
    if (i >= 0) {
        free(disk[i].data);
        disk[i].used = false;
        disk[i].data = NULL;
    }
    return true;
}

bool storage_exists(const char *folder, const char *name)
{
    return disk_present && disk_find(folder, name) >= 0;
}

/* --- Prüfungen -------------------------------------------------------------------- */

static int count_files(bool trashed)
{
    int n = 0;
    for (int i = 0; i < FS_MAX_FILES; i++)
        n += (trashed ? fs_trash_entry(i) : fs_entry(i)) != NULL;
    return n;
}

/* Jede gesicherte Datei liegt genau so auf dem Datenträger - und dort nichts sonst. */
static bool in_step(void)
{
    int on_disk = 0, saved = 0;
    for (int i = 0; i < DISK_MAX; i++)
        on_disk += disk[i].used;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *f = &files[i];
        if (!f->used || !f->saved)
            continue;
        saved++;
        int k = disk_find(f->trashed ? STORAGE_TRASH : STORAGE_FILES, f->name);
        if (k < 0 || disk[k].size != f->size || memcmp(disk[k].data, f->data, f->size) != 0 ||
            strcmp(disk[k].name, f->name) != 0)
            return false;
    }
    return on_disk == saved;
}

static bool holds(const file_t *f, const char *text)
{
    return f && f->size == strlen(text) && memcmp(f->data, text, f->size) == 0;
}

static int put(const char *name, const char *text)
{
    return fs_write(name, text, strlen(text), false);
}

static void wipe(void)
{
    disk_present = true;
    disk_full = false;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (files[i].used)
            erase(&files[i]);
    }
}

static void test_rename(void)
{
    wipe();
    CHECK(put("a.txt", "eins") == FS_OK);
    CHECK(put("b.txt", "zwei") == FS_OK);
    CHECK(fs_rename("a.txt", "b.txt") == FS_ERR_EXISTS);
    CHECK(fs_rename("a.txt", "B.TXT") == FS_ERR_EXISTS);
    CHECK(fs_rename("fehlt.txt", "c.txt") == FS_ERR_NOT_FOUND);
    CHECK(fs_rename("a.txt", "") == FS_ERR_NAME);
    CHECK(fs_rename("a.txt", "x/y") == FS_ERR_NAME);
    CHECK(fs_rename("a.txt", ".versteckt") == FS_ERR_NAME);
    CHECK(holds(fs_find("a.txt"), "eins") && holds(fs_find("b.txt"), "zwei"));

    uint32_t before = fs_generation();
    CHECK(fs_rename("a.txt", "c.txt") == FS_OK);
    CHECK(fs_generation() != before);
    CHECK(!fs_find("a.txt") && holds(fs_find("c.txt"), "eins") && in_step());

    /* nur Groß- und Kleinschreibung */
    CHECK(fs_rename("c.txt", "C.txt") == FS_OK);
    CHECK(strcmp(fs_find("c.txt")->name, "C.txt") == 0 && in_step());
    CHECK(fs_rename("C.txt", "C.txt") == FS_OK && in_step());

    /* Eine Datei, die zu groß zum Laden war, steht nur auf dem Datenträger */
    storage_save(STORAGE_FILES, "film.mp4", "groß", 5);
    CHECK(fs_rename("C.txt", "film.mp4") == FS_ERR_EXISTS && fs_find("C.txt"));
    CHECK(disk[disk_find(STORAGE_FILES, "film.mp4")].size == 5);
    storage_remove(STORAGE_FILES, "film.mp4");

    /* Der Datenträger ist voll: alles bleibt beim Alten */
    disk_full = true;
    CHECK(fs_rename("C.txt", "d.txt") == FS_ERR_STORAGE);
    CHECK(holds(fs_find("C.txt"), "eins") && !fs_find("d.txt") && in_step());
    disk_full = false;
    disk_present = false;
    CHECK(fs_rename("C.txt", "c.txt") == FS_ERR_STORAGE);
    CHECK(strcmp(fs_find("c.txt")->name, "C.txt") == 0);
    disk_present = true;
    CHECK(in_step());
}

static void test_trash(void)
{
    char name[FS_NAME_MAX];
    wipe();
    put("notiz.txt", "alt");
    CHECK(fs_trash("notiz.txt") == FS_OK);
    CHECK(!fs_find("notiz.txt") && count_files(false) == 0 && count_files(true) == 1 && in_step());
    CHECK(fs_trash("notiz.txt") == FS_ERR_NOT_FOUND);
    CHECK(fs_remove("notiz.txt") == FS_ERR_NOT_FOUND);      /* im Papierkorb, also sicher */

    /* Gleicher Name noch einmal: beide liegen nebeneinander im Papierkorb */
    put("notiz.txt", "neu");
    CHECK(count_files(true) == 1);
    CHECK(fs_trash("notiz.txt") == FS_OK && count_files(true) == 2 && in_step());
    CHECK(fs_restore("notiz-2.txt", name) == FS_OK && strcmp(name, "notiz-2.txt") == 0);
    CHECK(holds(fs_find("notiz-2.txt"), "neu"));

    /* Zurückholen überschreibt nichts */
    put("notiz.txt", "dritte");
    CHECK(fs_restore("notiz.txt", name) == FS_OK && strcmp(name, "notiz-3.txt") == 0);
    CHECK(holds(fs_find("notiz.txt"), "dritte") && holds(fs_find("notiz-3.txt"), "alt"));
    CHECK(count_files(true) == 0 && in_step());

    /* Kein Platz zum Verschieben: Die Datei bleibt, wo sie ist */
    disk_full = true;
    CHECK(fs_trash("notiz.txt") == FS_ERR_STORAGE && fs_find("notiz.txt") && in_step());
    disk_full = false;

    /* Endgültig */
    fs_trash("notiz.txt");
    fs_trash("notiz-2.txt");
    CHECK(fs_purge("notiz-3.txt") == FS_ERR_NOT_FOUND);     /* liegt nicht im Papierkorb */
    CHECK(fs_purge("notiz.txt") == FS_OK && count_files(true) == 1 && in_step());
    CHECK(fs_empty_trash() == 1 && count_files(true) == 0 && count_files(false) == 1 && in_step());

    /* Ohne Datenträger: alles im Arbeitsspeicher, später gesichert */
    wipe();
    disk_present = false;
    put("eins.txt", "1");
    put("zwei.txt", "2");
    CHECK(fs_trash("eins.txt") == FS_OK && fs_rename("zwei.txt", "drei.txt") == FS_OK);
    disk_present = true;
    fs_storage_ready();
    CHECK(in_step() && disk_find(STORAGE_TRASH, "eins.txt") >= 0 &&
          disk_find(STORAGE_FILES, "drei.txt") >= 0);
}

static void test_names(void)
{
    char name[FS_NAME_MAX], longest[FS_NAME_MAX];
    wipe();
    CHECK(fs_unique_name("neu.txt", name) && strcmp(name, "neu.txt") == 0);
    put("neu.txt", "");
    CHECK(fs_unique_name("neu.txt", name) && strcmp(name, "neu-2.txt") == 0);
    put("ohne", "");
    CHECK(fs_unique_name("ohne", name) && strcmp(name, "ohne-2") == 0);
    put("a.tar.gz", "");
    CHECK(fs_unique_name("a.tar.gz", name) && strcmp(name, "a.tar-2.gz") == 0);
    CHECK(!fs_unique_name("mit leer", name) && !fs_unique_name("", name));

    /* Der längste Name: Er wird gekürzt, nicht abgewiesen - auch bei Umlauten */
    for (int shift = 0; shift < 2; shift++) {
        size_t n = 0;
        if (shift)
            longest[n++] = 'x';
        while (n + 2 <= FS_NAME_MAX - 5) {
            longest[n++] = (char)0xC3;
            longest[n++] = (char)0xBC;
        }
        memcpy(longest + n, ".txt", 5);
        CHECK(put(longest, "x") == FS_OK);
        CHECK(fs_unique_name(longest, name) && valid_name(name) && !fs_find(name));
        size_t len = strlen(name);
        CHECK(len < FS_NAME_MAX && strcmp(name + len - 6, "-2.txt") == 0);
        CHECK((uint8_t)name[len - 7] == 0xBC);              /* kein halbes Zeichen */
    }
}

static void test_adopt(void)
{
    wipe();
    char *a = memcpy(malloc(4), "alt", 4), *b = memcpy(malloc(4), "weg", 4);
    CHECK(fs_adopt("x.txt", a, 3, false) == FS_OK && fs_adopt("x.txt", b, 3, true) == FS_OK);
    CHECK(count_files(false) == 1 && count_files(true) == 1);
    CHECK(holds(fs_find("x.txt"), "alt"));

    /* Der mitgelieferte Text wird nicht gesichert - umbenannt aber schon */
    wipe();
    fs_init();
    CHECK(fs_trash("willkommen.txt") == FS_OK && fs_restore("willkommen.txt", NULL) == FS_OK);
    CHECK(fs_find("willkommen.txt")->builtin && in_step());
    CHECK(fs_rename("willkommen.txt", "meins.txt") == FS_OK);
    CHECK(fs_find("meins.txt")->saved && !fs_find("meins.txt")->builtin && in_step());
}

/* Zufällige Folgen von Änderungen: Der Inhalt jeder Datei muss immer irgendwo sein. */
static void test_random(void)
{
    static const char *const names[] = { "a.txt", "A.txt", "b.txt", "b-2.txt", "c", "C", "a-2.txt" };
    const unsigned count = sizeof(names) / sizeof(names[0]);
    wipe();
    srand(4711);
    int expected = 0;
    for (int i = 0; i < 200000; i++) {
        const char *x = names[(unsigned)rand() % count], *y = names[(unsigned)rand() % count];
        disk_full = rand() % 8 == 0;
        switch (rand() % 6) {
        case 0: {
            bool fresh = !fs_find(x);
            if (expected < 60 && !disk_full && put(x, y) == FS_OK && fresh)
                expected++;
            break;
        }
        case 1: fs_rename(x, y); break;
        case 2: fs_trash(x); break;
        case 3: fs_restore(x, NULL); break;
        case 4: if (rand() % 4 == 0 && fs_purge(x) == FS_OK) expected--; break;
        case 5: if (rand() % 4 == 0 && fs_remove(x) == FS_OK) expected--; break;
        }
        disk_full = false;
        if (i % 64 == 0)
            fs_storage_ready();
        if (count_files(false) + count_files(true) != expected) {
            CHECK(!"Datei verloren oder verdoppelt");
            break;
        }
        if (i % 64 == 0 && !in_step()) {
            CHECK(!"Arbeitsspeicher und Datenträger passen nicht zusammen");
            break;
        }
    }
    checks++;
}

int main(void)
{
    test_rename();
    test_trash();
    test_names();
    test_adopt();
    test_random();
    wipe();
    printf("Dateiverwaltung: %d Prüfungen, %d Fehler\n", checks, failures);
    return failures != 0;
}
