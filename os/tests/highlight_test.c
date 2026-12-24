/*
 * Test für die farbige Hervorhebung (highlight.c) auf dem Entwicklungsrechner.
 * Zu jeder Sprache stehen hier Beispiele mit der erwarteten Farbe jedes
 * Zeichens; dazu kommt zufällig Zusammengewürfeltes, das niemals aus dem Tritt
 * bringen darf.
 */
#include <stdio.h>
#include <stdlib.h>

#include "../kernel/highlight.c"

static int checks, failures;

#define CHECK(condition) do { \
    checks++; \
    if (!(condition)) { \
        failures++; \
        if (failures < 40) \
            printf("FEHLER Zeile %d: %s\n", __LINE__, #condition); \
    } \
} while (0)

/* Ein Buchstabe für jede Farbe */
static const char letters[INKS + 1] = ".cksntayhb";

/* Färbt den ganzen Text; out bekommt zu jedem Byte einen Buchstaben, '\n' bleibt. */
static void paint(language_t language, const char *text, size_t len, char *out)
{
    highlight_t h;
    const char *p = text, *stop = text + len;
    highlight_begin(&h, language);
    while (p < stop) {
        const char *end = p;
        while (end < stop && *end != '\n')
            end++;
        while (p < end) {
            ink_t ink = INKS;
            size_t n = highlight_next(&h, p, end, &ink);
            CHECK(n >= 1 && n <= (size_t)(end - p) && ink < INKS && h.level < 3);
            if (n < 1 || n > (size_t)(end - p) || ink >= INKS)
                exit(1);
            memset(out + (p - text), letters[ink], n);
            p += n;
        }
        if (p < stop) {
            out[p - text] = '\n';
            p++;
        }
        highlight_newline(&h);
    }
}

/*
 * Vor jedem Farbwechsel steht im Beispiel '~' und der Buchstabe der Farbe:
 * "~kreturn ~n1~.;". Leerzeichen dürfen jede Farbe haben.
 */
static void expect(int line, language_t language, const char *marked)
{
    char text[2000], wanted[2000], got[2000], ink = '.';
    size_t len = 0;
    for (const char *p = marked; *p; p++) {
        if (*p == '~') {
            ink = *++p;
            continue;
        }
        text[len] = *p;
        wanted[len++] = *p == '\n' || *p == ' ' || *p == '\t' ? *p : ink;
    }
    text[len] = wanted[len] = got[len] = '\0';
    paint(language, text, len, got);
    for (size_t i = 0; i < len; i++)
        got[i] = text[i] == ' ' || text[i] == '\t' ? text[i] : got[i];
    checks++;
    if (strcmp(got, wanted) != 0) {
        failures++;
        printf("FEHLER Zeile %d:\n%s\nerwartet:\n%s\nist:\n%s\n\n", line, text, wanted, got);
    }
}
#define EXPECT(language, marked) expect(__LINE__, language, marked)

static void test_names(void)
{
    CHECK(highlight_language("index.html") == LANG_HTML);
    CHECK(highlight_language("INDEX.HTM") == LANG_HTML);
    CHECK(highlight_language("Webseite/kontakt.php") == LANG_PHP);
    CHECK(highlight_language("a.min.js") == LANG_JS);
    CHECK(highlight_language("stil.css") == LANG_CSS);
    CHECK(highlight_language("notiz.txt") == LANG_NONE);
    CHECK(highlight_language("js") == LANG_NONE);
    CHECK(highlight_language("ordner.js/datei") == LANG_NONE);
    CHECK(highlight_language("") == LANG_NONE);
    CHECK(highlight_language("ende.") == LANG_NONE);
    CHECK(highlight_language("x.webmanifest") == LANG_JSON);
    for (int l = 0; l < LANGUAGES; l++) {
        const info_t *info = &languages[l];
        /* Gesucht wird durch Halbieren: Die Listen müssen sortiert sein. */
        for (int i = 1; i < info->keyword_count; i++)
            CHECK(strcmp(info->keywords[i - 1], info->keywords[i]) < 0);
        for (int i = 1; i < info->type_count; i++)
            CHECK(strcmp(info->types[i - 1], info->types[i]) < 0);
        for (int i = 0; i < info->keyword_count; i++)
            CHECK(word_ink((language_t)l, info->keywords[i], strlen(info->keywords[i])) == INK_KEYWORD);
        for (int i = 0; i < info->type_count; i++)
            CHECK(word_ink((language_t)l, info->types[i], strlen(info->types[i])) != INK_TEXT);
    }
    CHECK(names("define", 6) && names("class", 5) && names("undef", 5) && !names("clas", 4));
}

static void test_html(void)
{
    EXPECT(LANG_HTML, "~t<p>~.Hallo ~n&amp; ~t<b>~.du~t</b></p>");
    EXPECT(LANG_HTML, "~t<a ~ahref~.=~s\"x.html\" ~aclass~.=~slos~t>~.Hi~t</a>");
    EXPECT(LANG_HTML, "~t<!DOCTYPE ~ahtml~t>\n~c<!-- a\n<b> -->~. c");
    EXPECT(LANG_HTML, "~t<img ~asrc~.=~s'a>b'\n ~aalt~.=~s\"zwei\nZeilen\"~t/>");
    EXPECT(LANG_HTML, "~.a < b & c &x ~n&#228;");
    EXPECT(LANG_HTML, "~t<style>p~.{~acolor~.:~yred~.}~t</style>");
    EXPECT(LANG_HTML, "~t<script>~kif ~.(a) x=~s'~t</script><p>");
    EXPECT(LANG_HTML, "~t<SCRIPT ~asrc~.=~sx~t></SCRIPT>~.k");
    EXPECT(LANG_HTML, "~t<script>\n~klet ~.a = ~s`x~k${~.b~k}~sy`\n~t</script>");
    EXPECT(LANG_HTML, "~t<my-tag ~adata-x~t>~.&nbsp ~t<br>");
    EXPECT(LANG_HTML, "~t<a ~ahref~.=~s\"offen\n<p>\"~t><b>");
    EXPECT(LANG_XML, "~t<?xml ~aversion~.=~s\"1.0\"~t?>\n~t<Style><a:b/></Style>");
    EXPECT(LANG_XML, "~t<x><![CDATA[~sa<b]]>~t</x>");
    EXPECT(LANG_XML, "~t<style>a~.{}~t</style><script/><b>");
}

static void test_php(void)
{
    EXPECT(LANG_PHP, "~t<h1><?php ~kecho ~a$x~.; ~t?></h1>");
    EXPECT(LANG_PHP, "~t<a ~ahref~.=~s\"~t<?= ~a$url ~t?>~s/x\"~t>");
    EXPECT(LANG_PHP, "~t<?php\n~c// eins ~t?>~.zwei\n~t<?php ~c# drei\n~a$a ~.= ~s'b\nc $d'~.;");
    EXPECT(LANG_PHP, "~t<?php ~a$a~.->class = ~s\"x ~a$y ~s{~a$z~s} \\$n\"~.; Foo::new(~yNULL~.);");
    EXPECT(LANG_PHP, "~t<?php ~a$t ~.= ~k<<<EOT\n~sHi ~a$n ~sEOT\n  ~kEOT~.; ~kif ~.(~n1~.) {}");
    EXPECT(LANG_PHP, "~t<?php ~a$t ~.= ~k<<<'X'\n~s$n\\\n~kX~.;\n~kELSE");
    EXPECT(LANG_PHP, "~t<?php ~kfunction ~ylos~.() { ~kreturn ~s\"?>\"~.; } ~t?>~.x");
    EXPECT(LANG_PHP, "~t<script>~kvar ~.a = ~s'~t<?= ~n1 ~t?>~sb'~.; ~c// ~t<?= ~n2 ~t?> ~cc\n"
                     "~.d~t</script>");
    EXPECT(LANG_PHP, "~t<style>a~.{~ab~.:~t<?=~n1~t?>~.}~t</style>");
    EXPECT(LANG_PHP, "~t<p ~t<? ~kif ~.(~a$a~.) ~t?> ~aid~.=~t<?=~n3~t?>>~.x ~c<!-- ~t<?php ~c/* a\n"
                     "?> */ ~t?> ~c-->~.y");
    EXPECT(LANG_HTML, "~t<?php ~c/* a\nb */ ~t?><p>");
    EXPECT(LANG_PHP, "~t<?php ~.#[A]\n~n1");
    EXPECT(LANG_PHP, "~t<?php\n~kclass ~yFoo ~kextends ~.Bar { ~kpublic ~.?~yint ~a$n~.; }");
}

static void test_css(void)
{
    EXPECT(LANG_CSS, "~tbody~., ~t.a ~.> ~t#b~k:hover ~.{ ~amargin~.: ~n0 -1.5em~.; }");
    EXPECT(LANG_CSS, "~ta ~.{ ~acolor~.: ~n#fff ~k!important~.; ~abackground~.: ~yurl(~sa;b.png)~. }");
    EXPECT(LANG_CSS, "~k@media ~yscreen and ~.(~amin-width~.: ~n600px~.) {\n"
                     "  ~ta~k:hover ~.{ ~aleft~.: ~ycalc~.(~n1px ~.+ ~yvar~.(~a--x~.)) }\n}\n~tb ~.{}");
    EXPECT(LANG_CSS, "~k:root~.{~a--x~.:~s\"a\"~.;}~c/* c\nd */ ~tb~.{}");
    EXPECT(LANG_CSS, "~tp ~.{ ~afont~.: ~n12px~./~n1.5\n  ~yArial~.;\n}");
    EXPECT(LANG_CSS, "~k@import ~s\"x.css\"~.;\n~ta~k::before ~.{ ~acontent~.: ~s'\\'' ~.}");
    EXPECT(LANG_CSS, "~k@keyframes ~yauf ~.{ ~n50% ~.{ ~atop~.: ~n0 ~.} }");
    EXPECT(LANG_SCSS, "~a$rand~.: ~n2px~.; ~c// k\n~t.a ~.{ &~k:hover ~.{ ~ab~.: ~a$rand ~.} }");
    EXPECT(LANG_CSS, "~ta ~.// ~tb");
}

static void test_js(void)
{
    EXPECT(LANG_JS, "~kconst ~.a = ~n1.5e-3~., b = ~ynull~.; ~c// x");
    EXPECT(LANG_JS, "~.x = a / ~n2 ~./ b; y = ~s/[/]\\/\"/gi~..test(~s'a'~.)");
    EXPECT(LANG_JS, "~kreturn ~s/a/ ~.+ i++ / ~n2 ~./ ~n3");
    EXPECT(LANG_JS, "~.a.default.class, a?.new");
    EXPECT(LANG_JS, "~s`a ~k${ ~.{b: ~s`c~k${~n1~k}~s`~.}.b ~k} ~sd\ne` ~.+ ~s`f`");
    EXPECT(LANG_JS, "~s\"a\\\"b\" ~.+ ~s'offen\n~n1");
    EXPECT(LANG_JS, "~s'a \\\nb' ~.+ ~s\"\"");
    EXPECT(LANG_JS, "~c/* a // b\n*/~kclass ~yAuto ~kextends ~.B { }");
    EXPECT(LANG_JS, "~.$a = ~n0xFFe~.+~n1~.; ~n.5~.; ~n1_000n");
    EXPECT(LANG_TS, "~kinterface ~yA ~.{ ~kreadonly ~.b: ~ystring ~.}");
    EXPECT(LANG_JSON, "~.{ ~a\"a \\\" b\" ~.: ~s\"c\"~., ~a\"d\"~.: [-~n1e+5~., ~ytrue~.] }");
}

static void test_programs(void)
{
    EXPECT(LANG_C, "~k#include ~s<stdio.h>\n~k  # define ~yN ~s'a'");
    EXPECT(LANG_C, "~kstatic ~ysize_t ~.f(~yint ~.a) { ~kreturn ~.a->~.for ? ~s\"%d\\n\" ~.: ~n0x1F~.; }");
    EXPECT(LANG_C, "~kstruct ~yp ~.x; ~c/* a\n * b */ ~.y;");
    EXPECT(LANG_CPP, "~ktemplate~.<~ktypename ~.T> ~kstruct ~yA ~.{ ~yauto ~.x = ~ynullptr~.; };");
    EXPECT(LANG_JAVA, "~y@Override\n~kpublic ~yvoid ~.a() { b = ~s\"\"\"\nx \"y\" z\n\"\"\"~.; }");
    EXPECT(LANG_PYTHON, "~y@app~..route(~s\"/\"~.)\n~kdef ~ylos~.(~yself~.):  ~c# hier\n"
                        "    ~s\"\"\"Text\n    'mehr'\"\"\"\n    ~kreturn ~sf\"{x}\" ~.+ rb + ~srb'a'~.+~s''");
    EXPECT(LANG_PYTHON, "~.a @ b; c = ~yNone");
    EXPECT(LANG_SQL, "~kSELECT ~.* ~kFrom ~s`a` ~kwhere ~.b = ~s'x\ny''z' ~c-- c\n~kAND ~.d > ~n5~.;");
    EXPECT(LANG_SQL, "~kcreate table ~.x (a ~yINT~.(~n11~.) ~knot ~ynull~.) ~c# y");
}

static void test_shell(void)
{
    EXPECT(LANG_SHELL, "~c#!/bin/sh\n~aA~.=~s\"x ~a$B~s\"~.; ~yecho ~a$A ~.a#b ~c# c");
    EXPECT(LANG_SHELL, "~kfor ~ai ~kin ~.a do; ~kdo ~yecho ~.for in ~a${i}~.; ~kdone");
    EXPECT(LANG_SHELL, "~kif ~.[ ~s'a\\' ~.= b ]; ~kthen\n  ~.ls -la | ~kwhile ~yread ~.x; ~kdo ~.y; ~kdone\n~kfi");
    EXPECT(LANG_SHELL, "~.cat ~k<<EOF ~.> x\n~sa ~a$b\n~s EOFx\n~kEOF\n~yexit ~n1");
    EXPECT(LANG_SHELL, "~kcase ~s\"~a$1~s\" ~kin\n  ~.a) ~yecho ~.x;;\n~kesac");
    EXPECT(LANG_SHELL, "~.cat ~k<<-'E'\n~s$a\n\t~kE\n~.x");
}

static void test_settings(void)
{
    EXPECT(LANG_INI, "~k[a b]\n~c; k\n~aname ~.= ~s\"x\" ~c# y\n~azahl~.=~n64M\n~aan~.=~yOn");
    EXPECT(LANG_INI, "~k---\n~aliste~.:\n  ~k- ~aname~.: Anna's Haus\n    ~azeit~.: ~n12:30\n  ~k- ~ytrue");
    EXPECT(LANG_INI, "~aurl~.: http://a.de/#x\n~s\"a b\"");
    EXPECT(LANG_INI, "~aPFAD~.=~s'C:\\'\n~aB~.=~a${PFAD}~./x");
    EXPECT(LANG_CONF, "~t<Directory \"/x\">\n  ~aOptions ~.Indexes ~yoff\n~t</Directory>");
}

static void test_markdown(void)
{
    EXPECT(LANG_MARKDOWN, "~h# Titel `a`\n~.Text ~b**fett** ~y_und_~. so");
    EXPECT(LANG_MARKDOWN, "~k- ~.a ~y*schräg*~., snake_case_x, ~s`c *d*`~., 2 * 3 * 4");
    EXPECT(LANG_MARKDOWN, "~k1. ~a[Seite]~s(http://x.de/a_b_c)~. und ~shttps://y.de~.)");
    EXPECT(LANG_MARKDOWN, "~k```js\n~s# kein Titel\n\nlet a\n~k```\n~.Ueber");
    EXPECT(LANG_MARKDOWN, "~c> > ~k- ~.a [ ] ~t<br> ~c<!-- x\ny -->~. \\*z\\*\n~k***\n~k====");
    EXPECT(LANG_MARKDOWN, "#hashtag\n####### sieben");
}

static void test_nothing(void)
{
    EXPECT(LANG_NONE, "if (\"a\") // b\n<p>");
}

/* --- Zufälliges --------------------------------------------------------------------------- */

static uint32_t seed = 1;
static uint32_t roll(uint32_t n)
{
    seed = seed * 1664525u + 1013904223u;
    return (seed >> 8) % n;
}

/* Alles, was irgendwo etwas bedeutet, in beliebiger Folge */
static void test_random(void)
{
    /* LANG_PHP_CODE gibt es nur innerhalb von Webseiten. */
    static const char *const pieces[] = {
        "<", ">", "/", "*", "\\", "\"", "'", "`", "$", "{", "}", "(", ")", "[", "]", "#", "@", "&",
        ";", ":", "=", "-", "+", ".", ",", "!", "?", "|", "%", "_", "\n", "\n", "\n", " ", "\t", "\r",
        "a", "0", "1e", "ä", "\xC3", "\xFF", "x-y", "<?php ", "<?=", "?>", "<script>", "</script>",
        "<style>", "</style", "<!--", "-->", "/*", "*/", "//", "${", "\"\"\"", "```", "<<<E", "<<E",
        "E", "url(", "@media ", "a:b", "color: red;", "<![CDATA[", "]]>", "for ", "in", "case ",
        "class ", "#include ", "<a b=", "&amp;", "rb'", "**", "](", "http://", "\\\n", "--", "- ",
    };
    char text[600], out[600];
    for (int round = 0; round < 150000; round++) {
        size_t len = 0;
        for (int n = 1 + (int)roll(60); n > 0 && len < sizeof(text) - 16; n--) {
            const char *piece = pieces[roll(sizeof(pieces) / sizeof(pieces[0]))];
            memcpy(text + len, piece, strlen(piece));
            len += strlen(piece);
        }
        /* Ein Puffer genau in dieser Länge: Liest etwas dahinter, fällt es auf. */
        char *exact = malloc(len);
        memcpy(exact, text, len);
        paint((language_t)roll(LANG_PHP_CODE), exact, len, out);
        free(exact);
        checks++;
    }
    for (int round = 0; round < 30000; round++) {
        char exact[40];
        size_t len = 1 + roll(sizeof(exact));
        for (size_t i = 0; i < len; i++)
            exact[i] = (char)(roll(4) ? 32 + roll(95) : roll(256));
        paint((language_t)roll(LANG_PHP_CODE), exact, len, out);
        checks++;
    }
}

int main(void)
{
    test_names();
    test_html();
    test_php();
    test_css();
    test_js();
    test_programs();
    test_shell();
    test_settings();
    test_markdown();
    test_nothing();
    test_random();
    printf("Farbige Hervorhebung: %d Prüfungen, %d Fehler\n", checks, failures);
    return failures != 0;
}
