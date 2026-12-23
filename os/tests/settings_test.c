/*
 * Test für Einstellungen, Uhrzeit und Hintergrundbild auf dem
 * Entwicklungsrechner: settings.c, time.c und background.c mit einem
 * nachgebildeten Datenträger. Die Sommerzeit wird Stunde für Stunde mit der
 * C-Bibliothek verglichen.
 */
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "../kernel/settings.c"
#include "../kernel/bootinfo.h"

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

boot_info_t boot_info = { .tsc_hz = 1000000000 };

void *kmalloc(size_t size) { return malloc(size); }
void *kzalloc(size_t size) { return calloc(1, size); }
void kfree(void *ptr) { free(ptr); }
void task_sleep(uint32_t ms) { (void)ms; }
int task_create(const char *name, void (*entry)(void *arg), void *arg, console_t *console)
{
    (void)name; (void)entry; (void)arg; (void)console;
    return 1;
}
void klog(const char *fmt, ...) { (void)fmt; }
int ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, size, fmt, args);
    va_end(args);
    return n;
}

static char layout[8] = "de";
bool keyboard_set_layout(const char *name) { strlcpy(layout, name, sizeof(layout)); return true; }

static int shown;                       /* 0: Farbverlauf, sonst Breite des Bilds */
void gui_refresh_desktop(void) { }
void gui_set_picture(image_t *image) { shown = image ? image->width : 0; image_free(image); }
void gui_screen_size(int *width, int *height) { *width = 64; *height = 48; }

/* Eine eigene Datei "bild.gif" und ein Datenträger mit zwei Plätzen */
static const uint8_t gif[] = {
    'G', 'I', 'F', '8', '9', 'a', 1, 0, 1, 0, 0x80, 0, 0, 200, 100, 50, 0, 0, 0,
    0x2C, 0, 0, 0, 0, 1, 0, 1, 0, 0, 2, 2, 0x44, 1, 0, 0x3B,
};
static struct { char name[32]; char *data; size_t size; } saved[2];
static bool disk_full;

const char *fs_error_text(int error) { (void)error; return "Fehler"; }
static char *copy_of(const void *data, size_t size)
{
    char *copy = malloc(size + 1);
    memcpy(copy, data, size);
    copy[size] = '\0';
    return copy;
}
int fs_read(const char *path, char **data, size_t *size)
{
    if (strcmp(path, "bild.gif") != 0 && strcmp(path, "kaputt.gif") != 0)
        return FS_ERR_NOT_FOUND;
    *size = path[0] == 'k' ? 12 : sizeof(gif);
    *data = copy_of(gif, *size);
    return FS_OK;
}
bool storage_available(void) { return true; }
bool storage_remove(const char *folder, const char *name, bool directory)
{
    (void)folder; (void)directory;
    for (int i = 0; i < 2; i++) {
        if (strcmp(saved[i].name, name) == 0) {
            free(saved[i].data);
            saved[i].data = NULL;
            saved[i].name[0] = '\0';
        }
    }
    return true;
}
bool storage_save(const char *folder, const char *name, const void *data, size_t size)
{
    if (disk_full)
        return false;
    storage_remove(folder, name, false);
    int i = saved[0].name[0] ? 1 : 0;
    strlcpy(saved[i].name, name, sizeof(saved[i].name));
    saved[i].data = copy_of(data, size);
    saved[i].size = size;
    return true;
}
bool storage_load(const char *folder, const char *name, size_t max, char **data, size_t *size)
{
    (void)folder;
    for (int i = 0; i < 2; i++) {
        if (strcmp(saved[i].name, name) == 0 && saved[i].size <= max) {
            *data = copy_of(saved[i].data, saved[i].size);
            *size = saved[i].size;
            return true;
        }
    }
    return false;
}

/* --- Neustart: Alles steht wieder auf den Standardwerten -------------------------- */

static void restart(void)
{
    memset(offsets, 0, sizeof(offsets));
    memset(changed, 0, sizeof(changed));
    memset(&request, 0, sizeof(request));
    memset(picture_name, 0, sizeof(picture_name));
    loaded = dirty = saving = false;
    picture_note = "";
    shown = 0;
}

/* Was settings_task() in einer Runde täte, nur ohne zu warten */
static void work(void)
{
    if (!loaded)
        load();
    if (request.open)
        prepare_picture();
    if (dirty)
        save();
}

static bool parse(const char *content)
{
    char *text = copy_of(content, strlen(content));
    settings_parse(text);
    free(text);
    return true;
}

static void test_values(void)
{
    /* Zufällige Werte überstehen Sichern und Laden. */
    srand(1);
    for (int round = 0; round < 2000; round++) {
        int want[SETTING_COUNT];
        restart();
        for (int id = 0; id < SETTING_COUNT; id++) {
            want[id] = table[id].min + rand() % (table[id].max - table[id].min + 1);
            store(id, want[id]);
        }
        char text[1024];
        size_t size = settings_format(text, sizeof(text));
        CHECK(size == strlen(text) && size < sizeof(text) - FS_PATH_MAX);
        restart();
        settings_parse(text);
        for (int id = 0; id < SETTING_COUNT; id++)
            CHECK(setting(id) == want[id]);
    }

    restart();
    CHECK(setting(SET_MOUSE_SPEED) == 5 && setting(SET_DOUBLE_CLICK) == 450);
    CHECK(setting(SET_AUTO_UPDATE) == 1 && setting(SET_KEYBOARD) == 0);

    /* Von Hand bearbeitet: BOM, Windows-Zeilenenden, Unbekanntes, Unsinn */
    parse("\xEF\xBB\xBFtastatur=us\r\nmaustempo=99\r\n\r\nfarbe=rot\r\ndoppelklick\r\n"
          "uhrkorrektur=-75\r\nmaustasten=quer\r\n# updates-suchen=nein\r\nhintergrund=3x");
    CHECK(setting(SET_KEYBOARD) == 1);
    CHECK(setting(SET_MOUSE_SPEED) == 9);
    CHECK(setting(SET_CLOCK_SHIFT) == -75);
    CHECK(setting(SET_MOUSE_SWAP) == 0 && setting(SET_DOUBLE_CLICK) == 450);
    CHECK(setting(SET_AUTO_UPDATE) == 1 && setting(SET_BACKDROP) == 0);

    /* Beliebiger Datenmüll darf nichts anrichten und nie unerlaubte Werte ergeben. */
    for (int round = 0; round < 20000; round++) {
        char junk[96];
        size_t size = (size_t)rand() % (sizeof(junk) - 1);
        static const char *const pieces[] = { "tastatur=", "bildname=", "uhrkorrektur=", "-", "=",
                                              "\n", "\r", "9999999999", "us", "\xEF\xBB\xBF", " " };
        size_t n = 0;
        while (n < size) {
            const char *piece = pieces[rand() % 11];
            for (; *piece && n < size; piece++)
                junk[n++] = *piece;
            if (rand() % 4 == 0 && n < size)
                junk[n++] = (char)(1 + rand() % 255);
        }
        junk[n] = '\0';
        parse(junk);
        for (int id = 0; id < SETTING_COUNT; id++)
            CHECK(setting(id) >= table[id].min && setting(id) <= table[id].max);
    }
}

static void test_storage(void)
{
    /* Was vor dem Laden geändert wurde, geht vor - alles andere kommt aus der Datei. */
    restart();
    work();
    setting_set(SET_KEYBOARD, 1);
    setting_set(SET_MOUSE_SPEED, 7);
    CHECK(strcmp(layout, "us") == 0);
    work();
    restart();
    setting_set(SET_MOUSE_SPEED, 2);
    work();
    CHECK(setting(SET_KEYBOARD) == 1 && setting(SET_MOUSE_SPEED) == 2);
    CHECK(strcmp(layout, "us") == 0);
    restart();
    work();
    CHECK(setting(SET_MOUSE_SPEED) == 2);
    CHECK(setting_set_name(SET_KEYBOARD, "de") && !setting_set_name(SET_KEYBOARD, "fr"));
    CHECK(strcmp(layout, "de") == 0);

    /* Eigenes Bild: erscheint, übersteht den Neustart und weicht einem Farbverlauf. */
    char name[FS_PATH_MAX];
    settings_use_picture("bild.gif");
    CHECK(*settings_picture_note());
    work();
    CHECK(shown == 64 && setting(SET_PICTURE) && !*settings_picture_note());
    restart();
    work();
    settings_picture_name(name);
    CHECK(shown == 64 && setting(SET_PICTURE) && strcmp(name, "bild.gif") == 0);
    settings_use_picture("kaputt.gif"); /* nicht lesbar: Das alte bleibt */
    work();
    settings_picture_name(name);
    CHECK(shown == 64 && setting(SET_PICTURE) && strcmp(name, "bild.gif") == 0);
    CHECK(*settings_picture_note());
    setting_set(SET_BACKDROP, 4);
    CHECK(shown == 0 && !setting(SET_PICTURE) && !*settings_picture_note());
    work();
    CHECK(!saved[1].name[0] || !saved[0].name[0]);      /* die Kopie ist weg */
    restart();
    work();
    CHECK(shown == 0 && setting(SET_BACKDROP) == 4);

    /* Ist die Kopie verschwunden, bleibt es beim Farbverlauf. */
    settings_use_picture("bild.gif");
    work();
    storage_remove("", PICTURE_NAME, false);
    restart();
    work();
    CHECK(shown == 0 && !setting(SET_PICTURE) && setting(SET_BACKDROP) == 4);

    /* Voller Datenträger: Das Bild erscheint, aber mit Hinweis. */
    disk_full = true;
    settings_use_picture("bild.gif");
    work();
    CHECK(shown == 64 && *settings_picture_note());
    disk_full = false;
    settings_use_picture("bild.gif");
    setting_set(SET_BACKDROP, 1);       /* schnell anders entschieden */
    work();
    CHECK(shown == 0 && !setting(SET_PICTURE) && setting(SET_BACKDROP) == 1);
    for (int i = 0; i < 2; i++)
        free(saved[i].data);
}

static void test_clock(void)
{
    /* Europas Regel seit 1996: letzter Sonntag im März bis letzter Sonntag im Oktober */
    setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
    tzset();
    int wrong = 0;
    for (time_t t = 820454400; t < (time_t)4102444800; t += 1800) {     /* 1996 bis 2099 */
        struct tm local;
        localtime_r(&t, &local);
        wrong += time_is_summer((uint64_t)t) != (local.tm_isdst > 0);
    }
    CHECK(wrong == 0);
    for (int i = 0; i < 20000; i++) {
        time_t t = (time_t)(((uint64_t)rand() << 16 ^ (uint64_t)rand()) % 7258118400u);
        struct tm utc;
        datetime_t split;
        gmtime_r(&t, &utc);
        time_split((uint64_t)t, &split);
        CHECK(split.year == utc.tm_year + 1900 && split.month == utc.tm_mon + 1 &&
              split.day == utc.tm_mday && split.hour == utc.tm_hour &&
              split.minute == utc.tm_min && split.second == utc.tm_sec);
    }

    datetime_t now;
    boot_info.boot_time.year = 2026;
    boot_info.boot_time.month = 7;
    boot_info.boot_time.day = 31;
    boot_info.boot_time.hour = 22;
    boot_info.boot_time.minute = 30;
    time_init();
    time_set_clock(false, 0);
    time_now(&now);
    CHECK(now.day == 31 && now.hour == 22 && now.minute == 30);
    time_set_clock(true, 0);            /* Sommerzeit: zwei Stunden später, schon der nächste Tag */
    time_now(&now);
    CHECK(now.month == 8 && now.day == 1 && now.hour == 0 && now.minute == 30);
    time_set_clock(false, -91);
    time_now(&now);
    CHECK(now.day == 31 && now.hour == 20 && now.minute == 59);
    boot_info.boot_time.month = 1;
    time_init();
    time_set_clock(true, 5);
    time_now(&now);
    CHECK(now.day == 31 && now.hour == 23 && now.minute == 35);
}

static void test_background(void)
{
    for (int round = 0; round < 3000; round++) {
        int w = 1 + rand() % 90, h = 1 + rand() % 90;
        int width = 1 + rand() % 70, height = 1 + rand() % 70;
        image_t *image = image_create(w, h);
        for (int i = 0; i < w * h; i++)
            image->pixels[i] = 0x004080C0;
        image = background_fit(image, width, height);
        CHECK(image && image->width == width && image->height == height);
        bool same = true;
        for (int i = 0; i < width * height; i++)
            same = same && (image->pixels[i] & 0xFFFFFF) == 0x4080C0;
        CHECK(same);
        image_free(image);
    }
    /* Links rot, rechts blau: Nach dem Zuschneiden bleibt die Mitte in der Mitte. */
    for (int size = 8; size <= 400; size *= 7) {
        image_t *image = image_create(100, 20);
        for (int i = 0; i < 2000; i++)
            image->pixels[i] = i % 100 < 50 ? 0xFF0000 : 0x0000FF;
        image = background_fit(image, size, size);
        CHECK(image->pixels[0] == 0xFF0000 && image->pixels[size - 1] == 0x0000FF);
        CHECK(image->pixels[size / 2 - 2] >> 16 > 0x80 && (image->pixels[size / 2 + 1] & 0xFF) > 0x80);
        image_free(image);
    }
    CHECK(background_fit(image_create(3, 3), 0, 5) == NULL);
}

int main(void)
{
    test_values();
    test_storage();
    test_clock();
    test_background();
    printf("Einstellungen: %d Prüfungen, %d Fehler\n", checks, failures);
    return failures != 0;
}
