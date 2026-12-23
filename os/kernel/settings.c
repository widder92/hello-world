/*
 * Einstellungen: Werte, ihre Wirkung und die Datei, in der sie stehen.
 *
 * Laden, Sichern und das Vorbereiten des Hintergrundbilds erledigt ein eigener
 * Task - so wartet niemand auf den Datenträger, der nur an einem Regler zieht.
 */
#include "settings.h"
#include "background.h"
#include "console.h"
#include "cpu.h"
#include "fs.h"
#include "gui.h"
#include "input.h"
#include "memory.h"
#include "storage.h"
#include "string.h"
#include "task.h"
#include "time.h"

#define FILE_NAME    "einstellungen.txt"
#define PICTURE_NAME "hintergrund.dat"  /* Kopie des Hintergrundbilds */
#define FILE_MAX     8192
#define SAVE_DELAY   400                /* ms: nicht bei jedem Schritt eines Reglers sichern */

static const char *const no_yes[] = { "nein", "ja", NULL };
static const char *const buttons[] = { "normal", "vertauscht", NULL };
static const char *const layouts[] = { "de", "us", NULL };
static const char *const clocks[] = { "ortszeit", "weltzeit", NULL };

/* So heißen die Angaben in der Datei; names: Werte stehen dort als Wort. */
static const struct {
    const char *key;
    int min, max, standard;
    const char *const *names;
} table[SETTING_COUNT] = {
    [SET_BACKDROP]     = { "hintergrund", 0, BACKDROP_COUNT - 1, 0, NULL },
    [SET_PICTURE]      = { "eigenes-bild", 0, 1, 0, no_yes },
    [SET_MOUSE_SPEED]  = { "maustempo", 1, 9, 5, NULL },
    [SET_MOUSE_SWAP]   = { "maustasten", 0, 1, 0, buttons },
    [SET_DOUBLE_CLICK] = { "doppelklick", 200, 1000, 450, NULL },
    [SET_KEYBOARD]     = { "tastatur", 0, 1, 0, layouts },
    [SET_CLOCK_UTC]    = { "rechneruhr", 0, 1, 0, clocks },
    [SET_CLOCK_SHIFT]  = { "uhrkorrektur", -CLOCK_SHIFT_MAX, CLOCK_SHIFT_MAX, 0, NULL },
    [SET_AUTO_UPDATE]  = { "updates-suchen", 0, 1, 1, no_yes },
};
#define KEY_PICTURE "bildname"

/*
 * Gespeichert ist der Abstand zum Standardwert: So stimmt alles auch, bevor
 * irgendetwas geladen wurde.
 */
static int offsets[SETTING_COUNT];
static bool changed[SETTING_COUNT];     /* vor dem Laden geändert - das geht vor */
static volatile bool loaded, dirty, saving;
static uint64_t changed_at;

/* Das Hintergrundbild: was gewünscht ist und wie weit es damit steht */
static char picture_name[FS_PATH_MAX];
static const char *volatile picture_note = "";
static struct {
    bool open;
    bool from_copy;                     /* die Kopie vom letzten Mal, nicht die Datei selbst */
    char path[FS_PATH_MAX];
    unsigned number;                    /* zählt mit jeder Entscheidung über den Hintergrund weiter */
} request;

int setting(setting_t id)
{
    return table[id].standard + offsets[id];
}

static void store(setting_t id, int value)
{
    value = value < table[id].min ? table[id].min : value > table[id].max ? table[id].max : value;
    offsets[id] = value - table[id].standard;
}

/* Sorgt dafür, dass der neue Wert gilt - soweit ihn nicht andere selbst abfragen. */
static void apply(setting_t id)
{
    if (id == SET_KEYBOARD)
        keyboard_set_layout(layouts[setting(id)]);
    else if (id == SET_CLOCK_UTC || id == SET_CLOCK_SHIFT)
        time_set_clock(setting(SET_CLOCK_UTC), setting(SET_CLOCK_SHIFT));
    else if (id == SET_BACKDROP)
        gui_refresh_desktop();
}

static void touch(setting_t id)
{
    changed[id] = true;
    changed_at = time_ms();
    dirty = true;
}

void setting_set(setting_t id, int value)
{
    uint64_t flags = irq_save();
    store(id, value);
    touch(id);
    if (id == SET_BACKDROP) {           /* ein Farbverlauf ersetzt das eigene Bild */
        store(SET_PICTURE, 0);
        touch(SET_PICTURE);
        request.open = false;
        request.number++;
        picture_note = "";
        picture_name[0] = '\0';
    }
    irq_restore(flags);
    if (id == SET_BACKDROP)
        gui_set_picture(NULL);
    apply(id);
}

static int find_name(setting_t id, const char *name)
{
    for (int i = 0; table[id].names && table[id].names[i]; i++) {
        if (strcmp(table[id].names[i], name) == 0)
            return i;
    }
    return -1;
}

bool setting_set_name(setting_t id, const char *name)
{
    int value = find_name(id, name);
    if (value >= 0)
        setting_set(id, value);
    return value >= 0;
}

/* --- Die Datei ------------------------------------------------------------------------- */

static bool parse_number(const char *text, int *out)
{
    bool minus = *text == '-';
    uint32_t value;
    if (!parse_uint(text + minus, &value) || value > 1000000)
        return false;
    *out = minus ? -(int)value : (int)value;
    return true;
}

static void take_line(char *line)
{
    char *value = line;
    while (*value && *value != '=')
        value++;
    if (*line == '#' || !*value)
        return;
    *value++ = '\0';
    if (strcmp(line, KEY_PICTURE) == 0) {
        if (!changed[SET_PICTURE])
            strlcpy(picture_name, value, sizeof(picture_name));
        return;
    }
    for (int id = 0; id < SETTING_COUNT; id++) {
        if (strcmp(line, table[id].key) != 0 || changed[id])
            continue;
        int number = find_name(id, value);
        if (table[id].names ? number >= 0 : parse_number(value, &number))
            store(id, number);
    }
}

void settings_parse(char *text)
{
    /* Wer die Datei unter Windows bearbeitet, hinterlässt vielleicht ein BOM und "\r\n". */
    if (strlen(text) >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0)
        text += 3;
    while (*text) {
        char *end = text;
        while (*end && *end != '\n')
            end++;
        char *next = *end ? end + 1 : end;
        while (end > text && (end[-1] == '\r' || end[-1] == ' '))
            end--;
        *end = '\0';
        take_line(text);
        text = next;
    }
}

size_t settings_format(char *out, size_t size)
{
    size_t n = (size_t)ksnprintf(out, size, "# Einstellungen von HelloOS\n");
    for (int id = 0; id < SETTING_COUNT; id++) {
        int value = setting(id);
        if (table[id].names)
            n += (size_t)ksnprintf(out + n, size - n, "%s=%s\n", table[id].key,
                                   table[id].names[value]);
        else
            n += (size_t)ksnprintf(out + n, size - n, "%s=%d\n", table[id].key, value);
    }
    if (setting(SET_PICTURE))
        n += (size_t)ksnprintf(out + n, size - n, KEY_PICTURE "=%s\n", picture_name);
    return n;
}

static void load(void)
{
    char *text;
    size_t size;
    bool found = storage_load(STORAGE_SETTINGS, FILE_NAME, FILE_MAX, &text, &size);

    uint64_t flags = irq_save();
    if (found)
        settings_parse(text);
    if (setting(SET_PICTURE) && !changed[SET_PICTURE]) {
        request.open = request.from_copy = true;
        request.number++;
    }
    loaded = true;
    irq_restore(flags);

    if (found)
        kfree(text);
    for (int id = 0; id < SETTING_COUNT; id++)
        apply(id);
}

static void save(void)
{
    char text[1024];
    saving = true;
    dirty = false;
    uint64_t flags = irq_save();
    size_t size = settings_format(text, sizeof(text));
    bool picture = setting(SET_PICTURE);
    irq_restore(flags);
    storage_save(STORAGE_SETTINGS, FILE_NAME, text, size);
    if (!picture)
        storage_remove(STORAGE_SETTINGS, PICTURE_NAME, false);
    saving = false;
}

/* --- Hintergrundbild -------------------------------------------------------------------- */

void settings_use_picture(const char *path)
{
    uint64_t flags = irq_save();
    strlcpy(request.path, path, sizeof(request.path));
    picture_note = "Das Bild wird vorbereitet ...";
    changed[SET_PICTURE] = true;        /* beim Laden gilt dann nicht mehr das alte Bild */
    request.open = true;
    request.from_copy = false;
    request.number++;
    irq_restore(flags);
}

void settings_picture_name(char *out)
{
    uint64_t flags = irq_save();
    strlcpy(out, picture_name, FS_PATH_MAX);
    irq_restore(flags);
}

const char *settings_picture_note(void)
{
    return picture_note;
}

/* Liest, entschlüsselt und zeigt das gewünschte Bild. */
static void prepare_picture(void)
{
    char path[FS_PATH_MAX];
    char *data = NULL;
    size_t size = 0;
    int width, height;
    const char *note = "", *reason = "nicht genug Speicher";

    uint64_t flags = irq_save();
    unsigned number = request.number;
    bool from_copy = request.from_copy;
    request.open = false;
    saving = true;
    strlcpy(path, from_copy ? PICTURE_NAME : request.path, sizeof(path));
    irq_restore(flags);

    image_t *image = NULL;
    int err = FS_OK;
    if (from_copy)
        err = storage_load(STORAGE_SETTINGS, PICTURE_NAME, FS_FILE_MAX, &data, &size)
                  ? FS_OK : FS_ERR_NOT_FOUND;
    else
        err = fs_read(path, &data, &size);
    if (err == FS_OK)
        image = image_decode((const uint8_t *)data, size, &reason);
    else
        reason = fs_error_text(err);
    gui_screen_size(&width, &height);
    if (image)
        image = background_fit(image, width, height);
    if (image && !from_copy && number == request.number &&
        !storage_save(STORAGE_SETTINGS, PICTURE_NAME, data, size)) {
        /* Dann soll beim nächsten Start auch kein altes Bild erscheinen. */
        storage_remove(STORAGE_SETTINGS, PICTURE_NAME, false);
        note = "Das Bild ließ sich nicht sichern - es bleibt nur bis zum Ausschalten.";
    }
    if (data)
        kfree(data);

    /* Hat sich der Benutzer inzwischen anders entschieden, gilt das. */
    flags = irq_save();
    bool current = number == request.number;
    if (current && image && !from_copy) {
        store(SET_PICTURE, 1);
        touch(SET_PICTURE);
        strlcpy(picture_name, path, sizeof(picture_name));
    } else if (current && !image && from_copy) {
        store(SET_PICTURE, 0);
        picture_name[0] = '\0';
    } else if (current && !image) {     /* es bleibt beim bisherigen Hintergrund */
        note = "Dieses Bild lässt sich nicht als Hintergrund verwenden.";
    }
    if (current)
        picture_note = note;
    irq_restore(flags);

    if (!image)
        klog("Hintergrundbild %s: %s\n", path, reason);
    else if (current)
        gui_set_picture(image);
    else
        image_free(image);
    saving = false;
}

/* --- Task --------------------------------------------------------------------------------- */

static void settings_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (!loaded && storage_available())
            load();
        if (request.open)
            prepare_picture();
        if (loaded && dirty && time_ms() - changed_at >= SAVE_DELAY)
            save();
        task_sleep(100);
    }
}

void settings_init(void)
{
    task_create("einstellungen", settings_task, NULL, NULL);
}

void settings_wait_loaded(uint32_t timeout_ms)
{
    uint64_t end = time_ms() + timeout_ms;
    while (!loaded && time_ms() < end)
        task_sleep(200);
}

void settings_flush(void)
{
    changed_at = 0;                     /* nicht länger warten */
    uint64_t end = time_ms() + 3000;
    while (loaded && (dirty || saving || request.open) && time_ms() < end)
        task_sleep(20);
}
