/*
 * Test für das Übertragen und Löschen ganzer Ordner (sftp_tree.c, sftp.c) auf
 * dem Entwicklungsrechner. Die Gegenseite ist ein kleiner SFTP-Server im
 * Arbeitsspeicher, der das echte Protokoll spricht - und der auf Wunsch voll
 * ist, etwas verbietet oder mittendrin die Verbindung verliert.
 *
 * Geprüft wird vor allem, dass bei jedem Abbruch und jedem Fehler, wo immer er
 * kommt, nichts Halbes liegen bleibt - und dass beim Löschen nichts verschwindet,
 * was nicht in dem Ordner liegt.
 */
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../kernel/console.h"
#include "../kernel/fs.h"
#include "../kernel/net.h"
#include "../kernel/sftp_tree.h"
#include "../kernel/storage.h"
#include "../kernel/task.h"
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

static int memory_left = -1;            /* so viele kmalloc() gelingen noch; -1: alle */
static int blocks;                      /* so viele sind gerade vergeben */

void *kmalloc(size_t size)
{
    if (memory_left == 0)
        return NULL;
    memory_left -= memory_left > 0;
    blocks++;
    return malloc(size ? size : 1);
}
void *kzalloc(size_t size)
{
    void *p = kmalloc(size);
    return p ? memset(p, 0, size) : NULL;
}
void kfree(void *ptr)
{
    blocks -= ptr != NULL;
    free(ptr);
}
int ksnprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, size, fmt, args);
    va_end(args);
    return n;
}
void task_sleep(uint32_t ms) { (void)ms; printf("Sperre hängt\n"); exit(1); }
bool task_alive(uint32_t pid) { (void)pid; return true; }
uint32_t task_current_pid(void) { return 1; }

/* Der eigene Datenträger: nimmt alles an, bis disk_left Dateien darauf liegen. */
static int disk_left = -1;
static bool disk = true;
bool storage_available(void) { return disk; }
bool storage_save(const char *folder, const char *name, const void *data, size_t size)
{
    (void)folder; (void)name; (void)data; (void)size;
    if (!disk || disk_left == 0)
        return false;
    disk_left -= disk_left > 0;
    return true;
}
bool storage_make_folder(const char *folder, const char *name) { (void)folder; (void)name; return disk; }
bool storage_remove(const char *folder, const char *name, bool directory) { (void)folder; (void)name; (void)directory; return disk; }
bool storage_move(const char *a, const char *b, const char *c, const char *d) { (void)a; (void)b; (void)c; (void)d; return disk; }
bool storage_exists(const char *folder, const char *name) { (void)folder; (void)name; return false; }
bool storage_load(const char *folder, const char *name, size_t max, char **data, size_t *size) { (void)folder; (void)name; (void)max; (void)data; (void)size; return false; }

/* Aus fat.c: nur was fs.c davon braucht */
bool fat_same_name(const char *a, const char *b)
{
    while (*a && *b) {
        char x = *a++, y = *b++;
        x += x >= 'A' && x <= 'Z' ? 32 : 0;
        y += y >= 'A' && y <= 'Z' ? 32 : 0;
        if (x != y)
            return false;
    }
    return *a == *b;
}

/* --- Der Server ---------------------------------------------------------------------- */

typedef struct {
    bool used, folder, special, locked;
    char path[1200];
    char target[1200];                  /* Verknüpfung: wohin sie zeigt */
    char *data;
    size_t size, claimed;               /* claimed: so groß tut sie nur */
} node_t;

#define NODES 2200
static node_t nodes[NODES];
static struct { int node, at; bool open, listing; } handles[16];
static uint8_t in[100000], *out;        /* Anfrage, Antworten */
static size_t in_len, out_len, out_at, out_cap;
static long requests_left = -1;         /* danach ist die Verbindung weg; -1: nie */
static long quota = -1;                 /* so viele Bytes nimmt der Server noch an */
static long requests;
static bool cut;

static node_t *raw_node(const char *path)
{
    for (int i = 0; i < NODES; i++) {
        if (nodes[i].used && strcmp(nodes[i].path, path) == 0)
            return &nodes[i];
    }
    return NULL;
}

static node_t *node(const char *path)   /* folgt Verknüpfungen, auch mitten im Pfad */
{
    char now[1200];
    strcpy(now, path);
    for (int hops = 0; hops < 8; hops++) {
        node_t *n = raw_node(now);
        if (n && !n->target[0])
            return n;
        bool followed = false;
        for (int i = 0; i < NODES && !followed; i++) {
            size_t len = strlen(nodes[i].path);
            if (nodes[i].used && nodes[i].target[0] && strncmp(now, nodes[i].path, len) == 0 &&
                (now[len] == '/' || now[len] == '\0')) {
                char next[2500];
                snprintf(next, sizeof(next), "%s%s", nodes[i].target, now + len);
                strcpy(now, next);
                followed = true;
            }
        }
        if (!followed)
            return NULL;
    }
    return NULL;
}

static node_t *put_node(const char *path, bool folder, const char *data, size_t size)
{
    node_t *n = raw_node(path);
    for (int i = 0; i < NODES && !n; i++)
        n = nodes[i].used ? NULL : &nodes[i];
    free(n->data);
    memset(n, 0, sizeof(*n));
    n->used = true;
    n->folder = folder;
    strcpy(n->path, path);
    n->data = malloc(size + 1);
    if (size)
        memcpy(n->data, data, size);
    n->size = n->claimed = size;
    return n;
}
static void server_file(const char *path, const char *text) { put_node(path, false, text, strlen(text)); }
static void server_folder(const char *path) { put_node(path, true, NULL, 0); }
static void server_link(const char *path, const char *target) { strcpy(put_node(path, false, NULL, 0)->target, target); }

static void remove_node(node_t *n)
{
    free(n->data);
    memset(n, 0, sizeof(*n));
}

static void server_clear(void)
{
    for (int i = 0; i < NODES; i++)
        remove_node(&nodes[i]);
    server_folder("/");
    server_folder("/web");
}

/* Der Name darin, wenn der Knoten direkt in diesem Ordner liegt */
static const char *child(const node_t *n, const char *folder)
{
    size_t len = strcmp(folder, "/") ? strlen(folder) : 0;
    if (!n->used || strncmp(n->path, folder, len) || n->path[len] != '/' || !n->path[len + 1] ||
        strchr(n->path + len + 1, '/'))
        return NULL;
    return n->path + len + 1;
}

static uint8_t answer[70000];
static size_t answer_len;
static void put8(uint8_t v) { answer[answer_len++] = v; }
static void put32(uint32_t v) { put_be32(answer + answer_len, v); answer_len += 4; }
static void put_text(const char *text, size_t len) { put32((uint32_t)len); memcpy(answer + answer_len, text, len); answer_len += len; }

static void put_attributes(const node_t *n)
{
    put32(0x0D);                        /* Größe, Rechte, Zeiten */
    put32(0);
    put32((uint32_t)n->claimed);
    put32(n->target[0] ? 0120777 : n->folder ? 0040755 : n->special ? 0010644 : 0100644);
    put32(1700000000);
    put32(1700000000);
}

static void put_status(uint32_t code) { put8(101); answer_len += 4; put32(code); put_text("Failure", 7); put_text("", 0); }

static const uint8_t *cursor;
static uint32_t get32(void) { uint32_t v = get_be32(cursor); cursor += 4; return v; }
static size_t get_text(char *text) { size_t n = get32(); memcpy(text, cursor, n); text[n] = '\0'; cursor += n; return n; }

static void handle_request(const uint8_t *p)
{
    static char text[70000];
    char other[1300];
    const uint8_t type = p[0];
    const uint32_t id = get_be32(p + 1);
    cursor = p + 5;
    answer_len = 0;
    requests++;
    if (type == 1) {                    /* Auftakt */
        put8(2);
        put32(3);
        goto send;
    }
    const size_t len = get_text(text);
    int h = type == 4 || type == 5 || type == 6 || type == 12 ? atoi(text) : -1;
    if (h >= 0)
        CHECK(h < 16 && len > 0 && handles[h].open);
    node_t *n = h >= 0 ? &nodes[handles[h].node] : node(text);
    switch (type) {
    case 3: case 11: {                  /* Datei oder Ordner öffnen */
        const uint32_t flags = type == 3 ? get32() : 0;
        if (type == 11 ? !n || !n->folder : n && n->folder) {
            put_status(n ? 4 : 2);
            break;
        }
        if (n && n->locked) {
            put_status(3);
            break;
        }
        CHECK(!n || !n->special);       /* so etwas zu öffnen, könnte ewig dauern */
        if (type == 3 && !n && (flags & 8)) {
            char *slash = strrchr(text, '/');
            strcpy(other, text);
            other[slash == text ? 1 : slash - text] = '\0';
            node_t *folder = node(other);
            if (!folder || !folder->folder || folder->locked) {
                put_status(folder ? 3 : 2);
                break;
            }
            n = put_node(text, false, NULL, 0);
        }
        if (!n) {
            put_status(2);
            break;
        }
        if (flags & 16)
            n->size = n->claimed = 0;
        for (h = 0; h < 16 && handles[h].open; )
            h++;
        CHECK(h < 16);
        handles[h].open = true;
        handles[h].node = (int)(n - nodes);
        handles[h].at = -2;
        put8(102);
        answer_len += 4;
        put_text(other, (size_t)sprintf(other, "%d", h));
        break;
    }
    case 4:
        handles[h].open = false;
        put_status(0);
        break;
    case 5: {
        cursor += 4;                    /* größer als 4 GB ist hier nichts */
        size_t at = get32(), want = get32();
        if (at >= n->size) {
            put_status(1);
            break;
        }
        size_t some = 1 + (size_t)rand() % 40000;
        want = want < n->size - at ? want : n->size - at;
        put8(103);
        answer_len += 4;
        put_text(n->data + at, some < want ? some : want);
        break;
    }
    case 6: {
        cursor += 4;
        size_t at = get32(), size = get_text(text);
        if (quota >= 0 && (long)size > quota) {
            put_status(4);
            break;
        }
        quota -= quota >= 0 ? (long)size : 0;
        size_t end = at + size > n->size ? at + size : n->size;
        n->data = realloc(n->data, end + 1);
        if (at > n->size)               /* davor ging etwas nicht: ein Loch */
            memset(n->data + n->size, 0, at - n->size);
        memcpy(n->data + at, text, size);
        n->size = n->claimed = end;
        put_status(0);
        break;
    }
    case 12: {                          /* je drei Einträge, dazu "." und ".." */
        const node_t *found[3];
        int count = 0, at = handles[h].at;
        for (; at < NODES && count < 3; at++) {
            if (at < 0 || child(&nodes[at], n->path))
                found[count++] = at < 0 ? NULL : &nodes[at];
        }
        handles[h].at = at;
        if (count == 0) {
            put_status(1);
            break;
        }
        put8(104);
        answer_len += 4;
        put32((uint32_t)count);
        for (int i = 0; i < count; i++) {
            const char *name = found[i] ? child(found[i], n->path) : "..";
            put_text(name, strlen(name));
            put_text("?", 1);
            put_attributes(found[i] ? found[i] : n);
        }
        break;
    }
    case 13: case 15: {
        /* Verknüpfungen im Pfad zählen, nur die letzte nicht: Wer einer folgt, löscht am Ziel. */
        char *slash = strrchr(text, '/');
        *slash = '\0';
        const node_t *folder = node(*text ? text : "/");
        snprintf(other, sizeof(other), "%s/%s", folder && folder->path[1] ? folder->path : "", slash + 1);
        node_t *own = folder ? raw_node(other) : NULL;
        bool empty = true;
        for (int i = 0; i < NODES; i++)
            empty = empty && !(own && child(&nodes[i], other));
        if (own && folder->locked) {
            put_status(3);
        } else if (own && own->folder == (type == 15) && empty) {
            remove_node(own);
            put_status(0);
        } else {
            put_status(own ? 4 : 2);
        }
        break;
    }
    case 14: {
        char *slash = strrchr(text, '/');
        strcpy(other, text);
        other[slash == text ? 1 : slash - text] = '\0';
        node_t *folder = node(other);
        if (!folder || folder->locked || n)
            put_status(!folder ? 2 : n ? 4 : 3);
        else {
            char real[2500];
            snprintf(real, sizeof(real), "%s%s", strcmp(folder->path, "/") ? folder->path : "", slash);
            server_folder(real);
            put_status(0);
        }
        break;
    }
    case 7: case 17:
        if (type == 7)
            n = raw_node(text);         /* die Verknüpfung selbst */
        if (n) {
            put8(105);
            answer_len += 4;
            put_attributes(n);
        } else {
            put_status(2);
        }
        break;
    default:
        CHECK(!"unbekannte Anfrage");
        put_status(8);
    }
    put_be32(answer + 1, id);
send:
    if (out_at == out_len)
        out_at = out_len = 0;
    if (out_len + answer_len + 4 > out_cap) {
        out_cap = out_len + answer_len + 100000;
        out = realloc(out, out_cap);
    }
    put_be32(out + out_len, (uint32_t)answer_len);
    memcpy(out + out_len + 4, answer, answer_len);
    out_len += answer_len + 4;
}

ssh_t *ssh_connect(const ssh_options_t *options, char *error, size_t error_size)
{
    (void)options; (void)error; (void)error_size;
    in_len = out_len = out_at = 0;
    cut = false;
    memset(handles, 0, sizeof(handles));
    return (ssh_t *)1;
}
bool ssh_open_subsystem(ssh_t *ssh, const char *name) { (void)ssh; (void)name; return true; }
const char *ssh_error(const ssh_t *ssh) { (void)ssh; return "Verbindung verloren"; }
void ssh_close(ssh_t *ssh) { (void)ssh; }

bool ssh_write(ssh_t *ssh, const void *data, size_t len)
{
    (void)ssh;
    if (cut)
        return false;
    memcpy(in + in_len, data, len);
    in_len += len;
    while (in_len >= 4 && in_len >= 4 + get_be32(in)) {
        size_t n = 4 + get_be32(in);
        if (requests_left == 0) {
            cut = true;
            return false;
        }
        requests_left -= requests_left > 0;
        handle_request(in + 4);
        memmove(in, in + n, in_len - n);
        in_len -= n;
    }
    return true;
}
bool ssh_read(ssh_t *ssh, void *buffer, size_t len)
{
    (void)ssh;
    if (cut)
        return false;
    if (out_len - out_at < len) {
        printf("wartet auf eine Antwort, die nie kommt\n");
        exit(1);
    }
    memcpy(buffer, out + out_at, len);
    out_at += len;
    return true;
}

/* --- Helfer ------------------------------------------------------------------------------ */

static sftp_t *link_up(void)
{
    ssh_options_t options = { 0 };
    char error[200];
    long keep = requests_left;
    requests_left = -1;
    sftp_t *s = sftp_connect(&options, error, sizeof(error));
    requests_left = keep;
    CHECK(s != NULL);
    return s;
}

static void own_clear(void)
{
    for (int i = 0; i < FS_MAX_FILES; i++) {
        const file_t *f = fs_entry(i);
        if (f) {
            char top[FS_PATH_MAX];
            strcpy(top, f->path);
            if (strchr(top, '/'))
                *strchr(top, '/') = '\0';
            fs_remove_all(top);
        }
    }
    CHECK(fs_free_entries() == FS_MAX_FILES);
}
static void own_file(const char *path, const char *text) { CHECK(fs_write(path, text, strlen(text), false) == FS_OK); }

static bool own_is(const char *path, const char *text)
{
    char *data;
    size_t size;
    if (fs_read(path, &data, &size) != FS_OK)
        return false;
    bool same = size == strlen(text) && memcmp(data, text, size) == 0;
    kfree(data);
    return same;
}
static bool server_is(const char *path, const char *text)
{
    node_t *n = raw_node(path);
    return n && !n->folder && n->size == strlen(text) && memcmp(n->data, text, n->size) == 0;
}

static long watches, watches_left = -1; /* so oft geht es noch weiter; -1: immer */
static bool watch(void *ctx, const tree_t *t)
{
    (void)ctx;
    watches++;
    CHECK(!t->now || t->bytes_done <= t->bytes);
    if (watches_left == 0)
        return false;
    watches_left -= watches_left > 0;
    return true;
}

static char note[1000], refusal[500], question[400];

typedef enum { REPLACE, KEEP } choice_t;

/* Plant und überträgt; 1: alles angekommen, 0: nicht alles, -1: ging gar nicht (refusal) */
static int run(sftp_t *s, bool upload, const char *names, const char *here, const char *there,
               const char *as, choice_t choice, tree_t *seen)
{
    tree_t t;
    int result = -1;
    *note = *refusal = *question = '\0';
    if (tree_plan(&t, s, upload, names, here, there, as, watch, NULL, refusal, sizeof(refusal))) {
        if (t.existing)
            tree_conflicts(&t, question, sizeof(question));
        tree_run(&t, s, choice == REPLACE, watch, NULL);
        result = tree_result(&t, note, sizeof(note));
        CHECK(*note && strlen(note) < sizeof(note));
    } else {
        CHECK(*refusal);
    }
    if (seen)
        *seen = t;
    tree_free(&t);
    if (sftp_alive(s)) {                /* alles beantwortet, alles wieder geschlossen? */
        CHECK(out_at == out_len && in_len == 0);
        for (int i = 0; i < 16; i++)
            CHECK(!handles[i].open);
    }
    return result;
}
#define SAYS(text, wanted) do { \
    checks++; \
    if (strcmp(text, wanted)) { \
        failures++; \
        printf("FEHLER Zeile %d: \"%s\" statt \"%s\"\n", __LINE__, text, wanted); \
    } \
} while (0)

/* --- Prüfungen ------------------------------------------------------------------------------- */

static void website(void)
{
    server_clear();
    server_folder("/web/seite");
    server_file("/web/seite/index.html", "<h1>Start</h1>");
    server_folder("/web/seite/bilder");
    server_file("/web/seite/bilder/a.png", "AAAA");
    server_folder("/web/seite/bilder/alt");
    server_file("/web/seite/bilder/alt/b.png", "BB");
    server_folder("/web/seite/leer");
    server_file("/web/einzeln.txt", "eins");
}

static void test_download(void)
{
    tree_t t;
    own_clear();
    website();
    sftp_t *s = link_up();

    CHECK(run(s, false, "einzeln.txt\n", "", "/web", NULL, KEEP, &t) == 1);
    CHECK(own_is("einzeln.txt", "eins") && t.done == 1 && t.count == 1 && !*question);
    SAYS(note, "einzeln.txt geholt (4 Bytes)");

    CHECK(run(s, false, "seite\n", "", "/web", NULL, KEEP, &t) == 1);
    CHECK(own_is("seite/index.html", "<h1>Start</h1>") && own_is("seite/bilder/a.png", "AAAA") &&
          own_is("seite/bilder/alt/b.png", "BB") && fs_is_folder("seite/leer"));
    CHECK(t.done == 3 && t.files == 3 && t.bytes == 20 && t.bytes_done == 20 && t.count == 7);
    SAYS(note, "3 Dateien geholt (20 Bytes)");

    /* Noch einmal: Vorhandenes bleibt oder wird ersetzt, der Rest kommt dazu. */
    own_file("seite/index.html", "meins");
    own_file("seite/nur-hier.txt", "bleibt");
    CHECK(fs_remove("seite/bilder/a.png") == FS_OK);
    CHECK(run(s, false, "seite\neinzeln.txt\n", "", "/web", NULL, KEEP, &t) == 1);
    SAYS(question, "3 von 4 Dateien gibt es hier schon, etwa einzeln.txt");
    SAYS(note, "1 Datei geholt, 3 gab es schon");
    CHECK(own_is("seite/index.html", "meins") && own_is("seite/bilder/a.png", "AAAA"));
    CHECK(run(s, false, "seite\n", "", "/web", NULL, KEEP, &t) == 1);
    SAYS(question, "Alle 3 Dateien gibt es hier schon, etwa index.html");
    SAYS(note, "Nichts geholt, 3 Dateien gab es schon");
    CHECK(run(s, false, "seite\n", "", "/web", NULL, REPLACE, &t) == 1);
    CHECK(own_is("seite/index.html", "<h1>Start</h1>") && own_is("seite/nur-hier.txt", "bleibt"));
    CHECK(t.done == 3 && t.existing == 3);
    CHECK(run(s, false, "einzeln.txt\n", "", "/web", NULL, REPLACE, &t) == 1);
    SAYS(question, "einzeln.txt gibt es hier schon.");

    /* In einen Unterordner, unter anderem Namen, mit anderer Schreibweise */
    CHECK(run(s, false, "bilder\n", "SEITE/leer", "/web/seite", NULL, KEEP, NULL) == 1);
    CHECK(own_is("seite/leer/bilder/alt/b.png", "BB"));
    CHECK(run(s, false, "bilder\n", "", "/web/seite", "seite/fotos", KEEP, NULL) == 1);
    CHECK(own_is("seite/fotos/a.png", "AAAA"));
    CHECK(run(s, false, "seite/leer\n", "", "/web", NULL, KEEP, NULL) == 1);
    CHECK(fs_is_folder("leer"));
    SAYS(note, "leer geholt, darin sind keine Dateien");

    /* Was nicht geht */
    CHECK(run(s, false, "gibtsnicht\n", "", "/web", NULL, KEEP, NULL) == -1);
    SAYS(refusal, "gibtsnicht: Gibt es auf dem Server nicht");
    CHECK(run(s, false, "", "", "/web", NULL, KEEP, NULL) == -1);
    own_file("bilder", "eine Datei");
    CHECK(run(s, false, "bilder\n", "", "/web/seite", NULL, REPLACE, NULL) == -1);
    SAYS(refusal, "bilder: am Ziel heißt schon eine Datei so");
    CHECK(own_is("bilder", "eine Datei"));
    CHECK(run(s, false, "einzeln.txt\n", "", "/web", "seite", REPLACE, NULL) == -1);
    SAYS(refusal, "seite: am Ziel heißt schon ein Ordner so");
    sftp_close(s);
}

static void test_odd_names(void)
{
    tree_t t;
    own_clear();
    website();
    server_file("/web/seite/.htaccess", "x");
    server_file("/web/seite/._a.txt", "x");
    server_file("/web/seite/a:b", "x");
    server_file("/web/seite/INDEX.html", "zweimal");
    server_file("/web/seite/a\\b", "x");
    server_link("/web/seite/kreis", "/web/seite");
    server_link("/web/seite/zeiger.txt", "/web/einzeln.txt");
    server_link("/web/seite/kaputt", "/nirgends");
    put_node("/web/seite/leitung", false, NULL, 0)->special = true;
    put_node("/web/seite/riesig.iso", false, NULL, 0)->claimed = 33u << 20;
    server_folder("/web/seite/geheim");
    server_file("/web/seite/geheim/x", "x");
    raw_node("/web/seite/geheim")->locked = true;
    server_file("/web/seite/zu.txt", "zu");
    raw_node("/web/seite/zu.txt")->locked = true;
    char deep[1100] = "/web/seite";
    while (strlen(deep) < 400) {
        strcat(deep, "/ein-ziemlich-langer-ordnername");
        server_folder(deep);
    }
    sftp_t *s = link_up();
    CHECK(run(s, false, "seite\n", "", "/web", NULL, KEEP, &t) == 0);
    /* ._a.txt, a:b, doppelt, a\b, kreis, leitung, riesig, geheim, zu tief */
    CHECK(t.left_out == 9);
    CHECK(t.failed == 2 && t.done == 5);        /* zu.txt, kaputt */
    CHECK(strstr(note, "5 von 7 Dateien geholt, 11 nicht - ") == note);
    CHECK(strstr(note, "; ._a.txt: eine Hilfsdatei von macOS; a:b: so darf hier nichts heißen; ") && strlen(note) < sizeof(note) - 1);
    CHECK(own_is("seite/zeiger.txt", "eins") && own_is("seite/bilder/alt/b.png", "BB"));
    CHECK(!fs_find("seite/kreis") && !fs_find("seite/leitung") && !fs_find("seite/riesig.iso") &&
          own_is("seite/.htaccess", "x") && fs_is_folder("seite/geheim") && !fs_find("seite/zu.txt"));
    CHECK(own_is("seite/index.html", "<h1>Start</h1>") || own_is("seite/index.html", "zweimal"));

    CHECK(run(s, false, "a:b\n", "", "/web/seite", NULL, KEEP, NULL) == -1);
    SAYS(refusal, "a:b: so darf hier nichts heißen");
    CHECK(run(s, false, "a\\b\n", "seite", "/web/seite", NULL, KEEP, NULL) == -1);
    SAYS(refusal, "a\\b: so darf hier nichts heißen");
    CHECK(run(s, false, "..\n", "seite", "/web/seite", NULL, KEEP, NULL) == -1);
    CHECK(run(s, false, "a:b\n", "", "/web/seite", "a-b.txt", KEEP, NULL) == 1);
    CHECK(own_is("a-b.txt", "x"));
    CHECK(run(s, true, "seite/.htaccess\n", NULL, "/web", NULL, KEEP, NULL) == 1);
    CHECK(server_is("/web/.htaccess", "x"));
    /* Wer eine Verknüpfung selbst auswählt, meint, worauf sie zeigt. */
    CHECK(run(s, false, "kreis\n", "", "/web/seite", NULL, KEEP, NULL) == 0);
    CHECK(own_is("kreis/bilder/a.png", "AAAA") && !fs_find("kreis/kreis"));
    sftp_close(s);
}

static void test_upload(void)
{
    tree_t t;
    own_clear();
    server_clear();
    CHECK(fs_make_folder("Seite") == FS_OK && fs_make_folder("Seite/bilder") == FS_OK &&
          fs_make_folder("Seite/bilder/alt") == FS_OK && fs_make_folder("Seite/leer") == FS_OK);
    own_file("Seite/bilder/alt/b.png", "BB");
    own_file("Seite/index.html", "neu");
    own_file("Seite/bilder/a.png", "");
    own_file("notiz.txt", "Notiz");
    sftp_t *s = link_up();

    CHECK(run(s, true, "Seite\nnotiz.txt\n", NULL, "/web", NULL, KEEP, &t) == 1);
    CHECK(server_is("/web/Seite/index.html", "neu") && server_is("/web/Seite/bilder/alt/b.png", "BB") &&
          server_is("/web/Seite/bilder/a.png", "") && raw_node("/web/Seite/leer")->folder &&
          server_is("/web/notiz.txt", "Notiz"));
    CHECK(t.done == 4 && !*question);
    SAYS(note, "4 Dateien hochgeladen (10 Bytes)");

    server_file("/web/Seite/index.html", "vom Server");
    server_file("/web/Seite/fremd.txt", "bleibt");
    own_file("Seite/dazu.txt", "dazu");
    CHECK(run(s, true, "Seite\n", NULL, "/web", NULL, KEEP, &t) == 1);
    SAYS(note, "1 Datei hochgeladen, 3 gab es schon");
    CHECK(server_is("/web/Seite/index.html", "vom Server") && server_is("/web/Seite/dazu.txt", "dazu"));
    CHECK(run(s, true, "Seite\n", NULL, "/web", NULL, REPLACE, &t) == 1);
    CHECK(server_is("/web/Seite/index.html", "neu") && server_is("/web/Seite/fremd.txt", "bleibt"));
    CHECK(run(s, true, "notiz.txt\n", NULL, "/web", NULL, REPLACE, NULL) == 1);
    SAYS(question, "notiz.txt gibt es auf dem Server schon.");
    SAYS(note, "notiz.txt hochgeladen (5 Bytes)");
    CHECK(run(s, true, "Seite/bilder\n", NULL, "/web", "Seite/bilder-neu", KEEP, NULL) == 1);
    CHECK(server_is("/web/Seite/bilder-neu/alt/b.png", "BB"));
    CHECK(run(s, true, "notiz.txt\n", NULL, "/web", "/oben.txt", KEEP, NULL) == 1);
    CHECK(server_is("/oben.txt", "Notiz"));

    /* Datei gegen Ordner, verbotene Ordner, Verschwundenes */
    server_clear();
    server_folder("/web/Seite");
    server_file("/web/Seite/bilder", "eine Datei");
    server_folder("/web/Seite/index.html");
    CHECK(run(s, true, "Seite\nweg.txt\n", NULL, "/web", NULL, REPLACE, &t) == 0);
    CHECK(server_is("/web/Seite/bilder", "eine Datei") && raw_node("/web/Seite/index.html")->folder);
    CHECK(t.left_out == 3 && t.done == 1 && server_is("/web/Seite/dazu.txt", "dazu"));
    server_clear();
    raw_node("/web")->locked = true;
    CHECK(run(s, true, "Seite\n", NULL, "/web", "x", REPLACE, &t) == 0);
    CHECK(t.done == 0 && t.failed == 8 && !raw_node("/web/x"));
    SAYS(note, "0 von 4 Dateien hochgeladen, 8 nicht - Seite: Keine Berechtigung auf dem Server");
    CHECK(run(s, true, "Seite\n", NULL, "/web", NULL, REPLACE, &t) == -1);
    SAYS(refusal, "Keine Berechtigung auf dem Server");
    sftp_close(s);
}

/* Wie viel hat hier Platz? */
static void test_limits(void)
{
    tree_t t;
    char path[100];
    own_clear();
    server_clear();
    server_folder("/web/viele");
    for (int i = 0; i < 1100; i++) {
        sprintf(path, "/web/viele/%d.txt", i);
        server_file(path, "x");
    }
    sftp_t *s = link_up();
    CHECK(run(s, false, "viele\n", "", "/web", NULL, KEEP, &t) == -1);
    SAYS(refusal, "Zu viele Dateien: Hier ist nur noch Platz für 1024 Dateien und Ordner");
    CHECK(fs_free_entries() == FS_MAX_FILES);
    for (int i = 1023; i < 1100; i++) {
        sprintf(path, "/web/viele/%d.txt", i);
        remove_node(raw_node(path));
    }
    CHECK(run(s, false, "viele\n", "", "/web", NULL, KEEP, &t) == 1 && t.done == 1023);
    CHECK(fs_free_entries() == 0);
    CHECK(run(s, false, "viele\n", "", "/web", NULL, REPLACE, &t) == 1 && t.done == 1023);
    /* Alles auf einmal wieder zurück */
    CHECK(run(s, true, "viele\n", NULL, "/", NULL, KEEP, &t) == 1 && t.done == 1023);

    /* Der eigene Datenträger ist mittendrin voll, oder es gibt keinen. */
    own_clear();
    disk_left = 5;
    CHECK(run(s, false, "viele\n", "", "/web", NULL, KEEP, &t) == 0);
    CHECK(t.stopped && t.done == 5 && t.failed == 1);  /* nach 0, 1, 10, 100 und 1000 */
    SAYS(note, "5 von 1023 Dateien geholt, 1 nicht - 1001.txt: der Datenträger nimmt es nicht an");
    disk_left = -1;
    own_clear();
    website();
    disk = false;
    CHECK(run(s, false, "seite\n", "", "/web", NULL, KEEP, &t) == 0 && t.done == 3 && t.unsaved);
    SAYS(note, "3 Dateien geholt (20 Bytes) - aber nur im Arbeitsspeicher, kein Datenträger");
    disk = true;
    sftp_close(s);
}

/* --- An jeder Stelle etwas dazwischen --- */

static char *big[2];                    /* zwei Fassungen eines längeren Texts */
#define BIG 200000

static void prepare(void)
{
    own_clear();
    server_clear();
    CHECK(fs_make_folder("s") == FS_OK && fs_make_folder("s/u") == FS_OK);
    own_file("s/a", big[0]);
    own_file("s/b", big[0]);
    own_file("s/u/c", big[0]);
    server_folder("/web/s");
    server_file("/web/s/b", big[1]);
    server_folder("/web/t");
    server_file("/web/t/d", big[1]);
    server_folder("/web/t/v");
    server_file("/web/t/v/e", big[1]);
    CHECK(fs_make_folder("t") == FS_OK);
    own_file("t/d", big[0]);
}

/* Jede Datei ist entweder ganz die alte, ganz die neue oder gar nicht da. */
static bool whole(bool server, const char *path, bool may_miss)
{
    if (server ? !raw_node(path) : !fs_find(path))
        return may_miss;
    return server ? server_is(path, big[0]) || server_is(path, big[1])
                  : own_is(path, big[0]) || own_is(path, big[1]);
}
static void all_whole(void)
{
    CHECK(whole(true, "/web/s/a", true) && whole(true, "/web/s/b", false) && whole(true, "/web/s/u/c", true));
    CHECK(whole(false, "t/d", false) && whole(false, "t/v/e", true));
    CHECK(own_is("s/a", big[0]) && server_is("/web/t/d", big[1]) && server_is("/web/t/v/e", big[1]));
}

static void test_interruptions(void)
{
    for (int i = 0; i < 2; i++) {
        big[i] = malloc(BIG + 1);
        for (int k = 0; k < BIG; k++)
            big[i][k] = (char)('a' + (k * (i + 1) / 100 + i) % 26);
        big[i][BIG] = '\0';
    }
    tree_t t;

    for (int upload = 0; upload < 2; upload++) {
        const char *name = upload ? "s\n" : "t\n";
        /* Abbrechen: So oft wird nachgefragt, und jedes Mal kann es ein Nein sein. */
        prepare();
        sftp_t *s = link_up();
        watches = requests = 0;
        srand(1);                       /* der Server liefert immer dieselben Stücke */
        CHECK(run(s, upload, name, "", "/web", NULL, REPLACE, &t) == 1 && t.done == t.files);
        const long steps = watches, all = requests;
        CHECK(steps > 20 && all > 20);
        int finished = 0;
        for (long k = 0; k < steps; k++) {
            prepare();
            watches_left = k;
            int result = run(s, upload, name, "", "/web", NULL, REPLACE, &t);
            watches_left = -1;
            CHECK(sftp_alive(s) && (result <= 0 || t.done == t.files));
            CHECK(result != 0 || strncmp(note, "Abgebrochen - ", 14) == 0);
            CHECK(result != -1 || strcmp(refusal, "Abgebrochen") == 0);
            finished += result == 1;
            all_whole();
        }
        CHECK(finished < steps / 2);
        sftp_close(s);

        /* Die Verbindung geht verloren: Halb kann dann nur sein, was gerade unterwegs war. */
        for (long k = 0; k < all; k++) {
            prepare();
            requests_left = k;
            s = link_up();
            requests_left = k;
            srand(1);
            int result = run(s, upload, name, "", "/web", NULL, REPLACE, &t);
            CHECK(result <= 0 && !sftp_alive(s));
            CHECK(strstr(result ? refusal : note, "Verbindung verloren"));
            requests_left = -1;
            CHECK(whole(false, "t/d", false) && whole(false, "t/v/e", true));
            CHECK(whole(true, "/web/s/a", true) + whole(true, "/web/s/b", true) +
                  whole(true, "/web/s/u/c", true) >= 2);
            sftp_close(s);
        }

        /* Der Speicher geht aus. */
        for (int k = 0; k < 120; k++) {
            prepare();
            s = link_up();
            const int before = blocks;
            memory_left = k;
            run(s, upload, name, "", "/web", NULL, REPLACE, &t);
            memory_left = -1;
            all_whole();
            const int after = blocks;
            CHECK(upload ? after - before <= 1 : after - before <= 4);  /* Antwortpuffer, Dateien */
            sftp_close(s);
        }
    }

    /* Der Server ist voll: Was neu war, verschwindet wieder; der Rest wird versucht. */
    sftp_t *s = link_up();
    for (long room = 0; room < 3 * BIG; room += 17000) {
        prepare();
        remove_node(raw_node("/web/s/b"));
        quota = room;
        int result = run(s, true, "s\n", NULL, "/web", NULL, REPLACE, &t);
        quota = -1;
        CHECK(result == 0 && sftp_alive(s) && t.done + t.failed == 3 && t.done <= room / BIG);
        CHECK(whole(true, "/web/s/a", true) && whole(true, "/web/s/b", true) && whole(true, "/web/s/u/c", true));
    }
    sftp_close(s);
    free(big[0]);
    free(big[1]);
}

/* --- Löschen --- */

static char meaning[500];
static void (*meanwhile)(void);         /* passiert auf dem Server nach der Rückfrage */

/* names wie bei tree_plan_delete(). 1: alles weg, 0: nicht alles, -1: ging gar nicht (refusal) */
static int delete_all(sftp_t *s, const char *names, const char *there, tree_t *seen)
{
    tree_t t;
    int result = -1;
    *note = *refusal = *question = *meaning = '\0';
    if (tree_plan_delete(&t, s, names, there, watch, NULL, refusal, sizeof(refusal))) {
        tree_delete_question(&t, question, sizeof(question), meaning, sizeof(meaning));
        if (meanwhile)
            meanwhile();
        tree_delete(&t, s, watch, NULL);
        result = tree_delete_result(&t, note, sizeof(note));
        CHECK(*note && *question && *meaning && strlen(note) < sizeof(note));
        CHECK(t.done + t.failed == t.count || t.cancelled || t.stopped);
    } else {
        CHECK(*refusal);
    }
    if (seen)
        *seen = t;
    tree_free(&t);
    if (sftp_alive(s)) {
        CHECK(out_at == out_len && in_len == 0);
        for (int i = 0; i < 16; i++)
            CHECK(!handles[i].open);
    }
    return result;
}
static int delete(sftp_t *s, const char *path, tree_t *seen)
{
    char there[1200], name[300];
    const char *slash = strrchr(path, '/');
    snprintf(there, sizeof(there), "%.*s", slash == path ? 1 : (int)(slash - path), path);
    snprintf(name, sizeof(name), "%s/", slash + 1);
    return delete_all(s, name, there, seen);
}

/* Alles auf dem Server, was nicht in diesem Ordner liegt und nicht er selbst ist */
static unsigned long outside(const char *folder)
{
    const size_t len = strlen(folder);
    unsigned long sum = 0;
    for (int i = 0; i < NODES; i++) {
        const node_t *n = &nodes[i];
        if (!n->used || (strncmp(n->path, folder, len) == 0 && (!n->path[len] || n->path[len] == '/')))
            continue;
        unsigned long h = 5381;
        for (const char *p = n->path; *p; p++)
            h = h * 33 + (unsigned char)*p;
        for (size_t k = 0; k < n->size; k++)
            h = h * 33 + (unsigned char)n->data[k];
        sum += h;
    }
    return sum;
}
static int inside(const char *folder)   /* so viel liegt noch darin */
{
    int n = 0;
    for (int i = 0; i < NODES; i++)
        n += nodes[i].used && strncmp(nodes[i].path, folder, strlen(folder)) == 0 &&
             nodes[i].path[strlen(folder)] == '/';
    return n;
}

/* Alles, was in einem Ordner liegen kann, auch Wege hinaus */
static void crowded_folder(void)
{
    website();
    server_folder("/web/weg");
    server_file("/web/weg/.htaccess", "Deny");
    server_file("/web/weg/a:b", "1");
    server_file("/web/weg/a\\b", "1");
    server_file("/web/weg/._a", "1");
    server_folder("/web/weg/tief");
    server_folder("/web/weg/tief/er");
    server_file("/web/weg/tief/er/index.html", "nicht das andere");
    server_link("/web/weg/tief/kreis", "/web/weg");
    server_link("/web/weg/hinaus", "/web/seite");
    server_link("/web/weg/hoch", "/");
    server_link("/web/weg/datei", "/web/einzeln.txt");
    server_link("/web/weg/kaputt", "/nirgends");
    put_node("/web/weg/leitung", false, NULL, 0)->special = true;
    server_file("/web/wegweiser.txt", "heißt nur ähnlich");
}

static void lock_deep(void) { raw_node("/web/weg/tief/er")->locked = true; }
static void lock_top(void) { raw_node("/web/weg")->locked = true; }
static void newcomer(void) { server_file("/web/weg/tief/neu.txt", "gerade gekommen"); }

static void test_delete(void)
{
    tree_t t;
    own_clear();
    own_file("eigene.txt", "bleibt");
    crowded_folder();
    sftp_t *s = link_up();
    unsigned long rest = outside("/web/weg");

    CHECK(delete(s, "/web/weg", &t) == 1);
    SAYS(question, "Ordner weg auf dem Server löschen?");
    SAYS(meaning, "11 Dateien und 2 Ordner darin sind damit endgültig weg (23 Bytes).");
    SAYS(note, "weg auf dem Server gelöscht, darin 11 Dateien und 2 Ordner");
    CHECK(t.count == 14 && t.done == 14 && !t.failed && !t.left_out);
    CHECK(!raw_node("/web/weg") && inside("/web/weg") == 0 && outside("/web/weg") == rest);

    /* Eine Verknüpfung mit einem vollen Ordner: Nur sie verschwindet. */
    server_link("/web/zeiger", "/web/seite");
    rest = outside("/web/zeiger");
    CHECK(delete(s, "/web/zeiger", &t) == 1 && t.count == 1);
    SAYS(question, "Verknüpfung zeiger auf dem Server löschen?");
    SAYS(meaning, "Worauf sie zeigt, bleibt erhalten.");
    SAYS(note, "zeiger auf dem Server gelöscht");
    CHECK(!raw_node("/web/zeiger") && outside("/web/zeiger") == rest);

    /* Eine Datei, ein leerer Ordner, einer mit genau einer Datei, einer mit genau einem Ordner */
    CHECK(delete(s, "/web/einzeln.txt", NULL) == 1);
    SAYS(question, "Datei einzeln.txt auf dem Server löschen?");
    SAYS(meaning, "Das lässt sich nicht rückgängig machen.");
    CHECK(delete(s, "/web/seite/leer", NULL) == 1);
    SAYS(meaning, "Er ist leer.");
    SAYS(note, "leer auf dem Server gelöscht");
    CHECK(delete(s, "/web/seite/bilder/alt", NULL) == 1);
    SAYS(meaning, "1 Datei darin ist damit endgültig weg (2 Bytes).");
    SAYS(note, "alt auf dem Server gelöscht, darin 1 Datei");
    server_folder("/web/a");
    server_folder("/web/a/b");
    CHECK(delete(s, "/web/a", NULL) == 1 && !raw_node("/web/a") && server_is("/web/seite/bilder/a.png", "AAAA"));
    SAYS(meaning, "1 Ordner darin ist damit endgültig weg (0 Bytes).");
    CHECK(delete(s, "/web/gibtsnicht", NULL) == -1);
    SAYS(refusal, "gibtsnicht: Gibt es auf dem Server nicht");

    /* Mehreres auf einmal; was es nicht mehr gibt, hält den Rest nicht auf. */
    crowded_folder();
    server_file("/web/zwei\nzeilen", "x");
    server_file("/web/zwei", "bleibt");
    server_file("/web/zeilen", "bleibt");
    server_link("/web/zeiger", "/web/seite");
    CHECK(delete_all(s, "weg/zwei\nzeilen/zeiger/", "/web", &t) == 1 && t.roots == 3 && t.count == 16);
    SAYS(question, "weg und 2 weitere Einträge auf dem Server löschen?");
    SAYS(meaning, "Endgültig weg: 13 Dateien und 3 Ordner."
                  " Die Ziele von Verknüpfungen bleiben.");
    SAYS(note, "3 Einträge auf dem Server gelöscht, zusammen 13 Dateien und 3 Ordner");
    CHECK(!raw_node("/web/weg") && !raw_node("/web/zwei\nzeilen") && !raw_node("/web/zeiger"));
    CHECK(server_is("/web/zwei", "bleibt") && server_is("/web/zeilen", "bleibt") &&
          server_is("/web/seite/index.html", "<h1>Start</h1>"));
    CHECK(delete_all(s, "zwei/fehlt/zeilen/", "/web", &t) == 1 && t.roots == 2 && t.left_out == 1);
    SAYS(question, "zwei und 1 weiteren Eintrag auf dem Server löschen?");
    CHECK(strstr(meaning, "Damit sind 2 Dateien endgültig weg (12 Bytes). Nicht ganz zu sehen - fehlt: "));
    rest = outside("/nichts");
    CHECK(delete_all(s, "", "/web", NULL) == -1 && delete_all(s, "../", "/web/seite", NULL) == -1 &&
          delete_all(s, "./", "/web/seite", NULL) == -1 && delete_all(s, "///", "/web/seite", NULL) == -1);
    CHECK(outside("/nichts") == rest);

    /* Verboten: Der Rest geht weg, die Ordner darüber bleiben stehen. */
    crowded_folder();
    raw_node("/web/weg/tief/er")->locked = true;
    rest = outside("/web/weg");
    CHECK(delete(s, "/web/weg", &t) == 0 && t.left_out == 1 && t.done == 10 && t.failed == 3);
    CHECK(strstr(meaning, "10 Dateien und 2 Ordner darin sind damit endgültig weg (7 Bytes). "
                          "Nicht ganz zu sehen - er: ") == meaning);
    CHECK(strstr(note, "10 von 13 gelöscht, 3 nicht - er: ") == note);
    CHECK(server_is("/web/weg/tief/er/index.html", "nicht das andere") && inside("/web/weg") == 3);
    CHECK(outside("/web/weg") == rest);
    raw_node("/web/weg")->locked = true;
    CHECK(delete(s, "/web/weg", &t) == 0 && t.count == 1);
    CHECK(strstr(meaning, "Was darin ist, ließ sich nicht nachsehen - weg: ") == meaning);
    CHECK(strstr(note, "weg: ") == note && inside("/web/weg") == 3);

    /* Zwischen Frage und Antwort ändert sich etwas. */
    static const struct { void (*what)(void); int left; const char *why; } changes[] = {
        { lock_deep, 3, "10 von 14 gelöscht, 4 nicht - index.html: " },
        { newcomer, 2, "12 von 14 gelöscht, 2 nicht - tief: " },
        { lock_top, 10, "3 von 14 gelöscht, 11 nicht - " },
    };
    for (int i = 0; i < 3; i++) {
        crowded_folder();
        rest = outside("/web/weg");
        meanwhile = changes[i].what;
        CHECK(delete(s, "/web/weg", NULL) == 0);
        meanwhile = NULL;
        CHECK(strstr(note, changes[i].why) == note);
        CHECK(inside("/web/weg") == changes[i].left && outside("/web/weg") == rest);
    }
    CHECK(own_is("eigene.txt", "bleibt") && fs_free_entries() == FS_MAX_FILES - 1);
    sftp_close(s);
}

/* Abbruch, Verbindungsverlust und Speichermangel an jeder Stelle */
static void test_delete_interrupted(void)
{
    tree_t t;
    crowded_folder();
    const unsigned long rest = outside("/web/weg");
    const int everything = inside("/web/weg");
    sftp_t *s = link_up();
    watches = requests = 0;
    CHECK(delete(s, "/web/weg", &t) == 1);
    const long steps = watches, all = requests;
    CHECK(steps > 15 && all > 25 && everything == 13);

    for (long k = 0; k < steps; k++) {
        crowded_folder();
        watches_left = k;
        int result = delete(s, "/web/weg", &t);
        watches_left = -1;
        CHECK(result <= 0 && t.cancelled && outside("/web/weg") == rest && raw_node("/web/weg"));
        SAYS(result ? refusal : "", result ? "Abgebrochen" : "");
        CHECK(result ? inside("/web/weg") == everything
                     : strncmp(note, "Abgebrochen - ", 14) == 0 && inside("/web/weg") == everything - t.done);
    }
    sftp_close(s);
    for (long k = 0; k < all; k++) {
        crowded_folder();
        s = link_up();
        requests_left = k;
        int result = delete(s, "/web/weg", &t);
        requests_left = -1;
        CHECK(result <= 0 && !sftp_alive(s) && strstr(result ? refusal : note, "Verbindung verloren"));
        CHECK(outside("/web/weg") == rest && raw_node("/web/weg"));
        CHECK(inside("/web/weg") == everything - (result ? 0 : t.done));
        sftp_close(s);
    }
    int refused = 0;
    for (int k = 0; k < 80; k++) {
        crowded_folder();
        s = link_up();
        memory_left = k;
        int result = delete(s, "/web/weg", &t);
        memory_left = -1;
        CHECK(outside("/web/weg") == rest);
        CHECK(result == 1 ? !raw_node("/web/weg") : raw_node("/web/weg") != NULL);
        CHECK(result != -1 || inside("/web/weg") == everything);
        refused += result == -1;
        sftp_close(s);
    }
    CHECK(refused > 10 && refused < 80);
}

/* Zufällige Bäume: herunterladen, woanders hochladen, vergleichen, dort wieder löschen */
static void test_random(void)
{
    for (int round = 0; round < 300; round++) {
        srand((unsigned)round);
        own_clear();
        server_clear();
        server_folder("/web/x");
        int count = rand() % 40;
        for (int i = 0; i < count; i++) {
            char path[1300];
            const node_t *folder;
            do
                folder = &nodes[rand() % (i + 4)];
            while (!folder->used || !folder->folder || strncmp(folder->path, "/web/x", 6) ||
                   strlen(folder->path) > 200);
            sprintf(path, "%s/%c%d ä", folder->path, 'a' + rand() % 26, i);
            if (rand() % 3 == 0) {
                server_folder(path);
            } else {
                size_t size = rand() % 4 ? (size_t)rand() % 300 : (size_t)rand() % 100000;
                char *data = malloc(size + 1);
                for (size_t k = 0; k < size; k++)
                    data[k] = (char)rand();
                put_node(path, false, data, size);
                free(data);
            }
        }
        sftp_t *s = link_up();
        CHECK(run(s, false, "x\n", "", "/web", NULL, KEEP, NULL) == 1);
        CHECK(run(s, true, "x\n", NULL, "/", NULL, KEEP, NULL) == 1);
        CHECK(fs_free_entries() == FS_MAX_FILES - 1 - count);
        for (int i = 0; i < NODES; i++) {
            if (nodes[i].used && strncmp(nodes[i].path, "/web/x", 6) == 0) {
                const node_t *twin = raw_node(nodes[i].path + 4);
                CHECK(twin && twin->folder == nodes[i].folder && twin->size == nodes[i].size &&
                      memcmp(twin->data, nodes[i].data, twin->size) == 0);
            }
        }
        const unsigned long rest = outside("/x");
        CHECK(delete(s, "/x", NULL) == 1 && !raw_node("/x") && inside("/x") == 0 && outside("/x") == rest);
        sftp_close(s);
    }
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    test_download();
    test_odd_names();
    test_upload();
    test_limits();
    test_interruptions();
    test_delete();
    test_delete_interrupted();
    test_random();
    own_clear();
    server_clear();
    for (int i = 0; i < NODES; i++)
        remove_node(&nodes[i]);
    free(out);
    CHECK(blocks == 0);
    printf("Ganze Ordner über SFTP: %d Prüfungen, %d Fehler\n", checks, failures);
    return failures != 0;
}
