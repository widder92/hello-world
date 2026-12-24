/*
 * Mehrere Dateien und ganze Ordner auf einmal mit einem Server austauschen
 * (über eine Verbindung aus sftp.h). Das geht in zwei Schritten: tree_plan()
 * sieht nach, was dazugehört, was sich nicht übertragen lässt und was es am
 * Ziel schon gibt; tree_run() überträgt es. Dazwischen ist Zeit für eine
 * Rückfrage.
 *
 * Gibt es einen Ordner am Ziel schon, kommt der Inhalt dazu; gelöscht wird
 * dort nichts. Das macht nur tree_delete(), siehe unten.
 */
#pragma once

#include "sftp.h"

typedef struct {
    char *here;                         /* der Pfad bei den eigenen Dateien (beim Löschen NULL) ... */
    char *there;                        /* ... und der auf dem Server */
    uint64_t size;
    int parent;                         /* der Ordner in dieser Liste, -1: keiner */
    bool folder;
    bool exists;                        /* gibt es am Ziel schon */
    bool failed;
} tree_item_t;

typedef struct {
    bool upload;                        /* sonst: vom Server holen ... */
    bool deleting;                      /* ... oder dort löschen */
    int roots;                          /* so viel war beim Löschen ausgewählt ... */
    bool link;                          /* ... darunter eine Verknüpfung */
    tree_item_t *items;                 /* Ordner stehen vor ihrem Inhalt */
    int count, capacity;
    int fresh;                          /* so viele davon gibt es am Ziel noch nicht */
    bool crowded;                       /* für so viele ist hier kein Platz */

    int files;                          /* Dateien, und wie groß sie zusammen sind */
    uint64_t bytes;
    int existing;                       /* Dateien, die es am Ziel schon gibt */
    int left_out;                       /* was sich nicht übertragen lässt ... */
    char left_out_why[400];             /* ... und warum: "Name: Grund; Name: Grund" */

    /* Wie weit es ist */
    const tree_item_t *now;             /* was gerade an der Reihe ist, NULL: noch nichts */
    int done, kept;                     /* Dateien: übertragen, vorhanden gelassen */
    int failed;                         /* Dateien und Ordner, mit denen es nicht ging */
    uint64_t bytes_done;                /* samt dem, was schon von der jetzigen da ist */
    char failed_why[400];
    bool cancelled;                     /* auf Wunsch abgebrochen */
    bool stopped;                       /* wegen eines Fehlers, nach dem nichts mehr geht */
    bool unsaved;                       /* etwas liegt nur im Arbeitsspeicher, kein Datenträger */
} tree_t;

/* Wird ständig aufgerufen, solange etwas geschieht; false: abbrechen. */
typedef bool (*tree_watch_t)(void *ctx, const tree_t *t);

/*
 * Stellt zusammen, was zu übertragen ist. names nennt es, hinter jedem ein
 * '\n': beim Hochladen ganze Pfade eigener Dateien und Ordner, sonst Namen im
 * Ordner there des Servers. Ziel ist der Ordner there bzw. der eigene here (beim
 * Hochladen ohne Bedeutung). as: am Ziel soll es so heißen, NULL: wie bisher.
 *
 * false: Es geht nicht, in error steht, warum. tree_free() braucht es so oder so.
 */
bool tree_plan(tree_t *t, sftp_t *s, bool upload, const char *names, const char *here,
               const char *there, const char *as, tree_watch_t watch, void *ctx,
               char *error, size_t error_size);

/*
 * Überträgt alles; replace: auch, was es am Ziel schon gibt. Geht mit einer
 * Datei etwas schief, kommen die übrigen trotzdem an die Reihe. Beim Abbrechen
 * bleibt nichts Halbes liegen: Eine Datei, die gerade eine andere ersetzt, wird
 * noch fertig hochgeladen. now zeigt nur auf das, was wirklich übertragen wird.
 */
void tree_run(tree_t *t, sftp_t *s, bool replace, tree_watch_t watch, void *ctx);
void tree_free(tree_t *t);

/* "3 von 12 Dateien gibt es auf dem Server schon, etwa index.html." */
void tree_conflicts(const tree_t *t, char *out, size_t size);
/* Was daraus geworden ist; false: Nicht alles kam an. */
bool tree_result(const tree_t *t, char *out, size_t size);

/*
 * Löscht etwas auf dem Server, einen Ordner mit allem darin. Auch hier erst
 * nachsehen, dann fragen, dann handeln: Gelöscht wird nur, was
 * tree_plan_delete() gefunden hat. Kam in einem Ordner inzwischen etwas dazu,
 * bleibt er stehen. Einer Verknüpfung wird nie gefolgt - sie selbst
 * verschwindet, ihr Ziel bleibt.
 *
 * names nennt, was im Ordner there weg soll, hinter jedem Namen ein '/': Auf
 * dem Server darf ein Name jedes andere Zeichen enthalten, auch '\n'. files
 * zählt wieder nur die Dateien; done und failed zählen hier alles.
 */
bool tree_plan_delete(tree_t *t, sftp_t *s, const char *names, const char *there,
                      tree_watch_t watch, void *ctx, char *error, size_t error_size);
/* "Ordner alt auf dem Server löschen?" und was das bedeutet */
void tree_delete_question(const tree_t *t, char *what, size_t what_size, char *meaning,
                          size_t meaning_size);
void tree_delete(tree_t *t, sftp_t *s, tree_watch_t watch, void *ctx);
bool tree_delete_result(const tree_t *t, char *out, size_t size);
