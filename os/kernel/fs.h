/*
 * Eigene Dateien und Ordner. Die Liste davon liegt im Arbeitsspeicher; steckt
 * der USB-Stick, von dem HelloOS gestartet wurde, wird jede Änderung dort im
 * Ordner DATEIEN gesichert und beim nächsten Start wieder geladen (siehe
 * storage.h). Der Inhalt kleiner Dateien steht ebenfalls im Arbeitsspeicher,
 * der von großen wird erst beim Öffnen vom Datenträger gelesen.
 *
 * Wo etwas liegt, sagt ein Pfad: "Urlaub/Bilder/strand.jpg", mit "/" zwischen
 * den Teilen und ohne eines am Anfang; "" steht für die oberste Ebene. Einen
 * aktuellen Ordner kennt nur das Programm, das einen anzeigt.
 *
 * Daneben gibt es den Papierkorb: Was dort liegt, sieht kein Programm mehr -
 * es lässt sich aber zurückholen, auch nach einem Neustart (Ordner PAPIERKORB).
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FS_MAX_FILES  1024              /* Dateien und Ordner zusammen, mit Papierkorb */
#define FS_NAME_MAX   128               /* ein Name, mit Nullbyte */
#define FS_PATH_MAX   256               /* ein ganzer Pfad, mit Nullbyte */
#define FS_FILE_MAX   (32u * 1024 * 1024)
#define FS_KEEP_MAX   (1024u * 1024)    /* größere bleiben nur auf dem Datenträger ... */
#define FS_KEEP_TOTAL (32u * 1024 * 1024) /* ... und beim Start alles über diese Summe */

typedef struct {
    bool used;
    bool folder;
    bool saved;                         /* liegt in dieser Fassung auf dem Stick */
    bool stored;                        /* liegt dort überhaupt, notfalls in einer älteren */
    bool builtin;                       /* mitgelieferter Text, wird nicht gesichert */
    bool trashed;                       /* liegt im Papierkorb */
    uint16_t unseen;                    /* Ordner: so viel darin kann HelloOS nicht zeigen */
    char path[FS_PATH_MAX];
    char *origin;                       /* im Papierkorb: der Pfad, von dem es kam, oder NULL */
    char *data;                         /* Inhalt - NULL, wenn er nur auf dem Datenträger liegt */
    size_t size;
} file_t;

enum {
    FS_OK = 0,
    FS_ERR_NAME = -1,                   /* ungültiger Dateiname */
    FS_ERR_FULL = -2,                   /* keine freien Einträge */
    FS_ERR_MEMORY = -3,
    FS_ERR_NOT_FOUND = -4,
    FS_ERR_SIZE = -5,                   /* Datei zu groß */
    FS_ERR_EXISTS = -6,                 /* den Namen gibt es schon */
    FS_ERR_STORAGE = -7,                /* der Datenträger nimmt es nicht an */
    FS_ERR_NO_FOLDER = -8,              /* den Ordner, in dem es liegen soll, gibt es nicht */
    FS_ERR_IS_FOLDER = -9,              /* das ist ein Ordner und keine Datei */
    FS_ERR_NOT_EMPTY = -10,             /* im Ordner ist noch etwas */
    FS_ERR_INSIDE = -11,                /* ein Ordner passt nicht in sich selbst */
    FS_ERR_READ = -12,                  /* der Datenträger liefert den Inhalt nicht */
    FS_ERR_UNSEEN = -13,                /* darin liegt etwas, das HelloOS nicht zeigen kann */
    FS_ERR_LONG = -14,                  /* der ganze Pfad würde zu lang */
};

void fs_init(void);

/* --- Pfade --------------------------------------------------------------------------- */

/* Der letzte Teil: "strand.jpg" */
const char *fs_base_name(const char *path);
/* Der Ordner, in dem es liegt (out fasst FS_PATH_MAX Bytes); auf der obersten Ebene "". */
void fs_parent(const char *path, char *out);
/* Ordner und Name zusammen; false, wenn es zu lang wird. */
bool fs_join(const char *folder, const char *name, char *out);
/*
 * Folgt einer Angabe des Benutzers von einem Ordner aus: "strand.jpg",
 * "Bilder/strand.jpg", "..", "/Urlaub". out bekommt den ganzen Pfad; false,
 * wenn er zu lang wird. Ob es ihn gibt, wird nicht geprüft.
 */
bool fs_resolve(const char *folder, const char *text, char *out);
/* Liegt der Eintrag direkt in diesem Ordner? Dann sein Name, sonst NULL. */
const char *fs_child(const file_t *f, const char *folder);
/* Liegt er irgendwo darin, auch in Unterordnern? */
bool fs_inside(const char *path, const char *folder);
/*
 * Mehrere Pfade in einem Text, hinter jedem ein '\n' - so reisen sie durch die
 * Zwischenablage und von einem Fenster ins andere. fs_next_path() holt den
 * nächsten nach out (FS_PATH_MAX Bytes); false: Es kommt keiner mehr.
 */
bool fs_next_path(const char **paths, char *out);
int fs_count_paths(const char *paths);

/* --- Dateien und Ordner ---------------------------------------------------------------- */

/*
 * Groß- und Kleinschreibung spielt bei Namen keine Rolle (wie auf dem Stick);
 * wie etwas wirklich geschrieben ist, steht im gefundenen Eintrag.
 */
const file_t *fs_find(const char *path);
bool fs_is_folder(const char *path);

/* Schreibt (oder hängt an) und legt die Datei bei Bedarf an; ihr Ordner muss da sein. */
int fs_write(const char *path, const char *data, size_t len, bool append);
int fs_make_folder(const char *path);
/* Löscht endgültig: eine Datei oder einen leeren Ordner. */
int fs_remove(const char *path);
/* Ebenso, aber einen Ordner auch mit allem, was darin ist. */
int fs_remove_all(const char *path);

/* Liefert eine eigene Kopie des Inhalts (kfree), mit Nullbyte dahinter. */
int fs_read(const char *path, char **data, size_t *size);

/* Für Auflistungen: Eintrag index oder NULL, wenn er unbenutzt ist. */
const file_t *fs_entry(int index);

/*
 * Gibt einer Datei oder einem Ordner einen neuen Pfad - ein anderer Name, ein
 * anderer Ordner oder beides. Vorhandenes wird nie überschrieben.
 */
int fs_move(const char *from, const char *to);
/* Kopiert eine Datei oder einen Ordner samt Inhalt; to darf es noch nicht geben. */
int fs_copy(const char *from, const char *to);

/*
 * Bildet aus einem gewünschten Pfad einen, den es noch nicht gibt: "notiz.txt",
 * sonst "notiz-2.txt", "notiz-3.txt" ... out fasst FS_PATH_MAX Bytes. Bei
 * Ordnern zählt ein Punkt im Namen nicht als Anfang der Endung.
 */
bool fs_unique_path(const char *wanted, bool folder, char *out);

/* Darf eine Datei oder ein Ordner so heißen? */
bool fs_valid_name(const char *name);
/*
 * Legt macOS so etwas ungefragt in jeden Ordner, den es anfasst (".DS_Store",
 * "._name")? HelloOS zeigt es nicht; mit seinem Ordner verschwindet es.
 */
bool fs_is_litter(const char *name);
/* So viele Dateien und Ordner können noch dazukommen. */
int fs_free_entries(void);

/* So viele Dateien und Ordner ganz oben in diesem Ordner kann HelloOS nicht zeigen. */
int fs_unseen(const char *folder, bool trashed);

/* Zählt bei jeder Änderung weiter - wer Dateien anzeigt, merkt so, dass er neu lesen muss. */
uint32_t fs_generation(void);

/* --- Papierkorb --------------------------------------------------------------------- */

/* Legt etwas in den Papierkorb (dort heißt es notfalls "name-2.txt"). */
int fs_trash(const char *path);
/*
 * Holt es dorthin zurück, wo es lag; gibt es den Ordner nicht mehr, entsteht
 * er neu. out (FS_PATH_MAX Bytes oder NULL) erfährt, wo es jetzt liegt.
 */
int fs_restore(const char *trash_name, char *out);
/* Löscht etwas im Papierkorb endgültig, Ordner samt Inhalt. */
int fs_purge(const char *trash_name);
/* Löscht alles im Papierkorb; liefert, wie viel das war - und in left, was sich nicht löschen ließ. */
int fs_empty_trash(int *left);
/* Wie fs_entry(), aber für das, was einzeln im Papierkorb liegt (nicht der Inhalt von Ordnern). */
const file_t *fs_trash_entry(int index);
/* Der Pfad, von dem Eintrag index in den Papierkorb kam (out: FS_PATH_MAX Bytes, notfalls ""). */
void fs_trash_origin(int index, char *out);

/* Text zu einem Fehlercode - für Meldungen an den Benutzer. */
const char *fs_error_text(int error);

/* --- Für storage.c ---------------------------------------------------------------- */

/*
 * Übernimmt, was auf dem Stick gefunden wurde; Ordner kommen vor ihrem Inhalt.
 * data (size + 1 Bytes, oder NULL) gehört danach der Dateiverwaltung. Mit dem
 * Pfad "" meldet storage.c, wie viel auf der obersten Ebene ungesehen blieb.
 */
int fs_adopt(const char *path, bool trashed, bool folder, char *data, size_t size, int unseen);
/* Der Stick ist da: bisher nur im Arbeitsspeicher Liegendes sichern. */
void fs_storage_ready(void);
