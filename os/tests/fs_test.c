/*
 * Test für die eigenen Dateien und Ordner auf dem Entwicklungsrechner:
 * Dateiverwaltung (fs.c), Datenträger (storage.c) und FAT32 (fat.c) zusammen,
 * auf einer nachgebildeten Platte im Arbeitsspeicher. Sie kann fehlen, voll
 * sein - und mitten in einer Änderung den Strom verlieren.
 *
 * Geprüft wird vor allem, dass dabei nie eine Datei verloren geht, dass
 * Arbeitsspeicher und Datenträger danach zusammenpassen und dass das
 * Dateisystem heil bleibt.
 */
#include <stdio.h>
#include <stdlib.h>

#include "../kernel/fs.c"
#include "../kernel/block.h"
#include "../kernel/bootinfo.h"
#include "../kernel/time.h"

static int checks, failures;

#define CHECK(condition) do { \
    checks++; \
    if (!(condition)) { \
        failures++; \
        if (failures < 40) \
            printf("FEHLER Zeile %d: %s\n", __LINE__, #condition); \
    } \
} while (0)

/* --- Ersatz für den übrigen Kernel --------------------------------------------- */

boot_info_t boot_info;

void *kmalloc(size_t size) { return malloc(size); }
void *kzalloc(size_t size) { return calloc(1, size); }
void kfree(void *ptr) { free(ptr); }
void task_sleep(uint32_t ms) { (void)ms; printf("Sperre hängt oder Platte fehlt\n"); exit(1); }
bool task_alive(uint32_t pid) { (void)pid; return true; }
uint32_t task_current_pid(void) { return 1; }
uint64_t time_ms(void) { return 0; }
void time_now(datetime_t *out) { *out = (datetime_t){ 2026, 5, 17, 12, 30, 0 }; }
void klog(const char *fmt, ...) { (void)fmt; }

int task_create(const char *name, void (*entry)(void *arg), void *arg, console_t *console)
{
    (void)name;
    (void)console;
    entry(arg);                         /* storage_task: läuft einmal durch */
    return 1;
}

int ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, size, fmt, args);
    va_end(args);
    return n;
}

/* --- Die Platte -------------------------------------------------------------------- */

#define SECTORS   12000u
#define RESERVED  32u
#define FAT_SIZE  93u                   /* Sektoren je Tabelle; ein Cluster ist ein Sektor */
#define DATA      (RESERVED + 2 * FAT_SIZE)
#define CLUSTERS  (SECTORS - DATA)

static uint8_t platter[SECTORS][SECTOR_SIZE];
static block_device_t disk = { .present = true, .sectors = SECTORS };
static long writes_left = -1;           /* danach ist der Strom weg; -1: nie */
static long writes_done;

block_device_t *block_get(int index) { return index == 0 && disk.present ? &disk : NULL; }
void block_allow_writes(block_device_t *dev, uint64_t first, uint64_t count) { (void)dev; (void)first; (void)count; }
bool block_flush(block_device_t *dev) { (void)dev; return true; }

bool block_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buffer)
{
    if (!dev->present || lba + count > SECTORS)
        return false;
    memcpy(buffer, platter[lba], (size_t)count * SECTOR_SIZE);
    return true;
}

bool block_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buffer)
{
    if (!dev->present || lba + count > SECTORS)
        return false;
    for (uint32_t i = 0; i < count; i++) {
        if (writes_left == 0)
            return false;
        if (writes_left > 0)
            writes_left--;
        writes_done++;
        memcpy(platter[lba + i], (const uint8_t *)buffer + (size_t)i * SECTOR_SIZE, SECTOR_SIZE);
    }
    return true;
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

static uint8_t *table(int copy, uint32_t cluster)
{
    return platter[RESERVED + (uint32_t)copy * FAT_SIZE + cluster / 128] + cluster % 128 * 4;
}

static uint8_t *cluster_data(uint32_t cluster)
{
    return platter[DATA + cluster - 2];
}

static void raw_entry(uint8_t *entry, const char *name, uint8_t attributes, uint32_t cluster,
                      uint32_t size)
{
    memcpy(entry, name, 11);
    entry[11] = attributes;
    entry[26] = (uint8_t)cluster;
    put32(entry + 28, size);
}

/* Frische Platte mit der Startdatei von HelloOS, an der storage.c sie erkennt */
static void format(void)
{
    static const char marker[] = HELLOOS_IMAGE_MARKER;
    memset(platter, 0, sizeof(platter));
    uint8_t *boot = platter[0];
    boot[12] = SECTOR_SIZE >> 8;
    boot[13] = 1;
    boot[14] = RESERVED;
    boot[16] = 2;
    put32(boot + 32, SECTORS);
    put32(boot + 36, FAT_SIZE);
    put32(boot + 44, 2);
    boot[510] = 0x55;
    boot[511] = 0xAA;
    for (int copy = 0; copy < 2; copy++) {
        for (uint32_t c = 0; c < 6; c++)
            put32(table(copy, c), 0x0FFFFFFF);
    }
    raw_entry(cluster_data(2), "EFI        ", 0x10, 3, 0);
    raw_entry(cluster_data(3), ".          ", 0x10, 3, 0);
    raw_entry(cluster_data(3) + 32, "..         ", 0x10, 0, 0);
    raw_entry(cluster_data(3) + 64, "BOOT       ", 0x10, 4, 0);
    raw_entry(cluster_data(4), ".          ", 0x10, 4, 0);
    raw_entry(cluster_data(4) + 32, "..         ", 0x10, 3, 0);
    raw_entry(cluster_data(4) + 64, "BOOTX64 EFI", 0x20, 5, sizeof(marker));
    memcpy(cluster_data(5), marker, sizeof(marker));
}

/* Belegt allen freien Platz (und gibt genau den wieder her). */
#define FILLER 0x0FFFFFF9u
static void set_full(bool full)
{
    for (uint32_t c = 2; c < CLUSTERS + 2; c++) {
        uint32_t now = get32(table(0, c));
        if (now == (full ? 0 : FILLER)) {
            put32(table(0, c), full ? FILLER : 0);
            put32(table(1, c), full ? FILLER : 0);
        }
    }
}

/* --- Prüfung des Dateisystems, unabhängig von fat.c ------------------------------------- */

static uint8_t reached[CLUSTERS + 2];
static int disk_items;                  /* Dateien und Ordner unter DATEIEN und PAPIERKORB */

static bool walk_chain(uint32_t c, int *length)
{
    *length = 0;
    while (c >= 2 && c < CLUSTERS + 2) {
        if (reached[c]++)
            return false;               /* gehört schon jemandem */
        (*length)++;
        c = get32(table(0, c)) & 0x0FFFFFFF;
    }
    return c >= 0x0FFFFFF8;
}

static bool walk_folder(uint32_t first, uint32_t parent, bool count, int depth)
{
    int length;
    if (depth > 200 || !walk_chain(first, &length))
        return false;
    for (uint32_t c = first, n = 0; c < 0x0FFFFFF8; c = get32(table(0, c)) & 0x0FFFFFFF, n++) {
        for (int i = 0; i < 16; i++) {
            const uint8_t *e = cluster_data(c) + i * 32;
            if (e[0] == 0)
                return true;
            uint32_t to = (uint32_t)(e[20] | e[21] << 8) << 16 | e[26] | (uint32_t)e[27] << 8;
            if (e[0] == 0xE5 || e[11] == 0x0F)
                continue;
            if (e[0] == '.') {          /* "." zeigt auf sich, ".." nach oben */
                if (to != (e[1] == '.' ? parent : first))
                    return false;
                continue;
            }
            bool mine = depth == 0 && (memcmp(e, "DATEIE", 6) == 0 || memcmp(e, "PAPIER", 6) == 0);
            disk_items += count;
            if (e[11] & 0x10) {
                if (!walk_folder(to, depth == 0 ? 0 : first, count || mine, depth + 1))
                    return false;
            } else if (to || get32(e + 28)) {
                if (!walk_chain(to, &length) || length != (int)((get32(e + 28) + 511) / 512))
                    return false;
            }
        }
    }
    return true;
}

/*
 * Ist das Dateisystem heil? lost: so viel Platz ist belegt, ohne jemandem zu
 * gehören. (Beide Tabellen gleich: das prüft same_tables() - fällt der Strom
 * zwischen den beiden aus, darf die zweite hinterherhinken.)
 */
static bool same_tables(void)
{
    return memcmp(platter[RESERVED], platter[RESERVED + FAT_SIZE], FAT_SIZE * SECTOR_SIZE) == 0;
}

static bool sound_disk(int *lost)
{
    memset(reached, 0, sizeof(reached));
    disk_items = 0;
    *lost = 0;
    if (!walk_folder(2, 0, false, 0))
        return false;
    for (uint32_t c = 2; c < CLUSTERS + 2; c++) {
        bool used = get32(table(0, c)) != 0;
        if (reached[c] && !used)
            return false;
        *lost += used && !reached[c];
    }
    return true;
}

/* --- Werkzeug für die Prüfungen ------------------------------------------------------------- */

static int count_entries(bool trashed, bool folders)
{
    int n = 0;
    for (int i = 0; i < FS_MAX_FILES; i++)
        n += files[i].used && files[i].trashed == trashed && files[i].folder == folders;
    return n;
}

static int count_files(bool trashed)
{
    return count_entries(trashed, false);
}

/* Alles Gesicherte liegt genau so auf dem Datenträger - und dort nichts sonst. */
static bool in_step(void)
{
    int saved = 0, lost;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *f = &files[i];
        if (!f->used || !f->saved)
            continue;
        saved++;
        if (!storage_exists(place_of(f->trashed), f->path))
            return false;
        if (f->folder)
            continue;
        char *data;
        size_t size;
        bool same = storage_load(place_of(f->trashed), f->path, FS_FILE_MAX, &data, &size) &&
                    size == f->size && (!f->data || memcmp(data, f->data, size) == 0);
        free(data);
        if (!same)
            return false;
    }
    return sound_disk(&lost) && same_tables() && lost == 0 && disk_items == saved;
}

static bool holds(const char *path, const char *text)
{
    char *data;
    size_t size;
    bool same = fs_read(path, &data, &size) == FS_OK && size == strlen(text) &&
                memcmp(data, text, size) == 0;
    free(data);
    return same;
}

static int put(const char *path, const char *text)
{
    return fs_write(path, text, strlen(text), false);
}

/* Schaltet den Rechner aus: Übrig bleibt, was auf dem Datenträger steht. */
static void power_off(void)
{
    for (int i = 0; i < FS_MAX_FILES; i++) {
        if (files[i].used)
            forget(&files[i]);
    }
    memset(top_unseen, 0, sizeof(top_unseen));
    origins_loaded = false;
    writes_left = -1;
    disk.present = true;
}

static void reboot(void)
{
    power_off();
    storage_init();
}

static void wipe(void)
{
    power_off();
    format();
    storage_init();
}

/* --- Dateien --------------------------------------------------------------------------------- */

static void test_files(void)
{
    char name[FS_PATH_MAX];
    wipe();
    CHECK(put("a.txt", "eins") == FS_OK && put("b.txt", "zwei") == FS_OK);
    CHECK(fs_move("a.txt", "b.txt") == FS_ERR_EXISTS && fs_move("a.txt", "B.TXT") == FS_ERR_EXISTS);
    CHECK(fs_move("fehlt.txt", "c.txt") == FS_ERR_NOT_FOUND);
    CHECK(fs_move("a.txt", "") == FS_ERR_NAME && fs_move("a.txt", "punkt.") == FS_ERR_NAME);
    CHECK(fs_move("a.txt", ".") == FS_ERR_NAME && fs_move("a.txt", "..") == FS_ERR_NAME &&
          fs_move("a.txt", "...") == FS_ERR_NAME && fs_move("a.txt", "._a.txt") == FS_ERR_NAME &&
          fs_move("a.txt", ".DS_Store") == FS_ERR_NAME);
    CHECK(fs_move("a.txt", " vorn") == FS_ERR_NAME && fs_move("a.txt", "hinten ") == FS_ERR_NAME);
    CHECK(fs_move("a.txt", "x/y") == FS_ERR_NO_FOLDER);
    CHECK(holds("a.txt", "eins") && holds("b.txt", "zwei"));

    uint32_t before = fs_generation();
    CHECK(fs_move("a.txt", "Meine Liste.txt") == FS_OK);
    CHECK(fs_generation() != before);
    CHECK(!fs_find("a.txt") && holds("meine liste.txt", "eins") && in_step());

    /* nur Groß- und Kleinschreibung */
    CHECK(fs_move("Meine Liste.txt", "MEINE Liste.txt") == FS_OK);
    CHECK(strcmp(fs_find("meine liste.txt")->path, "MEINE Liste.txt") == 0 && in_step());
    CHECK(fs_move("MEINE Liste.txt", "MEINE Liste.txt") == FS_OK && in_step());
    CHECK(fs_move("MEINE Liste.txt", "c.txt") == FS_OK && in_step());

    /* Etwas, das nur auf dem Datenträger steht, wird nicht überschrieben. */
    storage_save(STORAGE_FILES, "film.mp4", "groß", 5);
    CHECK(fs_move("c.txt", "film.mp4") == FS_ERR_EXISTS && fs_find("c.txt"));
    CHECK(put("film.mp4", "neu") == FS_ERR_EXISTS && fs_make_folder("Film.mp4") == FS_ERR_EXISTS);
    CHECK(fs_copy("c.txt", "film.mp4") == FS_ERR_EXISTS);
    CHECK(fs_unique_path("film.mp4", false, name) && strcmp(name, "film-2.mp4") == 0);
    storage_remove(STORAGE_FILES, "film.mp4", false);
    CHECK(in_step());

    /* Der Datenträger ist voll: Umbenennen geht trotzdem, Neues bleibt im Arbeitsspeicher. */
    set_full(true);
    CHECK(fs_move("c.txt", "d.txt") == FS_OK && holds("d.txt", "eins"));
    CHECK(put("e.txt", "fünf") == FS_OK && !fs_find("e.txt")->saved && holds("e.txt", "fünf"));
    CHECK(put("d.txt", "sechs") == FS_OK && !fs_find("d.txt")->saved && fs_find("d.txt")->stored);
    CHECK(fs_move("d.txt", "f.txt") == FS_OK && holds("f.txt", "sechs"));
    set_full(false);
    fs_storage_ready();
    CHECK(in_step() && fs_find("e.txt")->saved);
    reboot();
    CHECK(holds("e.txt", "fünf") && holds("f.txt", "sechs") && !fs_find("d.txt") && in_step());

    /* Kein Datenträger: Gesichertes bleibt, wie es ist */
    disk.present = false;
    CHECK(fs_move("f.txt", "g.txt") == FS_ERR_STORAGE && fs_trash("f.txt") == FS_ERR_STORAGE);
    CHECK(fs_remove("f.txt") == FS_ERR_STORAGE && holds("f.txt", "sechs"));
    CHECK(fs_find("f.txt")->saved);
    disk.present = true;
    CHECK(in_step());

    /* Anhängen, leeren, löschen */
    CHECK(fs_write("f.txt", " sieben", 7, true) == FS_OK && holds("f.txt", "sechs sieben"));
    CHECK(put("f.txt", "") == FS_OK && holds("f.txt", "") && in_step());
    CHECK(fs_remove("f.txt") == FS_OK && !fs_find("f.txt") && in_step());
    CHECK(fs_remove("f.txt") == FS_ERR_NOT_FOUND);
}

static void test_large(void)
{
    wipe();
    size_t size = FS_KEEP_MAX + 1000;
    char *big = malloc(size), *data;
    size_t n;
    for (size_t i = 0; i < size; i++)
        big[i] = (char)(i * 31 >> 5);

    /* Großes steht nur auf dem Datenträger und kommt beim Lesen von dort. */
    CHECK(fs_write("groß.bin", big, size, false) == FS_OK);
    CHECK(fs_find("groß.bin")->saved && !fs_find("groß.bin")->data && in_step());
    CHECK(fs_read("groß.bin", &data, &n) == FS_OK && n == size && memcmp(data, big, n) == 0);
    free(data);
    reboot();
    CHECK(fs_find("groß.bin") && !fs_find("groß.bin")->data && fs_find("groß.bin")->size == size);
    CHECK(fs_make_folder("Filme") == FS_OK && fs_move("groß.bin", "Filme/größer.bin") == FS_OK);
    CHECK(fs_copy("Filme/größer.bin", "kopie.bin") == FS_OK && in_step());
    CHECK(fs_write("kopie.bin", "!", 1, true) == FS_OK && in_step());
    CHECK(fs_read("kopie.bin", &data, &n) == FS_OK && n == size + 1 && data[size] == '!' &&
          memcmp(data, big, size) == 0);
    free(data);
    disk.present = false;
    CHECK(fs_read("kopie.bin", &data, &n) == FS_ERR_READ && !data);
    disk.present = true;
    CHECK(fs_trash("Filme") == FS_OK && fs_purge("Filme") == FS_OK && in_step());

    /* Ohne Datenträger bleibt auch Großes im Arbeitsspeicher. */
    disk.present = false;
    CHECK(fs_write("neu.bin", big, size, false) == FS_OK && fs_find("neu.bin")->data);
    disk.present = true;
    fs_storage_ready();
    CHECK(!fs_find("neu.bin")->data && in_step());
    free(big);
}

/* --- Ordner ------------------------------------------------------------------------------------ */

static void test_folders(void)
{
    char path[FS_PATH_MAX];
    wipe();
    CHECK(fs_make_folder("Urlaub") == FS_OK && fs_make_folder("urlaub") == FS_ERR_EXISTS);
    CHECK(fs_make_folder("Urlaub/Bilder") == FS_OK && fs_make_folder("Fehlt/Bilder") == FS_ERR_NO_FOLDER);
    CHECK(put("urlaub/bilder/strand 1.jpg", "Sand") == FS_OK);
    CHECK(strcmp(fs_find("URLAUB/BILDER/STRAND 1.JPG")->path, "Urlaub/Bilder/strand 1.jpg") == 0);
    CHECK(put("Urlaub", "x") == FS_ERR_IS_FOLDER && put("Urlaub/fehlt/x.txt", "x") == FS_ERR_NO_FOLDER);
    CHECK(put("Urlaub/liste.txt", "Hut") == FS_OK && put("Urlaub/liste.txt/x", "x") == FS_ERR_NO_FOLDER);
    CHECK(fs_is_folder("") && fs_is_folder("Urlaub") && !fs_is_folder("Urlaub/liste.txt"));
    CHECK(count_entries(false, true) == 2 && count_files(false) == 2 && in_step());

    /* Auflisten */
    CHECK(strcmp(fs_child(fs_find("urlaub/bilder"), "Urlaub"), "Bilder") == 0);
    CHECK(!fs_child(fs_find("urlaub/bilder/strand 1.jpg"), "Urlaub"));
    CHECK(!fs_child(fs_find("urlaub"), "Urlaub") && fs_child(fs_find("urlaub"), ""));
    CHECK(!fs_inside("Urlaubsfotos/x", "Urlaub"));

    /* Löschen geht nur bei leeren Ordnern, umbenennen immer - der Inhalt zieht mit. */
    CHECK(fs_remove("Urlaub") == FS_ERR_NOT_EMPTY);
    CHECK(fs_move("Urlaub", "Reise 2026") == FS_OK && in_step());
    CHECK(holds("Reise 2026/Bilder/strand 1.jpg", "Sand") && !fs_find("Urlaub/liste.txt"));
    CHECK(fs_move("Reise 2026", "REISE 2026") == FS_OK && in_step());
    CHECK(strcmp(fs_find("reise 2026/liste.txt")->path, "REISE 2026/liste.txt") == 0);

    /* Verschieben, aber nicht in sich selbst */
    CHECK(fs_move("Reise 2026", "Reise 2026/Bilder/Reise") == FS_ERR_INSIDE);
    CHECK(fs_copy("Reise 2026", "Reise 2026/Bilder/Reise") == FS_ERR_INSIDE);
    CHECK(fs_make_folder("Archiv") == FS_OK && fs_move("Reise 2026", "archiv/Reise") == FS_OK);
    CHECK(holds("Archiv/Reise/Bilder/strand 1.jpg", "Sand") && in_step());
    CHECK(fs_move("Archiv/Reise/Bilder", "Bilder") == FS_OK && in_step());
    CHECK(fs_move("Bilder", "Archiv/Reise/Bilder") == FS_OK && in_step());

    /* Kopieren, samt Unterordnern */
    CHECK(fs_unique_path("Archiv", true, path) && strcmp(path, "Archiv-2") == 0);
    CHECK(fs_copy("Archiv", path) == FS_OK && in_step());
    CHECK(holds("Archiv-2/Reise/Bilder/strand 1.jpg", "Sand") && holds("Archiv/Reise/liste.txt", "Hut"));
    CHECK(fs_copy("Archiv", "Archiv-2") == FS_ERR_EXISTS);
    put("Archiv-2/Reise/liste.txt", "Schal");
    CHECK(holds("Archiv/Reise/liste.txt", "Hut"));

    /* Alles ist nach einem Neustart noch so da, auch der leere Ordner */
    CHECK(fs_make_folder("Leer") == FS_OK);
    int files_before = count_files(false), folders_before = count_entries(false, true);
    reboot();
    CHECK(count_files(false) == files_before && count_entries(false, true) == folders_before);
    CHECK(holds("Archiv-2/Reise/liste.txt", "Schal") && fs_is_folder("Leer") && in_step());
    CHECK(fs_remove("Leer") == FS_OK && in_step());
    CHECK(fs_remove_all("Archiv-2") == FS_OK && !fs_find("Archiv-2/Reise/liste.txt") && in_step());

    /* Ein Ordner mit Punkt: Der Punkt gehört nicht zu einer Endung. */
    CHECK(fs_make_folder("Version 1.5") == FS_OK);
    CHECK(fs_unique_path("Version 1.5", true, path) && strcmp(path, "Version 1.5-2") == 0);

    /* Pfade haben eine Höchstlänge - auch die, die beim Verschieben entstehen. */
    char deep[2 * FS_PATH_MAX] = "", part[101];
    memset(part, 'n', 100);
    part[100] = '\0';
    CHECK(fs_make_folder(part) == FS_OK);
    snprintf(deep, sizeof(deep), "%s/%s", part, part);
    CHECK(fs_make_folder(deep) == FS_OK && in_step());
    CHECK(fs_move(part, "Archiv/kurz") == FS_OK && fs_move("Archiv/kurz", part) == FS_OK);
    CHECK(fs_make_folder("Archiv/ein Ordner mit einem ziemlich langen Namen, aber noch erlaubt") == FS_OK);
    snprintf(deep, sizeof(deep), "Archiv/ein Ordner mit einem ziemlich langen Namen, aber noch erlaubt/%s", part);
    CHECK(fs_move(part, deep) == FS_ERR_LONG && fs_copy(part, deep) == FS_ERR_LONG);
    CHECK(fs_find(part) && !fs_find(deep) && in_step());
}

static void test_paths(void)
{
    char out[FS_PATH_MAX], longest[FS_PATH_MAX + 10];
    static const struct { const char *folder, *text, *result; } cases[] = {
        { "", "a.txt", "a.txt" }, { "Urlaub", "a b.txt", "Urlaub/a b.txt" }, { "Urlaub", "/", "" },
        { "Urlaub/Bilder", "..", "Urlaub" }, { "Urlaub", "..", "" }, { "", "..", "" },
        { "Urlaub/Bilder", "../x/./y", "Urlaub/x/y" }, { "Urlaub", "/x/", "x" },
        { "Urlaub", "Bilder\\meer.png", "Urlaub/Bilder/meer.png" }, { "Urlaub", "", "Urlaub" },
        { "Urlaub", "..x", "Urlaub/..x" }, { "a", "../../../b", "b" }, { "a", "//b//c", "b/c" },
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        CHECK(fs_resolve(cases[i].folder, cases[i].text, out) && strcmp(out, cases[i].result) == 0);
    memset(longest, 'x', FS_PATH_MAX);
    longest[FS_PATH_MAX] = '\0';
    CHECK(!fs_resolve("", longest, out) && !fs_join("a", longest, out));
    longest[FS_PATH_MAX - 1] = '\0';
    CHECK(fs_resolve("", longest, out) && fs_join("", longest, out));
    CHECK(!fs_resolve("a", longest, out) && !fs_join("a", longest, out));
    strlcpy(out, "Urlaub", sizeof(out));
    CHECK(fs_join(out, "a", out) && strcmp(out, "Urlaub/a") == 0);
    fs_parent(out, out);
    CHECK(strcmp(out, "Urlaub") == 0 && strcmp(fs_base_name("a/b/c"), "c") == 0);

    /* Eine Liste von Pfaden, wie sie in der Zwischenablage liegt oder gezogen wird */
    const char *paths = "a.txt\nUrlaub/a b.txt\nx";
    CHECK(fs_count_paths("") == 0 && fs_count_paths("a\n") == 1 && fs_count_paths("a\nb/c\n") == 2);
    CHECK(fs_next_path(&paths, out) && strcmp(out, "a.txt") == 0);
    CHECK(fs_next_path(&paths, out) && strcmp(out, "Urlaub/a b.txt") == 0);
    CHECK(fs_next_path(&paths, out) && strcmp(out, "x") == 0 && !fs_next_path(&paths, out));
    paths = longest;                    /* zu lang: abgeschnitten, nichts daneben geschrieben */
    longest[FS_PATH_MAX - 1] = 'x';
    CHECK(fs_next_path(&paths, out) && strlen(out) == FS_PATH_MAX - 1 && !fs_next_path(&paths, out));
}

/* --- Papierkorb ---------------------------------------------------------------------------------- */

static void test_trash(void)
{
    char name[FS_PATH_MAX];
    int left;
    wipe();
    put("notiz.txt", "alt");
    CHECK(fs_trash("notiz.txt") == FS_OK);
    CHECK(!fs_find("notiz.txt") && count_files(false) == 0 && count_files(true) == 1);
    CHECK(fs_trash("notiz.txt") == FS_ERR_NOT_FOUND);
    CHECK(fs_remove("notiz.txt") == FS_ERR_NOT_FOUND);      /* im Papierkorb, also sicher */

    /* Gleicher Name noch einmal: beide liegen nebeneinander im Papierkorb */
    put("notiz.txt", "neu");
    CHECK(count_files(true) == 1);
    CHECK(fs_trash("notiz.txt") == FS_OK && count_files(true) == 2 && in_step());
    CHECK(fs_restore("notiz-2.txt", name) == FS_OK && strcmp(name, "notiz.txt") == 0);
    CHECK(holds("notiz.txt", "neu"));

    /* Zurückholen überschreibt nichts */
    CHECK(fs_restore("notiz.txt", name) == FS_OK && strcmp(name, "notiz-2.txt") == 0);
    CHECK(holds("notiz.txt", "neu") && holds("notiz-2.txt", "alt"));
    CHECK(count_files(true) == 0 && in_step());

    /* Ein Ordner wandert als Ganzes - und kommt dorthin zurück, wo er war, auch nach Neustart */
    fs_make_folder("Urlaub");
    fs_make_folder("Urlaub/Bilder");
    put("Urlaub/Bilder/meer.png", "Wasser");
    put("Urlaub/liste.txt", "Hut");
    CHECK(fs_trash("Urlaub/Bilder") == FS_OK && fs_trash("Urlaub/liste.txt") == FS_OK && in_step());
    int shown = 0;
    for (int i = 0; i < FS_MAX_FILES; i++)
        shown += fs_trash_entry(i) != NULL;
    CHECK(shown == 2 && count_files(true) == 2);
    reboot();
    CHECK(strcmp(find_trashed("Bilder")->origin, "Urlaub/Bilder") == 0 && in_step());
    CHECK(!find_trashed("Bilder/meer.png") && fs_purge("Bilder/meer.png") == FS_ERR_NOT_FOUND);
    CHECK(fs_restore("Bilder", name) == FS_OK && strcmp(name, "Urlaub/Bilder") == 0);
    CHECK(holds("Urlaub/Bilder/meer.png", "Wasser") && in_step());

    /* Den Ordner gibt es nicht mehr: Er entsteht neu. */
    fs_trash("Urlaub");
    CHECK(fs_restore("liste.txt", name) == FS_OK && strcmp(name, "Urlaub/liste.txt") == 0 && in_step());
    CHECK(fs_restore("Urlaub", name) == FS_OK && strcmp(name, "Urlaub-2") == 0);
    CHECK(holds("Urlaub-2/Bilder/meer.png", "Wasser") && in_step());
    /* ... oder dort liegt jetzt eine Datei: dann auf die oberste Ebene. */
    fs_trash("Urlaub/liste.txt");
    CHECK(fs_remove("Urlaub") == FS_OK);
    put("urlaub", "eine Datei");
    CHECK(fs_restore("liste.txt", name) == FS_OK && strcmp(name, "liste.txt") == 0 && in_step());

    /* Endgültig */
    fs_trash("notiz.txt");
    fs_trash("Urlaub-2");
    CHECK(fs_purge("notiz-2.txt") == FS_ERR_NOT_FOUND);     /* liegt nicht im Papierkorb */
    CHECK(fs_purge("notiz.txt") == FS_OK && count_files(true) == 1 && in_step());
    CHECK(fs_empty_trash(&left) == 1 && left == 0 && count_files(true) == 0 && in_step());
    CHECK(count_files(false) == 3);

    /* Ohne Datenträger: alles im Arbeitsspeicher, später gesichert */
    wipe();
    disk.present = false;
    put("eins.txt", "1");
    put("zwei.txt", "2");
    fs_make_folder("Neu");
    CHECK(fs_trash("eins.txt") == FS_OK && fs_move("zwei.txt", "Neu/drei.txt") == FS_OK);
    disk.present = true;
    fs_storage_ready();
    CHECK(in_step() && storage_exists(STORAGE_TRASH, "eins.txt") &&
          storage_exists(STORAGE_FILES, "Neu/drei.txt"));
}

/* Vor dem Laden schon benutzt: Der Stick meldet sich erst Sekunden nach dem Start. */
static void test_early(void)
{
    char name[FS_PATH_MAX];
    wipe();
    put("liste.txt", "alt");
    put("weg.txt", "alter Müll");
    fs_trash("weg.txt");
    fs_make_folder("Urlaub");
    put("Urlaub/a.txt", "a");

    power_off();
    disk.present = false;
    put("liste.txt", "neu");
    put("weg.txt", "neuer Müll");
    fs_trash("weg.txt");
    fs_make_folder("urlaub");
    put("urlaub/b.txt", "b");
    disk.present = true;
    storage_init();
    CHECK(holds("liste.txt", "neu"));
    CHECK(holds("Urlaub/a.txt", "a") && holds("Urlaub/b.txt", "b") && in_step());
    CHECK(count_files(true) == 2);      /* nichts im Papierkorb wurde überschrieben */
    CHECK(fs_restore("weg.txt", name) == FS_OK && holds(name, "alter Müll"));
    CHECK(fs_restore("weg-2.txt", name) == FS_OK && holds(name, "neuer Müll") && in_step());

    /* Der mitgelieferte Text wird nicht gesichert - umbenannt aber schon */
    wipe();
    fs_init();
    CHECK(fs_trash("willkommen.txt") == FS_OK && fs_restore("willkommen.txt", NULL) == FS_OK);
    CHECK(fs_find("willkommen.txt")->builtin && in_step());
    CHECK(fs_move("willkommen.txt", "meins.txt") == FS_OK);
    CHECK(fs_find("meins.txt")->saved && !fs_find("meins.txt")->builtin && in_step());
}

/* Namen, die mit einem Punkt beginnen: Dateien wie alle anderen */
static void test_dot_names(void)
{
    char name[FS_PATH_MAX];
    wipe();
    CHECK(fs_make_folder("Seite") == FS_OK && fs_make_folder("Seite/.git") == FS_OK);
    CHECK(put("Seite/.htaccess", "Require all granted") == FS_OK && put(".env", "A=1") == FS_OK);
    CHECK(put("Seite/.git/config", "[core]") == FS_OK && put(".user.ini", "x") == FS_OK);
    CHECK(put("htaccess", "ohne Punkt") == FS_OK && put(".a", "") == FS_OK && in_step());
    reboot();
    CHECK(holds("Seite/.htaccess", "Require all granted") && holds("seite/.HTACCESS", "Require all granted"));
    CHECK(holds(".env", "A=1") && holds("Seite/.git/config", "[core]") && holds(".user.ini", "x") &&
          holds("htaccess", "ohne Punkt") && holds(".a", ""));
    CHECK(count_files(false) == 6 && fs_unseen("", false) == 0 && fs_unseen("Seite", false) == 0);

    CHECK(fs_unique_path("Seite/.htaccess", false, name) && strcmp(name, "Seite/.htaccess-2") == 0);
    CHECK(fs_unique_path(".user.ini", false, name) && strcmp(name, ".user-2.ini") == 0);
    CHECK(fs_move("Seite/.htaccess", ".htaccess") == FS_OK && fs_copy(".htaccess", "Seite/.htaccess") == FS_OK);
    CHECK(put(".htaccess", "Deny") == FS_OK && in_step());
    CHECK(fs_trash("Seite/.git") == FS_OK && fs_trash(".env") == FS_OK && in_step());
    reboot();
    CHECK(holds(".htaccess", "Deny") && holds("Seite/.htaccess", "Require all granted"));
    CHECK(!fs_find("Seite/.git") && fs_restore(".git", NULL) == FS_OK && holds("Seite/.git/config", "[core]"));
    CHECK(fs_restore(".env", NULL) == FS_OK && holds(".env", "A=1") && in_step());
    CHECK(fs_remove(".env") == FS_OK && fs_trash("Seite") == FS_OK && fs_purge("Seite") == FS_OK && in_step());
}

/* Was HelloOS nicht zeigen kann, darf es auch nicht löschen. */
static void test_unseen(void)
{
    char longest[FS_NAME_MAX + 40];
    int left;
    wipe();
    memset(longest, 'x', sizeof(longest) - 1);
    longest[sizeof(longest) - 1] = '\0';
    storage_save(STORAGE_FILES, "Alt/da.txt", "da", 2);
    storage_save(STORAGE_FILES, "Alt/.DS_Store", "egal", 4);
    storage_save(STORAGE_FILES, "Alt/._da.txt", "egal", 4);
    char path[FS_NAME_MAX + 60];
    snprintf(path, sizeof(path), "Alt/tiefer/%s", longest);
    storage_save(STORAGE_FILES, path, "wichtig", 7);
    storage_save(STORAGE_FILES, longest, "oben", 4);
    reboot();
    CHECK(count_files(false) == 1 && count_entries(false, true) == 2);
    CHECK(fs_unseen("", false) == 1 && fs_unseen("Alt", false) == 0 && fs_unseen("alt/tiefer", false) == 1);
    CHECK(fs_remove("Alt/tiefer") == FS_ERR_UNSEEN && fs_copy("Alt", "Kopie") == FS_ERR_UNSEEN);
    CHECK(fs_move("Alt", "Neu") == FS_OK && fs_trash("Neu") == FS_OK);
    CHECK(fs_purge("Neu") == FS_ERR_UNSEEN && fs_empty_trash(&left) == 0 && left == 1);
    snprintf(path, sizeof(path), "Neu/tiefer/%s", longest);
    CHECK(storage_exists(STORAGE_TRASH, path) && find_trashed("Neu"));

    /* Zu viele Dateien: Der Rest bleibt liegen, sein Ordner weiß davon. */
    wipe();
    for (int i = 0; i < FS_MAX_FILES + 5; i++) {
        snprintf(path, sizeof(path), "Viele/%d", i);
        storage_save(STORAGE_FILES, path, "", 0);
    }
    reboot();
    CHECK(count_files(false) == FS_MAX_FILES - 1 && fs_unseen("Viele", false) == 6);
    CHECK(put("noch eine", "x") == FS_ERR_FULL && fs_make_folder("Voll") == FS_ERR_FULL);
    CHECK(fs_trash("Viele") == FS_OK && fs_purge("Viele") == FS_ERR_UNSEEN);
}

static void test_names(void)
{
    char name[FS_PATH_MAX], longest[FS_NAME_MAX];
    wipe();
    CHECK(fs_unique_path("neu.txt", false, name) && strcmp(name, "neu.txt") == 0);
    put("neu.txt", "");
    CHECK(fs_unique_path("neu.txt", false, name) && strcmp(name, "neu-2.txt") == 0);
    put("ohne", "");
    CHECK(fs_unique_path("ohne", false, name) && strcmp(name, "ohne-2") == 0);
    put("a.tar.gz", "");
    CHECK(fs_unique_path("a.tar.gz", false, name) && strcmp(name, "a.tar-2.gz") == 0);
    fs_make_folder("v1.2");
    put("v1.2/datei", "");
    CHECK(fs_unique_path("V1.2/datei", false, name) && strcmp(name, "v1.2/datei-2") == 0);
    CHECK(!fs_unique_path("mit:punkt", false, name) && !fs_unique_path("", false, name));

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
        CHECK(fs_unique_path(longest, false, name) && fs_valid_name(name) && !fs_find(name));
        size_t len = strlen(name);
        CHECK(len < FS_NAME_MAX && strcmp(name + len - 6, "-2.txt") == 0);
        CHECK((uint8_t)name[len - 7] == 0xBC);              /* kein halbes Zeichen */
    }
    CHECK(in_step());
}

/* --- Stromausfall ---------------------------------------------------------------------------------- */

static uint8_t before_cut[SECTORS][SECTOR_SIZE];

static void step_move(void)      { fs_move("Quelle/ein ziemlich langer Name.txt", "Ziel/noch ein ziemlich langer Name.txt"); }
static void step_rename(void)    { fs_move("Quelle/ein ziemlich langer Name.txt", "Quelle/kurz.txt"); }
static void step_folder(void)    { fs_move("Quelle", "Ziel/Quelle mit einem längeren Namen"); }
static void step_trash(void)     { fs_trash("Quelle"); }
static void step_replace(void)   { put("Quelle/zwei.txt", "ZWEI"); }
static void step_delete(void)    { fs_remove("leer/x.txt"); }
static void step_purge(void)     { fs_purge("Müll"); }
static void step_restore(void)   { fs_restore("Müll", NULL); }
static void step_make(void)      { fs_make_folder("Quelle/Neuer Ordner mit langem Namen"); }
static void step_copy(void)      { fs_copy("Quelle", "Kopie"); }
static void step_case(void)      { fs_move("Quelle", "QUELLE"); }

/* Wie oft liegt etwas mit diesem Inhalt irgendwo, auch im Papierkorb? */
static int copies_of(const char *text)
{
    int n = 0;
    for (int i = 0; i < FS_MAX_FILES; i++)
        n += files[i].used && !files[i].folder && files[i].data && strcmp(files[i].data, text) == 0;
    return n;
}

static void test_power_cut(void)
{
    static const struct { void (*run)(void); bool removes, copies, replaces; } steps[] = {
        { step_move, false, false, false }, { step_rename, false, false, false },
        { step_folder, false, false, false }, { step_trash, false, false, false },
        { step_restore, false, false, false }, { step_make, false, false, false },
        { step_case, false, false, false }, { step_copy, false, true, false },
        { step_replace, false, false, true }, { step_delete, true, false, false },
        { step_purge, true, false, false },
    };
    int lost;
    wipe();
    fs_make_folder("Quelle");
    fs_make_folder("Quelle/tiefer");
    fs_make_folder("Ziel");
    fs_make_folder("leer");
    fs_make_folder("Müll");
    put("Quelle/ein ziemlich langer Name.txt", "eins");
    put("Quelle/zwei.txt", "zwei");
    put("Quelle/tiefer/drei.txt", "drei");
    put("leer/x.txt", "weg-a");
    put("Müll/y.txt", "weg-b");
    put("bleibt.txt", "bleibt");
    fs_trash("Müll");
    /* Ein paar Dateien mehr, damit Verzeichnisse über mehrere Sektoren gehen */
    for (int i = 0; i < 9; i++) {
        char name[FS_PATH_MAX];
        snprintf(name, sizeof(name), "Ziel/Füllstoff mit Namen %d.txt", i);
        put(name, "f");
    }
    CHECK(in_step());
    memcpy(before_cut, platter, sizeof(platter));

    for (unsigned s = 0; s < sizeof(steps) / sizeof(steps[0]); s++) {
        memcpy(platter, before_cut, sizeof(platter));
        reboot();
        writes_done = 0;
        steps[s].run();
        long all = writes_done;
        CHECK(all > 0 && in_step());

        for (long cut = 0; cut < all; cut++) {
            memcpy(platter, before_cut, sizeof(platter));
            reboot();
            writes_left = cut;
            steps[s].run();
            /* Der Strom ist weg - neu starten und nachsehen */
            reboot();
            bool heal = sound_disk(&lost);
            int one = copies_of("eins"), two = copies_of("zwei") + copies_of("ZWEI");
            int three = copies_of("drei"), most = steps[s].copies ? 2 : 1;
            int gone = copies_of("weg-a") + copies_of("weg-b");
            bool ok = heal && one >= 1 && one <= most && two >= 1 && two <= most && three >= 1 &&
                      three <= most && copies_of("bleibt") == 1 && copies_of("f") == 9 &&
                      (gone == 2 || (steps[s].removes && gone == 1));
            if (!ok)
                printf("Schritt %u, Strom weg nach %ld von %ld: heil %d, eins %d zwei %d drei %d weg %d\n",
                       s, cut, all, heal, one, two, three, gone);
            CHECK(ok);

            /* Was übrig ist, lässt sich weiter benutzen: alles in den Papierkorb und leeren */
            for (int i = 0; i < FS_MAX_FILES; i++) {
                const file_t *f = fs_entry(i);
                if (f && fs_child(f, "") && strcmp(f->path, "bleibt.txt") != 0) {
                    char path[FS_PATH_MAX];
                    strlcpy(path, f->path, sizeof(path));
                    CHECK(fs_trash(path) == FS_OK);
                }
            }
            int left;
            fs_empty_trash(&left);
            CHECK(left == 0 && sound_disk(&lost) && disk_items == 1 && holds("bleibt.txt", "bleibt"));
        }
    }
}

/* --- Zufall ---------------------------------------------------------------------------------------------- */

/* Der Inhalt jeder Datei ist eine Nummer; gezählt wird, wie oft es jede gibt. */
#define NUMBERS 4096
static int census[NUMBERS], expected[NUMBERS];

static void count_numbers(int *out, const file_t *only)
{
    memset(out, 0, sizeof(census));
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *f = &files[i];
        if (f->used && !f->folder &&
            (!only || f == only || (f->trashed == only->trashed && fs_inside(f->path, only->path))))
            out[atoi(f->data)]++;
    }
}

static const char *random_path(char *out, bool top)
{
    static const char *const names[] = { "a", "A", "b.txt", "Mit Leerzeichen", "ein längerer Name als sonst.txt", "c" };
    int depth = top ? 1 : 1 + rand() % 3;
    out[0] = '\0';
    for (int i = 0; i < depth; i++)
        fs_join(out, names[(unsigned)rand() % 6], out);
    return out;
}

static void test_random(void)
{
    char x[FS_PATH_MAX], y[FS_PATH_MAX], number[8];
    int next = 0, reboots = 0, successes = 0, part[NUMBERS];
    wipe();
    srand(4711);
    for (int i = 0; i < 20000; i++) {
        bool full = rand() % 10 == 0, away = !full && rand() % 40 == 0;
        set_full(full);
        disk.present = !away;
        count_numbers(expected, NULL);
        random_path(x, false);
        random_path(y, false);
        const file_t *f = fs_find(x);
        int entries = count_entries(false, false) + count_entries(true, false);
        int result = FS_ERR_FULL;
        switch (rand() % 9) {
        case 0:
        case 1:
            if (entries >= 60 || f)
                break;
            next = (next + 1) % NUMBERS;
            snprintf(number, sizeof(number), "%d", next);
            result = put(x, number);
            if (result == FS_OK)
                expected[next]++;
            break;
        case 2: result = fs_make_folder(x); break;
        case 3: result = fs_move(x, y); break;
        case 4:
            if (entries >= 60 || !f)
                break;
            count_numbers(part, f);
            result = fs_copy(x, y);
            for (int k = 0; result == FS_OK && k < NUMBERS; k++)
                expected[k] += part[k];
            break;
        case 5: result = fs_trash(x); break;
        case 6: result = fs_restore(random_path(x, true), NULL); break;
        case 7:
            if (!(f = find_trashed(random_path(x, true))))
                break;
            count_numbers(part, f);
            result = fs_purge(x);
            for (int k = 0; result == FS_OK && k < NUMBERS; k++)
                expected[k] -= part[k];
            break;
        case 8:
            if (f && !f->folder) {
                int k = atoi(f->data);
                result = fs_remove(x);
                expected[k] -= result == FS_OK;
            } else {
                result = fs_remove(x);
            }
            break;
        }
        successes += result == FS_OK;
        set_full(false);
        disk.present = true;
        count_numbers(census, NULL);
        if (memcmp(census, expected, sizeof(census)) != 0) {
            CHECK(!"Datei verloren oder verdoppelt");
            break;
        }
        if (i % 50 == 0) {
            fs_storage_ready();
            if (!in_step()) {
                CHECK(!"Arbeitsspeicher und Datenträger passen nicht zusammen");
                break;
            }
        }
        if (i % 500 == 499) {
            fs_storage_ready();
            int folders = count_entries(false, true) + count_entries(true, true);
            reboot();
            reboots++;
            count_numbers(census, NULL);
            if (memcmp(census, expected, sizeof(census)) != 0 || !in_step() ||
                folders != count_entries(false, true) + count_entries(true, true)) {
                CHECK(!"Nach dem Neustart fehlt etwas");
                break;
            }
        }
    }
    CHECK(reboots == 40 && successes > 1500);
}

int main(void)
{
    test_files();
    test_large();
    test_folders();
    test_paths();
    test_trash();
    test_early();
    test_dot_names();
    test_unseen();
    test_names();
    test_power_cut();
    test_random();
    power_off();
    printf("Dateien und Ordner: %d Prüfungen, %d Fehler\n", checks, failures);
    return failures != 0;
}
