#include "shell.h"
#include "apps.h"
#include "block.h"
#include "bootinfo.h"
#include "claude.h"
#include "console.h"
#include "cpu.h"
#include "crypto.h"
#include "fat.h"
#include "fs.h"
#include "gui.h"
#include "http.h"
#include "input.h"
#include "listing.h"
#include "keyfile.h"
#include "memory.h"
#include "net.h"
#include "settings.h"
#include "sftp_tree.h"
#include "sound.h"
#include "storage.h"
#include "string.h"
#include "task.h"
#include "time.h"
#include "update.h"

#include <cpuid.h>

#define LINE_MAX     256
#define HISTORY_MAX  8

/* Zustand einer Shell - es können mehrere gleichzeitig laufen. */
typedef struct {
    char line[LINE_MAX];
    char history[HISTORY_MAX][LINE_MAX];
    int history_count;
    char folder[FS_PATH_MAX];           /* aktueller Ordner; "" ist die oberste Ebene */
    bool for_claude;                    /* was der Befehl ausgibt, liest Claude */
} shell_t;

/* --- Zeileneingabe ---------------------------------------------------------- */

static void prompt(const shell_t *sh)
{
    console_set_color(COLOR_GREEN);
    kprintf("helloos");
    console_set_color(COLOR_DEFAULT);
    kprintf("%s%s> ", *sh->folder ? ":" : "", sh->folder);
}

/* Löscht die sichtbare Zeile; Umlaute belegen zwei Bytes, aber eine Spalte. */
static void erase_line(const char *buf, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (((uint8_t)buf[i] & 0xC0) != 0x80)
            console_putc('\b');
    }
}

static void history_add(shell_t *sh, const char *line)
{
    if (sh->history_count > 0 &&
        strcmp(sh->history[sh->history_count - 1], line) == 0)
        return;
    if (sh->history_count == HISTORY_MAX) {
        memmove(sh->history[0], sh->history[1], (HISTORY_MAX - 1) * LINE_MAX);
        sh->history_count--;
    }
    strlcpy(sh->history[sh->history_count++], line, LINE_MAX);
}

/* Liest eine Zeile; false, wenn die Konsole geschlossen wurde. */
static bool read_line(shell_t *sh)
{
    char *buf = sh->line;
    size_t len = 0;
    int pos = sh->history_count;        /* Position beim Blättern im Verlauf */

    for (;;) {
        int c = console_getchar();

        if (c < 0)
            return false;
        if (c == '\n') {
            console_putc('\n');
            break;
        }
        if (c == 3) {                   /* Strg+C: Eingabe verwerfen */
            kprintf("^C\n");
            len = 0;
            break;
        }
        if (c == 12) {                  /* Strg+L: Bildschirm löschen */
            console_clear();
            prompt(sh);
            console_write(buf, len);
            continue;
        }
        if (c == '\b') {
            if (len == 0)
                continue;
            while (len > 0 && ((uint8_t)buf[len - 1] & 0xC0) == 0x80)
                len--;                  /* UTF-8-Folgebytes */
            if (len > 0)
                len--;
            console_putc('\b');
            continue;
        }
        if (c == KEY_UP || c == KEY_DOWN) {
            if (c == KEY_UP && pos > 0)
                pos--;
            else if (c == KEY_DOWN && pos < sh->history_count)
                pos++;
            else
                continue;
            erase_line(buf, len);
            len = 0;
            if (pos < sh->history_count) {
                strlcpy(buf, sh->history[pos], LINE_MAX);
                len = strlen(buf);
                console_write(buf, len);
            }
            continue;
        }
        if (c < 32 || c == 127 || c >= 0x800)
            continue;                   /* nicht druckbar */

        /* Zeichen als UTF-8 in den Puffer schreiben */
        if (c < 0x80) {
            if (len + 1 >= LINE_MAX)
                continue;
            buf[len++] = (char)c;
            console_putc((char)c);
        } else {
            if (len + 2 >= LINE_MAX)
                continue;
            buf[len++] = (char)(0xC0 | (c >> 6));
            buf[len++] = (char)(0x80 | (c & 0x3F));
            console_write(buf + len - 2, 2);
        }
    }
    buf[len] = '\0';
    return true;
}

/*
 * Trennt das nächste Wort ab und rückt *cursor dahinter. In Anführungszeichen
 * darf es Leerzeichen enthalten: "Meine Bilder/strand 1.jpg".
 */
static char *next_token(char **cursor)
{
    char *s = *cursor;
    while (*s == ' ')
        s++;
    char end = *s == '"' ? '"' : ' ';
    if (end == '"')
        s++;
    char *token = s;
    while (*s && *s != end)
        s++;
    if (*s)
        *s++ = '\0';
    while (*s == ' ')
        s++;
    *cursor = s;
    return token;
}

/* Der letzte Name in einer Zeile: Er darf auch ohne Anführungszeichen Leerzeichen enthalten. */
static char *last_token(char **cursor)
{
    while (**cursor == ' ')
        (*cursor)++;
    if (**cursor == '"')
        return next_token(cursor);
    char *token = *cursor;
    size_t len = strlen(token);
    while (len > 0 && token[len - 1] == ' ')
        token[--len] = '\0';
    *cursor = token + len;
    return token;
}

/* Macht aus einer Angabe den ganzen Pfad, vom Ordner der Shell aus gesehen. */
static bool path_from(const shell_t *sh, const char *text, char out[FS_PATH_MAX])
{
    if (fs_resolve(sh->folder, text, out))
        return true;
    kprintf("Der Pfad ist zu lang.\n");
    return false;
}

/* --- Befehle ---------------------------------------------------------------- */

struct command {
    const char *name;
    const char *usage;
    const char *help;
    void (*run)(shell_t *sh, char *args);
};

static const struct command commands[];

static void cmd_help(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    kprintf("Verfügbare Befehle:\n");
    for (const struct command *c = commands; c->name; c++) {
        console_set_color(COLOR_CYAN);
        kprintf("  %-22s", c->usage);
        console_set_color(COLOR_DEFAULT);
        kprintf("%s\n", c->help);
    }
}

static void cmd_clear(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    console_clear();
}

static void cmd_echo(shell_t *sh, char *args)
{
    (void)sh;
    kprintf("%s\n", args);
}

static void cmd_info(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    unsigned eax, ebx, ecx, edx;
    char vendor[13] = "unbekannt";
    char brand[49] = "";

    if (__get_cpuid(0, &eax, &ebx, &ecx, &edx)) {
        memcpy(vendor, &ebx, 4);
        memcpy(vendor + 4, &edx, 4);
        memcpy(vendor + 8, &ecx, 4);
        vendor[12] = '\0';
    }
    if (__get_cpuid_max(0x80000000, NULL) >= 0x80000004) {
        unsigned *out = (unsigned *)brand;
        for (unsigned leaf = 0x80000002; leaf <= 0x80000004; leaf++, out += 4)
            __get_cpuid(leaf, &out[0], &out[1], &out[2], &out[3]);
        brand[48] = '\0';
    }
    const char *model = brand;
    while (*model == ' ')
        model++;

    memory_stats_t mem;
    memory_stats(&mem);

    kprintf("System:      %s %s (x86-64, UEFI, Build %u)\n", OS_NAME, OS_VERSION,
            update_current_build());
    kprintf("Prozessor:   %s", vendor);
    if (*model)
        kprintf(" - %s", model);
    kprintf("\n");
    kprintf("Takt (TSC):  %llu MHz\n", boot_info.tsc_hz / 1000000);
    kprintf("Speicher:    %llu MiB nutzbar\n",
            (mem.total_bytes + 512 * 1024) / (1024 * 1024));
    if (gui_available()) {
        int w, h;
        gui_screen_size(&w, &h);
        kprintf("Bildschirm:  %d x %d Pixel\n", w, h);
    } else {
        kprintf("Bildschirm:  keiner (nur serielle Konsole)\n");
    }
    kprintf("Firmware:    %s\n", boot_info.firmware_vendor);
    kprintf("Tastatur:    %s\n", keyboard_layout_name());
}

static void cmd_mem(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    static const char *const types[EFI_MEMORY_TYPE_COUNT] = {
        "reserviert", "Startcode (Code)", "Startcode (Daten)",
        "Firmware beim Start (Code)", "Firmware beim Start (Daten)",
        "Firmware-Laufzeit (Code)", "Firmware-Laufzeit (Daten)", "frei",
        "defekt", "ACPI-Tabellen", "ACPI-Zustand", "Geräte (Speicher)",
        "Geräte (Ports)", "PAL-Code", "nichtflüchtig",
    };
    memory_stats_t mem;
    memory_stats(&mem);

    kprintf("Nutzbarer RAM: %llu MiB\n", mem.total_bytes / (1024 * 1024));
    kprintf("Kernel-Heap:   %llu MiB ab %p\n", mem.heap_size / (1024 * 1024),
            (void *)mem.heap_start);
    kprintf("               davon %llu KiB belegt (%llu Blöcke)\n",
            (mem.heap_used + 1023) / 1024, mem.heap_blocks);

    /* Speicherkarte der Firmware nach Art zusammenfassen */
    uint64_t pages[EFI_MEMORY_TYPE_COUNT] = { 0 };
    uint32_t regions[EFI_MEMORY_TYPE_COUNT] = { 0 };
    uint8_t *p = (uint8_t *)boot_info.mmap;
    uint8_t *end = p + boot_info.mmap_size;
    for (; p < end; p += boot_info.mmap_desc_size) {
        const efi_memory_descriptor_t *d = (const efi_memory_descriptor_t *)p;
        if (d->type < EFI_MEMORY_TYPE_COUNT) {
            pages[d->type] += d->number_of_pages;
            regions[d->type]++;
        }
    }
    kprintf("\nSpeicherkarte der Firmware:\n");
    for (int i = 0; i < EFI_MEMORY_TYPE_COUNT; i++) {
        if (regions[i])
            kprintf("  %10llu KiB in %3u Bereichen  %s\n", pages[i] * 4,
                    regions[i], types[i]);
    }
}

static void cmd_uptime(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    uint64_t ms = time_ms();
    uint32_t s = (uint32_t)(ms / 1000);
    kprintf("Laufzeit: %02u:%02u:%02u (%llu ms)\n", s / 3600, s / 60 % 60,
            s % 60, ms);
}

static void cmd_date(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    datetime_t now;
    time_now(&now);
    kprintf("%02u.%02u.%u %02u:%02u:%02u\n", now.day, now.month, now.year,
            now.hour, now.minute, now.second);
}

static void cmd_ps(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    static const char *const states[] = {
        "-", "bereit", "läuft", "schläft", "wartet", "beendet",
    };
    task_info_t info[MAX_TASKS];
    int count = task_snapshot(info, MAX_TASKS);

    kprintf("%4s  %-15s %10s  %s\n", "PID", "NAME", "CPU-ZEIT", "ZUSTAND");
    for (int i = 0; i < count; i++) {
        kprintf("%4u  %-15s %5llu.%02u s  %s\n", info[i].pid, info[i].name,
                info[i].cpu_ms / 1000, (uint32_t)(info[i].cpu_ms % 1000 / 10),
                states[info[i].state]);
    }
}

/* Demo-Task: zählt im Sekundentakt und beendet sich dann. */
static void counter_task(void *arg)
{
    uint32_t n = (uint32_t)(uintptr_t)arg;
    for (uint32_t i = 1; i <= n; i++) {
        kprintf("[Zähler, PID %u] %u von %u\n", task_current_pid(), i, n);
        task_sleep(1000);
    }
}

/* Demo-Task: rechnet ohne Pause - zeigt, dass der Kernel Tasks verdrängt. */
static void burn_task(void *arg)
{
    (void)arg;
    volatile uint64_t x = 0;
    for (;;)
        x++;
}

static void cmd_spawn(shell_t *sh, char *args)
{
    (void)sh;
    char *kind = next_token(&args);
    int pid;

    if (strcmp(kind, "counter") == 0) {
        uint32_t n = 5;
        if (*args && (!parse_uint(args, &n) || n == 0 || n > 1000)) {
            kprintf("Anzahl muss zwischen 1 und 1000 liegen.\n");
            return;
        }
        pid = task_create("zaehler", counter_task, (void *)(uintptr_t)n, NULL);
    } else if (strcmp(kind, "burn") == 0) {
        pid = task_create("heizung", burn_task, NULL, NULL);
    } else {
        kprintf("Aufruf: spawn counter [n] | spawn burn\n");
        return;
    }

    if (pid < 0)
        kprintf("Task konnte nicht gestartet werden.\n");
    else
        kprintf("Task gestartet (PID %d).\n", pid);
}

static void cmd_kill(shell_t *sh, char *args)
{
    (void)sh;
    uint32_t pid;
    if (!parse_uint(next_token(&args), &pid)) {
        kprintf("Aufruf: kill <pid>\n");
        return;
    }
    if (pid == 0 || pid == task_current_pid()) {
        kprintf("Leerlauf-Task und die eigene Shell lassen sich nicht beenden.\n");
        return;
    }
    if (task_kill(pid))
        kprintf("Task %u beendet.\n", pid);
    else
        kprintf("Kein laufender Task mit PID %u.\n", pid);
}

static void cmd_start(shell_t *sh, char *args)
{
    (void)sh;
    char *app = next_token(&args);
    if (!gui_available())
        kprintf("Es gibt keinen Bildschirm.\n");
    else if (!gui_launch(app))
        kprintf("Aufruf: start terminal | monitor | malen | info | claude | editor |\n"
                "              transfer | browser | dateien | bilder | einstellungen | aus\n");
}

static void cmd_browse(shell_t *sh, char *args)
{
    (void)sh;
    char *address = next_token(&args);
    if (!gui_available())
        kprintf("Der Browser braucht einen Bildschirm (für Text: \"web <adresse>\").\n");
    else if (!gui_launch_with("browser", address))
        kprintf("Der Browser ließ sich nicht starten.\n");
}

static void cmd_edit(shell_t *sh, char *args)
{
    char *name = last_token(&args), path[FS_PATH_MAX];
    if (!gui_available())
        kprintf("Der Editor braucht einen Bildschirm.\n");
    else if (path_from(sh, name, path) && !gui_launch_with("editor", path))
        kprintf("Der Editor ließ sich nicht starten.\n");
}

/* --- Netzwerk -------------------------------------------------------------------- */

static void cmd_net(shell_t *sh, char *args)
{
    (void)sh;
    char *sub = next_token(&args);
    if (strcmp(sub, "dns") == 0) {
        ip4_t server;
        if (!ip4_parse(next_token(&args), &server)) {
            kprintf("Aufruf: net dns <adresse>\n");
            return;
        }
        net_set_dns(server);
    }

    net_info_t info;
    char text[16];
    net_get_info(&info);
    if (!info.present) {
        kprintf("Keine unterstützte Netzwerkkarte gefunden.\n");
        return;
    }
    kprintf("Karte:       %s\n", info.driver);
    kprintf("MAC-Adresse: %02x:%02x:%02x:%02x:%02x:%02x\n", info.mac[0],
            info.mac[1], info.mac[2], info.mac[3], info.mac[4], info.mac[5]);
    kprintf("Verbindung:  %s\n", info.link ? "aktiv" : "kein Kabel");
    if (info.configured) {
        ip4_format(info.ip, text);
        kprintf("IP-Adresse:  %s\n", text);
        ip4_format(info.netmask, text);
        kprintf("Netzmaske:   %s\n", text);
        ip4_format(info.gateway, text);
        kprintf("Router:      %s\n", text);
    } else {
        kprintf("IP-Adresse:  noch keine (warte auf DHCP)\n");
    }
    if (info.dns) {
        ip4_format(info.dns, text);
        kprintf("DNS-Server:  %s\n", text);
    }
    kprintf("Pakete:      %llu empfangen, %llu gesendet\n", info.rx_packets,
            info.tx_packets);
    if (info.card_stats[0])
        kprintf("Karte zählt: %s\n", info.card_stats);
}

/* Prüft, ob das Netz bereit ist, und meldet es sonst dem Benutzer. */
static bool need_network(void)
{
    net_info_t info;
    net_get_info(&info);
    if (!info.present)
        kprintf("Keine unterstützte Netzwerkkarte gefunden.\n");
    else if (!info.configured)
        kprintf("Das Netzwerk ist noch nicht bereit (siehe \"net\").\n");
    return info.configured;
}

static void cmd_ping(shell_t *sh, char *args)
{
    (void)sh;
    char *host = next_token(&args);
    ip4_t target;
    char text[16];

    if (!*host) {
        kprintf("Aufruf: ping <name oder adresse>\n");
        return;
    }
    if (!need_network())
        return;
    if (!net_resolve(host, &target)) {
        kprintf("Name nicht auflösbar: %s\n", host);
        return;
    }
    ip4_format(target, text);
    kprintf("Ping an %s (%s):\n", host, text);

    int answered = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t ms;
        if (net_ping(target, 2000, &ms)) {
            kprintf("  Antwort von %s: Zeit=%u ms\n", text, ms);
            answered++;
        } else {
            kprintf("  keine Antwort\n");
        }
        if (i < 3)
            task_sleep(500);
    }
    kprintf("%d von 4 Paketen beantwortet.\n", answered);
}

static void cmd_dns(shell_t *sh, char *args)
{
    (void)sh;
    char *name = next_token(&args);
    ip4_t ip;
    char text[16];

    if (!*name) {
        kprintf("Aufruf: dns <name>\n");
        return;
    }
    if (!need_network())
        return;
    if (!net_resolve(name, &ip)) {
        kprintf("Name nicht auflösbar: %s\n", name);
        return;
    }
    ip4_format(ip, text);
    kprintf("%s hat die Adresse %s\n", name, text);
}

/* Gibt HTML als lesbaren Text aus: ohne Tags, Skripte und Leerraum-Wüsten. */
static void print_as_text(const char *html, size_t length, int max_lines)
{
    static const char *const hidden[] = { "script", "style", "head", NULL };
    static const char *const breaks[] = {
        "p", "br", "div", "li", "tr", "h1", "h2", "h3", "h4", "h5", "h6",
        "title", "section", "article", "ul", "ol", "table", NULL,
    };
    const char *p = html, *end = html + length;
    const char *skip_until = NULL;      /* Name des Tags, das den Bereich beendet */
    int lines = 0, column = 0;
    bool space = false, newline = false;

    while (p < end && lines < max_lines) {
        if (*p == '<') {
            /* Tagnamen herauslösen */
            const char *q = p + 1;
            bool closing = *q == '/';
            q += closing;
            char name[12];
            size_t n = 0;
            while (q < end && n + 1 < sizeof(name) &&
                   (((*q | 0x20) >= 'a' && (*q | 0x20) <= 'z') ||
                    (*q >= '0' && *q <= '9')))
                name[n++] = (char)(*q++ | 0x20);
            name[n] = '\0';
            while (q < end && *q != '>')
                q++;
            p = q < end ? q + 1 : end;

            if (skip_until) {
                if (closing && strcmp(name, skip_until) == 0)
                    skip_until = NULL;
                continue;
            }
            for (int i = 0; hidden[i] && !closing; i++) {
                if (strcmp(name, hidden[i]) == 0)
                    skip_until = hidden[i];
            }
            for (int i = 0; breaks[i]; i++) {
                if (strcmp(name, breaks[i]) == 0)
                    newline = true;
            }
            continue;
        }
        if (skip_until) {
            p++;
            continue;
        }

        char c = *p++;
        const char *replacement = NULL;
        if (c == '&') {                 /* die häufigsten HTML-Kürzel */
            static const struct {
                const char *code;
                const char *text;
            } entities[] = {
                { "amp;", "&" }, { "lt;", "<" }, { "gt;", ">" },
                { "quot;", "\"" }, { "nbsp;", " " }, { "#39;", "'" },
                { "auml;", "ä" }, { "ouml;", "ö" }, { "uuml;", "ü" },
                { "Auml;", "Ä" }, { "Ouml;", "Ö" }, { "Uuml;", "Ü" },
                { "szlig;", "ß" },
            };
            for (unsigned i = 0; i < sizeof(entities) / sizeof(entities[0]); i++) {
                size_t n = strlen(entities[i].code);
                if ((size_t)(end - p) >= n && memcmp(p, entities[i].code, n) == 0) {
                    replacement = entities[i].text;
                    c = replacement[0];
                    p += n;
                    break;
                }
            }
        }
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            space = true;
            continue;
        }

        /* Zeilen an Wortgrenzen umbrechen, sehr lange Wörter notfalls hart */
        bool wrap = (space && column >= 68) ||
                    (column >= 78 && ((uint8_t)c & 0xC0) != 0x80);
        if ((newline || wrap) && column > 0) {
            console_putc('\n');
            lines++;
            column = 0;
        } else if (space && column > 0) {
            console_putc(' ');
            column++;
        }
        newline = space = false;
        if (replacement) {
            kprintf("%s", replacement);
            column++;
            continue;
        }
        console_putc(c);
        if (((uint8_t)c & 0xC0) != 0x80)
            column++;                   /* UTF-8-Folgebytes zählen nicht */
    }
    if (column > 0)
        console_putc('\n');
    if (p < end)
        kprintf("[... gekürzt, insgesamt %zu Bytes]\n", length);
}

static void cmd_web(shell_t *sh, char *args)
{
    (void)sh;
    char *url = next_token(&args);
    if (!*url) {
        kprintf("Aufruf: web <adresse>   z. B. web http://example.com\n");
        return;
    }
    if (!need_network())
        return;

    http_response_t response;
    if (!http_get(url, 512 * 1024, &response)) {
        kprintf("Fehler: %s\n", response.error);
        return;
    }
    console_set_color(COLOR_CYAN);
    kprintf("Status %d, %zu Bytes, %s\n", response.status, response.length,
            response.content_type[0] ? response.content_type : "Typ unbekannt");
    console_set_color(COLOR_DEFAULT);
    print_as_text(response.body, response.length, 40);
    kfree(response.body);
}

static void warn_if_unsaved(const char *name);
static void cmd_ls(shell_t *sh, char *args);
static void cmd_cd(shell_t *sh, char *args);

static void cmd_get(shell_t *sh, char *args)
{
    char *url = next_token(&args);
    char *name = last_token(&args), path[FS_PATH_MAX];
    if (!*url || !*name) {
        kprintf("Aufruf: get <adresse> <datei>\n");
        return;
    }
    if (!path_from(sh, name, path) || !need_network())
        return;

    http_response_t response;
    if (!http_get(url, 4 * 1024 * 1024, &response)) {
        kprintf("Fehler: %s\n", response.error);
        return;
    }
    int err = response.status == 200 ? fs_write(path, response.body, response.length, false)
                                     : FS_OK;
    if (response.status != 200)
        kprintf("Der Server antwortet mit Status %d.\n", response.status);
    else if (err != FS_OK)
        kprintf("Datei konnte nicht gespeichert werden: %s.\n", fs_error_text(err));
    else {
        kprintf("%zu Bytes in %s gespeichert.\n", response.length, path);
        warn_if_unsaved(path);
    }
    kfree(response.body);
}

static void cmd_update(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    update_info_t info;
    update_get_info(&info);
    kprintf("Laufende Version: %s %s, Build %u\n", OS_NAME, OS_VERSION, info.build);
    kprintf("Update-Quelle:    %s\n", info.url);
    if (!info.enabled) {
        kprintf("Stand:            %s\n", info.state);
        return;
    }

    if (update_check(true)) {
        static char notes[2048];
        update_get_info(&info);
        update_available_notes(notes, sizeof(notes));
        if (notes[0]) {
            console_set_color(COLOR_CYAN);
            kprintf("\nDas ist neu in Build %u:\n", info.available_build);
            console_set_color(COLOR_DEFAULT);
            kprintf("%s\n\n", notes);
        }
        /* Installiert wird nur nach ausdrücklicher Zustimmung. */
        kprintf("Build %u jetzt installieren? (j/n) ", info.available_build);
        int answer = console_getchar();
        kprintf("%s\n", answer == 'j' || answer == 'J' ? "ja" : "nein");
        if (answer == 'j' || answer == 'J')
            update_install(true);
        else
            kprintf("Nicht installiert. \"update\" fragt jederzeit wieder.\n");
    }
    update_get_info(&info);
    if (info.installed_build)
        kprintf("Mit \"reboot\" startet HelloOS in der neuen Version.\n");
}

static void cmd_news(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    const char *notes = update_release_notes();
    kprintf("%s\n", notes[0] ? notes : "Für diese Version gibt es keine Beschreibung.");
}

/* Das Startprotokoll: die Meldungen der Treiber; "log fenster" öffnet es als Fenster. */
static void cmd_log(shell_t *sh, char *args)
{
    (void)sh;
    if (strcmp(args, "fenster") == 0) {
        if (!gui_launch("diagnose"))
            kprintf("Das geht nur mit der grafischen Oberfläche.\n");
        return;
    }
    char line[KLOG_WIDTH];
    int count = klog_count();
    for (int i = 0; i < count; i++) {
        klog_line(i, line, sizeof(line));
        kprintf("%s\n", line);
    }
}

static void cmd_disk(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    int count = 0;
    for (int i = 0; i < BLOCK_DEVICES_MAX; i++) {
        block_device_t *dev = block_get(i);
        fat_t fs;
        fat_file_t file;
        if (!dev)
            continue;
        count++;
        kprintf("%s: %llu MiB%s\n", dev->name, dev->sectors / 2048,
                dev->internal ? ", fest eingebaut" : "");
        int volumes = 0;
        for (int n = 0; n < 16 && fat_mount_nth(&fs, dev, n); n++, volumes++) {
            char label[12];
            fat_label(&fs, label);
            kprintf("  FAT32 \"%s\" ab Sektor %llu, %llu MiB", label, fs.start,
                    fs.sectors / 2048);
            if (fat_find(&fs, "EFI/BOOT/BOOTX64.EFI", &file))
                kprintf(", Startdatei EFI/BOOT/BOOTX64.EFI: %u Bytes", file.size);
            kprintf("\n");
            fat_unmount(&fs);
        }
        if (volumes == 0)
            kprintf("  kein FAT32-Dateisystem gefunden\n");
        if (dev->internal && dev->write_count == 0)
            kprintf("  schreibgeschützt (keine HelloOS-Partition in Benutzung)\n");
        else if (dev->internal)
            kprintf("  Schreiben erlaubt nur in der HelloOS-Partition: Sektor %llu bis %llu\n",
                    dev->write_first, dev->write_first + dev->write_count - 1);
    }
    if (count == 0)
        kprintf("Kein Datenträger gefunden.\n");
    bool internal = false;
    const char *name = storage_home_name(&internal);
    if (name)
        kprintf("HelloOS speichert auf: %s%s\n", name,
                internal ? " (eigene Partition auf der internen Platte)" : " (USB-Stick)");
}

/* --- Claude im Terminal ---------------------------------------------------------------- */

static claude_chat_t *shell_chat;       /* ein gemeinsames Gespräch für alle Terminals */

static void shell_claude_text(void *ctx, const char *text)
{
    (void)ctx;
    console_set_color(COLOR_YELLOW);
    kprintf("Claude: ");
    console_set_color(COLOR_DEFAULT);
    kprintf("%s\n", text);
}

static void shell_claude_note(void *ctx, const char *text)
{
    (void)ctx;
    console_set_color(COLOR_CYAN);
    kprintf("[%s]\n", text);
    console_set_color(COLOR_DEFAULT);
}

static bool shell_claude_confirm(void *ctx, const char *command)
{
    (void)ctx;
    kprintf("Claude möchte ausführen: %s\nErlauben? (j/n) ", command);
    int answer = console_getchar();
    bool yes = answer == 'j' || answer == 'J';
    kprintf("%s\n", yes ? "ja" : "nein");
    return yes;
}

static void cmd_claude(shell_t *sh, char *args)
{
    (void)sh;
    char hint[48];
    char *rest = args;
    char *word = next_token(&rest);

    if (strcmp(word, "key") == 0 && *rest) {
        claude_set_key(rest);
        kprintf(claude_has_key() ? "Der Schlüssel ist für diese Sitzung hinterlegt.\n"
                                 : "Das sieht nicht nach einem gültigen Schlüssel aus.\n");
        return;
    }
    if (strcmp(word, "modell") == 0 && *rest) {
        claude_set_model(next_token(&rest));
        kprintf("Modell: %s\n", claude_model());
        return;
    }
    if (strcmp(word, "effort") == 0 && *rest) {
        if (!claude_set_effort(next_token(&rest)))
            kprintf("Möglich sind: low, medium, high, xhigh, max\n");
        else
            kprintf("Gründlichkeit: %s\n", claude_effort());
        return;
    }
    if (strcmp(word, "neu") == 0 && !*rest) {
        /*
         * Arbeitet gerade ein anderes Terminal damit (oder wurde es mittendrin
         * geschlossen), bleibt das alte Gespräch einfach liegen.
         */
        if (!claude_chat_busy(shell_chat))
            claude_chat_free(shell_chat);
        shell_chat = NULL;
        kprintf("Neues Gespräch.\n");
        return;
    }
    if (!*word) {
        claude_key_hint(hint, sizeof(hint));
        kprintf("Aufruf: claude <frage>      mit Claude sprechen\n"
                "        claude neu          neues Gespräch beginnen\n"
                "        claude key <k>      API-Schlüssel hinterlegen\n"
                "        claude modell <m>   Modell wählen\n"
                "        claude effort <e>   Gründlichkeit: low, medium, high ...\n\n"
                "Schlüssel: %s\nModell:    %s\nGründlichkeit: %s\n",
                hint, claude_model(), claude_effort());
        return;
    }

    if (!need_network())
        return;
    if (!shell_chat)
        shell_chat = claude_chat_new();
    if (!shell_chat) {
        kprintf("Nicht genug Speicher.\n");
        return;
    }

    /* next_token() hat hinter dem ersten Wort getrennt - das rückgängig machen */
    if (*rest)
        word[strlen(word)] = ' ';
    claude_ui_t ui = { shell_claude_text, shell_claude_note, shell_claude_confirm, NULL };
    char error[200];
    if (!claude_send(shell_chat, word, &ui, error, sizeof(error))) {
        kprintf("Fehler: %s\n", error);
        if (!claude_has_key())
            kprintf("Schlüssel hinterlegen: \"claude key <schlüssel>\" oder eine Datei\n"
                    "claude.key im Hauptverzeichnis des HelloOS-Datenträgers.\n");
    }
}

/* --- Dateien übertragen (SFTP) ------------------------------------------------------ */

static bool yes_no(void)
{
    int answer = console_getchar();
    bool yes = answer == 'j' || answer == 'J';
    kprintf("%s\n", yes ? "ja" : "nein");
    return yes;
}

/* Fragt beim ersten Verbinden (oder nach einem Wechsel), ob der Server der richtige ist. */
static bool sftp_trust(void *ctx, const char *server, const char *type,
                       const char *fingerprint, bool changed)
{
    (void)ctx;
    if (changed) {
        console_set_color(COLOR_RED);
        kprintf("ACHTUNG: Der Schlüssel von %s hat sich geändert!\n", server);
        console_set_color(COLOR_DEFAULT);
        kprintf("Das passiert, wenn der Server neu eingerichtet wurde - oder wenn sich\n"
                "jemand zwischen dich und den Server geschaltet hat. Im Zweifel abbrechen\n"
                "und beim Anbieter nachfragen.\n");
    } else {
        kprintf("Mit %s wird zum ersten Mal verbunden.\n", server);
    }
    kprintf("Fingerabdruck des Serverschlüssels (%s):\n  %s\n", type, fingerprint);
    kprintf(changed ? "Trotzdem verbinden und den neuen Schlüssel merken? (j/n) "
                    : "Stimmt er mit der Angabe deines Anbieters überein? (j/n) ");
    return yes_no();
}

/*
 * Liest eine Zeile, ohne sie anzuzeigen (außer mit show); false bei Abbruch.
 * early_enter: Ein Enter gleich zu Beginn gilt nicht - es gehört noch zu der
 * Frage davor, bei der ein "j" genügt hätte.
 */
static bool read_answer(char *out, size_t size, bool show, bool early_enter)
{
    const uint64_t asked = time_ms();
    size_t len = 0;
    for (;;) {
        int c = console_getchar();
        if (c < 0 || c == 3) {
            memset(out, 0, size);
            kprintf("\n");
            return false;
        }
        if (c == '\n' && early_enter && len == 0 && time_ms() - asked < 1000)
            continue;
        if (c == '\n')
            break;
        const size_t before = len;
        if (c == '\b') {
            while (len > 0 && ((uint8_t)out[len - 1] & 0xC0) == 0x80)
                len--;
            if (len > 0)
                len--;
            if (show && len < before)
                kprintf("\b \b");
        } else if (c >= 32 && c < 0x80 && c != 127 && len + 1 < size) {
            out[len++] = (char)c;
        } else if (c >= 0x80 && c < 0x800 && len + 2 < size) {
            out[len++] = (char)(0xC0 | (c >> 6));
            out[len++] = (char)(0x80 | (c & 0x3F));
        }
        if (show && len > before)
            console_write(out + before, len - before);
    }
    out[len] = '\0';
    kprintf("\n");
    return true;
}

static bool read_secret(char *out, size_t size)
{
    return read_answer(out, size, false, false);
}

/* Der Server will zur Anmeldung noch etwas wissen. */
static bool sftp_ask(void *ctx, const char *about, const char *question, bool secret, char *answer,
                     size_t size)
{
    char text[200];
    (void)ctx;
    strlcpy(text, question, sizeof(text));
    const size_t n = strlen(text);
    if (n > 0 && text[n - 1] == ':')
        text[n - 1] = '\0';
    kprintf("%s\n%s%s: ", about, text, secret ? " (wird nicht angezeigt)" : "");
    return read_answer(answer, size, !secret, true);
}

/* Zeigt, was sich beim Übertragen tut: Prozente, bei mehreren Dateien auch die Namen. */
typedef struct {
    const tree_item_t *item;            /* hierzu steht schon etwas da */
    bool open;                          /* ... und die Zeile ist noch nicht zu Ende */
    int percent;
    uint64_t before, asked;             /* fertige Bytes davor; wann nach Strg+C gesehen wurde */
} sftp_view_t;

static bool sftp_watch(void *ctx, const tree_t *t)
{
    sftp_view_t *view = ctx;
    const tree_item_t *item = t->now;
    if (item && item != view->item) {
        if (view->open)
            kprintf("\n");
        view->item = item;
        view->percent = 0;
        view->before = t->bytes_done;
        view->open = t->files > 1 && !item->folder;
        if (view->open)
            kprintf("  %s", item->here && !t->upload ? item->here : item->there);
    }
    if (item && !t->deleting && item->size >= 512 * 1024) {     /* kleine Dateien sind sofort fertig */
        const int percent = (int)((t->bytes_done - view->before) * 100 / item->size);
        for (; view->percent + 25 <= percent; view->open = true) {
            view->percent += 25;
            kprintf(" %d%%", view->percent);
        }
    }
    const uint64_t now = time_ms();
    if (now - view->asked < 100)
        return true;
    view->asked = now;
    return !console_interrupted();
}

/*
 * Holt etwas vom Server oder legt es dort ab: eine Datei oder einen Ordner mit
 * allem darin. Eine einzelne Datei wird ohne Rückfrage ersetzt - sie wurde ja
 * genannt; bei einem Ordner ist nicht zu sehen, was es schon gibt.
 */
static void sftp_exchange(sftp_t *s, bool upload, const char *names, const char *here,
                          const char *there, const char *as)
{
    tree_t t;
    sftp_view_t view = { 0 };
    char text[1000];
    bool replace = true;
    if (!tree_plan(&t, s, upload, names, here, there, as, sftp_watch, &view, text, sizeof(text))) {
        kprintf("Fehler: %s\n", text);
        tree_free(&t);
        return;
    }
    if (t.existing > 0 && t.count > 1) {
        tree_conflicts(&t, text, sizeof(text));
        kprintf("%s\nErsetzen (j), überspringen (n) oder abbrechen (a)? ", text);
        const int key = console_getchar();
        replace = key == 'j' || key == 'J';
        const bool skip = key == 'n' || key == 'N';
        kprintf("%s\n", replace ? "ersetzen" : skip ? "überspringen" : "abbrechen");
        if (!replace && !skip) {
            tree_free(&t);
            return;
        }
    }
    tree_run(&t, s, replace, sftp_watch, &view);
    const bool good = tree_result(&t, text, sizeof(text));
    if (view.open)
        kprintf("\n");
    if (!good)
        console_set_color(COLOR_YELLOW);
    kprintf("%s\n", text);
    console_set_color(COLOR_DEFAULT);
    tree_free(&t);
}

/* Letzter Teil eines Pfads: "/var/www/index.html" -> "index.html" */
static const char *base_name(const char *path)
{
    const char *base = path;
    for (const char *p = path; *p; p++) {
        if (*p == '/' && p[1])
            base = p + 1;
    }
    return base;
}

/*
 * Löscht etwas auf dem Server: eine Datei gleich, einen Ordner mit allem darin
 * erst nach einer Rückfrage.
 */
static void sftp_delete(sftp_t *s, const char *cwd, char *path, size_t path_size)
{
    tree_t t;
    sftp_view_t view = { 0 };
    sftp_entry_t info;
    char text[1000], meaning[500];
    size_t len = strlen(path);
    while (len > 1 && path[len - 1] == '/')
        path[--len] = '\0';
    if (!sftp_lstat(s, path, &info) || (!info.directory && !sftp_remove(s, path))) {
        kprintf("Fehler: %s\n", sftp_error(s));
        return;
    }
    if (!info.directory)
        return;

    /* Der wahre Pfad: Hinter "x/.." oder "." steckt vielleicht der Ordner, in dem man gerade ist. */
    if (!sftp_realpath(s, path, text, sizeof(text))) {
        kprintf("Fehler: %s\n", sftp_error(s));
        return;
    }
    strlcpy(path, text, path_size);
    len = strcmp(path, "/") ? strlen(path) : 0;
    if (strlen(cwd) >= len && memcmp(cwd, path, len) == 0 && (!cwd[len] || cwd[len] == '/' || !len)) {
        kprintf("In diesem Ordner bist du gerade - geh erst mit cd heraus.\n");
        return;
    }
    char folder[1024], name[260];
    sftp_join(path, "..", folder, sizeof(folder));
    ksnprintf(name, sizeof(name), "%s/", base_name(path));
    if (!tree_plan_delete(&t, s, name, folder, sftp_watch, &view, text, sizeof(text))) {
        kprintf("Fehler: %s\n", text);
        tree_free(&t);
        return;
    }
    tree_delete_question(&t, text, sizeof(text), meaning, sizeof(meaning));
    kprintf("%s\n%s (j/n) ", text, meaning);
    if (yes_no()) {
        tree_delete(&t, s, sftp_watch, &view);
        const bool good = tree_delete_result(&t, text, sizeof(text));
        if (view.open)
            kprintf("\n");
        if (!good)
            console_set_color(COLOR_YELLOW);
        kprintf("%s\n", text);
        console_set_color(COLOR_DEFAULT);
    }
    tree_free(&t);
}

static void sftp_command(shell_t *sh, sftp_t *s, char *cwd, size_t cwd_size, char *line)
{
    char path[1024], other[1024], own[FS_PATH_MAX + 1];
    char *rest = line;
    char *command = next_token(&rest);

    if (strcmp(command, "pwd") == 0) {
        kprintf("%s\n", cwd);
    } else if (strcmp(command, "ls") == 0 || strcmp(command, "dir") == 0) {
        sftp_entry_t *entries;
        int count;
        sftp_join(cwd, last_token(&rest), path, sizeof(path));
        if (!sftp_list(s, path, &entries, &count)) {
            kprintf("Fehler: %s\n", sftp_error(s));
            return;
        }
        for (int i = 0; i < count; i++) {
            if (entries[i].directory)
                kprintf("    <Ordner>  %s/\n", entries[i].name);
            else
                kprintf("%12llu  %s\n", entries[i].size, entries[i].name);
        }
        kprintf("%d Einträge in %s\n", count, path);
        kfree(entries);
    } else if (strcmp(command, "cd") == 0) {
        sftp_entry_t *entries;
        int count;
        sftp_join(cwd, last_token(&rest), path, sizeof(path));
        /* Nur wechseln, wenn sich das Ziel wirklich auflisten lässt. */
        if (!sftp_realpath(s, path, other, sizeof(other)) ||
            !sftp_list(s, other, &entries, &count)) {
            kprintf("Fehler: %s\n", sftp_error(s));
            return;
        }
        kfree(entries);
        strlcpy(cwd, other, cwd_size);
    } else if (strcmp(command, "get") == 0) {
        char *remote = next_token(&rest);
        const char *name = *rest ? last_token(&rest) : NULL;
        if (!*remote) {
            kprintf("Aufruf: get <datei oder ordner auf dem server> [name hier]\n");
            return;
        }
        /* Der Ordner, in dem es liegt, und wie es darin heißt */
        sftp_join(cwd, remote, path, sizeof(path));
        size_t len = strlen(path);
        while (len > 1 && path[len - 1] == '/')
            path[--len] = '\0';
        sftp_join(path, "..", other, sizeof(other));
        ksnprintf(own, sizeof(own), "%s\n", base_name(path));
        sftp_exchange(s, false, own, sh->folder, other, name);
    } else if (strcmp(command, "put") == 0) {
        char *local = next_token(&rest);
        const char *name = *rest ? last_token(&rest) : NULL;
        if (!*local) {
            kprintf("Aufruf: put <datei oder ordner hier> [name auf dem server]\n");
            return;
        }
        if (!fs_resolve(sh->folder, local, path)) {
            kprintf("%s: %s\n", local, fs_error_text(FS_ERR_LONG));
            return;
        }
        ksnprintf(own, sizeof(own), "%s\n", path);
        sftp_exchange(s, true, own, "", cwd, name);
    } else if (strcmp(command, "rm") == 0 || strcmp(command, "mkdir") == 0 ||
               strcmp(command, "rmdir") == 0) {
        const char *name = last_token(&rest);
        if (!*name) {
            kprintf("Aufruf: %s <name>\n", command);
            return;
        }
        sftp_join(cwd, name, path, sizeof(path));
        if (strcmp(command, "rm") == 0)
            sftp_delete(s, cwd, path, sizeof(path));
        else if (!(command[0] == 'm' ? sftp_mkdir(s, path) : sftp_rmdir(s, path)))
            kprintf("Fehler: %s\n", sftp_error(s));
    } else if (strcmp(command, "mv") == 0) {
        char *from = next_token(&rest);
        if (!*from || !*rest) {
            kprintf("Aufruf: mv <alter name> <neuer name>\n");
            return;
        }
        sftp_join(cwd, from, path, sizeof(path));
        sftp_join(cwd, last_token(&rest), other, sizeof(other));
        if (!sftp_rename(s, path, other))
            kprintf("Fehler: %s\n", sftp_error(s));
    } else if (strcmp(command, "lls") == 0) {
        cmd_ls(sh, rest);
    } else if (strcmp(command, "lcd") == 0) {
        cmd_cd(sh, rest);
    } else {
        kprintf("Befehle auf dem Server:\n"
                "  ls [ordner]            auflisten\n"
                "  cd <ordner>, pwd       Ordner wechseln, anzeigen\n"
                "  get <name> [neu]       Datei oder ganzen Ordner holen\n"
                "  put <name> [neu]       eigene Datei oder Ordner auf den Server legen\n"
                "  rm <name>              Datei löschen; Ordner mit allem darin nach Rückfrage\n"
                "  mkdir / rmdir <ordner> Ordner anlegen / leeren Ordner löschen\n"
                "  mv <alt> <neu>         umbenennen\n"
                "  lls, lcd <ordner>      eigene Dateien auflisten, eigenen Ordner wechseln\n"
                "  ende                   Verbindung trennen\n"
                "Strg+C bricht ab, was gerade läuft. Namen mit Leerzeichen stehen in \"...\".\n");
    }
}

/* Lädt den Schlüssel und fragt nach seinem Passwort, wenn er eines hat. */
static ssh_key_t *load_key(const shell_t *sh, const char *name)
{
    char path[FS_PATH_MAX], password[128] = "", error[200];
    ssh_key_t *key = NULL;
    if (!path_from(sh, name, path))
        return NULL;
    sshkey_result_t result = keyfile_load(path, NULL, &key, error, sizeof(error));
    if (result == SSHKEY_PROTECTED) {
        kprintf("Passwort des Schlüssels %s (wird nicht angezeigt): ", fs_base_name(path));
        if (!read_secret(password, sizeof(password)))
            return NULL;
        result = keyfile_load(path, password, &key, error, sizeof(error));
        memset(password, 0, sizeof(password));
    }
    if (result != SSHKEY_OK)
        kprintf("Fehler: %s\n", error);
    return key;
}

static void cmd_key(shell_t *sh, char *args)
{
    char password[128], again[128], path[FS_PATH_MAX], error[200], *text;
    size_t size;
    if (*last_token(&args)) {
        kprintf("Aufruf: schluessel\n"
                "Legt im aktuellen Ordner einen neuen Schlüssel an, mit dem du dich ohne\n"
                "Passwort bei einem Server anmelden kannst.\n");
        return;
    }
    kprintf("Passwort, das den neuen Schlüssel schützt (wird nicht angezeigt; leer: keins): ");
    if (!read_secret(password, sizeof(password)))
        return;
    bool same = true;
    if (*password) {
        kprintf("Noch einmal: ");
        same = read_secret(again, sizeof(again)) && strcmp(password, again) == 0;
        memset(again, 0, sizeof(again));
    }
    if (!same)
        kprintf("Das war nicht zweimal dasselbe - es wurde nichts angelegt.\n");
    else if (!keyfile_create(sh->folder, password, path, error, sizeof(error)))
        kprintf("Fehler: %s\n", error);
    else {
        kprintf("Angelegt: %s (geheim - nicht weitergeben)\n"
                "Der Server braucht diese Zeile, sie steht auch in %s.pub:\n", path, path);
        strlcpy(path + strlen(path), ".pub", FS_PATH_MAX - strlen(path));
        if (fs_read(path, &text, &size) == FS_OK) {
            console_write(text, size);
            kfree(text);
        }
        if (!storage_available())
            kprintf("Es gibt keinen Datenträger: Beim Ausschalten ist der Schlüssel weg.\n");
    }
    memset(password, 0, sizeof(password));
}

static void cmd_sftp(shell_t *sh, char *args)
{
    char *target = next_token(&args), *key_name = last_token(&args);
    char *at = NULL, *colon = NULL;
    for (char *p = target; *p; p++) {
        if (*p == '@')
            at = p;                     /* das letzte @ trennt (Benutzernamen mit @ gibt es) */
    }
    for (char *p = at ? at : target; *p; p++) {
        if (*p == ':')
            colon = p;
    }
    uint32_t port = 22;
    if (!at || at == target || !at[1] ||
        (colon && (!parse_uint(colon + 1, &port) || port == 0 || port > 65535))) {
        kprintf("Aufruf: sftp <benutzer>@<server>[:port] [schlüsseldatei]\n"
                "Verbindet verschlüsselt mit einem Server, um Dateien zu holen und\n"
                "abzulegen - etwa die einer Webseite. Mit einer Schlüsseldatei geht es\n"
                "ohne Passwort; \"schluessel\" legt eine an.\n");
        return;
    }
    *at = '\0';
    if (colon)
        *colon = '\0';
    if (!need_network())
        return;

    char password[128] = "";
    ssh_key_t *key = *key_name ? load_key(sh, key_name) : NULL;
    if (*key_name && !key)
        return;
    if (!key) {
        kprintf("Passwort für %s (wird nicht angezeigt): ", target);
        if (!read_secret(password, sizeof(password)))
            return;
    }

    char error[200];
    ssh_options_t options = {
        .host = at + 1, .port = (uint16_t)port, .user = target,
        .password = password, .key = key, .trust = sftp_trust, .ask = sftp_ask,
    };
    kprintf("Verbinde mit %s ...\n", at + 1);
    sftp_t *s = sftp_connect(&options, error, sizeof(error));
    memset(password, 0, sizeof(password));
    sshkey_free(key);
    if (!s) {
        kprintf("Fehler: %s\n", error);
        return;
    }

    char cwd[1024];
    if (!sftp_realpath(s, ".", cwd, sizeof(cwd)))
        strlcpy(cwd, "/", sizeof(cwd));
    kprintf("Verbunden. \"hilfe\" zeigt die Befehle, \"ende\" trennt.\n");

    shell_t *session = kzalloc(sizeof(*session));   /* eigener Befehlsverlauf */
    while (session && sftp_alive(s)) {
        console_set_color(COLOR_CYAN);
        kprintf("sftp:%s", cwd);
        console_set_color(COLOR_DEFAULT);
        kprintf("> ");
        if (!read_line(session))
            break;
        char *line = session->line;
        while (*line == ' ')
            line++;
        if (!*line)
            continue;
        if (strcmp(line, "ende") == 0 || strcmp(line, "exit") == 0 ||
            strcmp(line, "quit") == 0 || strcmp(line, "bye") == 0)
            break;
        history_add(session, line);
        sftp_command(sh, s, cwd, sizeof(cwd), line);
    }
    if (!sftp_alive(s))
        kprintf("Die Verbindung ist beendet: %s\n", sftp_error(s));
    else
        kprintf("Verbindung getrennt.\n");
    kfree(session);
    sftp_close(s);
}

/* --- Dateien ---------------------------------------------------------------------- */

/* Hinweis, wenn etwas nicht auf dem Stick gesichert werden konnte. */
static void warn_if_unsaved(const char *path)
{
    const file_t *f = fs_find(path);
    if (!f || f->saved)
        return;
    console_set_color(COLOR_YELLOW);
    kprintf(storage_available()
                ? "Hinweis: %s konnte nicht auf dem Datenträger gesichert werden.\n"
                : "Hinweis: %s liegt nur im Arbeitsspeicher - kein Datenträger zum "
                  "Sichern gefunden.\n", f->path);
    console_set_color(COLOR_DEFAULT);
}

/* Meldet, warum etwas mit einer Datei nicht ging. */
static void file_error(int err, const char *name)
{
    if (err == FS_ERR_NOT_FOUND)
        kprintf("Datei nicht gefunden: %s\n", name);
    else if (err == FS_ERR_IS_FOLDER)
        kprintf("%s ist ein Ordner.\n", name);
    else if (err == FS_ERR_NAME)
        kprintf("Ungültiger Name (höchstens %d Zeichen, ohne / \\ : * ? \" < > |).\n",
                FS_NAME_MAX - 1);
    else if (err == FS_ERR_FULL)
        kprintf("Es gibt schon %d Dateien und Ordner - mehr geht nicht.\n", FS_MAX_FILES);
    else
        kprintf("%s: %s.\n", name, fs_error_text(err));
}

static void ls_line(const listed_t *item, const char *note)
{
    if (item->folder)
        kprintf("%14s  %s/%s\n", "<Ordner>", item->name, note);
    else
        kprintf("%8u Bytes  %s%s\n", (uint32_t)item->size, item->name, note);
}

static void cmd_ls(shell_t *sh, char *args)
{
    char path[FS_PATH_MAX];
    char *name = last_token(&args);
    if (!path_from(sh, name, path))
        return;
    if (!fs_is_folder(path)) {
        const file_t *f = fs_find(path);
        if (f)
            kprintf("%8u Bytes  %s\n", (uint32_t)f->size, f->path);
        else
            kprintf("Ordner nicht gefunden: %s\n", name);
        return;
    }
    listed_t *items = kmalloc(FS_MAX_FILES * sizeof(*items));
    if (!items) {
        kprintf("Nicht genug Speicher.\n");
        return;
    }
    int count = list_folder(path, false, SORT_NAME, false, items, FS_MAX_FILES), folders = 0;
    for (int i = 0; i < count; i++) {
        folders += items[i].folder;
        ls_line(&items[i], items[i].saved || items[i].builtin ? "" : "   (nicht gesichert)");
    }
    kfree(items);
    kprintf("%d Datei(en)", count - folders);
    if (folders)
        kprintf(", %d Ordner", folders);
    if (storage_available())
        kprintf(", gesichert auf dem Datenträger im Ordner %s%s%s\n", STORAGE_FILES,
                *path ? "/" : "", path);
    else
        kprintf(" - kein Datenträger zum Sichern gefunden\n");
    int unseen = fs_unseen(path, false);
    if (unseen)
        kprintf("%d weitere lassen sich nicht anzeigen (zu viele oder zu langer Name).\n", unseen);
}

static void cmd_cd(shell_t *sh, char *args)
{
    char path[FS_PATH_MAX];
    char *name = last_token(&args);
    if (!path_from(sh, *name ? name : "/", path))
        return;
    const file_t *f = fs_find(path);
    if (!fs_is_folder(path))
        kprintf(f ? "%s ist kein Ordner.\n" : "Ordner nicht gefunden: %s\n", name);
    else
        strlcpy(sh->folder, f ? f->path : "", sizeof(sh->folder));
}

static void cmd_mkdir(shell_t *sh, char *args)
{
    char path[FS_PATH_MAX];
    char *name = last_token(&args);
    if (!*name) {
        kprintf("Aufruf: mkdir <ordner>\n");
        return;
    }
    if (!path_from(sh, name, path))
        return;
    int err = fs_make_folder(path);
    if (err != FS_OK)
        file_error(err, name);
    else
        warn_if_unsaved(path);
}

static void cmd_cat(shell_t *sh, char *args)
{
    char *name = last_token(&args), path[FS_PATH_MAX];
    if (!*name) {
        kprintf("Aufruf: cat <datei>\n");
        return;
    }
    if (!path_from(sh, name, path))
        return;
    char *data;
    size_t size;
    int err = fs_read(path, &data, &size);
    if (err != FS_OK) {
        file_error(err, name);
        return;
    }
    if (sh->for_claude && sshkey_is_secret(data, size)) {
        kprintf("%s ist ein geheimer Schlüssel. Den bekommt Claude nicht zu sehen.\n", name);
    } else {
        console_write(data, size);
        if (size > 0 && data[size - 1] != '\n')
            console_putc('\n');
    }
    kfree(data);
}

static void cmd_sha256(shell_t *sh, char *args)
{
    char *name = last_token(&args), path[FS_PATH_MAX];
    char *data;
    size_t size;
    if (!*name) {
        kprintf("Aufruf: sha256 <datei>\n");
        return;
    }
    if (!path_from(sh, name, path))
        return;
    int err = fs_read(path, &data, &size);
    if (err != FS_OK) {
        file_error(err, name);
        return;
    }
    uint8_t hash[32];
    sha256(data, size, hash);
    kfree(data);
    for (int i = 0; i < 32; i++)
        kprintf("%02x", hash[i]);
    kprintf("  %s\n", name);
}

static void write_file(const shell_t *sh, char *args, bool append)
{
    char *name = next_token(&args), path[FS_PATH_MAX];
    if (!*name || !*args) {
        kprintf("Aufruf: %s <datei> <text>\n", append ? "append" : "write");
        return;
    }
    if (!path_from(sh, name, path))
        return;
    /* Text und Zeilenende in einem Rutsch - sonst würde zweimal gesichert. */
    char text[LINE_MAX + 1];
    ksnprintf(text, sizeof(text), "%s\n", args);
    int err = fs_write(path, text, strlen(text), append);
    if (err == FS_OK)
        warn_if_unsaved(path);
    else
        file_error(err, name);
}

static void cmd_write(shell_t *sh, char *args)
{
    write_file(sh, args, false);
}

static void cmd_append(shell_t *sh, char *args)
{
    write_file(sh, args, true);
}

static void cmd_rm(shell_t *sh, char *args)
{
    char *name = last_token(&args), path[FS_PATH_MAX];
    if (!*name) {
        kprintf("Aufruf: rm <datei>\n");
        return;
    }
    if (!path_from(sh, name, path))
        return;
    int err = fs_remove(path);
    if (err == FS_ERR_NOT_EMPTY)
        kprintf("Der Ordner ist nicht leer. Samt Inhalt nimmt ihn: papierkorb hinein %s\n", name);
    else if (err != FS_OK)
        file_error(err, name);
}

static void cmd_ren(shell_t *sh, char *args)
{
    char from[FS_PATH_MAX], folder[FS_PATH_MAX], to[FS_PATH_MAX];
    char *name = next_token(&args), *new_name = last_token(&args);
    if (!*name || !*new_name) {
        kprintf("Aufruf: ren <datei> <neuer name>\n");
        return;
    }
    if (fs_base_name(new_name) != new_name) {
        kprintf("Das ist kein Name, sondern ein Pfad - zum Verschieben gibt es mv.\n");
        return;
    }
    if (!path_from(sh, name, from))
        return;
    fs_parent(from, folder);
    int err = fs_join(folder, new_name, to) ? fs_move(from, to) : FS_ERR_LONG;
    if (err != FS_OK) {
        kprintf("Umbenennen geht nicht: %s\n", fs_error_text(err));
        return;
    }
    kprintf("%s heißt jetzt %s.\n", name, new_name);
    warn_if_unsaved(to);
}

/* mv und cp: Ist das Ziel ein vorhandener Ordner, kommt es dort hinein. */
static void move_or_copy(const shell_t *sh, char *args, bool move)
{
    char from[FS_PATH_MAX], to[FS_PATH_MAX];
    char *source = next_token(&args), *target = last_token(&args);
    if (!*source || !*target) {
        kprintf("Aufruf: %s <datei oder ordner> <ziel>\n", move ? "mv" : "cp");
        return;
    }
    if (!path_from(sh, source, from) || !path_from(sh, target, to))
        return;
    int err = FS_OK;
    if (!*from)
        err = FS_ERR_INSIDE;            /* die oberste Ebene selbst */
    else if (fs_is_folder(to) && !fat_same_name(from, to) &&
             !fs_join(to, fs_base_name(from), to))
        err = FS_ERR_LONG;
    if (err == FS_OK)
        err = move ? fs_move(from, to) : fs_copy(from, to);
    if (err != FS_OK) {
        kprintf("%s geht nicht: %s\n", move ? "Verschieben" : "Kopieren", fs_error_text(err));
        return;
    }
    kprintf("%s nach /%s\n", move ? "Verschoben" : "Kopiert", to);
    warn_if_unsaved(to);
}

static void cmd_mv(shell_t *sh, char *args)
{
    move_or_copy(sh, args, true);
}

static void cmd_cp(shell_t *sh, char *args)
{
    move_or_copy(sh, args, false);
}

static void show_trash(void)
{
    int files = 0, folders = 0;
    for (int i = 0; i < FS_MAX_FILES; i++) {
        char origin[FS_PATH_MAX], note[FS_PATH_MAX + 16] = "";
        const file_t *f = fs_trash_entry(i);
        if (!f)
            continue;
        listed_t item = { .folder = f->folder, .size = f->size };
        strlcpy(item.name, f->path, sizeof(item.name));
        fs_trash_origin(i, origin);
        fs_parent(origin, origin);
        if (*origin)
            ksnprintf(note, sizeof(note), "   (aus %s)", origin);
        ls_line(&item, note);
        folders += item.folder;
        files += !item.folder;
    }
    kprintf("%d Datei(en)", files);
    if (folders)
        kprintf(" und %d Ordner", folders);
    kprintf(" im Papierkorb\n");
}

static void cmd_trash(shell_t *sh, char *args)
{
    char path[FS_PATH_MAX];
    char *what = next_token(&args);
    char *name = last_token(&args);
    if (!*what) {
        show_trash();
    } else if (strcmp(what, "leeren") == 0) {
        int left, gone = fs_empty_trash(&left);
        kprintf("Papierkorb geleert (%d endgültig gelöscht).\n", gone);
        if (left)
            kprintf("%d ließ sich nicht löschen: %s.\n", left, fs_error_text(FS_ERR_UNSEEN));
    } else if (*name && strcmp(what, "hinein") == 0) {
        if (!path_from(sh, name, path))
            return;
        int err = fs_trash(path);
        if (err == FS_OK)
            kprintf("%s liegt im Papierkorb.\n", name);
        else
            kprintf("Das geht nicht: %s\n", fs_error_text(err));
    } else if (*name && strcmp(what, "zurück") == 0) {
        int err = fs_restore(name, path);
        if (err == FS_OK)
            kprintf("%s ist wieder da.\n", path);
        else
            kprintf("Das geht nicht: %s\n", fs_error_text(err));
    } else {
        kprintf("Aufruf: papierkorb                    zeigt, was darin liegt\n"
                "        papierkorb hinein <datei>     legt eine Datei oder einen Ordner hinein\n"
                "        papierkorb zurück <datei>     holt sie dorthin zurück, wo sie war\n"
                "        papierkorb leeren             löscht alles darin endgültig\n");
    }
}

static void cmd_keymap(shell_t *sh, char *args)
{
    (void)sh;
    char *name = next_token(&args);
    if (!*name)
        kprintf("Aktuelle Tastaturbelegung: %s\n", keyboard_layout_name());
    else if (setting_set_name(SET_KEYBOARD, name))
        kprintf("Tastaturbelegung: %s\n", name);
    else
        kprintf("Unbekannte Belegung. Verfügbar: de, us\n");
}

static void cmd_history(shell_t *sh, char *args)
{
    (void)args;
    for (int i = 0; i < sh->history_count; i++)
        kprintf("%3d  %s\n", i + 1, sh->history[i]);
}

static void cmd_panic(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    kprintf("Löse absichtlich eine Division durch Null aus ...\n");
    __asm__ volatile("xor %%edx, %%edx; xor %%ecx, %%ecx; div %%ecx"
                     : : : "eax", "ecx", "edx", "cc");
}

static void cmd_sound(shell_t *sh, char *args)
{
    (void)sh;
    char *word = next_token(&args);
    uint32_t percent;
    static const struct {
        const char *name;
        sound_id_t id;
    } names[] = {
        { "start", SOUND_STARTUP }, { "ende", SOUND_SHUTDOWN }, { "hinweis", SOUND_NOTIFY },
        { "fehler", SOUND_ERROR }, { "test", SOUND_NOTIFY },
    };

    if (!sound_available()) {
        kprintf("Kein Ton: %s.\n", sound_describe());
        return;
    }
    if (!*word) {
        kprintf("Soundkarte:  %s\n", sound_describe());
        if (sound_volume())
            kprintf("Lautstärke:  %d %%\n", sound_volume());
        else
            kprintf("Lautstärke:  aus (stumm)\n");
        kprintf("Aufruf: sound <0-100> | aus | test | start | hinweis | fehler | ende\n");
        return;
    }
    if (strcmp(word, "aus") == 0) {
        sound_set_volume(0);
        kprintf("Ton aus.\n");
        return;
    }
    if (parse_uint(word, &percent) && percent <= 100) {
        sound_set_volume((int)percent);
        kprintf("Lautstärke: %u %%\n", percent);
        sound_play(SOUND_NOTIFY);
        return;
    }
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(word, names[i].name) == 0) {
            if (sound_volume() == 0)
                kprintf("Der Ton ist ausgeschaltet (\"sound 70\" schaltet ihn ein).\n");
            sound_play(names[i].id);
            return;
        }
    }
    kprintf("Aufruf: sound <0-100> | aus | test | start | hinweis | fehler | ende\n");
}

static void cmd_reboot(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    kprintf("Neustart ...\n");
    power_reboot();
}

static void cmd_shutdown(shell_t *sh, char *args)
{
    (void)sh;
    (void)args;
    kprintf("System wird heruntergefahren. Tschüss!\n");
    power_shutdown();
}

static const struct command commands[] = {
    { "help",     "help",                "Diese Übersicht anzeigen", cmd_help },
    { "info",     "info",                "Systeminformationen", cmd_info },
    { "mem",      "mem",                 "Speicherbelegung und Speicherkarte", cmd_mem },
    { "uptime",   "uptime",              "Laufzeit seit dem Start", cmd_uptime },
    { "date",     "date",                "Datum und Uhrzeit", cmd_date },
    { "ps",       "ps",                  "Laufende Tasks auflisten", cmd_ps },
    { "spawn",    "spawn counter|burn",  "Demo-Task im Hintergrund starten", cmd_spawn },
    { "kill",     "kill <pid>",          "Task beenden", cmd_kill },
    { "start",    "start <programm>",    "Fenster-Programm starten", cmd_start },
    { "log",      "log [fenster]",       "Startprotokoll: Meldungen der Treiber", cmd_log },
    { "net",      "net",                 "Zustand des Netzwerks", cmd_net },
    { "ping",     "ping <ziel>",         "Erreichbarkeit eines Rechners prüfen", cmd_ping },
    { "dns",      "dns <name>",          "Namen in eine Adresse auflösen", cmd_dns },
    { "web",      "web <adresse>",       "Webseite als Text anzeigen", cmd_web },
    { "browse",   "browse [adresse]",    "Webseite im Browser-Fenster öffnen", cmd_browse },
    { "get",      "get <adresse> <datei>", "Datei aus dem Netz laden", cmd_get },
    { "sftp",     "sftp <benutzer>@<server>", "Dateien verschlüsselt mit einem Server austauschen", cmd_sftp },
    { "schluessel", "schluessel",        "Schlüssel für die Anmeldung ohne Passwort anlegen", cmd_key },
    { "claude",   "claude <frage>",      "Mit dem KI-Assistenten Claude sprechen", cmd_claude },
    { "update",   "update",              "Nach Updates suchen (fragt vor der Installation)", cmd_update },
    { "news",     "news",                "Was ist neu in dieser Version", cmd_news },
    { "disk",     "disk",                "Datenträger anzeigen", cmd_disk },
    { "ls",       "ls [ordner]",         "Dateien und Ordner auflisten", cmd_ls },
    { "cd",       "cd [ordner]",         "Ordner wechseln (.. geht eine Ebene hoch)", cmd_cd },
    { "mkdir",    "mkdir <ordner>",      "Ordner anlegen", cmd_mkdir },
    { "cat",      "cat <datei>",         "Datei anzeigen", cmd_cat },
    { "edit",     "edit [datei]",        "Datei im Texteditor öffnen", cmd_edit },
    { "write",    "write <datei> <text>", "Datei (über)schreiben", cmd_write },
    { "append",   "append <datei> <text>", "Zeile an Datei anhängen", cmd_append },
    { "rm",       "rm <datei>",          "Datei oder leeren Ordner endgültig löschen", cmd_rm },
    { "ren",      "ren <datei> <neu>",   "Datei oder Ordner umbenennen", cmd_ren },
    { "mv",       "mv <datei> <ziel>",   "Datei oder Ordner verschieben", cmd_mv },
    { "cp",       "cp <datei> <ziel>",   "Datei oder Ordner kopieren", cmd_cp },
    { "papierkorb", "papierkorb [hinein|zurück <datei>|leeren]", "Gelöschtes zeigen, zurückholen", cmd_trash },
    { "sha256",   "sha256 <datei>",      "Prüfsumme einer Datei", cmd_sha256 },
    { "echo",     "echo <text>",         "Text ausgeben", cmd_echo },
    { "sound",    "sound [0-100|aus|test]", "Lautstärke und Systemklänge", cmd_sound },
    { "keymap",   "keymap [de|us]",      "Tastaturbelegung anzeigen/ändern", cmd_keymap },
    { "history",  "history",             "Befehlsverlauf anzeigen", cmd_history },
    { "clear",    "clear",               "Bildschirm löschen", cmd_clear },
    { "panic",    "panic",               "Kernel-Panic auslösen (Test)", cmd_panic },
    { "reboot",   "reboot",              "Neu starten", cmd_reboot },
    { "shutdown", "shutdown",            "Herunterfahren", cmd_shutdown },
    { NULL, NULL, NULL, NULL },
};

static void execute(shell_t *sh, char *line)
{
    char *name = next_token(&line);
    if (!*name)
        return;
    if (strcmp(name, "hilfe") == 0 || strcmp(name, "?") == 0)
        name = "help";

    for (const struct command *c = commands; c->name; c++) {
        if (strcmp(c->name, name) == 0) {
            c->run(sh, line);
            return;
        }
    }
    kprintf("Unbekannter Befehl: %s (\"help\" zeigt alle Befehle)\n", name);
}

/* --- Schnittstelle für den Assistenten -------------------------------------------- */

bool shell_command_info(int index, const char **usage, const char **help)
{
    if (index < 0 || index >= (int)(sizeof(commands) / sizeof(commands[0])) - 1)
        return false;
    *usage = commands[index].usage;
    *help = commands[index].help;
    return true;
}

shell_risk_t shell_command_risk(const char *line)
{
    static const char *const safe[] = {
        "help", "hilfe", "?", "info", "mem", "uptime", "date", "ps", "ls", "cd", "cat",
        "sha256", "disk", "news", "echo", "history", "start", "log", NULL,
    };
    /*
     * ping, dns, web und get stehen bewusst nicht in der Liste: Was Claude
     * gelesen hat, soll nicht ohne Rückfrage an fremde Rechner gehen können.
     */
    /* Ohne Angaben zeigen diese nur an; mit Angaben ändern sie etwas. */
    static const char *const safe_without_arguments[] = { "net", "keymap", "papierkorb", NULL };
    /* sftp fragt nach Passwort und Befehlen - das geht nur mit einem Menschen. */
    static const char *const forbidden[] = { "panic", "claude", "sftp", "schluessel", NULL };

    char copy[LINE_MAX];
    char *cursor = copy;
    strlcpy(copy, line, sizeof(copy));
    char *name = next_token(&cursor);

    for (int i = 0; forbidden[i]; i++) {
        if (strcmp(name, forbidden[i]) == 0)
            return SHELL_FORBIDDEN;
    }
    for (int i = 0; safe[i]; i++) {
        if (strcmp(name, safe[i]) == 0)
            return SHELL_SAFE;
    }
    for (int i = 0; safe_without_arguments[i]; i++) {
        if (strcmp(name, safe_without_arguments[i]) == 0)
            return *cursor ? SHELL_ASK : SHELL_SAFE;
    }
    for (const struct command *c = commands; c->name; c++) {
        if (strcmp(name, c->name) == 0)
            return SHELL_ASK;
    }
    return SHELL_UNKNOWN;
}

/* Eine Konsole, die alles Geschriebene in einem Puffer sammelt. */
typedef struct {
    console_t console;                  /* muss das erste Feld sein */
    char *text;
    size_t size, len;
} capture_t;

static void capture_putc(console_t *self, char c)
{
    capture_t *cap = (capture_t *)self;
    uint64_t flags = irq_save();
    if (c == '\b') {
        if (cap->len > 0)
            cap->len--;
    } else if (cap->len + 1 < cap->size) {
        cap->text[cap->len++] = c;
    }
    irq_restore(flags);
}

static int capture_getchar(console_t *self)
{
    (void)self;
    return -1;                          /* niemand da, der etwas eintippt */
}

static void capture_release(console_t *self)
{
    capture_t *cap = (capture_t *)self;
    kfree(cap->text);
    kfree(cap);
}

size_t shell_run_captured(const char *line, char *out, size_t size)
{
    /*
     * Die Konsole liegt im Heap und wird mitgezählt: Startet der Befehl
     * einen Hintergrund-Task, schreibt der vielleicht noch weiter, wenn wir
     * hier längst fertig sind.
     */
    capture_t *cap = kzalloc(sizeof(*cap));
    char *text = kmalloc(size);
    if (!cap || !text || size == 0) {
        kfree(cap);
        kfree(text);
        return 0;
    }
    cap->text = text;
    cap->size = size;
    cap->console.putc = capture_putc;
    cap->console.getchar = capture_getchar;
    cap->console.release = capture_release;

    console_t *previous = task_console();
    console_ref(previous);
    task_set_console(&cap->console);

    shell_t *sh = kzalloc(sizeof(*sh));
    if (sh) {
        char copy[LINE_MAX];
        strlcpy(copy, line, sizeof(copy));
        sh->for_claude = true;
        execute(sh, copy);
        kfree(sh);
    }

    uint64_t flags = irq_save();
    size_t len = cap->len;
    memcpy(out, cap->text, len);
    out[len] = '\0';
    irq_restore(flags);

    task_set_console(previous);         /* gibt die Sammelkonsole frei, wenn unbenutzt */
    console_unref(previous);
    return len;
}

void shell_run(void)
{
    /* Auf dem Stack, damit nichts verloren geht, wenn der Task beendet wird */
    shell_t state;
    shell_t *sh = &state;
    memset(sh, 0, sizeof(*sh));

    console_set_color(COLOR_CYAN);
    kprintf("%s %s", OS_NAME, OS_VERSION);
    console_set_color(COLOR_DEFAULT);
    kprintf(" - tippe \"help\" für eine Befehlsübersicht.\n\n");

    for (;;) {
        char copy[LINE_MAX];

        prompt(sh);
        if (!read_line(sh))
            break;

        /* Leerzeichen am Ende entfernen */
        size_t len = strlen(sh->line);
        while (len > 0 && sh->line[len - 1] == ' ')
            sh->line[--len] = '\0';
        if (len == 0)
            continue;

        /* Der API-Schlüssel gehört nicht in den Befehlsverlauf. */
        if (memcmp(sh->line, "claude key ", 11) != 0)
            history_add(sh, sh->line);
        strlcpy(copy, sh->line, LINE_MAX);  /* execute() zerlegt den Puffer */
        execute(sh, copy);
    }
}
