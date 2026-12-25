/*
 * Dateiübertragung als Fenster: links ein eigener Ordner, rechts einer auf
 * dem Server (über SFTP, siehe sftp.h). Was dauert - verbinden, auflisten,
 * übertragen -, erledigt ein Helfer-Task, damit das Fenster bedienbar bleibt.
 *
 * Übertragen werden Dateien und ganze Ordner (siehe sftp_tree.h), mit den
 * Schaltflächen oder durch Ziehen (siehe gui.h): Eigenes, auch aus anderen
 * Fenstern, auf die rechte Seite, etwas vom Server in einen eigenen Ordner -
 * links oder in einem Fenster "Dateien".
 *
 * Solange keine Verbindung besteht, geht es auf der rechten Seite darum, wie
 * man sich anmeldet: mit dem Passwort oder mit einer Schlüsseldatei.
 */
#include "apps.h"
#include "console.h"
#include "fs.h"
#include "gui.h"
#include "input.h"
#include "keyfile.h"
#include "listing.h"
#include "memory.h"
#include "settings.h"
#include "sftp_tree.h"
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
#define ASK_COLUMNS  45                 /* so viel bleibt neben einer Frage für die Antwort */
#define BUTTON_H     28
#define STATUS_Y     (HEIGHT - 44)
#define BUTTON_Y     (STATUS_Y - 10 - BUTTON_H)
#define ROWS         ((BUTTON_Y - 10 - LIST_Y) / ROW_H)
#define LIST_H       (ROWS * ROW_H)
#define COLUMNS      (PANE_W / FONT_W - 1)
#define SETTINGS     "transfer.txt"
#define SETTINGS_MAX 1024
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
#define FOCUS(which) (FOCUS_LOCAL + (which))

/* Die beiden Listen */
typedef enum { LOCAL, REMOTE } which_t;

typedef struct {
    bool *marks;                        /* je Eintrag; ".." ist keiner */
    int marked;                         /* so viele sind markiert */
    int cursor, anchor, top;            /* Zeilen - in einem Unterordner ist die oberste ".." */
} pane_t;

typedef enum {
    JOB_CONNECT, JOB_LIST, JOB_DOWNLOAD, JOB_UPLOAD, JOB_DELETE, JOB_MKDIR,
} job_t;

typedef enum {
    PROMPT_NONE,
    PROMPT_WAIT,                        /* der Helfer hat etwas gefragt und wartet */
    PROMPT_CONFIRM,                     /* Eigenes löschen? */
    PROMPT_NAME,                        /* Name für einen neuen Ordner */
    PROMPT_KEY, PROMPT_KEY_AGAIN,       /* Passwort für einen neuen Schlüssel, zweimal */
    PROMPT_ASK,                         /* der Helfer wartet auf eine Antwort für den Server */
} prompt_t;

typedef enum { ANSWER_NONE, ANSWER_YES, ANSWER_NO, ANSWER_SKIP } answer_t;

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
    int remote_count;
    sftp_entry_t *incoming;             /* vom Helfer bereitgelegt */
    int incoming_count;
    char incoming_cwd[1024];
    bool incoming_ready;

    char key[FS_PATH_MAX];              /* Anmeldung mit dieser Schlüsseldatei; "": Passwort */

    char folder[FS_PATH_MAX];           /* der eigene Ordner links */
    listed_t *local;                    /* FS_MAX_FILES Plätze */
    int local_count;
    uint32_t local_generation;
    pane_t pane[2];

    /* Laufender Auftrag */
    bool busy;
    job_t job;
    char job_name[256];
    char *names;                        /* was übertragen oder gelöscht wird ... */
    char job_folder[FS_PATH_MAX];       /* ... in oder aus diesem eigenen Ordner ... */
    char job_remote[1024];              /* ... und diesem auf dem Server */
    bool cancel;                        /* der Benutzer hat genug */
    int file, files;                    /* die wievielte Datei von wie vielen */
    uint64_t progress_done, progress_total;
    uint64_t busy_since;

    char status[360];
    bool status_error;

    prompt_t prompt;
    char prompt_line[2][320];
    char prompt_yes[20];
    bool prompt_skip;                   /* auch "Überspringen" anbieten */
    answer_t answer;                    /* für den Helfer */
    char input[128], first_input[128];
    size_t input_len;
    bool input_secret;                  /* bei PROMPT_ASK: nur Sternchen zeigen */
    char ask_text[960];                 /* die ganze Frage, wenn sie unten nicht hinpasst */
    uint64_t asked_at;

    uint64_t last_click;
    int last_click_row, last_click_pane;

    pane_t *press;                      /* in dieser Liste ist die Maustaste gedrückt */
    int press_x, press_y;
    enum { THEN_NOTHING, THEN_ONLY_THIS, THEN_UNMARK } then;    /* beim Loslassen */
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

static bool watch(void *ctx, const tree_t *t)
{
    app_t *app = ctx;
    if (t->now) {
        strlcpy(app->job_name, fs_base_name(t->now->there), sizeof(app->job_name));
        const int file = t->done + t->kept + t->failed + 1;
        const int files = t->deleting ? t->count : t->files;
        app->file = file < files ? file : files;
        app->files = files;
        app->progress_done = t->deleting ? (uint64_t)(t->done + t->failed) : t->bytes_done;
        app->progress_total = t->deleting ? (uint64_t)t->count : t->bytes;
    } else {
        set_status(app, false, "Sehe nach, was dazugehört: %d gefunden", t->count);
    }
    return !app->cancel && !app->closing;
}

/* Stellt die Frage aus prompt_line und wartet, bis sie beantwortet ist. */
static answer_t wait_for(app_t *app, prompt_t prompt)
{
    app->answer = ANSWER_NONE;
    app->prompt = prompt;
    sound_play(SOUND_NOTIFY);
    while (app->answer == ANSWER_NONE && !app->closing)
        task_sleep(50);
    app->prompt = PROMPT_NONE;
    app->busy_since = time_ms();
    return app->answer == ANSWER_NONE ? ANSWER_NO : app->answer;
}

static answer_t wait_for_answer(app_t *app, const char *yes, bool skip)
{
    strlcpy(app->prompt_yes, yes, sizeof(app->prompt_yes));
    app->prompt_skip = skip;
    return wait_for(app, PROMPT_WAIT);
}

/* Der Server will zur Anmeldung noch etwas wissen, etwa einen Code vom Handy. */
static bool ask(void *ctx, const char *about, const char *question, bool secret, char *answer,
                size_t size)
{
    app_t *app = ctx;
    const int columns = (WIDTH - 2 * MARGIN) / FONT_W;
    bool fits = gfx_text_width(about) / FONT_W <= columns &&
                gfx_text_width(question) / FONT_W <= columns - ASK_COLUMNS;
    for (const char *p = about; *p; p++)
        fits = fits && *p != '\n';
    strlcpy(app->prompt_line[0], fits ? about : "Der Server fragt etwas - es steht rechts oben:",
            sizeof(app->prompt_line[0]));
    strlcpy(app->prompt_line[1], question, sizeof(app->prompt_line[1]));
    ksnprintf(app->ask_text, sizeof(app->ask_text), "%s%s%s", fits ? "" : about,
              fits ? "" : "\n\n", fits ? "" : question);
    app->input_secret = secret;
    app->asked_at = time_ms();
    app->input_len = 0;
    memset(app->input, 0, sizeof(app->input));
    const bool given = wait_for(app, PROMPT_ASK) == ANSWER_YES;
    if (given)
        strlcpy(answer, app->input, size);
    memset(app->input, 0, sizeof(app->input));
    app->input_len = 0;
    return given;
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
    return wait_for_answer(app, changed ? "Trotzdem" : "Vertrauen", false) == ANSWER_YES;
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

/* Ein Auftrag für sftp_tree.h ist vorbei; gab es dabei ein Nein, ist das kein Fehler. */
static void report(app_t *app, tree_t *t, bool good, bool refused, const char *text)
{
    tree_free(t);
    set_status(app, !good, "%s", text);
    if (!good && !refused && !app->cancel)
        sound_play(SOUND_ERROR);
}

/*
 * Überträgt, was in names steht. Gibt es etwas davon am Ziel schon, wird einmal
 * gefragt: ersetzen, überspringen oder ganz sein lassen.
 */
static void exchange(app_t *app, bool upload)
{
    tree_t t;
    char text[sizeof(app->status)];
    answer_t answer = ANSWER_YES;
    bool good = false;

    if (tree_plan(&t, app->sftp, upload, app->names, app->job_folder, app->job_remote, NULL, watch,
                  app, text, sizeof(text))) {
        if (t.existing > 0) {
            tree_conflicts(&t, app->prompt_line[0], sizeof(app->prompt_line[0]));
            strlcpy(app->prompt_line[1],
                    upload ? "Was dort ersetzt wird, lässt sich nicht zurückholen."
                           : "Die eigene Fassung wird beim Ersetzen überschrieben.",
                    sizeof(app->prompt_line[1]));
            answer = wait_for_answer(app, "Ersetzen", t.files > 1);
        }
        strlcpy(text, "Abgebrochen", sizeof(text));
        if (answer != ANSWER_NO) {
            tree_run(&t, app->sftp, answer == ANSWER_YES, watch, app);
            good = tree_result(&t, text, sizeof(text));
        }
    }
    if (upload && answer != ANSWER_NO && sftp_alive(app->sftp))
        load_directory(app, app->cwd);
    report(app, &t, good, answer == ANSWER_NO, text);
}

/* Löscht names auf dem Server, nach einer Rückfrage; Ordner mit allem darin. */
static void delete_remote(app_t *app)
{
    tree_t t;
    char text[sizeof(app->status)];
    bool good = false, refused = false;

    if (tree_plan_delete(&t, app->sftp, app->names, app->cwd, watch, app, text, sizeof(text))) {
        tree_delete_question(&t, app->prompt_line[0], sizeof(app->prompt_line[0]),
                             app->prompt_line[1], sizeof(app->prompt_line[1]));
        refused = wait_for_answer(app, "Löschen", false) != ANSWER_YES;
        strlcpy(text, "Nichts gelöscht", sizeof(text));
        if (!refused) {
            tree_delete(&t, app->sftp, watch, app);
            good = tree_delete_result(&t, text, sizeof(text));
            if (sftp_alive(app->sftp))
                load_directory(app, app->cwd);
        }
    }
    report(app, &t, good, refused, text);
}

static void remember_server(const app_t *app)
{
    char text[SETTINGS_MAX];
    int n = ksnprintf(text, sizeof(text), "%s\n%s\n%s\n%s\n", app->field[F_HOST],
                      app->field[F_PORT], app->field[F_USER], app->key);
    storage_save(STORAGE_SETTINGS, SETTINGS, text, (size_t)n);
}

/* false: Der Schlüssel ist nicht zu gebrauchen, unten steht der Grund. */
static bool load_key(app_t *app, ssh_key_t **key)
{
    char error[200];
    *key = NULL;
    if (!*app->key)
        return true;
    const sshkey_result_t result = keyfile_load(app->key, app->field[F_PASSWORD], key, error,
                                                sizeof(error));
    if (result == SSHKEY_OK)
        return true;
    set_status(app, true, result == SSHKEY_PROTECTED ? "%s - es gehört oben ins letzte Feld" : "%s",
               error);
    app->focus = F_PASSWORD;
    return false;
}

static void worker(void *arg)
{
    app_t *app = arg;
    char path[1024], error[200];
    bool ok = false;

    switch (app->job) {
    case JOB_CONNECT: {
        uint32_t port = 22;
        if (app->field_len[F_PORT] > 0 &&
            (!parse_uint(app->field[F_PORT], &port) || port == 0 || port > 65535)) {
            set_status(app, true, "Der Port muss eine Zahl zwischen 1 und 65535 sein");
            break;
        }
        set_status(app, false, "Verbinde mit %s ...", app->field[F_HOST]);
        ssh_key_t *key;
        if (!load_key(app, &key))
            break;
        ssh_options_t options = {
            .host = app->field[F_HOST], .port = (uint16_t)port,
            .user = app->field[F_USER], .password = app->field[F_PASSWORD], .key = key,
            .trust = trust, .ask = ask, .ctx = app,
        };
        app->sftp = sftp_connect(&options, error, sizeof(error));
        sshkey_free(key);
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
    case JOB_DOWNLOAD:
    case JOB_UPLOAD:
        exchange(app, app->job == JOB_UPLOAD);
        ok = true;                      /* was schiefging, steht schon in der Statuszeile */
        break;
    case JOB_DELETE:
        delete_remote(app);
        ok = true;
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
    }
    if (app->sftp && (!sftp_alive(app->sftp) || !app->connected)) {
        sftp_close(app->sftp);
        app->sftp = NULL;
        app->connected = false;
        app->focus = F_HOST;
    }
    kfree(app->names);
    app->names = NULL;
    app->progress_total = 0;
    app->files = 0;
    app->busy = false;
}

static void start_job(app_t *app, job_t job, const char *name)
{
    if (app->busy)
        return;
    app->job = job;
    strlcpy(app->job_name, name ? name : "", sizeof(app->job_name));
    app->progress_done = app->progress_total = 0;
    app->file = app->files = 0;
    app->cancel = false;
    app->busy = true;
    app->busy_since = time_ms();
    if (task_create("uebertragung", worker, app, NULL) < 0) {
        kfree(app->names);
        app->names = NULL;
        app->busy = false;
        set_status(app, true, "Zu viele Tasks - bitte etwas schließen");
    }
}

static bool keep_names(app_t *app, const char *names)
{
    const size_t size = strlen(names) + 1;
    kfree(app->names);
    app->names = kmalloc(size);
    if (app->names)
        memcpy(app->names, names, size);
    else
        set_status(app, true, "Dafür reicht der Speicher nicht");
    return app->names != NULL;
}

/*
 * Überträgt Dateien und ganze Ordner. names wie bei tree_plan(): beim Hochladen
 * eigene Pfade, sonst Namen aus dem Ordner, der rechts zu sehen ist.
 */
static void start_exchange(app_t *app, bool upload, const char *names, const char *folder,
                           const char *remote)
{
    if (app->busy || !keep_names(app, names))
        return;
    strlcpy(app->job_folder, folder, sizeof(app->job_folder));
    strlcpy(app->job_remote, remote, sizeof(app->job_remote));
    set_status(app, false, "");
    start_job(app, upload ? JOB_UPLOAD : JOB_DOWNLOAD, NULL);
}

/* Lässt sich das, was gerade läuft, abbrechen? */
static bool can_cancel(const app_t *app)
{
    return app->busy &&
           (app->job == JOB_UPLOAD || app->job == JOB_DOWNLOAD || app->job == JOB_DELETE) &&
           app->prompt == PROMPT_NONE && !app->cancel;
}

/* --- Listen ----------------------------------------------------------------------------------- */

static pane_t *pane_of(app_t *app, which_t which)
{
    return &app->pane[which];
}

static int entries(const app_t *app, which_t which)
{
    return which == LOCAL ? app->local_count : app->remote_count;
}

/* 1, wenn die oberste Zeile ".." ist, sonst 0 */
static int parent_rows(const app_t *app, which_t which)
{
    return which == LOCAL ? *app->folder != '\0' : app->connected && strcmp(app->cwd, "/") != 0;
}

static int rows(const app_t *app, which_t which)
{
    return entries(app, which) + parent_rows(app, which);
}

static const listed_t *local_entry(const app_t *app, int row)
{
    row -= parent_rows(app, LOCAL);
    return row >= 0 && row < app->local_count ? &app->local[row] : NULL;
}

static const sftp_entry_t *remote_entry(const app_t *app, int row)
{
    row -= parent_rows(app, REMOTE);
    return row >= 0 && row < app->remote_count ? &app->remote[row] : NULL;
}

static const char *entry_name(const app_t *app, which_t which, int i)
{
    return which == LOCAL ? app->local[i].name : app->remote[i].name;
}

/* --- Markieren --- */

static bool is_marked(const app_t *app, which_t which, int row)
{
    const int i = row - parent_rows(app, which);
    return i >= 0 && i < entries(app, which) && app->pane[which].marks[i];
}

static void mark(app_t *app, which_t which, int row, bool on)
{
    pane_t *p = pane_of(app, which);
    const int i = row - parent_rows(app, which);
    if (i < 0 || i >= entries(app, which) || p->marks[i] == on)
        return;                         /* ".." bleibt immer außen vor */
    p->marks[i] = on;
    p->marked += on ? 1 : -1;
}

static void mark_none(app_t *app, which_t which)
{
    for (int i = 0; i < entries(app, which); i++)
        app->pane[which].marks[i] = false;
    app->pane[which].marked = 0;
}

static void mark_only(app_t *app, which_t which, int row)
{
    pane_t *p = pane_of(app, which);
    mark_none(app, which);
    mark(app, which, row, true);
    p->cursor = p->anchor = row;
}

/* Alles vom Anker bis hierher */
static void mark_to(app_t *app, which_t which, int row)
{
    pane_t *p = pane_of(app, which);
    const int from = p->anchor < row ? p->anchor : row, to = p->anchor < row ? row : p->anchor;
    mark_none(app, which);
    for (int i = from; i <= to; i++)
        mark(app, which, i, true);
    p->cursor = row;
}

static int first_marked(const app_t *app, which_t which)
{
    int row = 0;
    while (row < rows(app, which) && !is_marked(app, which, row))
        row++;
    return row;
}

/*
 * Die Namen von allem, was markiert ist, hinter jedem das Zeichen end; folder
 * kommt davor, wenn er nicht "" ist. NULL: nichts markiert oder kein Speicher.
 * Ein Name, in dem end selbst vorkommt, fehlt: Daraus würden sonst zwei.
 */
static char *marked_names(const app_t *app, which_t which, const char *folder, char end)
{
    const bool *marks = app->pane[which].marks;
    size_t size = 1, n = 0;
    for (int i = 0; i < entries(app, which); i++)
        size += marks[i] ? strlen(folder) + strlen(entry_name(app, which, i)) + 2 : 0;
    char *names = size > 1 ? kmalloc(size) : NULL;
    if (!names)
        return NULL;
    for (int i = 0; i < entries(app, which); i++) {
        const char *name = entry_name(app, which, i);
        bool usable = marks[i];
        for (const char *p = name; usable && *p; p++)
            usable = *p != end;
        if (usable)
            n += (size_t)ksnprintf(names + n, size - n, "%s%s%s%c", folder, *folder ? "/" : "",
                                   name, end);
    }
    names[n] = '\0';
    return names;
}

/* Steht name in der Liste names (hinter jedem ein '/')? */
static bool listed(const char *names, const char *name)
{
    while (*names) {
        const char *p = name;
        while (*p && *p == *names) {
            p++;
            names++;
        }
        if (!*p && *names == '/')
            return true;
        while (*names++ != '/')
            ;
    }
    return false;
}

/* Was in einer Liste ausgewählt ist, über ein Neulesen hinweg */
typedef struct {
    char *names;                        /* die markierten, hinter jedem ein '/' */
    char cursor[256];
    int first;                          /* die erste markierte Zeile */
} kept_t;

static void keep_marks(const app_t *app, which_t which, kept_t *kept)
{
    const int i = app->pane[which].cursor - parent_rows(app, which);
    kept->names = marked_names(app, which, "", '/');
    kept->first = first_marked(app, which);
    strlcpy(kept->cursor, i >= 0 && i < entries(app, which) ? entry_name(app, which, i) : "",
            sizeof(kept->cursor));
}

/*
 * Markiert wieder, was es vorher war; neu gelesen ist die Liste, und markiert
 * ist darin nichts. Gibt es nichts davon mehr, trifft es die nachgerückte Zeile.
 */
static void restore_marks(app_t *app, which_t which, kept_t *kept)
{
    pane_t *p = pane_of(app, which);
    const int above = parent_rows(app, which), last = rows(app, which) - 1;
    int cursor = -1;
    for (int i = 0; i < entries(app, which); i++) {
        const char *name = entry_name(app, which, i);
        mark(app, which, i + above, kept->names && listed(kept->names, name));
        if (strcmp(name, kept->cursor) == 0)
            cursor = i + above;
    }
    if (kept->names && p->marked == 0)
        mark_only(app, which, kept->first < last ? kept->first : last);
    else if (cursor >= 0 || p->marked > 0)
        p->cursor = cursor >= 0 ? cursor : first_marked(app, which);
    if (p->cursor > last)
        p->cursor = last;
    if (p->cursor < 0)
        p->cursor = 0;
    p->anchor = p->cursor;
    kfree(kept->names);
    kept->names = NULL;
}

/* --- Neu lesen --- */

static void refresh_local(app_t *app)
{
    if (app->local_generation == fs_generation())
        return;
    kept_t kept;
    keep_marks(app, LOCAL, &kept);
    mark_none(app, LOCAL);
    app->local_generation = fs_generation();
    while (!fs_is_folder(app->folder))  /* gelöscht oder umbenannt */
        fs_parent(app->folder, app->folder);
    app->local_count = list_folder(app->folder, false, SORT_NAME, false, app->local, FS_MAX_FILES);
    restore_marks(app, LOCAL, &kept);
}

static void show_local(app_t *app, const char *folder)
{
    mark_none(app, LOCAL);
    strlcpy(app->folder, folder, sizeof(app->folder));
    app->local_generation = fs_generation() - 1;
    refresh_local(app);
    app->pane[LOCAL].top = 0;
    mark_only(app, LOCAL, 0);
}

static void take_incoming(app_t *app)
{
    if (!app->incoming_ready)
        return;
    const bool same = strcmp(app->cwd, app->incoming_cwd) == 0;
    kept_t kept = { 0 };
    if (same)
        keep_marks(app, REMOTE, &kept);
    pane_t *p = pane_of(app, REMOTE);
    kfree(app->remote);
    kfree(p->marks);
    app->remote = app->incoming;
    app->remote_count = app->incoming_count;
    strlcpy(app->cwd, app->incoming_cwd, sizeof(app->cwd));
    app->incoming = NULL;
    app->incoming_ready = false;
    p->marks = kzalloc((size_t)app->remote_count + 1);
    p->marked = 0;
    if (!p->marks) {
        app->remote_count = 0;
        set_status(app, true, "Dafür reicht der Speicher nicht");
    }
    restore_marks(app, REMOTE, &kept);
    if (!same) {
        p->top = 0;
        mark_only(app, REMOTE, 0);
    }
}

/* Hält den Cursor im sichtbaren Ausschnitt. */
static void reveal(app_t *app, which_t which)
{
    pane_t *p = pane_of(app, which);
    if (p->cursor < p->top)
        p->top = p->cursor;
    if (p->cursor >= p->top + ROWS)
        p->top = p->cursor - ROWS + 1;
    if (p->top < 0)
        p->top = 0;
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

/* Die Schaltflächen unten rechts, von rechts gezählt: 0 ist "Abbrechen". */
/* Schaltflächen rechts, solange keine Verbindung besteht */
enum { K_USE, K_NEW, K_PASSWORD, KEY_BUTTONS };
static const char *const key_label[KEY_BUTTONS] = {
    "Als Schlüssel verwenden", "Neuer Schlüssel ...", "Mit Passwort anmelden",
};
#define KEY_BUTTON_ROW 9                /* so viele Zeilen unter dem Anfang der Liste */

static bool key_button_shown(const app_t *app, int i)
{
    return !app->connected && (i == K_PASSWORD) == (*app->key != '\0');
}

static rect_t key_rect(const app_t *app, int i)
{
    return rect_make(RIGHT_X + 12 + (i == K_NEW ? 208 : 0), LIST_Y + 12 + KEY_BUTTON_ROW * ROW_H,
                     i == K_NEW ? 160 : 200, BUTTON_H);
}

static rect_t answer_rect(const app_t *app, int i)
{
    return rect_make(WIDTH - MARGIN - 110 - i * 116, STATUS_Y, 110, BUTTON_H);
}

static rect_t no_rect(const app_t *app)
{
    return answer_rect(app, 0);
}

static bool may_skip(const app_t *app)
{
    return app->prompt == PROMPT_WAIT && app->prompt_skip;
}

static rect_t skip_rect(const app_t *app)
{
    return answer_rect(app, 1);
}

static rect_t yes_rect(const app_t *app)
{
    return answer_rect(app, may_skip(app) ? 2 : 1);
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

static void draw_row(const app_t *app, surface_t *s, which_t which, int row, const char *name,
                     const char *detail, color_t color)
{
    const pane_t *p = &app->pane[which];
    const int x = which == LOCAL ? LEFT_X : RIGHT_X, y = LIST_Y + (row - p->top) * ROW_H;
    const bool focused = app->focus == FOCUS(which), here = row == p->cursor;
    char shown[200];
    if (is_marked(app, which, row) || (here && row < parent_rows(app, which)))
        gfx_fill(s, x + 1, y, PANE_W - 2, ROW_H, focused ? C_SELECTED : C_BAR);
    if (here && focused && (p->marked != 1 || !is_marked(app, which, row)))
        gfx_frame(s, x + 1, y, PANE_W - 2, ROW_H, C_FOCUS);
    fit(name, COLUMNS - 11, shown, sizeof(shown));
    gfx_text(s, x + 6, y + 1, shown, color, false);
    gfx_text(s, x + PANE_W - 6 - gfx_text_width(detail), y + 1, detail, C_MUTED, false);
}

static void draw_pane(const app_t *app, surface_t *s, which_t which, const char *title)
{
    const int x = which == LOCAL ? LEFT_X : RIGHT_X, marked = app->pane[which].marked;
    char shown[200], count[32] = "";
    if (marked > 1)
        ksnprintf(count, sizeof(count), "%d markiert", marked);
    const int width = gfx_text_width(count);
    fit(title, COLUMNS - width / FONT_W, shown, sizeof(shown));
    gfx_text(s, x + 2, HEADER_Y, shown, C_TEXT, true);
    gfx_text(s, x + PANE_W - 6 - width, HEADER_Y, count, C_FOCUS, false);
    gfx_fill(s, x, LIST_Y - 2, PANE_W, LIST_H + 4, C_FIELD);
    gfx_frame(s, x, LIST_Y - 2, PANE_W, LIST_H + 4, app->focus == FOCUS(which) ? C_FOCUS : C_BORDER);
}

/* --- Wohin kommt, was hier losgelassen wird? --- */

static rect_t pane_rect(const app_t *app, which_t which)
{
    return rect_make(which == LOCAL ? LEFT_X : RIGHT_X, LIST_Y - 2, PANE_W, LIST_H + 4);
}

/*
 * Was geschieht mit dem, was hier losgelassen wird? Links kommt etwas vom
 * Server in einen eigenen Ordner, rechts wird Eigenes hochgeladen - jeweils in
 * den Ordner, der zu sehen ist, oder in den, auf dessen Zeile der Zeiger steht.
 */
typedef struct {
    enum { DROP_NONE, DROP_DOWNLOAD, DROP_UPLOAD, DROP_KEY } action;
    char folder[1024];
    rect_t where;                       /* das wird hervorgehoben */
} target_t;

static void drop_at(const app_t *app, const drag_t *d, int x, int y, target_t *to)
{
    to->action = DROP_NONE;
    if (app->busy || app->prompt != PROMPT_NONE)
        return;
    const bool upload = d->kind == DRAG_FILES;
    if (!upload && (d->kind != DRAG_FOREIGN || !app->connected))
        return;
    to->where = pane_rect(app, upload ? REMOTE : LOCAL);
    if (!rect_contains(to->where, x, y))
        return;
    if (!app->connected) {
        to->action = d->count == 1 ? DROP_KEY : DROP_NONE;
        return;
    }
    to->action = upload ? DROP_UPLOAD : DROP_DOWNLOAD;
    strlcpy(to->folder, upload ? app->cwd : app->folder, sizeof(to->folder));

    const int row = y >= LIST_Y ? (y - LIST_Y) / ROW_H : ROWS;
    bool into = false;
    if (row < ROWS && upload) {
        const sftp_entry_t *e = remote_entry(app, app->pane[REMOTE].top + row);
        into = e && e->directory;
        if (into)
            sftp_join(app->cwd, e->name, to->folder, sizeof(to->folder));
    } else if (row < ROWS) {
        const listed_t *f = local_entry(app, app->pane[LOCAL].top + row);
        into = f && f->folder && fs_join(app->folder, f->name, to->folder);
    }
    if (into)
        to->where = rect_make(to->where.x + 1, LIST_Y + row * ROW_H, PANE_W - 2, ROW_H);
}

/* Rechts, solange keine Verbindung besteht */
static void draw_login(const app_t *app, surface_t *s)
{
    static const char *const with_password[] = {
        "Oben Server, Benutzer und Passwort eintragen,", "dann \"Verbinden\" (oder Enter).", "",
        "Die Verbindung läuft über SFTP - verschlüsselt.", "",
        "Statt mit dem Passwort geht es auch mit einem", "Schlüssel: seine Datei links markieren oder",
        "hierher ziehen. Oder einen neuen anlegen:",
    };
    char with_key[8][80], public_path[FS_PATH_MAX + 4];
    if (app->prompt == PROMPT_ASK && *app->ask_text) {
        const char *rest = app->ask_text;
        for (int y = LIST_Y + 12; y + ROW_H <= LIST_Y + LIST_H; y += ROW_H) {
            if (!gfx_wrap_line(&rest, (PANE_W - 24) / FONT_W, with_key[0], sizeof(with_key)))
                break;
            gfx_text(s, RIGHT_X + 12, y, with_key[0], C_TEXT, false);
        }
        return;
    }
    const char *name = fs_base_name(app->key);
    char file[FS_NAME_MAX];
    fit(name, 34, file, sizeof(file));
    ksnprintf(with_key[0], 80, "Anmeldung mit dem Schlüssel");
    ksnprintf(with_key[1], 80, "%s", file);
    ksnprintf(with_key[2], 80, "%s", "");
    ksnprintf(with_key[3], 80, "Oben Server und Benutzer eintragen. Das letzte");
    ksnprintf(with_key[4], 80, "Feld ist für das Passwort des Schlüssels.");
    ksnprintf(with_key[5], 80, "%s", "");
    ksnprintf(public_path, sizeof(public_path), "%s.pub", app->key);
    if (fs_find(public_path)) {
        ksnprintf(with_key[6], 80, "Der Server muss ihn kennen: Dort gehört hin, was");
        ksnprintf(with_key[7], 80, "in %s.pub steht.", file);
    } else {
        ksnprintf(with_key[6], 80, "Der Server muss ihn kennen: Dort gehört sein");
        ksnprintf(with_key[7], 80, "öffentlicher Teil hin.");
    }
    for (int i = 0; i < 8; i++) {
        const bool marked = *app->key && i == 1;
        gfx_text(s, RIGHT_X + 12, LIST_Y + 12 + i * ROW_H, *app->key ? with_key[i] : with_password[i],
                 marked ? C_TEXT : C_MUTED, marked);
    }
    for (int i = 0; i < KEY_BUTTONS; i++) {
        if (key_button_shown(app, i))
            ui_button(s, key_rect(app, i), key_label[i], false);
    }
}

/* Eine Frage, dahinter das Eingetippte - von einem Geheimnis nur Sternchen */
static void draw_input(const app_t *app, surface_t *s, int y, const char *question, bool secret)
{
    int end = gfx_text(s, MARGIN, y, question, C_TEXT, true) + FONT_W;
    const int columns = (WIDTH - MARGIN - 29 * FONT_W - end) / FONT_W;
    size_t from = 0;
    int length = 0;
    for (size_t i = 0; i < app->input_len; i++)
        length += ((uint8_t)app->input[i] & 0xC0) != 0x80;
    for (int skip = length - columns; skip > 0; skip--) {       /* zu lang: Man sieht das Ende */
        for (from++; ((uint8_t)app->input[from] & 0xC0) == 0x80; from++)
            ;
        length--;
    }
    if (!secret)
        end = gfx_text(s, end, y, app->input + from, C_TEXT, false);
    for (int i = 0; secret && i < length; i++)
        end = gfx_text(s, end, y, "*", C_TEXT, true);
    gfx_fill(s, end + 1, y, 2, FONT_H, C_TEXT);
    gfx_text(s, WIDTH - MARGIN - 27 * FONT_W, y, "Enter weiter  Esc abbrechen", C_MUTED, false);
}

static void draw(app_t *app)
{
    const char *const hint[FIELDS] = {
        "Server", "Port 22", "Benutzer", *app->key ? "Schlüssel-Passwort" : "Passwort",
    };
    surface_t *s = window_surface(app->window);
    char text[FS_PATH_MAX + 80], detail[32];

    gfx_fill(s, 0, 0, WIDTH, HEIGHT, C_BACKGROUND);

    /* Verbindungszeile */
    for (int i = 0; i < FIELDS; i++) {
        rect_t r = field_rect(i);
        bool focused = app->focus == i && !app->connected && app->prompt == PROMPT_NONE;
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
    draw_pane(app, s, LOCAL, text);
    reveal(app, LOCAL);
    for (int row = app->pane[LOCAL].top, n = 0; n < ROWS && row < rows(app, LOCAL); row++, n++) {
        const listed_t *f = local_entry(app, row);
        strlcpy(detail, f && f->folder ? "Ordner" : "eine Ebene höher", sizeof(detail));
        if (f && !f->folder)
            format_size(f->size, detail, sizeof(detail));
        draw_row(app, s, LOCAL, row, f ? f->name : "..", detail,
                 !f || f->folder ? C_FOLDER : f->saved || f->builtin ? C_TEXT : C_ERROR);
    }

    /* Rechts: der Server */
    if (app->connected)
        ksnprintf(text, sizeof(text), "Server: %s", app->cwd);
    else
        strlcpy(text, "Server (nicht verbunden)", sizeof(text));
    draw_pane(app, s, REMOTE, text);
    if (app->connected) {
        reveal(app, REMOTE);
        for (int row = app->pane[REMOTE].top, n = 0; n < ROWS && row < rows(app, REMOTE);
             row++, n++) {
            const sftp_entry_t *e = remote_entry(app, row);
            strlcpy(detail, e ? "Ordner" : "eine Ebene höher", sizeof(detail));
            if (e && !e->directory)
                format_size(e->size, detail, sizeof(detail));
            draw_row(app, s, REMOTE, row, e ? e->name : "..", detail,
                     !e || e->directory ? C_FOLDER : C_TEXT);
        }
    } else {
        draw_login(app, s);
    }

    if (app->over) {
        target_t to;
        drop_at(app, app->over, app->over_x, app->over_y, &to);
        if (to.action != DROP_NONE) {
            gfx_frame(s, to.where.x, to.where.y, to.where.w, to.where.h, C_FOCUS);
            gfx_frame(s, to.where.x + 1, to.where.y + 1, to.where.w - 2, to.where.h - 2, C_FOCUS);
        }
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
    } else if (app->prompt == PROMPT_KEY || app->prompt == PROMPT_KEY_AGAIN) {
        const char *ask = app->prompt == PROMPT_KEY
                              ? "Passwort, das den neuen Schlüssel schützt (leer: keins):"
                              : "Noch einmal dasselbe Passwort:";
        draw_input(app, s, STATUS_Y + 6, ask, true);
    } else if (app->prompt == PROMPT_ASK) {
        fit(app->prompt_line[0], (WIDTH - 2 * MARGIN) / FONT_W, text, sizeof(text));
        gfx_text(s, MARGIN, STATUS_Y - 2, text, C_TEXT, true);
        fit(app->prompt_line[1], (WIDTH - 2 * MARGIN) / FONT_W - ASK_COLUMNS, text, sizeof(text));
        draw_input(app, s, STATUS_Y + 16, text, app->input_secret);
    } else if (app->prompt != PROMPT_NONE) {
        int columns = (yes_rect(app).x - 2 * MARGIN) / FONT_W;
        fit(app->prompt_line[0], columns, text, sizeof(text));
        gfx_text(s, MARGIN, STATUS_Y - 2, text, C_TEXT, true);
        fit(app->prompt_line[1], columns, text, sizeof(text));
        gfx_text(s, MARGIN, STATUS_Y + 16, text, C_TEXT, false);
        ui_button(s, yes_rect(app), app->prompt_yes, true);
        if (may_skip(app))
            ui_button(s, skip_rect(app), "Überspringen", false);
        ui_button(s, no_rect(app), "Abbrechen", false);
    } else if (app->busy && app->files > 0) {
        const uint64_t total = app->progress_total;
        const int percent = total ? (int)(app->progress_done * 100 / total) : 0;
        char line[sizeof(app->job_name) + 60];
        int n = 0;
        if (app->files > 1)
            n = ksnprintf(line, sizeof(line), "%d von %d: ", app->file, app->files);
        strlcpy(line + n, app->job_name, sizeof(line) - (size_t)n);
        fit(app->cancel ? "Wird abgebrochen ..." : line, (400 - 2 * MARGIN) / FONT_W - 6, text,
            sizeof(text));
        gfx_text(s, MARGIN, STATUS_Y + 6, text, C_TEXT, false);
        ksnprintf(text, sizeof(text), "%d %%", percent);
        gfx_text(s, 400 - MARGIN - gfx_text_width(text), STATUS_Y + 6, text, C_TEXT, false);
        int bar = no_rect(app).x - MARGIN - 400;
        gfx_frame(s, 400, STATUS_Y + 8, bar, 12, C_BORDER);
        gfx_fill(s, 401, STATUS_Y + 9, (bar - 2) * percent / 100, 10, C_FOCUS);
    } else if (app->busy) {
        ksnprintf(text, sizeof(text), "%s  (%llu s)",
                  app->status[0] ? app->status : "Einen Moment ...",
                  (time_ms() - app->busy_since) / 1000);
        gfx_text(s, MARGIN, STATUS_Y + 6, text, C_TEXT, false);
    } else {
        fit(app->status[0] ? app->status
                           : "Tab wechselt die Seite, Enter öffnet, Entf löscht, Strg+Klick markiert mehrere. Ziehen überträgt.",
            (WIDTH - 2 * MARGIN) / FONT_W, text, sizeof(text));
        gfx_text(s, MARGIN, STATUS_Y + 6, text,
                 !app->status[0] ? C_MUTED : app->status_error ? C_ERROR : C_GOOD, false);
    }
    if (can_cancel(app))
        ui_button(s, no_rect(app), "Abbrechen", false);
    window_invalidate(app->window, 0, 0, WIDTH, HEIGHT);
}

/* --- Aktionen ---------------------------------------------------------------------------------- */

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
        start_job(app, JOB_CONNECT, NULL);
    }
}

/* Wie marked_names(); ist nichts dabei, steht unten, warum. */
static char *chosen(app_t *app, which_t which, const char *folder, char end)
{
    char *names = marked_names(app, which, folder, end);
    if (names && *names)
        return names;
    if (names)
        set_status(app, true, "Namen mit einem Zeilenumbruch gehen hier nicht");
    else if (app->pane[which].marked)
        set_status(app, true, "Dafür reicht der Speicher nicht");
    else
        set_status(app, true, "Erst in der Liste etwas auswählen");
    kfree(names);
    return NULL;
}

static void action_upload(app_t *app)
{
    char *paths = need_connection(app) ? chosen(app, LOCAL, app->folder, '\n') : NULL;
    if (paths)
        start_exchange(app, true, paths, app->folder, app->cwd);
    kfree(paths);
}

static void action_download(app_t *app)
{
    char *names = need_connection(app) ? chosen(app, REMOTE, "", '\n') : NULL;
    if (names)
        start_exchange(app, false, names, app->folder, app->cwd);
    kfree(names);
}

static void action_open_remote(app_t *app)
{
    const int row = app->pane[REMOTE].cursor;
    const sftp_entry_t *e = remote_entry(app, row);
    if (!app->connected || row >= rows(app, REMOTE))
        return;
    if (app->pane[REMOTE].marked > 1)
        action_download(app);
    else if (!e)
        start_job(app, JOB_LIST, "..");
    else if (e->directory)
        start_job(app, JOB_LIST, e->name);
    else
        action_download(app);
}

/* Öffnet links einen Ordner oder bearbeitet eine Datei. */
static void action_edit(app_t *app)
{
    char path[FS_PATH_MAX];
    const listed_t *f = local_entry(app, app->pane[LOCAL].cursor);
    if (app->pane[LOCAL].cursor >= rows(app, LOCAL))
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
    char *paths = chosen(app, LOCAL, app->folder, '\n'), path[FS_PATH_MAX];
    const char *p = paths;
    const bool kept = paths && keep_names(app, paths);
    if (!kept || !fs_next_path(&p, path)) {
        kfree(paths);
        return;
    }
    const int count = fs_count_paths(paths);
    if (count > 1)
        ksnprintf(app->prompt_line[0], sizeof(app->prompt_line[0]),
                  "%d eigene Einträge löschen, Ordner mit allem darin?", count);
    else
        ksnprintf(app->prompt_line[0], sizeof(app->prompt_line[0]),
                  fs_is_folder(path) ? "Eigenen Ordner %s mit allem darin löschen?"
                                     : "Eigene Datei %s löschen?", fs_base_name(path));
    strlcpy(app->prompt_line[1], "Aus dem Papierkorb lässt sich das zurückholen.",
            sizeof(app->prompt_line[1]));
    strlcpy(app->prompt_yes, "Löschen", sizeof(app->prompt_yes));
    app->prompt = PROMPT_CONFIRM;       /* weiter geht es in answered() */
    sound_play(SOUND_NOTIFY);
    kfree(paths);
}

static void action_delete_remote(app_t *app)
{
    char *names = need_connection(app) ? chosen(app, REMOTE, "", '/') : NULL;
    if (names && !app->busy && keep_names(app, names)) {
        set_status(app, false, "");
        start_job(app, JOB_DELETE, NULL);
    }
    kfree(names);
}

/* Legt Eigenes in den Papierkorb. */
static void trash_paths(app_t *app, const char *paths)
{
    char path[FS_PATH_MAX], name[FS_PATH_MAX] = "";
    int count = 0, failed = 0, error = FS_OK;
    while (fs_next_path(&paths, path)) {
        const int err = fs_trash(path);
        count++;
        if (err != FS_OK)
            failed++;
        if (failed <= (err != FS_OK)) { /* das Letzte, das gelang, oder das Erste, das scheiterte */
            strlcpy(name, fs_base_name(path), sizeof(name));
            error = err;
        }
    }
    if (failed > 1)
        set_status(app, true, "%d von %d ließen sich nicht löschen - %s: %s", failed, count, name,
                   fs_error_text(error));
    else if (failed)
        set_status(app, true, "%s ließ sich nicht löschen: %s", name, fs_error_text(error));
    else if (count > 1)
        set_status(app, false, "%d Einträge liegen im Papierkorb", count);
    else
        set_status(app, false, "%s liegt im Papierkorb", name);
}

/* Eine Antwort auf die Rückfrage, die gerade unten steht */
static void answered(app_t *app, answer_t answer)
{
    if (app->prompt == PROMPT_WAIT) {
        if (app->answer == ANSWER_NONE)
            app->answer = answer;       /* der Helfer macht weiter */
    } else {
        app->prompt = PROMPT_NONE;
        if (answer == ANSWER_YES)
            trash_paths(app, app->names);
        kfree(app->names);
        app->names = NULL;
    }
}

/* --- Ziehen --- */

/* Die Maus bewegt sich mit gedrückter Taste: Alles Markierte hängt sich an den Zeiger. */
static void drag_move(app_t *app, int x, int y)
{
    int dx = x - app->press_x, dy = y - app->press_y;
    if (!app->press || dx * dx + dy * dy < DRAG_START * DRAG_START)
        return;
    const which_t which = app->press == pane_of(app, LOCAL) ? LOCAL : REMOTE;
    const int row = app->press->cursor;
    const listed_t *f = which == LOCAL ? local_entry(app, row) : NULL;
    const sftp_entry_t *e = which == REMOTE ? remote_entry(app, row) : NULL;
    app->press = NULL;
    if (!f && !e)
        return;                         /* ".." lässt sich nicht ziehen */
    char *names = chosen(app, which, which == LOCAL ? app->folder : "", '\n');
    if (names && !window_start_drag(app->window, e ? DRAG_FOREIGN : DRAG_FILES, names,
                                    f ? f->type->icon
                                    : e->directory ? ICON_FOLDER : file_type(e->name)->icon))
        set_status(app, true, "Dafür reicht der Speicher nicht");
    kfree(names);
}

/* Die Maustaste ist wieder oben, und gezogen wurde nichts. */
static void released(app_t *app)
{
    if (app->press && app->then != THEN_NOTHING) {
        const which_t which = app->press == pane_of(app, LOCAL) ? LOCAL : REMOTE;
        if (app->then == THEN_UNMARK)
            mark(app, which, app->press->cursor, false);
        else
            mark_only(app, which, app->press->cursor);
    }
    app->press = NULL;
}

/* --- Anmeldung mit einem Schlüssel --- */

/* Nimmt diese Datei zum Anmelden, wenn sie dafür taugt. */
static void use_key(app_t *app, const char *path)
{
    char error[200];
    ssh_key_t *key;
    const sshkey_result_t result = keyfile_load(path, NULL, &key, error, sizeof(error));
    sshkey_free(key);
    if (result == SSHKEY_BAD) {
        set_status(app, true, "%s", error);
        return;
    }
    strlcpy(app->key, path, sizeof(app->key));
    if (result == SSHKEY_PROTECTED)
        set_status(app, false, "%s - es gehört oben ins letzte Feld", error);
    else
        set_status(app, false, "Der Schlüssel hat kein Passwort - das letzte Feld bleibt leer");
    app->focus = !app->field_len[F_HOST] ? F_HOST : !app->field_len[F_USER] ? F_USER : F_PASSWORD;
}

static void action_use_key(app_t *app)
{
    char *paths = NULL, path[FS_PATH_MAX];
    if (app->pane[LOCAL].marked > 1)
        set_status(app, true, "Bitte nur eine Datei markieren");
    else
        paths = chosen(app, LOCAL, app->folder, '\n');
    const char *p = paths;
    if (paths && fs_next_path(&p, path))
        use_key(app, path);
    kfree(paths);
}

static void create_key(app_t *app)
{
    char error[200], path[FS_PATH_MAX];
    if (!keyfile_create(app->folder, app->input, path, error, sizeof(error))) {
        set_status(app, true, "Der Schlüssel ließ sich nicht anlegen: %s", error);
        return;
    }
    strlcpy(app->key, path, sizeof(app->key));
    /* Links steht der öffentliche Teil bereit: Den braucht man jetzt. */
    refresh_local(app);
    ksnprintf(error, sizeof(error), "%s.pub", fs_base_name(path));
    for (int row = 0; row < rows(app, LOCAL); row++) {
        const listed_t *f = local_entry(app, row);
        if (f && strcmp(f->name, error) == 0)
            mark_only(app, LOCAL, row);
    }
    app->focus = FOCUS_LOCAL;
    if (storage_available())
        set_status(app, false, "Angelegt. Den Inhalt von %s beim Server hinterlegen - Enter öffnet ihn",
                   error);
    else
        set_status(app, true, "Angelegt, aber ohne Datenträger: Beim Ausschalten ist der Schlüssel weg");
}

static void ask_key_password(app_t *app, prompt_t prompt)
{
    app->prompt = prompt;
    memset(app->input, 0, sizeof(app->input));
    app->input_len = 0;
}

static void key_prompt_key(app_t *app, int key, int mods)
{
    if (key != 27 && key != '\n') {
        textline_key(app->input, &app->input_len, sizeof(app->input), key, mods, LINE_SECRET);
        return;
    }
    if (key == '\n' && app->prompt == PROMPT_KEY && app->input_len > 0) {
        memcpy(app->first_input, app->input, sizeof(app->first_input));
        ask_key_password(app, PROMPT_KEY_AGAIN);
        return;
    }
    if (key == '\n' && app->prompt == PROMPT_KEY_AGAIN && strcmp(app->input, app->first_input) != 0)
        set_status(app, true, "Das war nicht zweimal dasselbe - es wurde nichts angelegt");
    else if (key == '\n')
        create_key(app);
    memset(app->first_input, 0, sizeof(app->first_input));
    ask_key_password(app, PROMPT_NONE);
}

/* Etwas schwebt über dem Fenster (EV_DRAG) oder ist wieder weg. */
static void drag_over(app_t *app, const event_t *ev)
{
    char text[1100];
    target_t to;
    drag_release(app->over);
    app->over = ev->type == EV_DRAG ? window_drag(app->window) : NULL;
    if (!app->over)
        return;
    app->over_x = ev->x;
    app->over_y = ev->y;
    drop_at(app, app->over, ev->x, ev->y, &to);
    if (to.action == DROP_UPLOAD)
        ksnprintf(text, sizeof(text), "Hochladen nach: %s", to.folder);
    else if (to.action == DROP_DOWNLOAD)
        ksnprintf(text, sizeof(text), "Holen nach: %s",
                  *to.folder ? fs_base_name(to.folder) : "Eigene Dateien");
    else
        strlcpy(text, "Als Schlüssel verwenden", sizeof(text));
    window_answer_drag(app->window, to.action == DROP_NONE ? NULL : text);
}

static void drop(app_t *app, const event_t *ev)
{
    target_t to;
    drag_t *d = window_take_drop(app->window);
    drag_release(app->over);
    app->over = NULL;
    if (!d)
        return;
    drop_at(app, d, ev->x, ev->y, &to);
    if (to.action == DROP_UPLOAD) {
        app->focus = FOCUS_REMOTE;
        start_exchange(app, true, d->paths, "", to.folder);
    } else if (to.action == DROP_DOWNLOAD) {
        drag_deliver(d, to.folder);     /* auch an sich selbst */
    } else if (to.action == DROP_KEY) {
        const char *p = d->paths;
        char path[FS_PATH_MAX];
        if (fs_next_path(&p, path))
            use_key(app, path);
    }
    drag_release(d);
}

/* Etwas aus diesem Fenster wurde losgelassen, und nur es selbst kann es ans Ziel bringen. */
static void deliver(app_t *app)
{
    drag_t *d = window_take_delivery(app->window);
    if (!d)
        return;
    if (d->to_trash)
        trash_paths(app, d->paths);
    else if (app->busy || app->prompt != PROMPT_NONE)
        set_status(app, true, "Erst muss der laufende Auftrag fertig sein");
    else if (need_connection(app))
        start_exchange(app, false, d->paths, d->folder, app->cwd);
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
            start_job(app, JOB_LIST, ".");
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

/* Mit Umschalt wächst die Markierung bis dorthin, mit Strg bleibt sie, wie sie ist. */
static void move_cursor(app_t *app, which_t which, int to, int mods)
{
    pane_t *p = pane_of(app, which);
    const int count = rows(app, which);
    to = to >= count ? count - 1 : to;
    to = to < 0 ? 0 : to;
    if (mods & MOD_SHIFT)
        mark_to(app, which, to);
    else if (mods & MOD_CTRL)
        p->cursor = p->anchor = to;
    else
        mark_only(app, which, to);
}

static void key_pressed(app_t *app, int key, int mods)
{
    if (app->prompt == PROMPT_WAIT || app->prompt == PROMPT_CONFIRM) {
        if (key == 'j' || key == 'J')
            answered(app, ANSWER_YES);
        else if (key == 'n' || key == 'N' || key == 27)
            answered(app, ANSWER_NO);
        return;
    }
    if (app->prompt == PROMPT_NAME) {
        if (key == 27) {
            app->prompt = PROMPT_NONE;
        } else if (key == '\n') {
            app->prompt = PROMPT_NONE;
            if (app->input_len > 0)
                start_job(app, JOB_MKDIR, app->input);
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
    if (app->prompt == PROMPT_KEY || app->prompt == PROMPT_KEY_AGAIN) {
        key_prompt_key(app, key, mods);
        return;
    }
    if (app->prompt == PROMPT_ASK) {
        if (app->answer != ANSWER_NONE)
            return;                     /* der Helfer holt sie gerade ab */
        if (key == '\n' && app->input_len == 0 && time_ms() - app->asked_at < 1000)
            return;                     /* das galt noch der Frage davor */
        if (key == '\n')
            app->answer = ANSWER_YES;
        else if (key == 27)
            app->answer = ANSWER_NO;
        else
            textline_key(app->input, &app->input_len, sizeof(app->input), key, mods,
                         app->input_secret ? LINE_SECRET : 0);
        return;
    }
    if (key == 27 && can_cancel(app))
        app->cancel = true;
    if (app->busy)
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

    const which_t which = app->focus == FOCUS_LOCAL ? LOCAL : REMOTE;
    const int cursor = app->pane[which].cursor;
    if ((mods & MOD_CTRL) && key < KEY_UP) {
        for (int i = 0; key == 1 && i < rows(app, which); i++)      /* Strg+A */
            mark(app, which, i, true);
        if (key == ' ')
            mark(app, which, cursor, !is_marked(app, which, cursor));
        return;
    }
    switch (key) {
    case KEY_UP:        move_cursor(app, which, cursor - 1, mods); break;
    case KEY_DOWN:      move_cursor(app, which, cursor + 1, mods); break;
    case KEY_PAGE_UP:   move_cursor(app, which, cursor - ROWS + 1, mods); break;
    case KEY_PAGE_DOWN: move_cursor(app, which, cursor + ROWS - 1, mods); break;
    case KEY_HOME:      move_cursor(app, which, 0, mods); break;
    case KEY_END:       move_cursor(app, which, rows(app, which) - 1, mods); break;
    case KEY_LEFT:      app->focus = FOCUS_LOCAL; break;
    case KEY_RIGHT:     app->focus = FOCUS_REMOTE; break;
    case 27:            mark_only(app, which, cursor); break;
    case KEY_DELETE:
        if (which == LOCAL)
            action_delete_local(app);
        else
            action_delete_remote(app);
        break;
    case '\b':                          /* eine Ebene höher */
        if (which == LOCAL && *app->folder) {
            mark_only(app, LOCAL, 0);
            action_edit(app);
        } else if (which == REMOTE && parent_rows(app, REMOTE)) {
            start_job(app, JOB_LIST, "..");
        }
        break;
    case '\n':
        if (which == LOCAL)
            action_edit(app);
        else
            action_open_remote(app);
        break;
    default:
        break;
    }
}

static void mouse_pressed(app_t *app, int x, int y, int mods)
{
    if (app->prompt == PROMPT_WAIT || app->prompt == PROMPT_CONFIRM) {
        if (rect_contains(yes_rect(app), x, y))
            answered(app, ANSWER_YES);
        else if (rect_contains(no_rect(app), x, y))
            answered(app, ANSWER_NO);
        else if (may_skip(app) && rect_contains(skip_rect(app), x, y))
            answered(app, ANSWER_SKIP);
        return;
    }
    if (can_cancel(app) && rect_contains(no_rect(app), x, y))
        app->cancel = true;
    if (app->busy || app->prompt != PROMPT_NONE)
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
    for (int i = 0; i < KEY_BUTTONS; i++) {
        if (!key_button_shown(app, i) || !rect_contains(key_rect(app, i), x, y))
            continue;
        set_status(app, false, "");
        if (i == K_USE) {
            action_use_key(app);
        } else if (i == K_NEW) {
            ask_key_password(app, PROMPT_KEY);
        } else {
            app->key[0] = '\0';
            app->focus = F_PASSWORD;
        }
        return;
    }

    /* Klick in eine Liste: markieren; zwei Klicks kurz hintereinander öffnen */
    const which_t which = x < RIGHT_X ? LOCAL : REMOTE;
    if (!rect_contains(pane_rect(app, which), x, y) || y < LIST_Y || y >= LIST_Y + LIST_H)
        return;
    pane_t *p = pane_of(app, which);
    const int row = p->top + (y - LIST_Y) / ROW_H;
    const bool ctrl = mods & MOD_CTRL, extend = mods & MOD_SHIFT;
    app->focus = FOCUS(which);
    if (row >= rows(app, which)) {
        if (!ctrl && !extend)
            mark_none(app, which);
        return;
    }
    const bool was = is_marked(app, which, row);
    app->then = THEN_NOTHING;
    if (extend) {
        mark_to(app, which, row);
    } else if (was) {
        /* Erst das Loslassen entscheidet: Vielleicht wird alles Markierte gezogen. */
        app->then = ctrl ? THEN_UNMARK : p->marked > 1 ? THEN_ONLY_THIS : THEN_NOTHING;
        p->cursor = p->anchor = row;
    } else if (ctrl) {
        mark(app, which, row, true);
        p->cursor = p->anchor = row;
    } else {
        mark_only(app, which, row);
    }

    uint64_t now = time_ms();
    bool twice = app->last_click_pane == FOCUS(which) && app->last_click_row == row && !ctrl &&
                 !extend && p->marked <= 1 &&
                 now - app->last_click < (uint64_t)setting(SET_DOUBLE_CLICK);
    app->last_click = twice || ctrl || extend ? 0 : now;
    app->last_click_pane = FOCUS(which);
    app->last_click_row = row;
    if (twice) {
        if (which == LOCAL)
            action_edit(app);
        else
            action_open_remote(app);
        return;
    }
    app->press = p;                     /* der Anfang vom Ziehen? */
    app->press_x = x;
    app->press_y = y;
}

/* Server und Benutzer der letzten Verbindung vorbelegen (nie das Passwort). */
static void load_settings(app_t *app)
{
    char *text;
    size_t size;
    if (!storage_load(STORAGE_SETTINGS, SETTINGS, SETTINGS_MAX, &text, &size))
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
    size_t n = 0;
    while (p[n] && p[n] != '\n' && n + 1 < sizeof(app->key))
        n++;
    strlcpy(app->key, p, n + 1);
    if (!fs_find(app->key))             /* die Datei gibt es nicht mehr */
        app->key[0] = '\0';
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
        app->pane[LOCAL].marks = kzalloc(FS_MAX_FILES);
        if (app->local && app->pane[LOCAL].marks)
            app->window = window_create("Dateien übertragen", WIDTH, HEIGHT);
    }
    if (!app || !app->window) {
        if (app) {
            kfree(app->local);
            kfree(app->pane[LOCAL].marks);
        }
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
        draw(app);

        event_t ev;
        if (!window_get_event(app->window, &ev, app->busy ? 200 : 1000))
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
            mouse_pressed(app, ev.x, ev.y, ev.mods);
        else if (ev.type == EV_MOUSE_MOVE)
            drag_move(app, ev.x, ev.y);
        else if (ev.type == EV_MOUSE_UP)
            released(app);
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
    window_destroy(app->window);
    while (app->busy)
        task_sleep(100);
    sftp_close(app->sftp);
    memset(app->field[F_PASSWORD], 0, sizeof(app->field[F_PASSWORD]));
    memset(app->input, 0, sizeof(app->input));
    memset(app->first_input, 0, sizeof(app->first_input));
    kfree(app->incoming);
    kfree(app->remote);
    kfree(app->local);
    kfree(app->names);
    kfree(app->pane[LOCAL].marks);
    kfree(app->pane[REMOTE].marks);
    kfree(app);
}
