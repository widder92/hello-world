/*
 * Jede Sprache hat eine Funktion, die das nächste Stück einer Zeile bestimmt.
 * Kommentare und Zeichenketten sind Zustände (mode): Ihr Anfang ist ein Stück,
 * der Rest das nächste. So dürfen sie über Zeilen reichen und lassen sich von
 * eingestreutem PHP unterbrechen. Vorausgeschaut wird nur bis zum Zeilenende
 * und nur begrenzt weit - sonst würden sehr lange Zeilen zäh.
 */
#include "highlight.h"
#include "string.h"

typedef highlight_part_t part_t;

#define AHEAD 1000                      /* so weit wird höchstens vorausgeschaut */

enum {                                  /* mode */
    IN_CODE, IN_COMMENT, IN_LINE_COMMENT, IN_STRING, IN_HEREDOC, IN_TAG, IN_CDATA, IN_URL,
    IN_FENCE,
};
enum {                                  /* before */
    B_START,                            /* Anfang; in CSS: Selektor oder Eigenschaft */
    B_BLANK, B_OPERATOR, B_VALUE,
    B_DOT,                              /* gleich kommt der Name eines Mitglieds */
    B_NAMES,                            /* gleich kommt ein Name, der hier festgelegt wird */
    B_INCLUDE, B_EQUALS, B_LINK,
    B_PROPERTY, B_AT,                   /* CSS: Eigenschaft vor dem ':', hinter @media */
};

/* --- Sprachen --------------------------------------------------------------------------- */

enum {
    F_SLASH = 1, F_HASH = 2, F_DASH = 4, F_BLOCK = 8,   /* Kommentare: // # -- und Blöcke */
    F_MULTILINE = 0x10,                 /* Zeichenketten reichen über Zeilen */
    F_NO_CASE = 0x20,                   /* Schlüsselwörter auch in Großbuchstaben */
    F_DIRECTIVES = 0x40,                /* #include */
    F_BACKTICK = 0x80,                  /* `...` ... */
    F_TEMPLATES = 0x100,                /* ... mit ${ } darin */
    F_TRIPLE = 0x200,
    F_AT = 0x400,                       /* @Override */
    F_VARIABLES = 0x800,                /* $name, auch in "..." */
    F_DOLLAR = 0x1000,                  /* $ ist ein Buchstabe */
    F_KEYS = 0x2000,                    /* "name": ist ein Schlüssel */
    F_REGEX = 0x4000,
    F_RAW = 0x8000,                     /* '\' bedeutet nichts, F_RAW_SINGLE: nur in '...' */
    F_RAW_SINGLE = 0x10000,
    F_PREFIXES = 0x20000,               /* f"..." */
};

typedef struct {
    uint32_t flags;
    const char *const *keywords;        /* nach Bytes sortiert */
    int keyword_count;
    const char *const *types;           /* Typen und feste Werte, ebenso */
    int type_count;
    language_t base;                    /* die Wörter dieser Sprache gelten auch */
} info_t;

static const char *const js_keywords[] = {
    "async", "await", "break", "case", "catch", "class", "const", "continue", "debugger",
    "default", "delete", "do", "else", "export", "extends", "finally", "for", "from",
    "function", "if", "import", "in", "instanceof", "let", "new", "of", "return", "static",
    "switch", "throw", "try", "typeof", "var", "void", "while", "with", "yield",
};
static const char *const js_types[] = {
    "Array", "Boolean", "Date", "Error", "Infinity", "JSON", "Map", "Math", "NaN", "Number",
    "Object", "Promise", "RegExp", "Set", "String", "Symbol", "console", "document", "false",
    "null", "super", "this", "true", "undefined", "window",
};
static const char *const ts_keywords[] = {
    "abstract", "as", "declare", "enum", "implements", "interface", "is", "keyof", "namespace",
    "private", "protected", "public", "readonly", "satisfies", "type",
};
static const char *const ts_types[] = {
    "any", "bigint", "boolean", "never", "number", "object", "string", "symbol", "unknown",
};
static const char *const json_types[] = { "false", "null", "true" };
static const char *const php_keywords[] = {
    "abstract", "and", "as", "break", "callable", "case", "catch", "class", "clone", "const",
    "continue", "declare", "default", "die", "do", "echo", "else", "elseif", "empty",
    "enddeclare", "endfor", "endforeach", "endif", "endswitch", "endwhile", "enum", "exit",
    "extends", "final", "finally", "fn", "for", "foreach", "function", "global", "goto", "if",
    "implements", "include", "include_once", "instanceof", "insteadof", "interface", "isset",
    "list", "match", "namespace", "new", "or", "print", "private", "protected", "public",
    "readonly", "require", "require_once", "return", "static", "switch", "throw", "trait", "try",
    "unset", "use", "var", "while", "xor", "yield",
};
static const char *const php_types[] = {
    "__class__", "__dir__", "__file__", "__function__", "__line__", "__method__",
    "__namespace__", "array", "bool", "false", "float", "int", "iterable", "mixed", "never",
    "null", "object", "parent", "self", "string", "true", "void",
};
static const char *const c_keywords[] = {
    "break", "case", "const", "continue", "default", "do", "else", "enum", "extern", "for",
    "goto", "if", "inline", "register", "restrict", "return", "sizeof", "static", "struct",
    "switch", "typedef", "union", "volatile", "while",
};
static const char *const c_types[] = {
    "NULL", "bool", "char", "double", "false", "float", "int", "long", "short", "signed",
    "true", "unsigned", "void",
};
static const char *const cpp_keywords[] = {
    "catch", "class", "concept", "constexpr", "delete", "explicit", "final", "friend",
    "mutable", "namespace", "new", "noexcept", "operator", "override", "private", "protected",
    "public", "requires", "template", "throw", "try", "typename", "using", "virtual",
};
static const char *const cpp_types[] = { "auto", "nullptr", "std", "this" };
static const char *const java_keywords[] = {
    "abstract", "assert", "break", "case", "catch", "class", "continue", "default", "do",
    "else", "enum", "extends", "final", "finally", "for", "if", "implements", "import",
    "instanceof", "interface", "native", "new", "package", "private", "protected", "public",
    "record", "return", "static", "switch", "synchronized", "throw", "throws", "transient",
    "try", "volatile", "while", "yield",
};
static const char *const java_types[] = {
    "String", "boolean", "byte", "char", "double", "false", "float", "int", "long", "null",
    "short", "super", "this", "true", "var", "void",
};
static const char *const python_keywords[] = {
    "and", "as", "assert", "async", "await", "break", "class", "continue", "def", "del",
    "elif", "else", "except", "finally", "for", "from", "global", "if", "import", "in", "is",
    "lambda", "nonlocal", "not", "or", "pass", "raise", "return", "try", "while", "with",
    "yield",
};
static const char *const python_types[] = {
    "False", "None", "True", "bool", "bytes", "cls", "dict", "float", "int", "list", "object",
    "self", "set", "str", "tuple",
};
static const char *const sql_keywords[] = {
    "add", "after", "all", "alter", "and", "as", "asc", "auto_increment", "begin", "between",
    "by", "cascade", "case", "charset", "collate", "column", "commit", "constraint", "create",
    "cross", "database", "default", "delete", "desc", "distinct", "drop", "else", "end",
    "engine", "exists", "foreign", "from", "full", "grant", "group", "having", "if", "in",
    "index", "inner", "insert", "into", "is", "join", "key", "left", "like", "limit", "lock",
    "not", "offset", "on", "or", "order", "outer", "primary", "references", "replace", "right",
    "rollback", "select", "set", "table", "tables", "then", "transaction", "trigger",
    "truncate", "union", "unique", "unlock", "update", "use", "using", "values", "view",
    "when", "where", "with",
};
static const char *const sql_types[] = {
    "bigint", "binary", "blob", "boolean", "char", "current_timestamp", "date", "datetime",
    "decimal", "double", "false", "float", "int", "integer", "json", "longtext", "mediumtext",
    "null", "numeric", "real", "serial", "smallint", "text", "time", "timestamp", "tinyint",
    "true", "unsigned", "varchar",
};
static const char *const shell_keywords[] = {
    "case", "do", "done", "elif", "else", "esac", "fi", "for", "function", "if", "select",
    "then", "until", "while",
};
static const char *const shell_types[] = {     /* eingebaute Befehle */
    "alias", "break", "cd", "continue", "echo", "eval", "exec", "exit", "export", "local",
    "printf", "read", "return", "set", "shift", "source", "test", "trap", "unset",
};
static const char *const ini_types[] = { "false", "no", "null", "off", "on", "true", "yes" };

#define WORDS(list) list, (int)(sizeof(list) / sizeof(list[0]))
#define NO_WORDS    NULL, 0

static const info_t languages[LANGUAGES] = {
    [LANG_NONE] = { 0, NO_WORDS, NO_WORDS, LANG_NONE },
    [LANG_HTML] = { F_MULTILINE | F_RAW, NO_WORDS, NO_WORDS, LANG_NONE },
    [LANG_XML]  = { F_MULTILINE | F_RAW, NO_WORDS, NO_WORDS, LANG_NONE },
    [LANG_PHP]  = { F_MULTILINE | F_RAW, NO_WORDS, NO_WORDS, LANG_NONE },
    [LANG_CSS]  = { 0, NO_WORDS, NO_WORDS, LANG_NONE },
    [LANG_SCSS] = { F_SLASH, NO_WORDS, NO_WORDS, LANG_NONE },
    [LANG_JS]   = { F_SLASH | F_BLOCK | F_BACKTICK | F_TEMPLATES | F_DOLLAR | F_REGEX,
                    WORDS(js_keywords), WORDS(js_types), LANG_NONE },
    [LANG_TS]   = { F_SLASH | F_BLOCK | F_BACKTICK | F_TEMPLATES | F_DOLLAR | F_REGEX | F_AT,
                    WORDS(ts_keywords), WORDS(ts_types), LANG_JS },
    [LANG_JSON] = { F_SLASH | F_BLOCK | F_KEYS, NO_WORDS, WORDS(json_types), LANG_NONE },
    [LANG_C]    = { F_SLASH | F_BLOCK | F_DIRECTIVES, WORDS(c_keywords), WORDS(c_types),
                    LANG_NONE },
    [LANG_CPP]  = { F_SLASH | F_BLOCK | F_DIRECTIVES, WORDS(cpp_keywords), WORDS(cpp_types),
                    LANG_C },
    [LANG_JAVA] = { F_SLASH | F_BLOCK | F_AT | F_TRIPLE | F_DOLLAR, WORDS(java_keywords),
                    WORDS(java_types), LANG_NONE },
    [LANG_PYTHON] = { F_HASH | F_TRIPLE | F_AT | F_PREFIXES, WORDS(python_keywords),
                      WORDS(python_types), LANG_NONE },
    [LANG_SQL]  = { F_HASH | F_DASH | F_BLOCK | F_MULTILINE | F_NO_CASE | F_BACKTICK,
                    WORDS(sql_keywords), WORDS(sql_types), LANG_NONE },
    [LANG_SHELL] = { F_MULTILINE | F_VARIABLES | F_RAW_SINGLE, WORDS(shell_keywords),
                     WORDS(shell_types), LANG_NONE },
    [LANG_INI]  = { F_NO_CASE | F_RAW_SINGLE, NO_WORDS, WORDS(ini_types), LANG_NONE },
    [LANG_CONF] = { F_NO_CASE | F_RAW_SINGLE, NO_WORDS, WORDS(ini_types), LANG_NONE },
    [LANG_MARKDOWN] = { 0, NO_WORDS, NO_WORDS, LANG_NONE },
    [LANG_PHP_CODE] = { F_SLASH | F_HASH | F_BLOCK | F_MULTILINE | F_NO_CASE | F_VARIABLES,
                        WORDS(php_keywords), WORDS(php_types), LANG_NONE },
};

static const struct {
    char ending[12];
    language_t language;
} endings[] = {
    { "html", LANG_HTML }, { "htm", LANG_HTML }, { "xhtml", LANG_HTML }, { "shtml", LANG_HTML },
    { "vue", LANG_HTML },
    { "xml", LANG_XML }, { "svg", LANG_XML }, { "rss", LANG_XML }, { "atom", LANG_XML },
    { "xsl", LANG_XML }, { "xslt", LANG_XML }, { "xsd", LANG_XML }, { "kml", LANG_XML },
    { "gpx", LANG_XML }, { "plist", LANG_XML },
    { "php", LANG_PHP }, { "phtml", LANG_PHP }, { "inc", LANG_PHP },
    { "css", LANG_CSS }, { "scss", LANG_SCSS }, { "less", LANG_SCSS },
    { "js", LANG_JS }, { "mjs", LANG_JS }, { "cjs", LANG_JS }, { "jsx", LANG_JS },
    { "ts", LANG_TS }, { "tsx", LANG_TS },
    { "json", LANG_JSON }, { "webmanifest", LANG_JSON }, { "geojson", LANG_JSON },
    { "map", LANG_JSON },
    { "c", LANG_C }, { "h", LANG_C },
    { "cpp", LANG_CPP }, { "cc", LANG_CPP }, { "cxx", LANG_CPP }, { "hpp", LANG_CPP },
    { "hh", LANG_CPP }, { "ino", LANG_CPP },
    { "java", LANG_JAVA }, { "py", LANG_PYTHON }, { "pyw", LANG_PYTHON }, { "sql", LANG_SQL },
    { "sh", LANG_SHELL }, { "bash", LANG_SHELL }, { "zsh", LANG_SHELL },
    { "ini", LANG_INI }, { "cfg", LANG_INI }, { "yml", LANG_INI }, { "yaml", LANG_INI },
    { "toml", LANG_INI }, { "env", LANG_INI }, { "properties", LANG_INI },
    { "conf", LANG_CONF }, { "htaccess", LANG_CONF },
    { "md", LANG_MARKDOWN }, { "markdown", LANG_MARKDOWN },
};

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
}

/* Steht hier dieses Wort? Groß- und Kleinschreibung zählt nicht; word ist klein. */
static bool starts(const char *p, const char *end, const char *word)
{
    for (; *word; word++, p++) {
        if (p >= end || lower(*p) != *word)
            return false;
    }
    return true;
}

language_t highlight_language(const char *name)
{
    const char *ending = NULL;
    for (const char *p = name; *p; p++) {
        if (*p == '.')
            ending = p + 1;
        else if (*p == '/')
            ending = NULL;
    }
    if (!ending)
        return LANG_NONE;
    const char *end = ending + strlen(ending);
    for (size_t i = 0; i < sizeof(endings) / sizeof(endings[0]); i++) {
        if (strlen(endings[i].ending) == (size_t)(end - ending) &&
            starts(ending, end, endings[i].ending))
            return endings[i].language;
    }
    return LANG_NONE;
}

/* --- Zeichen und Wörter --------------------------------------------------------------------- */

static bool blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

static bool digit(char c)
{
    return c >= '0' && c <= '9';
}

static bool letter(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (uint8_t)c >= 0x80;
}

static bool alnum(char c)
{
    return letter(c) || digit(c);
}

static size_t blanks(const char *p, const char *end)
{
    size_t n = 0;
    while (p + n < end && blank(p[n]))
        n++;
    return n;
}

/* Ist c eines dieser Zeichen? */
static bool one_of(char c, const char *chars)
{
    while (*chars && *chars != c)
        chars++;
    return *chars != '\0';
}

/* Länge des Namens ab p; also: was außer Buchstaben und Ziffern noch dazugehört */
static size_t name_at(const char *p, const char *end, const char *also)
{
    size_t n = 0;
    while (p + n < end && (alnum(p[n]) || one_of(p[n], also)))
        n++;
    return n;
}

/* Vergleicht wie strcmp(), word hat keine Null am Ende. */
static int compare(const char *word, size_t len, const char *entry)
{
    for (size_t i = 0; i < len; i++) {
        if (word[i] != entry[i])
            return (uint8_t)word[i] < (uint8_t)entry[i] ? -1 : 1;
    }
    return entry[len] ? -1 : 0;
}

static bool listed(const char *const *list, int count, const char *word, size_t len)
{
    int low = 0, high = count;
    while (low < high) {
        int middle = (low + high) / 2;
        int order = compare(word, len, list[middle]);
        if (order == 0)
            return true;
        if (order < 0)
            high = middle;
        else
            low = middle + 1;
    }
    return false;
}

/* Schlüsselwort, Typ oder gewöhnliches Wort? */
static ink_t word_ink(language_t language, const char *p, size_t len)
{
    char word[24];
    if (len >= sizeof(word))
        return INK_TEXT;
    for (size_t i = 0; i < len; i++)
        word[i] = languages[language].flags & F_NO_CASE ? lower(p[i]) : p[i];
    for (; language != LANG_NONE; language = languages[language].base) {
        const info_t *info = &languages[language];
        if (listed(info->keywords, info->keyword_count, word, len))
            return INK_KEYWORD;
        if (listed(info->types, info->type_count, word, len))
            return INK_TYPE;
    }
    return INK_TEXT;
}

static uint32_t hash(const char *p, size_t len)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; i++)
        h = (h ^ (uint8_t)p[i]) * 16777619u;
    return h | 1;
}

static uint32_t flags_of(const part_t *h)
{
    return languages[h->language].flags;
}

static bool is_web(uint8_t language)
{
    return language == LANG_HTML || language == LANG_XML || language == LANG_PHP;
}

/* --- Kommentare und Zeichenketten ------------------------------------------------------------- */

/* Bis hinter die Endmarke; fehlt sie in dieser Zeile, geht es in der nächsten weiter. */
static size_t until(part_t *h, const char *p, const char *end, const char *mark)
{
    size_t len = strlen(mark);
    for (const char *q = p; (size_t)(end - q) >= len; q++) {
        if (*q == *mark && memcmp(q, mark, len) == 0) {
            h->mode = IN_CODE;
            return (size_t)(q - p) + len;
        }
    }
    return (size_t)(end - p);
}

static size_t line_comment(part_t *h, const char *p, const char *end)
{
    const char *q = p;
    while (q < end && !(h->language == LANG_PHP_CODE && end - q >= 2 && q[0] == '?' && q[1] == '>'))
        q++;
    if (q < end)
        h->mode = IN_CODE;              /* "?>" beendet das PHP auch im Kommentar */
    return (size_t)(q - p);
}

/* Länge von "$name" oder "${...}", 0: keine Variable */
static size_t variable(const part_t *h, const char *p, const char *end)
{
    if (end - p < 2 || *p != '$')
        return 0;
    if (letter(p[1]))
        return 1 + name_at(p + 1, end, "");
    if (h->language == LANG_SHELL && (digit(p[1]) || one_of(p[1], "?#@*!$-")))
        return 2;
    if (p[1] != '{')
        return 0;
    size_t n = 2;
    while (p + n < end && n < AHEAD && p[n] != '}' && p[n] != h->quote)
        n++;
    return p + n < end && p[n] == '}' ? n + 1 : 2;
}

/*
 * In einer Zeichenkette (oder zwischen <<<TEXT und TEXT, dann beendet sie kein
 * Zeichen): bis zum Ende, zur nächsten Variablen oder zum Ende der Zeile.
 */
static size_t string(part_t *h, const char *p, const char *end, ink_t *ink)
{
    const uint32_t flags = flags_of(h);
    const char q = h->quote;
    const bool raw = (flags & F_RAW) || (q == '\'' && ((flags & F_RAW_SINGLE) ||
                                                       h->mode == IN_HEREDOC));
    size_t n = 0;

    *ink = h->key ? INK_NAME : INK_STRING;
    h->carry = false;
    for (; p + n < end; n++) {
        char c = p[n];
        if (c == '\\' && !raw) {
            h->carry = p + n + 1 == end;
            n += !h->carry;
        } else if (c == q && h->mode == IN_STRING) {
            size_t marks = h->triple ? 3 : 1;
            if (h->triple && !(end - p - (ptrdiff_t)n >= 3 && p[n + 1] == q && p[n + 2] == q))
                continue;
            h->mode = IN_CODE;
            h->before = B_VALUE;
            return n + marks;
        } else if (c == '$' && q == '"' && (flags & F_VARIABLES)) {
            size_t len = variable(h, p + n, end);
            if (len == 0)
                continue;
            if (n > 0)
                return n;
            *ink = INK_NAME;
            return len;
        } else if (c == '$' && q == '`' && (flags & F_TEMPLATES) && p + n + 1 < end &&
                   p[n + 1] == '{' && h->depth < HIGHLIGHT_NESTED) {
            if (n > 0)
                return n;
            h->braces[h->depth++] = 0;
            h->mode = IN_CODE;
            h->before = B_OPERATOR;
            *ink = INK_KEYWORD;
            return 2;
        }
    }
    return n;
}

static size_t open_string(part_t *h, const char *p, const char *end, ink_t *ink)
{
    const uint32_t flags = flags_of(h);
    h->mode = IN_STRING;
    h->quote = *p;
    h->triple = (flags & F_TRIPLE) && end - p >= 3 && p[1] == *p && p[2] == *p;
    h->key = false;
    if (flags & F_KEYS) {               /* folgt ein Doppelpunkt? */
        size_t n = 1;
        while (p + n < end && n < AHEAD && p[n] != *p)
            n += p[n] == '\\' ? 2 : 1;
        n++;
        if (p + n < end)
            n += blanks(p + n, end);
        h->key = p + n < end && p[n] == ':';
    }
    *ink = h->key ? INK_NAME : INK_STRING;
    return h->triple ? 3 : 1;
}

/* "<<<TEXT" in PHP, "<<TEXT" in der Shell; 0: Das ist keiner. */
static size_t open_heredoc(part_t *h, const char *p, const char *end)
{
    const bool php = h->language == LANG_PHP_CODE;
    size_t n = php ? 3 : 2;
    if (end - p <= (ptrdiff_t)n || p[0] != '<' || p[1] != '<' || (p[2] == '<') != php)
        return 0;
    n += !php && p[n] == '-';
    n += blanks(p + n, end);
    char quote = p + n < end && (p[n] == '\'' || p[n] == '"') ? p[n++] : 0;
    size_t len = name_at(p + n, end, "");
    if (len == 0 || digit(p[n]))
        return 0;
    h->word = hash(p + n, len);
    n += len;
    if (quote && p + n < end && p[n] == quote)
        n++;
    h->quote = quote == '\'' || (quote && !php) ? '\'' : '"';
    h->pending = true;
    h->before = B_VALUE;
    return n;
}

static size_t heredoc(part_t *h, const char *p, const char *end, ink_t *ink)
{
    if (h->fresh) {
        size_t n = blanks(p, end), len = name_at(p + n, end, "");
        h->fresh = false;
        if (len > 0 && hash(p + n, len) == h->word) {
            h->mode = IN_CODE;
            h->before = B_VALUE;
            *ink = INK_KEYWORD;
            return n + len;
        }
    }
    h->key = false;
    return string(h, p, end, ink);
}

/* --- Programmiersprachen -------------------------------------------------------------------- */

/* Länge eines regulären Ausdrucks samt Schaltern, 0: keiner - dann ist '/' ein Geteiltzeichen. */
static size_t regex(const char *p, const char *end)
{
    bool set = false;
    for (size_t n = 1; p + n < end && n < AHEAD; n++) {
        if (p[n] == '\\')
            n++;
        else if (p[n] == '[')
            set = true;
        else if (p[n] == ']')
            set = false;
        else if (p[n] == '/' && !set)
            return n + 1 + name_at(p + n + 1, end, "");
    }
    return 0;
}

static size_t number(const char *p, const char *end)
{
    const bool hex = end - p > 1 && p[0] == '0' && lower(p[1]) == 'x';
    size_t n = 1;
    while (p + n < end && (alnum(p[n]) || p[n] == '.' ||
                           ((p[n] == '-' || p[n] == '+') && lower(p[n - 1]) == 'e' && !hex)))
        n++;
    return n;
}

/* Legt das Wort danach einen Namen fest? */
static bool names(const char *p, size_t len)
{
    static const char *const list[] = {
        "class", "def", "define", "enum", "fn", "function", "ifdef", "ifndef", "interface",
        "namespace", "struct", "trait", "undef", "union",
    };
    return listed(WORDS(list), p, len);
}

static size_t word(part_t *h, const char *p, const char *end, ink_t *ink)
{
    const uint32_t flags = flags_of(h);
    size_t n = name_at(p, end, flags & F_DOLLAR ? "$" : "");

    if ((flags & F_PREFIXES) && n <= 2 && p + n < end && (p[n] == '"' || p[n] == '\'')) {
        bool prefix = true;
        for (size_t i = 0; i < n; i++)
            prefix = prefix && one_of(lower(p[i]), "bfru");
        if (prefix)
            return n + open_string(h, p + n, end, ink);
    }
    *ink = h->before == B_DOT ? INK_TEXT : word_ink(h->language, p, n);
    if (*ink == INK_KEYWORD) {
        h->before = names(p, n) ? B_NAMES : B_OPERATOR;
        return n;
    }
    if (h->before == B_NAMES ||
        ((flags & F_DIRECTIVES) && n > 2 && p[n - 2] == '_' && p[n - 1] == 't'))
        *ink = INK_TYPE;
    h->before = B_VALUE;
    return n;
}

static size_t code(part_t *h, const char *p, const char *end, ink_t *ink)
{
    const uint32_t flags = flags_of(h);
    const char c = *p, d = end - p > 1 ? p[1] : '\0';
    const bool fresh = h->fresh;
    size_t n;

    if (blank(c))
        return blanks(p, end);
    h->fresh = false;

    /* Kommentare */
    if (c == '/' && d == '*' && (flags & F_BLOCK)) {
        h->mode = IN_COMMENT;
        *ink = INK_COMMENT;
        return 2;
    }
    if ((c == '/' && d == '/' && (flags & F_SLASH)) || (c == '-' && d == '-' && (flags & F_DASH)) ||
        (c == '#' && (flags & F_HASH) && !(d == '[' && h->language == LANG_PHP_CODE))) {
        h->mode = IN_LINE_COMMENT;
        *ink = INK_COMMENT;
        return 1;
    }

    /* Werte */
    if (c == '"' || c == '\'' || (c == '`' && (flags & F_BACKTICK)))
        return open_string(h, p, end, ink);
    if (digit(c) || (c == '.' && digit(d) && h->before != B_VALUE)) {
        *ink = INK_NUMBER;
        h->before = B_VALUE;
        return number(p, end);
    }
    if (c == '$' && (flags & F_VARIABLES) && letter(d)) {
        *ink = INK_NAME;
        h->before = B_VALUE;
        return 1 + name_at(p + 1, end, "");
    }
    if (letter(c) || (c == '$' && (flags & F_DOLLAR)))
        return word(h, p, end, ink);
    if (c == '/' && (flags & F_REGEX) && h->before != B_VALUE && (n = regex(p, end)) > 0) {
        *ink = INK_STRING;
        h->before = B_VALUE;
        return n;
    }
    if (c == '<' && h->language == LANG_PHP_CODE && (n = open_heredoc(h, p, end)) > 0) {
        *ink = INK_KEYWORD;
        return n;
    }

    /* Anweisungen an den Übersetzer, Anmerkungen */
    if (c == '#' && fresh && (flags & F_DIRECTIVES)) {
        size_t gap = blanks(p + 1, end);
        size_t len = name_at(p + 1 + gap, end, "");
        *ink = INK_KEYWORD;
        h->before = len == 7 && memcmp(p + 1 + gap, "include", 7) == 0 ? B_INCLUDE
                    : names(p + 1 + gap, len) ? B_NAMES : B_OPERATOR;
        return 1 + gap + len;
    }
    if (c == '<' && h->before == B_INCLUDE) {
        for (n = 1; p + n < end && p[n] != '>'; )
            n++;
        *ink = INK_STRING;
        h->before = B_VALUE;
        return p + n < end ? n + 1 : n;
    }
    if (c == '@' && (flags & F_AT) && letter(d) && (fresh || h->language != LANG_PYTHON)) {
        *ink = INK_TYPE;
        h->before = B_VALUE;
        return 1 + name_at(p + 1, end, "");
    }

    /* Satzzeichen */
    if (h->depth > 0 && c == '{') {
        uint8_t *open = &h->braces[h->depth - 1];
        *open += *open < 255;
    } else if (h->depth > 0 && c == '}') {
        uint8_t *open = &h->braces[h->depth - 1];
        if (*open == 0) {               /* zurück in die Zeichenkette */
            h->depth--;
            h->mode = IN_STRING;
            h->quote = '`';
            h->triple = h->key = false;
            *ink = INK_KEYWORD;
            return 1;
        }
        (*open)--;
    }
    if ((c == '+' && d == '+') || (c == '-' && d == '-'))
        return 2;                       /* gehört zu dem Wert daneben */
    if ((c == '-' && d == '>') || (c == ':' && d == ':')) {
        h->before = B_DOT;
        return 2;
    }
    h->before = c == '.' ? B_DOT : c == ')' || c == ']' ? B_VALUE : B_OPERATOR;
    return 1;
}

/* --- Webseiten ------------------------------------------------------------------------------- */

static void begin_part(part_t *h, language_t language)
{
    memset(h, 0, sizeof(*h));
    h->language = (uint8_t)language;
    h->fresh = true;
}

/* Beginnt hier PHP? Liefert die Länge von "<?php", "<?=" oder "<?". */
static size_t php_starts(const char *p, const char *end)
{
    if (end - p < 2 || p[0] != '<' || p[1] != '?')
        return 0;
    if (starts(p + 2, end, "php") && (end - p == 5 || !alnum(p[5])))
        return 5;
    if (end - p > 2 && p[2] == '=')
        return 3;
    return end - p == 2 || blank(p[2]) ? 2 : 0;
}

/* Endet hier das <script> oder <style>, in dem der Text steckt? */
static bool embedded_ends(const highlight_t *s, const char *p, const char *end)
{
    const char *name = s->part[1].language == LANG_CSS ? "style" : "script";
    size_t len = 2 + strlen(name);
    return end - p >= 2 && p[0] == '<' && p[1] == '/' && starts(p + 2, end, name) &&
           ((size_t)(end - p) == len || !alnum(p[len]));
}

static size_t html(highlight_t *s, part_t *h, const char *p, const char *end, ink_t *ink)
{
    const char c = *p, d = end - p > 1 ? p[1] : '\0';
    size_t n;

    if (h->mode == IN_CDATA) {
        *ink = INK_STRING;
        return until(h, p, end, "]]>");
    }
    if (h->mode == IN_TAG && c != '<') {
        if (blank(c))
            return blanks(p, end);
        if (c == '"' || c == '\'') {
            h->mode = IN_STRING;
            h->quote = c;
            *ink = INK_STRING;
            return 1;
        }
        if (c == '>') {
            const uint32_t inside = h->word;
            h->mode = IN_CODE;
            h->word = 0;
            *ink = INK_TAG;
            if (inside && h->before != B_OPERATOR) {    /* nicht nach "/" */
                begin_part(&s->part[1], (language_t)inside);
                s->level = 1;
            }
            return 1;
        }
        if (c == '=' && h->before != B_EQUALS) {
            h->before = B_EQUALS;
            return 1;
        }
        if (h->before == B_EQUALS) {    /* Wert ohne Anführungszeichen */
            for (n = 1; p + n < end && !blank(p[n]) && p[n] != '>'; )
                n++;
            h->before = B_VALUE;
            *ink = INK_STRING;
            return n;
        }
        if (c == '/' || c == '?') {
            h->before = B_OPERATOR;
            *ink = INK_TAG;
            return 1;
        }
        for (n = 1; p + n < end && !blank(p[n]) && !one_of(p[n], "=>/<\"'?"); )
            n++;
        h->before = B_VALUE;
        *ink = INK_NAME;
        return n;
    }

    h->mode = IN_CODE;
    if (c == '&') {
        n = 1 + (d == '#');
        n += name_at(p + n, end, "");
        if (p + n < end && p[n] == ';' && n > 1) {
            *ink = INK_NUMBER;
            return n + 1;
        }
        return 1;
    }
    if (c != '<') {
        for (n = 1; p + n < end && p[n] != '<' && p[n] != '&'; )
            n++;
        return n;
    }
    if (starts(p, end, "<!--")) {
        h->mode = IN_COMMENT;
        *ink = INK_COMMENT;
        return 4;
    }
    if (starts(p, end, "<![cdata[")) {
        h->mode = IN_CDATA;
        *ink = INK_TAG;
        return 9;
    }
    n = 1 + (d == '/' || d == '!' || d == '?');
    size_t len = name_at(p + n, end, "-:.");
    if (len == 0 || digit(p[n]))
        return 1;                       /* ein einzelnes "<" */
    h->mode = IN_TAG;
    h->before = B_START;
    h->word = 0;
    if (n == 1) {
        const bool any_case = h->language != LANG_XML;
        if (len == 6 && (any_case ? starts(p + 1, end, "script") : !memcmp(p + 1, "script", 6)))
            h->word = LANG_JS;
        else if (len == 5 && (any_case ? starts(p + 1, end, "style") : !memcmp(p + 1, "style", 5)))
            h->word = LANG_CSS;
    }
    *ink = INK_TAG;
    return n + len;
}

/* --- CSS -------------------------------------------------------------------------------------- */

/* Folgt auf den Namen ein ':', und ist das keine Bedingung wie in "a:hover {"? */
static bool is_property(const char *p, const char *end)
{
    p += blanks(p, end);
    if (p >= end || *p != ':')
        return false;
    for (size_t n = 1; p + n < end && n < AHEAD; n++) {
        if (p[n] == ';' || p[n] == '}')
            return true;
        if (p[n] == '{' && p[n - 1] != '#')
            return false;
    }
    return true;
}

static size_t css(part_t *h, const char *p, const char *end, ink_t *ink)
{
    const char c = *p, d = end - p > 1 ? p[1] : '\0';
    const bool value = h->before == B_VALUE || h->before == B_AT;
    size_t n;

    if (blank(c))
        return blanks(p, end);
    if (c == '/' && d == '*') {
        h->mode = IN_COMMENT;
        *ink = INK_COMMENT;
        return 2;
    }
    if (c == '/' && d == '/' && (flags_of(h) & F_SLASH)) {
        h->mode = IN_LINE_COMMENT;
        *ink = INK_COMMENT;
        return 2;
    }
    if (c == '"' || c == '\'') {
        h->mode = IN_STRING;
        h->quote = c;
        *ink = INK_STRING;
        return 1;
    }
    if (c == '{' || c == '}' || c == ';') {
        if (c == '{')
            h->depth += h->depth < 255;
        else if (c == '}')
            h->depth -= h->depth > 0;
        h->before = B_START;
        return 1;
    }
    if (c == '@' && letter(d)) {
        *ink = INK_KEYWORD;
        if (!value)
            h->before = B_AT;
        return 1 + name_at(p + 1, end, "-");
    }
    if (c == '$' && letter(d)) {        /* Variable in SCSS */
        *ink = INK_NAME;
        n = 1 + name_at(p + 1, end, "-");
        if (!value && is_property(p + n, end))
            h->before = B_PROPERTY;
        return n;
    }

    if (value) {
        if (c == '#' && alnum(d)) {
            *ink = INK_NUMBER;
            return 1 + name_at(p + 1, end, "");
        }
        const char e = end - p > 2 ? p[2] : '\0';
        if (digit(c) || (c == '.' && digit(d)) ||
            ((c == '-' || c == '+') && (digit(d) || (d == '.' && digit(e))))) {
            *ink = INK_NUMBER;
            return 1 + name_at(p + 1, end, ".%");
        }
        if (c == '!') {
            n = 1 + blanks(p + 1, end);
            *ink = INK_KEYWORD;
            return n + name_at(p + n, end, "");
        }
    } else {
        if ((c == '.' || c == '#') && (letter(d) || d == '-')) {
            *ink = INK_TAG;
            return 1 + name_at(p + 1, end, "-");
        }
        if (c == ':' && h->before == B_PROPERTY) {
            h->before = B_VALUE;
            return 1;
        }
        if (c == ':') {
            *ink = INK_KEYWORD;
            n = 1 + (d == ':');
            return n + name_at(p + n, end, "-");
        }
        if (digit(c)) {
            *ink = INK_NUMBER;
            return name_at(p, end, ".%");
        }
    }
    if (!letter(c) && !(c == '-' && (letter(d) || d == '-')))
        return 1;

    n = name_at(p, end, "-");
    if (h->before == B_VALUE || h->before == B_AT) {
        const bool call = p + n < end && p[n] == '(';
        *ink = n > 2 && c == '-' && d == '-' ? INK_NAME : INK_TYPE;
        if (call && n == 3 && starts(p, end, "url") &&
            !(p + 4 < end && (p[4] == '"' || p[4] == '\''))) {
            h->mode = IN_URL;
            return 4;
        }
        const char *next = p + n + blanks(p + n, end);
        if (h->before == B_AT && next < end && *next == ':')
            *ink = INK_NAME;            /* "@media (min-width: 600px)" */
        return n;
    }
    if ((h->depth > 0 || (c == '-' && d == '-')) && is_property(p + n, end)) {
        h->before = B_PROPERTY;
        *ink = INK_NAME;
        return n;
    }
    *ink = INK_TAG;
    return n;
}

/* --- Shell und Einstellungsdateien ------------------------------------------------------------- */

static size_t shell(part_t *h, const char *p, const char *end, ink_t *ink)
{
    const char c = *p;
    const uint8_t before = h->before;
    const bool command = h->fresh || before == B_START;     /* hier steht ein Befehl */
    size_t n;

    if (blank(c)) {
        if (before != B_START && before != B_NAMES)
            h->before = B_BLANK;
        return blanks(p, end);
    }
    h->fresh = false;
    if (c == '#' && (command || before == B_BLANK || before == B_NAMES)) {
        h->mode = IN_LINE_COMMENT;
        *ink = INK_COMMENT;
        return 1;
    }
    if (c == '"' || c == '\'')
        return open_string(h, p, end, ink);
    if ((n = variable(h, p, end)) > 0) {
        h->before = B_VALUE;
        *ink = INK_NAME;
        return n;
    }
    if (c == '<' && (n = open_heredoc(h, p, end)) > 0) {
        *ink = INK_KEYWORD;
        return n;
    }
    if (c == '\\') {
        h->before = B_VALUE;
        return end - p > 1 ? 2 : 1;
    }
    if (letter(c)) {
        n = name_at(p, end, "-./:+%@,~");
        h->before = B_VALUE;
        if (before == B_NAMES) {        /* der Name nach "for" oder "function" */
            *ink = INK_NAME;
            h->depth = 1;               /* danach darf ein "in" kommen */
            return n;
        }
        size_t plain = name_at(p, end, "");
        if (command && p + plain < end && p[plain] == '=') {
            *ink = INK_NAME;
            return plain;
        }
        if (h->depth && n == 2 && p[0] == 'i' && p[1] == 'n') {
            h->depth = 0;
            *ink = INK_KEYWORD;
            return n;
        }
        if (command)
            *ink = word_ink(LANG_SHELL, p, n);
        if (*ink == INK_KEYWORD) {
            h->depth = starts(p, end, "case");
            h->before = starts(p, end, "for") || starts(p, end, "function") ||
                        starts(p, end, "select") ? B_NAMES : h->depth ? B_VALUE : B_START;
        }
        return n;
    }
    if (digit(c)) {
        n = name_at(p, end, "-./:+%@,~");
        *ink = before != B_VALUE && name_at(p, end, "") == n ? INK_NUMBER : INK_TEXT;
        h->before = B_VALUE;
        return n;
    }
    h->before = one_of(c, ";|&(){!`") ? B_START : B_VALUE;
    return 1;
}

/* Länge des Schlüssels in "name = wert" oder "name: wert", 0: So eine Zeile ist es nicht. */
static size_t key_length(const char *p, const char *end)
{
    size_t n = 0;
    if (*p == '"' || *p == '\'') {
        for (n = 1; p + n < end && n < AHEAD && p[n] != *p; )
            n++;
        n++;
    }
    size_t last = n;                    /* ohne die Leerzeichen am Ende */
    for (; p + n < end && n < AHEAD; n++) {
        const char c = p[n];
        if (c == '=' || (c == ':' && (p + n + 1 == end || blank(p[n + 1]))))
            return last;
        if (c == '"' || c == '\'' || (c == '#' && blank(p[n - (n > 0)])))
            return 0;
        if (!blank(c))
            last = n + 1;
    }
    return 0;
}

static size_t settings(part_t *h, const char *p, const char *end, ink_t *ink)
{
    const char c = *p, d = end - p > 1 ? p[1] : '\0';
    const uint8_t before = h->before;
    const bool begins = before != B_VALUE;                  /* hier fängt ein Wert an */
    size_t n;

    if (blank(c)) {
        h->before = B_BLANK;
        return blanks(p, end);
    }
    if (c == '#' && (h->fresh || begins)) {
        h->mode = IN_LINE_COMMENT;
        *ink = INK_COMMENT;
        return 1;
    }
    if (h->fresh) {
        if (c == ';') {
            h->mode = IN_LINE_COMMENT;
            *ink = INK_COMMENT;
            return 1;
        }
        if (c == '-' && (d == '\0' || blank(d))) {          /* Aufzählung in YAML */
            *ink = INK_KEYWORD;
            return 1;
        }
        h->fresh = false;
        h->before = B_VALUE;
        if (c == '[' || (c == '<' && h->language == LANG_CONF)) {
            const char close = c == '[' ? ']' : '>';
            for (n = 1; p + n < end && p[n] != close; )
                n++;
            *ink = c == '[' ? INK_KEYWORD : INK_TAG;
            return p + n < end ? n + 1 : n;
        }
        if (c == '-' && d == '-') {
            *ink = INK_KEYWORD;
            return (size_t)(end - p);
        }
        n = key_length(p, end);
        if (n == 0 && h->language == LANG_CONF)
            n = name_at(p, end, "-.");
        if (n > 0) {
            *ink = INK_NAME;
            return n;
        }
    }
    if (begins && (c == '"' || c == '\''))
        return open_string(h, p, end, ink);
    if ((n = variable(h, p, end)) > 0) {
        h->before = B_VALUE;
        *ink = INK_NAME;
        return n;
    }
    if (alnum(c) || (c == '-' && digit(d))) {
        size_t digits = 0, letters = 0;
        n = 1 + name_at(p + 1, end, "-.:/%@+");
        for (size_t i = 0; i < n; i++) {
            digits += digit(p[i]) || one_of(p[i], "-.:%");
            letters += letter(p[i]);
        }
        h->before = B_VALUE;
        if (begins && !letter(c) && digits + letters == n && letters <= 2)
            *ink = INK_NUMBER;          /* auch "64M" und "12:30" */
        else if (begins)
            *ink = word_ink(h->language, p, n);
        return n;
    }
    h->before = one_of(c, "=:,[{(|") ? B_OPERATOR : B_VALUE;
    return 1;
}

/* --- Markdown ----------------------------------------------------------------------------------- */

/* Länge bis hinter das schließende Zeichen (count davon hintereinander), 0: Es kommt keines. */
static size_t closes(const char *p, const char *end, char mark, size_t count)
{
    for (size_t n = count + 1; p + n + count <= end && n < AHEAD; n++) {
        size_t same = 0;
        while (same < count && p[n + same] == mark)
            same++;
        if (same == count)
            return n + count;
    }
    return 0;
}

/* Besteht der Rest der Zeile nur aus diesem Zeichen - eine Linie? */
static bool is_rule(const char *p, const char *end)
{
    size_t count = 0;
    if (!one_of(*p, "-*_="))
        return false;
    for (const char *q = p; q < end; q++) {
        if (*q != *p && !blank(*q))
            return false;
        count += *q == *p;
    }
    return count >= 3;
}

static size_t markdown(part_t *h, const char *p, const char *end, ink_t *ink)
{
    const char c = *p, d = end - p > 1 ? p[1] : '\0';
    const size_t room = (size_t)(end - p);
    size_t n;

    if (h->mode == IN_FENCE) {
        size_t gap = blanks(p, end);
        *ink = INK_STRING;
        if (h->fresh && room - gap >= 3 && p[gap] == h->quote && p[gap + 1] == h->quote &&
            p[gap + 2] == h->quote) {
            h->mode = IN_CODE;
            *ink = INK_KEYWORD;
        }
        h->fresh = false;
        return room;
    }
    if (blank(c)) {
        h->before = B_BLANK;
        return blanks(p, end);
    }
    if (h->fresh) {
        if (c == '>') {                 /* Zitat; darin gilt dasselbe noch einmal */
            *ink = INK_COMMENT;
            return 1;
        }
        h->fresh = false;
        h->before = B_BLANK;
        if ((c == '`' || c == '~') && room >= 3 && d == c && p[2] == c) {
            h->mode = IN_FENCE;
            h->quote = c;
            *ink = INK_KEYWORD;
            return room;
        }
        for (n = 0; n < room && p[n] == '#'; )
            n++;
        if (n > 0 && n <= 6 && (n == room || blank(p[n]))) {
            *ink = INK_HEADING;
            return room;
        }
        if (is_rule(p, end)) {
            *ink = INK_KEYWORD;
            return room;
        }
        for (n = 0; n < room && n < 9 && digit(p[n]); )
            n++;
        if ((one_of(c, "-*+") && blank(d)) ||
            (n > 0 && n + 1 < room && (p[n] == '.' || p[n] == ')') && blank(p[n + 1]))) {
            *ink = INK_KEYWORD;
            return n + 1;
        }
    }

    const uint8_t before = h->before;
    h->before = B_BLANK;
    if (starts(p, end, "<!--")) {
        h->mode = IN_COMMENT;
        *ink = INK_COMMENT;
        return 4;
    }
    if (starts(p, end, "http://") || starts(p, end, "https://")) {
        for (n = 7; n < room && !blank(p[n]) && !one_of(p[n], ")>]\""); )
            n++;
        *ink = INK_STRING;
        return n;
    }
    if (c == '`') {
        for (n = 1; n < room && p[n] == '`'; )
            n++;
        size_t len = closes(p, end, '`', n);
        *ink = len ? INK_STRING : INK_TEXT;
        return len ? len : n;
    }
    if ((c == '*' || c == '_') && before != B_VALUE) {
        n = 1 + (d == c);
        size_t len = n < room && !blank(p[n]) ? closes(p, end, c, n) : 0;
        if (len) {
            *ink = n == 2 ? INK_STRONG : INK_TYPE;
            return len;
        }
        return n;
    }
    if (c == '[' && (n = closes(p, end, ']', 1)) > 0 && p + n < end && p[n] == '(') {
        h->before = B_LINK;
        *ink = INK_NAME;
        return n;
    }
    if (c == '(' && before == B_LINK && (n = closes(p, end, ')', 1)) > 0) {
        *ink = INK_STRING;
        return n;
    }
    if (c == '<' && (letter(d) || d == '/') && (n = closes(p, end, '>', 1)) > 0) {
        *ink = INK_TAG;
        return n;
    }
    if (c == '\\' && room > 1)
        return 2;
    if (alnum(c)) {
        h->before = B_VALUE;
        return name_at(p, end, "");
    }
    return 1;
}

/* --- Zusammen ----------------------------------------------------------------------------------- */

static size_t lex(highlight_t *s, const char *p, const char *end, ink_t *ink)
{
    part_t *h = &s->part[s->level];
    *ink = INK_TEXT;
    switch (h->mode) {
    case IN_COMMENT:
        *ink = INK_COMMENT;
        return until(h, p, end, is_web(h->language) || h->language == LANG_MARKDOWN ? "-->" : "*/");
    case IN_LINE_COMMENT:
        *ink = INK_COMMENT;
        return line_comment(h, p, end);
    case IN_HEREDOC:
        return heredoc(h, p, end, ink);
    case IN_URL:
        *ink = INK_STRING;
        return until(h, p, end, ")");
    case IN_STRING: {
        const uint8_t before = h->before;
        size_t n = string(h, p, end, ink);
        if (h->mode == IN_CODE && is_web(h->language))
            h->mode = IN_TAG;           /* der Wert eines Attributs */
        else if (h->language == LANG_CSS || h->language == LANG_SCSS)
            h->before = before;
        return n;
    }
    }
    switch (h->language) {
    case LANG_NONE:
        return (size_t)(end - p);
    case LANG_HTML:
    case LANG_XML:
    case LANG_PHP:
        return html(s, h, p, end, ink);
    case LANG_CSS:
    case LANG_SCSS:
        return css(h, p, end, ink);
    case LANG_SHELL:
        return shell(h, p, end, ink);
    case LANG_INI:
    case LANG_CONF:
        return settings(h, p, end, ink);
    case LANG_MARKDOWN:
        return markdown(h, p, end, ink);
    default:
        return code(h, p, end, ink);
    }
}

void highlight_begin(highlight_t *h, language_t language)
{
    memset(h, 0, sizeof(*h));
    begin_part(&h->part[0], language);
}

size_t highlight_next(highlight_t *s, const char *p, const char *end, ink_t *ink)
{
    if (!is_web(s->part[0].language))
        return lex(s, p, end, ink);

    size_t n;
    if (s->level == 2) {
        const part_t *h = &s->part[2];
        if ((h->mode == IN_CODE || h->mode == IN_LINE_COMMENT) && end - p >= 2 && p[0] == '?' &&
            p[1] == '>') {
            s->level = s->under;
            *ink = INK_TAG;
            return 2;
        }
        return lex(s, p, end, ink);
    }
    if ((n = php_starts(p, end)) > 0) {
        s->under = s->level;
        s->level = 2;
        begin_part(&s->part[2], LANG_PHP_CODE);
        s->part[2].fresh = false;
        *ink = INK_TAG;
        return n;
    }
    if (s->level == 1 && embedded_ends(s, p, end)) {
        s->level = 0;
        s->part[0].mode = IN_CODE;
    }

    /*
     * PHP unterbricht alles, auch Zeichenketten und Kommentare, und "</script>"
     * beendet ein Skript, wo immer es steht. Kommt so etwas in dem Stück vor,
     * reicht es nur bis dahin.
     */
    const highlight_t saved = *s;
    n = lex(s, p, end, ink);
    for (size_t i = 1; i < n; i++) {
        if (p[i] == '<' && (php_starts(p + i, end) ||
                            (saved.level == 1 && embedded_ends(&saved, p + i, end)))) {
            *s = saved;
            return lex(s, p, p + i, ink);
        }
    }
    return n;
}

void highlight_newline(highlight_t *s)
{
    part_t *h = &s->part[s->level];
    const bool lines = (flags_of(h) & F_MULTILINE) || h->triple || h->carry ||
                       (h->quote == '`' && (flags_of(h) & F_BACKTICK));
    if (h->mode == IN_LINE_COMMENT || h->mode == IN_URL || (h->mode == IN_STRING && !lines))
        h->mode = IN_CODE;
    if (h->pending) {
        h->pending = false;
        if (h->mode == IN_CODE) {
            h->mode = IN_HEREDOC;
            h->triple = false;
        }
    }
    /* In der Shell und in Einstellungen ist mit der Zeile auch die Anweisung zu Ende. */
    if (h->mode == IN_CODE && (h->language == LANG_SHELL || h->language == LANG_INI ||
                               h->language == LANG_CONF || h->language == LANG_MARKDOWN)) {
        h->before = B_START;
        if (h->language == LANG_SHELL && h->depth == 1)
            h->depth = 0;
    }
    h->carry = false;
    h->fresh = true;
}
