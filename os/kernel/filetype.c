#include "filetype.h"
#include "string.h"

#define TEXT(extension, label) { extension, label, ICON_TEXT, "editor" }
#define PICTURE(extension)     { extension, "Bild", ICON_PICTURE, "bilder" }

static const file_type_t types[] = {
    PICTURE("png"), PICTURE("jpg"), PICTURE("jpeg"), PICTURE("gif"),
    TEXT("txt", "Text"), TEXT("md", "Text"), TEXT("log", "Protokoll"), TEXT("csv", "Tabelle"),
    TEXT("html", "Webseite"), TEXT("htm", "Webseite"), TEXT("php", "Webseite"),
    TEXT("css", "Stylesheet"), TEXT("js", "Skript"), TEXT("py", "Skript"), TEXT("sh", "Skript"),
    TEXT("json", "Daten"), TEXT("xml", "Daten"), TEXT("svg", "Daten"),
    TEXT("ini", "Einstellungen"), TEXT("conf", "Einstellungen"), TEXT("yml", "Einstellungen"),
    TEXT("htaccess", "Einstellungen"), TEXT("pub", "Schlüssel"), TEXT("pem", "Schlüssel"),
    TEXT("ppk", "Schlüssel"),
    TEXT("c", "Quelltext"), TEXT("h", "Quelltext"), TEXT("sql", "Quelltext"),
    { "pdf", "PDF", ICON_FILE, NULL }, { "zip", "Archiv", ICON_FILE, NULL },
};
static const file_type_t unknown = { "", "Datei", ICON_FILE, NULL };
/* ".htaccess", ".gitignore", ".env": Der Punkt am Anfang ist kein Anfang einer Endung. */
static const file_type_t dot_file = TEXT("", "Einstellungen");
const file_type_t file_type_folder = { "", "Ordner", ICON_FOLDER, NULL };

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

const file_type_t *file_type(const char *name)
{
    const char *extension = NULL;
    for (const char *p = name; *p; p++) {
        if (*p == '.' && p != name)
            extension = p + 1;
    }
    for (unsigned i = 0; extension && i < sizeof(types) / sizeof(types[0]); i++) {
        const char *a = extension, *b = types[i].extension;
        while (*a && lower(*a) == *b) {
            a++;
            b++;
        }
        if (!*a && !*b)
            return &types[i];
    }
    return name[0] == '.' && !extension ? &dot_file : &unknown;
}

bool file_is_picture(const char *name)
{
    return file_type(name)->icon == ICON_PICTURE;
}

static bool digit(char c)
{
    return c >= '0' && c <= '9';
}

int file_name_compare(const char *a, const char *b)
{
    while (*a && *b) {
        if (digit(*a) && digit(*b)) {
            /* "bild-9" vor "bild-10": erst die Länge der Zahl, dann ihre Ziffern */
            while (*a == '0' && digit(a[1]))
                a++;
            while (*b == '0' && digit(b[1]))
                b++;
            int n = 0, m = 0;
            while (digit(a[n]))
                n++;
            while (digit(b[m]))
                m++;
            if (n != m)
                return n - m;
            for (; n > 0; n--, a++, b++) {
                if (*a != *b)
                    return *a - *b;
            }
            continue;
        }
        char x = lower(*a++), y = lower(*b++);
        if (x != y)
            return (unsigned char)x - (unsigned char)y;
    }
    return (unsigned char)*a - (unsigned char)*b;
}
