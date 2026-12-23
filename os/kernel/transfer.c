/*
 * Dateiübertragung als Fenster: links ein eigener Ordner, rechts einer auf
 * dem Server (über SFTP, siehe sftp.h). Was dauert - verbinden, auflisten,
 * übertragen -, erledigt ein Helfer-Task, damit das Fenster bedienbar bleibt.
 *
 * Übertragen wird auch durch Ziehen (siehe gui.h): eigene Dateien, auch aus
 * anderen Fenstern, auf die rechte Seite, Dateien vom Server in einen eigenen
 * Ordner - links oder in einem Fenster "Dateien".
 */
#include "apps.h"
#include "console.h"
#include "fs.h"
#include "gui.h"
#include "input.h"
#include "listing.h"
#include "memory.h"
#include "settings.h"
#include "sftp.h"
#include "storage.h"
#include "sound.h"
#include "string.h"
#include "task.h"
#include "textedit.h"
#include "time.h"

/* Das Fenster lässt sich vergrößern: Die beiden Listen wachsen mit. */
#define WIDTH        (app->width)
#define HEIGHT       (app->height)
#define START_WIDTH  900
#define START_HEIGHT 556
#define MARGIN       12
#define FIELD_Y      10
#define FIELD_H      26
#define PANE_W       ((WIDTH - 3 * MARGIN) / 2)
#define LEFT_X       MARGIN
#define RIGHT_X      (MARGIN + PANE_W + 12)
#define HEADER_Y     46
#define LIST_Y       68
#define ROW_H        18
#define BUTTON_H     28
#define STATUS_Y     (HEIGHT - 44)
#define BUTTON_Y     (STATUS_Y - 10 - BUTTON_H)
#define ROWS         ((BUTTON_Y - 10 - LIST_Y) / ROW_H)
#define LIST_H       (ROWS * ROW_H)
#define COLUMNS      (PANE_W / FONT_W - 1)
#define SETTINGS     "transfer.txt"
#define DRAG_START   6                  /* erst ab so vielen Pixeln wird aus einem Klick ein Ziehen */

#define C_BACKGROUND RGB(246, 244, 240)
#define C_TEXT       RGB(34, 38, 48)
#define C_MUTED      RGB(120, 124, 134)
#define C_FIELD      RGB(255, 255, 255)
#define C_BORDER     RGB(190, 192, 198)
#define C_FOCUS      RGB(48, 104, 196)
#define C_SELECTED   RGB(206, 222, 248)
#define C_FOLDER     RGB(150, 100, 20)
#define C_ERROR      RGB(196, 56, 56)
#define C_GOOD       RGB(40, 130, 70)
#define C_BAR        RGB(232, 230, 224)

enum { F_HOST, F_PORT, F_USER, F_PASSWORD, FIELDS, FOCUS_LOCAL = FIELDS, FOCUS_REMOTE };

typedef enum {
    JOB_CONNECT, JOB_LIST, JOB_DOWNLOAD, JOB_UPLOAD, JOB_DELETE, JOB_MKDIR,
} job_t;

typedef enum {
    PROMPT_NONE,
    PROMPT_TRUST,                       /* Helfer wartet: Serverschlüssel annehmen? */
    PROMPT_CONFIRM,                     /* Rückfrage vor einer Aktion */
    PROMPT_NAME,                        /* Name für einen neuen Ordner */
} prompt_t;

typedef struct {
    window_t *window;
    int width, height;
    bool closing;

    char field[FIELDS][96];
    size_t field_len[FIELDS];
    int focus;

    /* Verbindung - nur der Helfer-Task spricht mit dem Server */
    sftp_t *sftp;
    bool connected;
    char cwd[1024];
    sftp_entry_t *remote;               /* gehört dem Fenster-Task */
    int remote_count, remote_selected, remote_top;
    sftp_entry_t *incoming;             /* vom Helfer bereitgelegt */
    int incoming_count;
    char incoming_cwd[1024];
    bool incoming_ready;

    char folder[FS_PATH_MAX];           /* der eigene Ordner links */
    listed_t *local;                    /* FS_MAX_FILES Plätze */
    int local_count, local_selected, local_top;
    uint32_t local_generation;

    /* Laufender Auftrag */
    bool busy;
    job_t job;
    char job_name[256];
    char job_folder[FS_PATH_MAX];       /* der eigene Ordner, für den der Auftrag gilt */
    bool job_directory;
    drag_t *queue;                      /* Dateien, die nacheinander hochgeladen werden ... */
    const char *queue_next;             /* ... ab hier stehen sie noch aus */
    int queue_done;
    uint64_t progress_done, progress_total;
    uint64_t busy_since;

    char status[200];
    bool status_error;

    prompt_t prompt;
    char prompt_line[2][320];
    char prompt_yes[20];
    job_t confirm_job;                  /* was nach "Ja" geschieht */
    bool confirm_local;                 /* ... oder: eigene Datei löschen */
    int trust_answer;                   /* 0 offen, 1 ja, 2 nein */
    char input[64];
    size_t input_len;

    uint64_t last_click;
    int last_click_row, last_click_pane;

    int press_pane;                     /* in dieser Liste ist die Maustaste gedrückt, 0: in keiner */
    int press_x, press_y;
    drag_t *over;                       /* Dateien, die gerade über das Fenster gezogen werden */
    int over_x, over_y;
} app_t;

static void set_status(app_t *app, bool error, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    kvsnprintf(app->status, sizeof(app->status), fmt, ap);
    va_end(ap);
    app->status_error = error;
}

/* --- Helfer-Task ------------------------------------------------------------------------- */

static void progress(void *ctx, uint64_t done, uint64_t total)
{
    app_t *app = ctx;
    app->progress_done = done;
    app->progress_total = total;
}

static bool trust(void *ctx, const char *server, const char *type,
                  const char *fingerprint, bool changed)
{
    app_t *app = ctx;
    ksnprintf(app->prompt_line[0], sizeof(app->prompt_line[0]),
              changed ? "ACHTUNG: Der Schlüssel von %s hat sich geändert! Im Zweifel abbrechen."
                      : "Erste Verbindung mit %s. Stimmt der Fingerabdruck (%s)?",
              server, type);
    strlcpy(app->prompt_line[1], fingerprint, sizeof(app->prompt_line[1]));
    strlcpy(app->prompt_yes, changed ? "Trotzdem" : "Vertrauen", sizeof(app->prompt_yes));
    app->trust_answer = 0;
    app->prompt = PROMPT_TRUST;
    sound_play(SOUND_NOTIFY);
    while (app->trust_answer == 0 && !app->closing)
        task_sleep(50);
    app->prompt = PROMPT_NONE;
    return app->trust_answer == 1;
}

/* Liest einen Ordner und legt das Ergebnis für den Fenster-Task bereit. */
static bool load_directory(app_t *app, const char *path)
{
    sftp_entry_t *entries;
    int count;
    char real[1024];

    if (!sftp_realpath(app->sftp, path, real, sizeof(real)) ||
        !sftp_list(app->sftp, real, &entries, &count))
        return false;
    while (app->incoming_ready && !app->closing)
        task_sleep(20);                 /* das vorige Ergebnis ist noch nicht abgeholt */
    app->incoming = entries;
    app->incoming_count = count;
    strlcpy(app->incoming_cwd, real, sizeof(app->incoming_cwd));
    app->incoming_ready = true;
    return true;
}

static void remember_server(const app_t *app)
{
    char text[320];
    int n = ksnprintf(text, sizeof(text), "%s\n%s\n%s\n", app->field[F_HOST],
                      app->field[F_PORT], app->field[F_USER]);
    storage_save(STORAGE_SETTINGS, SETTINGS, text, (size_t)n);
}

static void worker(void *arg)
{
    app_t *app = arg;
    char path[1024], error[200], own[FS_PATH_MAX];
    bool ok = false;

    switch (app->job) {
    case JOB_CONNECT: {
        uint32_t port = 22;
        if (app->field_len[F_PORT] > 0 &&
            (!parse_uint(app->field[F_PORT], &port) || port == 0 || port > 65535)) {
            set_status(app, true, "Der Port muss eine Zahl zwischen 1 und 65535 sein");
            break;
        }
        ssh_options_t options = {
            .host = app->field[F_HOST], .port = (uint16_t)port,
            .user = app->field[F_USER], .password = app->field[F_PASSWORD],
            .trust = trust, .trust_ctx = app,
        };
        set_status(app, false, "Verbinde mit %s ...", app->field[F_HOST]);
        app->sftp = sftp_connect(&options, error, sizeof(error));
        if (!app->sftp) {
            set_status(app, true, "%s", error);
            break;
        }
        /* Das Passwort wird nicht mehr gebraucht. */
        memset(app->field[F_PASSWORD], 0, sizeof(app->field[F_PASSWORD]));
        app->field_len[F_PASSWORD] = 0;
        ok = load_directory(app, ".");
        if (ok) {
            app->connected = true;
            app->focus = FOCUS_REMOTE;
            remember_server(app);
            set_status(app, false, "Verbunden mit %s", app->field[F_HOST]);
        }
        break;
    }
    case JOB_LIST:
        sftp_join(app->cwd, app->job_name, path, sizeof(path));
        ok = load_directory(app, path);
        if (ok)
            set_status(app, false, "");
        break;
    case JOB_DOWNLOAD: {
        char *data;
        size_t size;
        sftp_join(app->cwd, app->job_name, path, sizeof(path));
        ok = sftp_download(app->sftp, path, FS_FILE_MAX, &data, &size, progress, app);
        if (!ok)
            break;
        int err = fs_join(app->job_folder, app->job_name, own)
                      ? fs_write(own, data, size, false) : FS_ERR_LONG;
        kfree(data);
        if (err != FS_OK) {
            set_status(app, true, "%s ließ sich hier nicht speichern: %s",
                       app->job_name, fs_error_text(err));
            ok = true;                  /* kein Fehler der Verbindung */
            break;
        }
        const file_t *f = fs_find(own);
        set_status(app, !(f && f->saved), f && f->saved
                       ? "%s geholt (%zu Bytes)"
                       : "%s geholt (%zu Bytes) - aber nur im Arbeitsspeicher, kein Datenträger",
                   app->job_name, size);
        break;
    }
    case JOB_UPLOAD: {
        char *data;
        size_t size;
        int err = fs_join(app->job_folder, app->job_name, own) ? fs_read(own, &data, &size)
                                                               : FS_ERR_LONG;
        if (err != FS_OK) {
            set_status(app, true, "%s lässt sich nicht lesen: %s", app->job_name,
                       fs_error_text(err));
            ok = true;
            break;
        }
        sftp_join(app->cwd, app->job_name, path, sizeof(path));
        ok = sftp_upload(app->sftp, path, data, size, progress, app);
        kfree(data);
        if (ok) {
            set_status(app, false, "%s hochgeladen (%zu Bytes)", app->job_name, size);
            ok = load_directory(app, app->cwd);
        }
        break;
    }
    case JOB_DELETE:
        sftp_join(app->cwd, app->job_name, path, sizeof(path));
        ok = app->job_directory ? sftp_rmdir(app->sftp, path)
                                : sftp_remove(app->sftp, path);
        if (ok) {
            set_status(app, false, "%s auf dem Server gelöscht", app->job_name);
            ok = load_directory(app, app->cwd);
        } else if (app->job_directory && sftp_alive(app->sftp)) {
            set_status(app, true, "Der Ordner ließ sich nicht löschen - ist er leer?");
            ok = true;
        }
        break;
    case JOB_MKDIR:
        sftp_join(app->cwd, app->job_name, path, sizeof(path));
        ok = sftp_mkdir(app->sftp, path);
        if (ok) {
            set_status(app, false, "Ordner %s angelegt", app->job_name);
            ok = load_directory(app, app->cwd);
        }
        break;
    }

    if (!ok && app->sftp) {
        set_status(app, true, "%s", sftp_error(app->sftp));
        sound_play(SOUND_ERROR);
        if (!sftp_alive(app->sftp) || !app->connected) {
            sftp_close(app->sftp);
            app->sftp = NULL;
            app->connected = false;
            app->focus = F_HOST;
        }
    }
    app->progress_total = 0;
    app->busy = false;
}

/* Bei JOB_DOWNLOAD und JOB_UPLOAD steht der eigene Ordner dazu schon in job_folder. */
static void start_job(app_t *app, job_t job, const char *name, bool directory)
{
    if (app->busy)
        return;
    app->job = job;
    strlcpy(app->job_name, name ? name : "", sizeof(app->job_name));
    app->job_directory = directory;
    app->progress_done = app->progress_total = 0;
    app->busy = true;
    app->busy_since = time_ms();
    if (task_create("uebertragung", worker, app, NULL) < 0) {
        app->busy = false;
        set_status(app, true, "Zu viele Tasks - bitte etwas schließen");
    }
}

/* --- Listen ----------------------------------------------------------------------------------- */

static void refresh_local(app_t *app)
{
    if (app->local_generation == fs_generation())
        return;
    app->local_generation = fs_generation();
    while (!fs_is_folder(app->folder))  /* gelöscht oder umbenannt */
        fs_parent(app->folder, app->folder);
    app->local_count = list_folder(app->folder, false, SORT_NAME, false, app->local, FS_MAX_FILES);
}

static void show_local(app_t *app, const char *folder)
{
    strlcpy(app->folder, folder, sizeof(app->folder));
    app->local_selected = app->local_top = 0;
    app->local_generation = fs_generation() - 1;
    refresh_local(app);
}

/* Auch links ist Zeile 0 in einem Unterordner "..". */
static int local_rows(const app_t *app)
{
    return app->local_count + (*app->folder ? 1 : 0);
}

static const listed_t *local_entry(const app_t *app, int row)
{
    if (*app->folder)
        row--;
    return row >= 0 && row < app->local_count ? &app->local[row] : NULL;
}

/* Zeile 0 des Server-Ordners ist ".." (außer ganz oben). */
static bool has_parent(const app_t *app)
{
    return app->connected && strcmp(app->cwd, "/") != 0;
}

static int remote_rows(const app_t *app)
{
    return app->remote_count + (has_parent(app) ? 1 : 0);
}

static const sftp_entry_t *remote_entry(const app_t *app, int row)
{
    if (has_parent(app))
        row--;
    return row >= 0 && row < app->remote_count ? &app->remote[row] : NULL;
}

static void take_incoming(app_t *app)
{
    if (!app->incoming_ready)
        return;
    bool same = strcmp(app->cwd, app->incoming_cwd) == 0;
    kfree(app->remote);
    app->remote = app->incoming;
    app->remote_count = app->incoming_count;
    strlcpy(app->cwd, app->incoming_cwd, sizeof(app->cwd));
    app->incoming = NULL;
    app->incoming_ready = false;
    if (!same) {
        app->remote_selected = 0;
        app->remote_top = 0;
    } else if (app->remote_selected >= remote_rows(app)) {
        app->remote_selected = remote_rows(app) ? remote_rows(app) - 1 : 0;
    }
}

/* Hält die Auswahl im sichtbaren Ausschnitt. */
static void clamp(const app_t *app, int count, int *selected, int *top)
{
    if (*selected >= count)
        *selected = count ? count - 1 : 0;
    if (*selected < 0)
        *selected = 0;
    if (*selected < *top)
        *top = *selected;
    if (*selected >= *top + ROWS)
        *top = *selected - ROWS + 1;
    if (*top < 0)
        *top = 0;
}

/* --- Zeichnen ---------------------------------------------------------------------------------- */

static rect_t field_rect(int i)
{
    static const int x[FIELDS] = { 12, 320, 392, 580 };
    static const int w[FIELDS] = { 300, 64, 180, 180 };
    return rect_make(x[i], FIELD_Y, w[i], FIELD_H);
}

static rect_t connect_rect(void)
{
    return rect_make(768, FIELD_Y, 120, FIELD_H);
}

enum { B_UPLOAD, B_EDIT, B_DELETE_LOCAL, B_DOWNLOAD, B_MKDIR, B_DELETE_REMOTE, B_RELOAD,
       BUTTONS };
static const char *const button_label[BUTTONS] = {
    "Hochladen >>", "Bearbeiten", "Löschen",
    "<< Herunterladen", "Neuer Ordner", "Löschen", "Neu laden",
};

static rect_t button_rect(const app_t *app, int i)
{
    static const int offset[BUTTONS] = { 0, 126, 232, 0, 146, 262, 342 };
    static const int w[BUTTONS] = { 120, 100, 76, 140, 110, 74, 90 };
    return rect_make((i < B_DOWNLOAD ? LEFT_X : RIGHT_X) + offset[i], BUTTON_Y, w[i],
                     BUTTON_H);
}

static rect_t yes_rect(const app_t *app)
{
    return rect_make(WIDTH - MARGIN - 110 - 6 - 110, STATUS_Y, 110, BUTTON_H);
}

static rect_t no_rect(const app_t *app)
{
    return rect_make(WIDTH - MARGIN - 110, STATUS_Y, 110, BUTTON_H);
}

/* Kürzt einen Text auf columns Zeichen; ".." zeigt, dass etwas fehlt. */
static void fit(const char *text, int columns, char *out, size_t size)
{
    size_t n = 0;
    int shown = 0;
    int total = gfx_text_width(text) / FONT_W;
    int limit = total > columns ? columns - 2 : columns;
    while (*text && shown < limit && n + 4 < size) {
        out[n++] = *text++;
        while (((uint8_t)*text & 0xC0) == 0x80 && n + 4 < size)
            out[n++] = *text++;
        shown++;
    }
    if (total > columns) {
        out[n++] = '.';
        out[n++] = '.';
    }
    out[n] = '\0';
}

static void format_size(uint64_t bytes, char *out, size_t size)
{
    if (bytes < 10000)
        ksnprintf(out, size, "%llu B", bytes);
    else if (bytes < 10 * 1024 * 1024)
        ksnprintf(out, size, "%llu KB", bytes / 1024);
    else
        ksnprintf(out, size, "%llu MB", bytes / (1024 * 1024));
}

static void draw_row(const app_t *app, surface_t *s, int x, int row, const char *name,
                     const char *detail, bool selected, bool focused, color_t color)
{
    char shown[200];
    int y = LIST_Y + row * ROW_H;
    if (selected)
        gfx_fill(s, x + 1, y, PANE_W - 2, ROW_H, focused ? C_SELECTED : C_BAR);
    fit(name, COLUMNS - 11, shown, sizeof(shown));
    gfx_text(s, x + 6, y + 1, shown, color, false);
    gfx_text(s, x + PANE_W - 6 - gfx_text_width(detail), y + 1, detail, C_MUTED, false);
}

static void draw_pane(const app_t *app, surface_t *s, int x, const char *title,
                      bool focused)
{
    char shown[200];
    fit(title, COLUMNS, shown, sizeof(shown));
    gfx_text(s, x + 2, HEADER_Y, shown, C_TEXT, true);
    gfx_fill(s, x, LIST_Y - 2, PANE_W, LIST_H + 4, C_FIELD);
    gfx_frame(s, x, LIST_Y - 2, PANE_W, LIST_H + 4, focused ? C_FOCUS : C_BORDER);
}

/* --- Wohin kommt, was hier losgelassen wird? --- */

static rect_t pane_rect(const app_t *app, int pane)
{
    return rect_make(pane == FOCUS_LOCAL ? LEFT_X : RIGHT_X, LIST_Y - 2, PANE_W, LIST_H + 4);
}

/* Die Ordner unter diesen Pfaden: So etwas lässt sich nicht hochladen. */
static bool has_folder(const char *paths)
{
    char path[FS_PATH_MAX];
    while (fs_next_path(&paths, path)) {
        if (fs_is_folder(path))
            return true;
    }
    return false;
}

/*
 * Was geschieht mit dem, was hier losgelassen wird? Links kommt etwas vom
 * Server in den Ordner folder, rechts werden eigene Dateien hochgeladen.
 */
typedef enum { DROP_NONE, DROP_DOWNLOAD, DROP_UPLOAD } drop_t;

static drop_t drop_at(const app_t *app, const drag_t *d, int x, int y, char *folder, rect_t *where)
{
    if (!app->connected || app->busy || app->queue || app->prompt != PROMPT_NONE)
        return DROP_NONE;
    *where = pane_rect(app, FOCUS_REMOTE);
    if (rect_contains(*where, x, y))
        return d->kind == DRAG_FILES && !has_folder(d->paths) ? DROP_UPLOAD : DROP_NONE;
    *where = pane_rect(app, FOCUS_LOCAL);
    if (!rect_contains(*where, x, y) || d->kind != DRAG_FOREIGN)
        return DROP_NONE;
    strlcpy(folder, app->folder, FS_PATH_MAX);
    int row = y >= LIST_Y ? (y - LIST_Y) / ROW_H : ROWS;
    const listed_t *f = row < ROWS ? local_entry(app, app->local_top + row) : NULL;
    if (f && f->folder && fs_join(app->folder, f->name, folder))
        *where = rect_make(LEFT_X + 1, LIST_Y + row * ROW_H, PANE_W - 2, ROW_H);
    return DROP_DOWNLOAD;
}

static void draw(app_t *app)
{
    static const char *const hint[FIELDS] = { "Server", "Port 22", "Benutzer", "Passwort" };
    surface_t *s = window_surface(app->window);
    char text[FS_PATH_MAX + 80], detail[32];

    gfx_fill(s, 0, 0, WIDTH, HEIGHT, C_BACKGROUND);

    /* Verbindungszeile */
    for (int i = 0; i < FIELDS; i++) {
        rect_t r = field_rect(i);
        bool focused = app->focus == i && !app->connected;
        gfx_fill(s, r.x, r.y, r.w, r.h, app->connected ? C_BAR : C_FIELD);
        gfx_frame(s, r.x, r.y, r.w, r.h, focused ? C_FOCUS : C_BORDER);
        if (app->field_len[i] == 0 && !focused) {
            gfx_text(s, r.x + 6, r.y + 5, i == F_PASSWORD && app->connected ? "" : hint[i],
                     C_MUTED, false);
            continue;
        }
        if (i == F_PASSWORD) {
            size_t n = 0;
            for (const char *p = app->field[i]; *p && n + 1 < sizeof(text); p++) {
                if (((uint8_t)*p & 0xC0) != 0x80)
                    text[n++] = '*';
            }
            text[n] = '\0';
        } else {
            strlcpy(text, app->field[i], sizeof(text));
        }
        /* Passt der Text nicht ins Feld, ist sein Ende zu sehen. */
        const char *shown = text;
        int columns = (r.w - 14) / FONT_W;
        for (int extra = gfx_text_width(shown) / FONT_W - columns; extra > 0; extra--) {
            shown++;
            while (((uint8_t)*shown & 0xC0) == 0x80)
                shown++;
        }
        int end = gfx_text(s, r.x + 6, r.y + 5, shown, C_TEXT, false);
        if (focused)
            gfx_fill(s, end + 1, r.y + 5, 2, FONT_H, C_TEXT);
    }
    ui_button(s, connect_rect(), app->connected ? "Trennen" : "Verbinden", !app->connected);

    /* Links: eigene Dateien */
    ksnprintf(text, sizeof(text), "%s%s", *app->folder ? app->folder : "Eigene Dateien",
              storage_available() ? "" : " (nur Arbeitsspeicher!)");
    draw_pane(app, s, LEFT_X, text, app->focus == FOCUS_LOCAL);
    clamp(app, local_rows(app), &app->local_selected, &app->local_top);
    for (int row = 0; row < ROWS && app->local_top + row < local_rows(app); row++) {
        int index = app->local_top + row;
        const listed_t *f = local_entry(app, index);
        strlcpy(detail, f && f->folder ? "Ordner" : "eine Ebene höher", sizeof(detail));
        if (f && !f->folder)
            format_size(f->size, detail, sizeof(detail));
        draw_row(app, s, LEFT_X, row, f ? f->name : "..", detail, index == app->local_selected,
                 app->focus == FOCUS_LOCAL,
                 !f || f->folder ? C_FOLDER : f->saved || f->builtin ? C_TEXT : C_ERROR);
    }

    /* Rechts: der Server */
    if (app->connected)
        ksnprintf(text, sizeof(text), "Server: %s", app->cwd);
    else
        strlcpy(text, "Server (nicht verbunden)", sizeof(text));
    draw_pane(app, s, RIGHT_X, text, app->focus == FOCUS_REMOTE);
    if (app->connected) {
        int rows = remote_rows(app);
        clamp(app, rows, &app->remote_selected, &app->remote_top);
        for (int row = 0; row < ROWS && app->remote_top + row < rows; row++) {
            int index = app->remote_top + row;
            const sftp_entry_t *e = remote_entry(app, index);
            bool selected = index == app->remote_selected;
            if (!e) {
                draw_row(app, s, RIGHT_X, row, "..", "eine Ebene höher", selected,
                         app->focus == FOCUS_REMOTE, C_FOLDER);
            } else if (e->directory) {
                draw_row(app, s, RIGHT_X, row, e->name, "Ordner", selected,
                         app->focus == FOCUS_REMOTE, C_FOLDER);
            } else {
                format_size(e->size, detail, sizeof(detail));
                draw_row(app, s, RIGHT_X, row, e->name, detail, selected,
                         app->focus == FOCUS_REMOTE, C_TEXT);
            }
        }
    } else {
        gfx_text(s, RIGHT_X + 12, LIST_Y + 12,
                 "Oben Server, Benutzer und Passwort eintragen,", C_MUTED, false);
        gfx_text(s, RIGHT_X + 12, LIST_Y + 12 + ROW_H,
                 "dann \"Verbinden\" (oder Enter).", C_MUTED, false);
        gfx_text(s, RIGHT_X + 12, LIST_Y + 12 + 3 * ROW_H,
                 "Die Verbindung läuft über SFTP - verschlüsselt.", C_MUTED, false);
    }

    rect_t target;
    if (app->over && drop_at(app, app->over, app->over_x, app->over_y, text, &target) != DROP_NONE) {
        gfx_frame(s, target.x, target.y, target.w, target.h, C_FOCUS);
        gfx_frame(s, target.x + 1, target.y + 1, target.w - 2, target.h - 2, C_FOCUS);
    }

    for (int i = 0; i < BUTTONS; i++)
        ui_button(s, button_rect(app, i), button_label[i], false);

    /* Unten: Rückfrage oder Statuszeile */
    gfx_fill(s, 0, STATUS_Y - 6, WIDTH, HEIGHT - STATUS_Y + 6, C_BAR);
    if (app->prompt == PROMPT_NAME) {
        ksnprintf(text, sizeof(text), "Name des neuen Ordners: %s", app->input);
        int end = gfx_text(s, MARGIN, STATUS_Y + 6, text, C_TEXT, true);
        gfx_fill(s, end + 1, STATUS_Y + 6, 2, FONT_H, C_TEXT);
        gfx_text(s, WIDTH - MARGIN - 28 * FONT_W, STATUS_Y + 6,
                 "Enter anlegen   Esc abbrechen", C_MUTED, false);
    } else if (app->prompt != PROMPT_NONE) {
        int columns = (yes_rect(app).x - 2 * MARGIN) / FONT_W;
        fit(app->prompt_line[0], columns, text, sizeof(text));
        gfx_text(s, MARGIN, STATUS_Y - 2, text, C_TEXT, true);
        fit(app->prompt_line[1], columns, text, sizeof(text));
        gfx_text(s, MARGIN, STATUS_Y + 16, text, C_TEXT, false);
        ui_button(s, yes_rect(app), app->prompt_yes, true);
        ui_button(s, no_rect(app), "Abbrechen", false);
    } else if (app->busy && app->progress_total > 0) {
        int percent = (int)(app->progress_done * 100 / app->progress_total);
        ksnprintf(text, sizeof(text), "%s: %d %%", app->job_name, percent);
        gfx_text(s, MARGIN, STATUS_Y + 6, text, C_TEXT, false);
        int bar = WIDTH - 400 - MARGIN;
        gfx_frame(s, 400, STATUS_Y + 8, bar, 12, C_BORDER);
        gfx_fill(s, 401, STATUS_Y + 9, (bar - 2) * percent / 100, 10, C_FOCUS);
    } else if (app->busy) {
        ksnprintf(text, sizeof(text), "%s  (%llu s)",
                  app->status[0] ? app->status : "Einen Moment ...",
                  (time_ms() - app->busy_since) / 1000);
        gfx_text(s, MARGIN, STATUS_Y + 6, text, C_TEXT, false);
    } else {
        fit(app->status[0] ? app->status
                           : "Tab wechselt die Seite, Enter öffnet, Entf löscht. Ziehen überträgt.",
            (WIDTH - 2 * MARGIN) / FONT_W, text, sizeof(text));
        gfx_text(s, MARGIN, STATUS_Y + 6, text,
                 !app->status[0] ? C_MUTED : app->status_error ? C_ERROR : C_GOOD, false);
    }
    window_invalidate(app->window, 0, 0, WIDTH, HEIGHT);
}

/* --- Aktionen ---------------------------------------------------------------------------------- */

static const listed_t *selected_local(const app_t *app)
{
    return local_entry(app, app->local_selected);
}

static void ask(app_t *app, job_t job, const char *yes, const char *line0,
                const char *line1)
{
    strlcpy(app->prompt_line[0], line0, sizeof(app->prompt_line[0]));
    strlcpy(app->prompt_line[1], line1, sizeof(app->prompt_line[1]));
    strlcpy(app->prompt_yes, yes, sizeof(app->prompt_yes));
    sound_play(SOUND_NOTIFY);
    app->confirm_job = job;
    app->confirm_local = false;
    app->job_directory = false;
    app->prompt = PROMPT_CONFIRM;
}

static bool need_connection(app_t *app)
{
    if (!app->connected)
        set_status(app, true, "Erst mit einem Server verbinden");
    return app->connected;
}

static void action_connect(app_t *app)
{
    if (app->connected) {
        /* Trennen: Der Helfer ist nicht beschäftigt, also darf das Fenster schließen. */
        sftp_close(app->sftp);
        app->sftp = NULL;
        app->connected = false;
        app->focus = F_HOST;
        set_status(app, false, "Verbindung getrennt");
    } else if (app->field_len[F_HOST] == 0 || app->field_len[F_USER] == 0) {
        set_status(app, true, "Server und Benutzer müssen eingetragen sein");
    } else {
        start_job(app, JOB_CONNECT, NULL, false);
    }
}

/* Lädt eine Datei aus diesem Ordner hoch - oder fragt erst, ob sie eine andere ersetzen darf. */
static void upload(app_t *app, const char *folder, const char *name)
{
    char line[320];
    strlcpy(app->job_folder, folder, sizeof(app->job_folder));
    strlcpy(app->job_name, name, sizeof(app->job_name));
    for (int i = 0; i < app->remote_count; i++) {
        if (strcmp(app->remote[i].name, name) == 0) {
            ksnprintf(line, sizeof(line), "%s gibt es auf dem Server schon.", name);
            ask(app, JOB_UPLOAD, "Ersetzen", line,
                "Die Datei dort wird überschrieben - das lässt sich nicht rückgängig machen.");
            return;
        }
    }
    start_job(app, JOB_UPLOAD, name, false);
}

/* Holt eine Datei vom Server in diesen eigenen Ordner; auch hier wird erst gefragt. */
static void download(app_t *app, const char *folder, const char *name)
{
    char line[320], own[FS_PATH_MAX];
    strlcpy(app->job_folder, folder, sizeof(app->job_folder));
    strlcpy(app->job_name, name, sizeof(app->job_name));
    const file_t *there = fs_join(folder, name, own) ? fs_find(own) : NULL;
    if (there && there->folder) {
        set_status(app, true, "Dort heißt schon ein Ordner %s", name);
        return;
    }
    if (there) {
        ksnprintf(line, sizeof(line), "%s gibt es in %s schon.", name,
                  *folder ? folder : "\"Eigene Dateien\"");
        ask(app, JOB_DOWNLOAD, "Ersetzen", line, "Die eigene Fassung wird überschrieben.");
        return;
    }
    start_job(app, JOB_DOWNLOAD, name, false);
}

static const char no_folder_up[] =
    "Ordner lassen sich nicht als Ganzes hochladen - nur einzelne Dateien";
static const char no_folder_down[] =
    "Ordner lassen sich nicht als Ganzes holen - nur einzelne Dateien";

static void action_upload(app_t *app)
{
    const listed_t *f = selected_local(app);
    if (!need_connection(app) || !f)
        return;
    if (f->folder)
        set_status(app, true, "%s", no_folder_up);
    else
        upload(app, app->folder, f->name);
}

static void action_download(app_t *app)
{
    const sftp_entry_t *e = remote_entry(app, app->remote_selected);
    if (!need_connection(app) || !e)
        return;
    if (e->directory)
        set_status(app, true, "%s", no_folder_down);
    else
        download(app, app->folder, e->name);
}

static void action_open_remote(app_t *app)
{
    const sftp_entry_t *e = remote_entry(app, app->remote_selected);
    if (!app->connected || app->remote_selected >= remote_rows(app))
        return;
    if (!e)
        start_job(app, JOB_LIST, "..", true);
    else if (e->directory)
        start_job(app, JOB_LIST, e->name, true);
    else
        action_download(app);
}

/* Öffnet links einen Ordner oder bearbeitet eine Datei. */
static void action_edit(app_t *app)
{
    char path[FS_PATH_MAX];
    const listed_t *f = selected_local(app);
    if (app->local_selected >= local_rows(app))
        return;
    if (!f) {
        fs_parent(app->folder, path);
        show_local(app, path);
    } else if (!fs_join(app->folder, f->name, path)) {
        set_status(app, true, "Der Pfad ist zu lang");
    } else if (f->folder) {
        show_local(app, path);
    } else if (!gui_launch_with("editor", path)) {
        set_status(app, true, "Der Editor ließ sich nicht starten");
    }
}

static void action_delete_local(app_t *app)
{
    const listed_t *f = selected_local(app);
    char line[320];
    if (!f)
        return;
    strlcpy(app->job_name, f->name, sizeof(app->job_name));
    ksnprintf(line, sizeof(line), f->folder ? "Eigenen Ordner %s mit allem darin löschen?"
                                            : "Eigene Datei %s löschen?", f->name);
    ask(app, JOB_DELETE, "Löschen", line, "Aus dem Papierkorb lässt sich das zurückholen.");
    app->confirm_local = true;
}

static void action_delete_remote(app_t *app)
{
    const sftp_entry_t *e = remote_entry(app, app->remote_selected);
    char line[320];
    if (!need_connection(app) || !e)
        return;
    strlcpy(app->job_name, e->name, sizeof(app->job_name));
    ksnprintf(line, sizeof(line), "%s %s auf dem Server löschen?",
              e->directory ? "Ordner" : "Datei", e->name);
    ask(app, JOB_DELETE, "Löschen", line, "Das lässt sich nicht rückgängig machen.");
    app->job_directory = e->directory;
}

/* Der Benutzer hat die Rückfrage bejaht. */
static void confirmed(app_t *app)
{
    app->prompt = PROMPT_NONE;
    if (app->confirm_local) {
        char path[FS_PATH_MAX];
        int err = fs_join(app->folder, app->job_name, path) ? fs_trash(path) : FS_ERR_LONG;
        if (err == FS_OK)
            set_status(app, false, "%s liegt im Papierkorb", app->job_name);
        else
            set_status(app, true, "%s ließ sich nicht löschen: %s", app->job_name,
                       fs_error_text(err));
        return;
    }
    char name[256];
    strlcpy(name, app->job_name, sizeof(name));
    start_job(app, app->confirm_job, name, app->job_directory);
}

/* --- Mehrere Dateien hochladen, eine nach der anderen --- */

/* Schluss damit; why: was dazwischenkam, NULL: alle sind drüben. */
static void end_queue(app_t *app, const char *why)
{
    char text[sizeof(app->status)];
    strlcpy(text, why ? why : "", sizeof(text));
    if (app->queue->count > 1 && why)
        set_status(app, true, "%s - %d von %d hochgeladen", text, app->queue_done,
                   app->queue->count);
    else if (app->queue->count > 1)
        set_status(app, false, "%d Dateien hochgeladen", app->queue_done);
    drag_release(app->queue);
    app->queue = NULL;
}

/* Ist der vorige Auftrag fertig, kommt die nächste Datei an die Reihe. */
static void next_in_queue(app_t *app)
{
    char path[FS_PATH_MAX], folder[FS_PATH_MAX];
    if (!app->queue || app->busy || app->incoming_ready || app->prompt != PROMPT_NONE)
        return;
    if (app->queue_next != app->queue->paths) {     /* wie ging die vorige aus? */
        if (app->status_error) {
            end_queue(app, app->status);
            return;
        }
        app->queue_done++;
    }
    if (!fs_next_path(&app->queue_next, path)) {
        end_queue(app, NULL);
        return;
    }
    fs_parent(path, folder);
    upload(app, folder, fs_base_name(path));
}

/* Nein zu einer Rückfrage: Damit sind auch die übrigen Dateien vom Tisch. */
static void refused(app_t *app)
{
    app->prompt = PROMPT_NONE;
    if (app->queue)
        end_queue(app, "Abgebrochen");
}

/* --- Ziehen --- */

/* Die Maus bewegt sich mit gedrückter Taste: Was gewählt ist, hängt sich an den Zeiger. */
static void drag_move(app_t *app, int x, int y)
{
    char path[FS_PATH_MAX + 1];
    int dx = x - app->press_x, dy = y - app->press_y;
    if (!app->press_pane || dx * dx + dy * dy < DRAG_START * DRAG_START)
        return;
    const bool local = app->press_pane == FOCUS_LOCAL;
    const listed_t *f = local ? selected_local(app) : NULL;
    const sftp_entry_t *e = local ? NULL : remote_entry(app, app->remote_selected);
    app->press_pane = 0;
    if (e && e->directory) {
        set_status(app, true, "%s", no_folder_down);
        return;
    }
    if (e)
        ksnprintf(path, sizeof(path), "%s\n", e->name);
    else if (f && fs_join(app->folder, f->name, path) && strlen(path) + 1 < sizeof(path))
        memcpy(path + strlen(path), "\n", 2);
    else
        return;                         /* ".." lässt sich nicht ziehen */
    if (!window_start_drag(app->window, e ? DRAG_FOREIGN : DRAG_FILES, path,
                           f ? f->type->icon : file_type(e->name)->icon))
        set_status(app, true, "Dafür reicht der Speicher nicht");
}

/* Etwas schwebt über dem Fenster (EV_DRAG) oder ist wieder weg. */
static void drag_over(app_t *app, const event_t *ev)
{
    char folder[FS_PATH_MAX], text[1100];
    rect_t where;
    drag_release(app->over);
    app->over = ev->type == EV_DRAG ? window_drag(app->window) : NULL;
    if (!app->over)
        return;
    app->over_x = ev->x;
    app->over_y = ev->y;
    drop_t to = drop_at(app, app->over, ev->x, ev->y, folder, &where);
    ksnprintf(text, sizeof(text), "%s: %s", to == DROP_UPLOAD ? "Hochladen nach" : "Holen nach",
              to == DROP_UPLOAD ? app->cwd
              : to == DROP_DOWNLOAD && *folder ? fs_base_name(folder) : "Eigene Dateien");
    window_answer_drag(app->window, to == DROP_NONE ? NULL : text);
}

static void drop(app_t *app, const event_t *ev)
{
    char folder[FS_PATH_MAX];
    rect_t where;
    drag_t *d = window_take_drop(app->window);
    drag_release(app->over);
    app->over = NULL;
    if (!d)
        return;
    drop_t to = drop_at(app, d, ev->x, ev->y, folder, &where);
    if (to == DROP_UPLOAD) {
        app->queue = d;                 /* der Rest geschieht in next_in_queue() */
        app->queue_next = d->paths;
        app->queue_done = 0;
        app->focus = FOCUS_REMOTE;
        set_status(app, false, "");
        return;
    }
    if (to == DROP_DOWNLOAD)
        drag_deliver(d, folder);        /* auch an sich selbst */
    else if (d->kind == DRAG_FILES && !app->busy && !app->queue && app->prompt == PROMPT_NONE &&
             rect_contains(pane_rect(app, FOCUS_REMOTE), ev->x, ev->y) && need_connection(app))
        set_status(app, true, "%s", no_folder_up);
    drag_release(d);
}

/* Etwas aus diesem Fenster wurde losgelassen, und nur es selbst kann es ans Ziel bringen. */
static void deliver(app_t *app)
{
    char path[FS_PATH_MAX];
    drag_t *d = window_take_delivery(app->window);
    const char *paths = d ? d->paths : "";
    if (!d || !fs_next_path(&paths, path)) {
        drag_release(d);
        return;
    }
    if (d->to_trash) {
        int err = fs_trash(path);
        if (err == FS_OK)
            set_status(app, false, "%s liegt im Papierkorb", fs_base_name(path));
        else
            set_status(app, true, "%s ließ sich nicht löschen: %s", fs_base_name(path),
                       fs_error_text(err));
    } else if (app->busy || app->queue || app->prompt != PROMPT_NONE) {
        set_status(app, true, "Erst muss der laufende Auftrag fertig sein");
    } else if (need_connection(app)) {
        download(app, d->folder, path);
    }
    drag_release(d);
}

static void button_pressed(app_t *app, int button)
{
    switch (button) {
    case B_UPLOAD:        action_upload(app); break;
    case B_EDIT:          action_edit(app); break;
    case B_DELETE_LOCAL:  action_delete_local(app); break;
    case B_DOWNLOAD:      action_download(app); break;
    case B_DELETE_REMOTE: action_delete_remote(app); break;
    case B_RELOAD:
        if (need_connection(app))
            start_job(app, JOB_LIST, ".", true);
        break;
    case B_MKDIR:
        if (need_connection(app)) {
            app->prompt = PROMPT_NAME;
            app->input[0] = '\0';
            app->input_len = 0;
        }
        break;
    }
}

static void key_pressed(app_t *app, int key, int mods)
{
    if (app->prompt == PROMPT_TRUST || app->prompt == PROMPT_CONFIRM) {
        bool yes = key == 'j' || key == 'J';
        bool no = key == 'n' || key == 'N' || key == 27;
        if (app->prompt == PROMPT_TRUST && (yes || no))
            app->trust_answer = yes ? 1 : 2;
        else if (yes)
            confirmed(app);
        else if (no)
            refused(app);
        return;
    }
    if (app->prompt == PROMPT_NAME) {
        if (key == 27) {
            app->prompt = PROMPT_NONE;
        } else if (key == '\n') {
            app->prompt = PROMPT_NONE;
            if (app->input_len > 0)
                start_job(app, JOB_MKDIR, app->input, true);
        } else {
            size_t n = 0;
            textline_key(app->input, &app->input_len, sizeof(app->input), key, mods, 0);
            for (size_t i = 0; i < app->input_len; i++) {       /* auch Eingefügtes ohne '/' */
                if (app->input[i] != '/')
                    app->input[n++] = app->input[i];
            }
            app->input[n] = '\0';
            app->input_len = n;
        }
        return;
    }
    if (app->busy || app->queue)
        return;

    if (key == '\t') {
        if (app->connected)
            app->focus = app->focus == FOCUS_LOCAL ? FOCUS_REMOTE : FOCUS_LOCAL;
        else if (mods & MOD_SHIFT)
            app->focus = app->focus == 0 ? FOCUS_LOCAL : app->focus - 1;
        else
            app->focus = app->focus >= FOCUS_LOCAL ? 0 : app->focus + 1;
        return;
    }
    if (app->focus < FIELDS) {
        if (key == '\n')
            action_connect(app);
        else
            textline_key(app->field[app->focus], &app->field_len[app->focus], sizeof(app->field[0]),
                         key, mods, app->focus == F_PASSWORD ? LINE_SECRET : LINE_NO_SPACES);
        return;
    }

    bool local = app->focus == FOCUS_LOCAL;
    int *selected = local ? &app->local_selected : &app->remote_selected;
    int count = local ? local_rows(app) : remote_rows(app);
    switch (key) {
    case KEY_UP:        (*selected)--; break;
    case KEY_DOWN:      (*selected)++; break;
    case KEY_PAGE_UP:   *selected -= ROWS - 1; break;
    case KEY_PAGE_DOWN: *selected += ROWS - 1; break;
    case KEY_HOME:      *selected = 0; break;
    case KEY_END:       *selected = count - 1; break;
    case KEY_LEFT:      app->focus = FOCUS_LOCAL; break;
    case KEY_RIGHT:     app->focus = FOCUS_REMOTE; break;
    case KEY_DELETE:
        if (local)
            action_delete_local(app);
        else
            action_delete_remote(app);
        break;
    case '\b':                          /* eine Ebene höher */
        if (local && *app->folder) {
            app->local_selected = 0;
            action_edit(app);
        } else if (!local && has_parent(app)) {
            start_job(app, JOB_LIST, "..", true);
        }
        return;
    case '\n':
        if (local)
            action_edit(app);
        else
            action_open_remote(app);
        break;
    default:
        break;
    }
    if (*selected < 0)
        *selected = 0;
    if (*selected >= count)
        *selected = count ? count - 1 : 0;
}

static void mouse_pressed(app_t *app, int x, int y)
{
    if (app->prompt == PROMPT_TRUST || app->prompt == PROMPT_CONFIRM) {
        bool yes = rect_contains(yes_rect(app), x, y);
        bool no = rect_contains(no_rect(app), x, y);
        if (app->prompt == PROMPT_TRUST && (yes || no))
            app->trust_answer = yes ? 1 : 2;
        else if (yes)
            confirmed(app);
        else if (no)
            refused(app);
        return;
    }
    if (app->busy || app->queue || app->prompt != PROMPT_NONE)
        return;

    if (rect_contains(connect_rect(), x, y)) {
        action_connect(app);
        return;
    }
    for (int i = 0; i < FIELDS && !app->connected; i++) {
        if (rect_contains(field_rect(i), x, y)) {
            app->focus = i;
            return;
        }
    }
    for (int i = 0; i < BUTTONS; i++) {
        if (rect_contains(button_rect(app, i), x, y)) {
            button_pressed(app, i);
            return;
        }
    }

    /* Klick in eine Liste: auswählen; zwei Klicks kurz hintereinander öffnen */
    if (y < LIST_Y || y >= LIST_Y + LIST_H)
        return;
    int pane = x >= LEFT_X && x < LEFT_X + PANE_W ? FOCUS_LOCAL
             : x >= RIGHT_X && x < RIGHT_X + PANE_W ? FOCUS_REMOTE : -1;
    if (pane < 0)
        return;
    int row = (y - LIST_Y) / ROW_H;
    int index = (pane == FOCUS_LOCAL ? app->local_top : app->remote_top) + row;
    int count = pane == FOCUS_LOCAL ? local_rows(app) : remote_rows(app);
    app->focus = pane;
    if (index >= count)
        return;
    if (pane == FOCUS_LOCAL)
        app->local_selected = index;
    else
        app->remote_selected = index;

    uint64_t now = time_ms();
    bool twice = app->last_click_pane == pane && app->last_click_row == index &&
                 now - app->last_click < (uint64_t)setting(SET_DOUBLE_CLICK);
    app->last_click = twice ? 0 : now;
    app->last_click_pane = pane;
    app->last_click_row = index;
    if (twice) {
        if (pane == FOCUS_LOCAL)
            action_edit(app);
        else
            action_open_remote(app);
        return;
    }
    app->press_pane = pane;             /* der Anfang vom Ziehen? */
    app->press_x = x;
    app->press_y = y;
}

/* Server und Benutzer der letzten Verbindung vorbelegen (nie das Passwort). */
static void load_settings(app_t *app)
{
    char *text;
    size_t size;
    if (!storage_load(STORAGE_SETTINGS, SETTINGS, 512, &text, &size))
        return;
    const char *p = text;
    for (int i = 0; i < F_PASSWORD; i++) {
        size_t n = 0;
        while (*p && *p != '\n' && n + 1 < sizeof(app->field[i])) {
            if ((uint8_t)*p > 32)
                app->field[i][n++] = *p;
            p++;
        }
        app->field[i][n] = '\0';
        app->field_len[i] = n;
        while (*p && *p != '\n')
            p++;
        if (*p == '\n')
            p++;
    }
    kfree(text);
    if (app->field_len[F_HOST] && app->field_len[F_USER])
        app->focus = F_PASSWORD;
}

void transfer_app(void *arg)
{
    (void)arg;
    app_t *app = kzalloc(sizeof(*app));
    if (app) {
        app->width = START_WIDTH;
        app->height = START_HEIGHT;
        app->local = kmalloc(FS_MAX_FILES * sizeof(listed_t));
        app->window = app->local ? window_create("Dateien übertragen", WIDTH, HEIGHT) : NULL;
    }
    if (!app || !app->window) {
        if (app)
            kfree(app->local);
        kfree(app);
        return;
    }
    window_set_icon(app->window, ICON_TRANSFER);
    window_accept_drops(app->window);
    /* Kleiner als zu Beginn passt die Kopfzeile nicht mehr hinein. */
    window_set_resizable(app->window, START_WIDTH, 300);
    load_settings(app);
    show_local(app, "");

    for (;;) {
        take_incoming(app);
        refresh_local(app);
        next_in_queue(app);
        draw(app);

        event_t ev;
        if (!window_get_event(app->window, &ev, app->busy || app->queue ? 200 : 1000))
            continue;                   /* regelmäßig neu zeichnen: Fortschritt, neue Dateien */
        if (ev.type == EV_CLOSE)
            break;
        if (ev.type == EV_RESIZE && window_resize(app->window, ev.x, ev.y)) {
            app->width = ev.x;
            app->height = ev.y;
        }
        if (ev.type == EV_KEY)
            key_pressed(app, ev.key, ev.mods);
        else if (ev.type == EV_MOUSE_DOWN)
            mouse_pressed(app, ev.x, ev.y);
        else if (ev.type == EV_MOUSE_MOVE)
            drag_move(app, ev.x, ev.y);
        else if (ev.type == EV_MOUSE_UP)
            app->press_pane = 0;
        else if (ev.type == EV_DRAG || ev.type == EV_DRAG_LEAVE)
            drag_over(app, &ev);
        else if (ev.type == EV_DROP)
            drop(app, &ev);
        else if (ev.type == EV_DELIVER)
            deliver(app);
    }

    /* Fenster sofort schließen; auf einen noch laufenden Helfer aber warten. */
    app->closing = true;
    drag_release(app->over);
    drag_release(app->queue);
    window_destroy(app->window);
    while (app->busy)
        task_sleep(100);
    sftp_close(app->sftp);
    memset(app->field[F_PASSWORD], 0, sizeof(app->field[F_PASSWORD]));
    kfree(app->incoming);
    kfree(app->remote);
    kfree(app->local);
    kfree(app);
}
