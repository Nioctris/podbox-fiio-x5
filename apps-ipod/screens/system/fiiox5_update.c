/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Updates of the first-generation FiiO X5 from a drive on its USB socket: the
 * file UPDATE_FILE there, which tools/x5_update/make_update.py makes. X5 Link
 * has it from the network.
 *
 *   512 bytes   struct header, signed
 *   manifest    a line for each file: SHA-256, size, place, path
 *   the files
 *
 * The files that differ from those on the card are written to UPDATE_DIR/new
 * and read back, the old ones are copied to UPDATE_DIR/old. UPDATE_DIR/ready
 * says that all are there. The next boot copies the new ones to their places,
 * before any of them is in use, and does that again after a loss of power: to
 * move a file is several writes on FAT, and one can get lost between them. The
 * internal memory is not touched.
 *
 * Both restarts start factory.x5 from the RAM (restart-fiio_x5.c). Where that
 * cannot be, the boot loader does it, and that wants the Shortcuts button.
 ****************************************************************************/

#include "config.h"

#if defined(FIIO_X5) && defined(HAVE_USB_HOST) && !defined(SIMULATOR)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "string-extra.h"
#include "input/action.h"
#include "audio.h"
#include "backlight.h"
#include "button.h"
#include "dir.h"
#include "file.h"
#include "fiiox5_update.h"
#include "fiiox5_update_key.h"
#include "kernel.h"
#include "lang.h"
#include "lcd.h"
#include "misc.h"
#include "mv.h"
#include "powermgmt.h"
#include "restart-fiio_x5.h"
#include "rbpaths.h"
#include "widgets/splash.h"
#include "sound.h"
#include "system.h"
#include "system/ed25519_verify.h"
#include "system/sha256.h"
#include "system/shutdown.h"
#include "widgets/yesno.h"

#define UPDATE_FILE  "/<USB8>/X5 Link/Player update.x5u"
#define UPDATE_DIR   ROCKBOX_DIR "/update"
#define NEW_DIR      UPDATE_DIR "/new"
#define OLD_DIR      UPDATE_DIR "/old"
#define READY_FILE   UPDATE_DIR "/ready"
#define BACK_FILE    UPDATE_DIR "/previous"   /* the list of what is in old */
#define SKIP_FILE    UPDATE_DIR "/skip"
#define LOG_FILE     UPDATE_DIR "/log.txt"

#define POLL_TIME    (5 * HZ)     /* the screen is lit for not much longer */
#define MIN_BATTERY  30             /* percent */
#define SPARE_KB     4096           /* that stay free on the card */
#define TRIES        6              /* the network may be slow */
#define SIGNED       448
#define PIECE        32768

struct header
{
    char magic[8];
    uint32_t format, build, manifest, total, files;     /* little endian */
    char name[36];
    uint8_t digest[32];             /* of the manifest */
    uint8_t zero[SIGNED - 96];
    uint8_t signature[64];
};

struct entry
{
    uint8_t digest[32];
    uint32_t size, at;
    const char *path;
};

static char list[65536 + 1];
static uint8_t piece[PIECE] CACHEALIGN_ATTR;
static union { struct header h; uint8_t b[512]; } head CACHEALIGN_ATTR;
static const char *why;             /* the last thing that went wrong */

static void log_line(const char *what, const char *path)
{
    int fd = open(LOG_FILE, O_WRONLY | O_CREAT | O_APPEND, 0666);

    if (fd < 0)
        return;
    fdprintf(fd, "podbox%d: %s %s\n", FIIOX5_BUILD, what, path);
    close(fd);
}

static bool failed(const char *what)
{
    why = what;
    return false;
}

static void numbered(char *to, size_t room, const char *dir, int n)
{
    snprintf(to, room, "%s/%d", dir, n);
}

/* Only the program: nothing above it, and not this folder */
static bool good_path(const char *p)
{
    size_t n = strlen(p);

    if (n < 2 || n > 200 || strstr(p, "..") || strstr(p, "//")
        || strchr(p, '<') || strchr(p, '\\') || p[n - 1] == '/')
        return false;
    return !strcmp(p, "/factory.x5")
        || (!strncmp(p, ROCKBOX_DIR "/", sizeof(ROCKBOX_DIR))
            && strncmp(p, UPDATE_DIR "/", sizeof(UPDATE_DIR)));
}

/* Text of a small file; its length, or -1 */
static int read_text(const char *path, char *to, int room)
{
    int fd = open(path, O_RDONLY), n;

    if (fd < 0)
        return -1;
    n = read(fd, to, room - 1);
    close(fd);
    if (n >= 0)
        to[n] = '\0';
    return n;
}

static bool write_text(const char *path, const char *text, int len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    bool ok;

    if (fd < 0)
        return false;
    ok = write(fd, text, len) == len;
    return close(fd) >= 0 && ok;
}

static char *next_line(char **at)
{
    char *line = *at, *end;

    if (!*line)
        return NULL;
    end = strchr(line, '\n');
    *at = end ? end + 1 : line + strlen(line);
    if (end)
        *end = '\0';
    return line;
}

/** The restart **/

/* The boot loader's encoding: XOR with the low bytes of the first primes */
#define KEY_LENGTH   172

static void decode(uint8_t *p, uint32_t size)
{
    uint8_t key[KEY_LENGTH];

    for (int n = 2, found = 0; found < KEY_LENGTH; n++)
    {
        int d = 2;

        while (d * d <= n && n % d)
            d++;
        if (d * d > n)
            key[found++] = n;
    }
    for (uint32_t i = 0; i < size; i++)
        p[i] ^= key[i % KEY_LENGTH];
}

/* Brings /factory.x5 to where fiiox5_restart() takes it from. That it is one is
 * seen from its size and from the recovery stub at its end, the same in all of
 * them. The code at its start then checks the program, as at every start, but
 * can only stop there: so all of it is read a second time here. */
static bool load_player(void)
{
    static const uint8_t stub[32] = {
        0xe3, 0x02, 0xfe, 0x3e, 0x3a, 0x63, 0x13, 0xb4,
        0xcb, 0x38, 0xf8, 0x34, 0x4c, 0x12, 0x27, 0x68,
        0x04, 0x38, 0x8e, 0xed, 0x80, 0x46, 0x95, 0x6b,
        0xc6, 0x66, 0xa4, 0x03, 0x84, 0x0b, 0x09, 0xd5,
    };
    uint8_t *image = FIIOX5_RESTART_IMAGE, digest[32];
    struct sha256_ctx c;
    int fd = open("/factory.x5", O_RDONLY);
    bool ok = fd >= 0 && lseek(fd, 0, SEEK_END) == (off_t)FIIOX5_FACTORY_SIZE;

    fiiox5_restart_arm(false);
    for (int pass = 0; ok && pass < 2; pass++)
    {
        ok = lseek(fd, 0, SEEK_SET) == 0;
        for (uint32_t at = 0; ok && at < FIIOX5_FACTORY_SIZE; at += PIECE)
        {
            int n = MIN(FIIOX5_FACTORY_SIZE - at, PIECE);

            ok = read(fd, piece, n) == n;
            if (ok && !pass)
                memcpy(image + at, piece, n);
            else if (ok)
                ok = !memcmp(image + at, piece, n);
        }
    }
    if (fd >= 0)
        close(fd);
    if (!ok)
        return false;
    decode(image, FIIOX5_FACTORY_SIZE);
    sha256_init(&c);
    sha256_update(&c, image + FIIOX5_FACTORY_STUB,
                  FIIOX5_FACTORY_SIZE - FIIOX5_FACTORY_STUB);
    sha256_final(&c, digest);
    if (memcmp(digest, stub, sizeof(stub)))
        return false;
    fiiox5_restart_arm(true);
    return true;
}

void fiiox5_restart_player(void)
{
    splash(0, "Restarting PodBox");
    if (load_player())
        sys_reboot();
    else
        splash(3 * HZ, "factory.x5 cannot be read");
}

/** The change at boot **/

/* The folders of a path that is new to the card */
static void make_folders(const char *path)
{
    char dir[MAX_PATH];

    strmemccpy(dir, path, sizeof(dir));
    for (char *p = dir + 1; (p = strchr(p, '/')); *p++ = '/')
    {
        *p = '\0';
        if (!dir_exists(dir))
            mkdir(dir);
    }
}

/* Whether both can be read and are the same */
static bool same_once(const char *a, const char *b)
{
    static uint8_t other[PIECE] CACHEALIGN_ATTR;
    int one = open(a, O_RDONLY), two = open(b, O_RDONLY), n = 0;
    bool ok = one >= 0 && two >= 0;

    while (ok)
    {
        n = read(one, piece, PIECE);
        ok = n >= 0 && read(two, other, PIECE) == n && !memcmp(piece, other, n);
        if (n < PIECE)
            break;
    }
    if (one >= 0)
        close(one);
    if (two >= 0)
        close(two);
    return ok;
}

/* A difference is looked at once more: the card may have been read badly */
static bool same_as(const char *a, const char *b)
{
    if (same_once(a, b))
        return true;
    if (!same_once(a, b))
        return false;
    log_line("differed only once:", b);
    return true;
}

static bool copy_file(const char *from, const char *to)
{
    int in = open(from, O_RDONLY), out, n = PIECE;
    bool ok;

    if (in < 0)
        return false;
    out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    ok = out >= 0;
    while (ok && n == PIECE)
    {
        n = read(in, piece, PIECE);
        ok = n >= 0 && write(out, piece, n) == n;
    }
    close(in);
    if (out >= 0 && close(out) < 0)
        ok = false;
    return ok && same_as(from, to);
}

/* The files of dir take their places. They stay in dir too: after a loss of
 * power all of this is done again from the start. */
static bool put_in_place(const char *dir, int n, const char *path)
{
    char from[40];

    numbered(from, sizeof(from), dir, n);
    if (!file_exists(from) || same_as(from, path))
        return true;
    make_folders(path);
    if (strcmp(path, "/factory.x5"))
        return copy_file(from, path);
    /* The boot loader starts this one: it is never half written, and it keeps
     * its directory entry. The loader wants the short name FACTORY.X5, and a
     * rename() over the old file makes FACTOR~1.X5. */
    return copy_file(from, "/factory.new")
        && (file_exists(path) ? file_take_over("/factory.new", path)
                              : rename("/factory.new", path)) >= 0
        && same_as(from, path);
}

/* A `ready` file: the build it leads to, the one before, a path in each line
 * after that, factory.x5 the last */
static int read_list(const char *file, int *to, int *from)
{
    int len = read_text(file, list, sizeof(list));
    char *end;

    if (len < 8 || list[len - 1] != '\n')
        return -1;
    *to = strtol(list, &end, 10);
    *from = strtol(end, &end, 10);
    if (*end != '\n' || *to <= 0 || *from <= 0)
        return -1;
    return end + 1 - list;
}

/* The boot loader starts the stock firmware when Shortcuts is not held */
static void wait_shortcuts(void)
{
    const long end = current_tick + 20 * HZ;

    while (!(button_status() & BUTTON_SHORTCUT) && TIME_BEFORE(current_tick, end))
        sleep(HZ / 20);
}

void fiiox5_update_finish(void)
{
    int to, from, at, n = 0, bad = -1;
    char *p, *line;

    if (!file_exists(READY_FILE))
        return;
    at = read_list(READY_FILE, &to, &from);
    if (at < 0)
    {
        log_line("the list is damaged:", READY_FILE);
        remove(READY_FILE);
        return;
    }
    lcd_clear_display();
    lcd_putsf(0, 0, "Installing podbox%d...", to);
    lcd_puts(0, 1, "Do not switch off");
    lcd_update();
    for (p = list + at; bad < 0 && (line = next_line(&p)); n++)
        if (!good_path(line) || !put_in_place(NEW_DIR, n, line))
        {
            log_line("not put in its place:", line);
            bad = n;
        }
    if (bad >= 0)
    {
        read_list(READY_FILE, &to, &from);
        for (p = list + at, n = 0; n <= bad && (line = next_line(&p)); n++)
            if (good_path(line))
                put_in_place(OLD_DIR, n, line);
        remove(READY_FILE);
        lcd_puts(0, 2, "Failed, the old version stays");
        lcd_update();
        sleep(3 * HZ);
        return;
    }
    remove(BACK_FILE);
    rename(READY_FILE, BACK_FILE);
    list[at - 1] = '\0';
    log_line("installed", list);
    lcd_clear_display();
    lcd_putsf(0, 0, "podbox%d is installed", to);
    lcd_puts(0, 1, "Restarting...");
    lcd_update();
    if (load_player())
    {
        audiohw_close();
        fiiox5_restart();
    }
    lcd_puts(0, 1, "Hold Shortcuts (upper left)");
    lcd_puts(0, 2, "until the player starts");
    lcd_update();
    wait_shortcuts();
    system_reboot();
}

/** The file on the drive **/

static bool read_at(int fd, uint32_t at, void *to, int len)
{
    for (int i = 0; i < TRIES; i++)
    {
        if (i)
            sleep(HZ / 2);
        if (lseek(fd, at, SEEK_SET) == (off_t)at && read(fd, to, len) == len)
            return true;
    }
    return failed("The drive does not answer");
}

static uint32_t number(const void *p)
{
    const uint8_t *b = p;

    return b[0] | b[1] << 8 | b[2] << 16 | (uint32_t)b[3] << 24;
}

/* 1: there is a package and it is signed, 0: none, -1: not a good one */
static int read_header(int fd)
{
    static uint8_t mixed[512], plain[512];
    unsigned long long len;

    /* X5 Link has another answer when the network has another version. A read
     * of a few sectors only is answered by the disk cache, always the same:
     * more than DC_RA_MAXREQ go to the drive. */
    if (lseek(fd, 0, SEEK_SET) || read(fd, piece, 4096) != 4096)
        return 0;
    memcpy(head.b, piece, 512);
    if (memcmp(head.h.magic, "X5UPDATE", 8))
        return 0;
    memcpy(mixed, head.h.signature, 64);
    memcpy(mixed + 64, head.b, SIGNED);
    if (number(&head.h.format) != 1
        || ed25519_open(plain, &len, mixed, sizeof(mixed), fiiox5_update_key))
        return -1;
    head.h.name[sizeof(head.h.name) - 1] = '\0';
    return 1;
}

static int hex(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* "digest size place path" */
static bool parse(char *line, struct entry *e)
{
    char *end;

    if (strlen(line) < 70)
        return false;
    for (int i = 0; i < 32; i++)
    {
        int a = hex(line[i * 2]), b = hex(line[i * 2 + 1]);

        if (a < 0 || b < 0)
            return false;
        e->digest[i] = a << 4 | b;
    }
    e->size = strtoul(line + 64, &end, 10);
    e->at = strtoul(end, &end, 10);
    if (*end != ' ')
        return false;
    e->path = end + 1;
    return good_path(e->path);
}

static bool read_manifest(int fd)
{
    uint32_t len = number(&head.h.manifest);
    struct sha256_ctx c;
    uint8_t digest[32];

    if (!len || len >= sizeof(list))
        return failed("The update is too large");
    for (uint32_t at = 0; at < len; at += PIECE)
    {
        uint32_t n = MIN(len - at, PIECE);

        if (!read_at(fd, 512 + at, piece, n))
            return false;
        memcpy(list + at, piece, n);
    }
    list[len] = '\0';
    sha256_init(&c);
    sha256_update(&c, (uint8_t *)list, len);
    sha256_final(&c, digest);
    if (memcmp(digest, head.h.digest, 32))
        return failed("The update changed meanwhile");
    return true;
}

static bool cancelled(void)
{
    /* The socket has power only while the screen is lit */
    backlight_on();
    reset_poweroff_timer();
    if (!action_userabort(TIMEOUT_NOBLOCK))
        return false;
    why = "Cancelled";
    return true;
}

/* False: it is another one, or it was cancelled, see why */
static bool digest_once(const char *path, const struct entry *e, bool *sized)
{
    struct sha256_ctx c;
    uint8_t digest[32];
    uint32_t left = e->size;
    int fd = open(path, O_RDONLY);
    bool ok;

    if (fd < 0)
        return false;
    ok = lseek(fd, 0, SEEK_END) == (off_t)e->size && !lseek(fd, 0, SEEK_SET);
    *sized = ok;
    sha256_init(&c);
    while (ok && left)
    {
        int n = MIN(left, PIECE);

        ok = read(fd, piece, n) == n && !cancelled();
        sha256_update(&c, piece, n);
        left -= n;
    }
    close(fd);
    if (!ok)
        return false;
    sha256_final(&c, digest);
    return !memcmp(digest, e->digest, 32);
}

static bool same_file(const char *path, const struct entry *e)
{
    bool sized = false;

    if (digest_once(path, e, &sized))
        return true;
    if (!sized || why || !digest_once(path, e, &sized))
        return false;
    log_line("differed only once:", path);
    return true;
}

static bool copy(int fd, const struct entry *e, const char *to,
                 uint32_t *done, uint32_t all)
{
    int out = open(to, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    bool ok = true;

    if (out < 0)
        return failed("The card cannot be written");
    for (uint32_t at = 0; ok && at < e->size; at += PIECE)
    {
        int n = MIN(e->size - at, PIECE);

        ok = !cancelled() && read_at(fd, e->at + at, piece, n);
        if (ok && write(out, piece, n) != n)
            ok = failed("The card cannot be written");
        *done += n;
        splash_progress(*done / 1024, all / 1024 + 1, "Loading %s", head.h.name);
    }
    if (close(out) < 0 && ok)
        ok = failed("The card cannot be written");
    if (ok && !same_file(to, e))
        ok = why ? false : failed("A file came damaged");
    return ok;
}

/** Making it ready **/

static void empty(const char *dir)
{
    char path[40];

    for (int n = 0; n < 1000; n++)
    {
        numbered(path, sizeof(path), dir, n);
        if (file_exists(path))
            remove(path);
    }
}

/* Copies of the files that will change, for the way back */
static bool keep_old(const char *file)
{
    int to, from, at = read_list(file, &to, &from), n = 0;
    char *p, *line, name[40];

    if (at < 0)
        return false;
    remove(BACK_FILE);
    mkdir(OLD_DIR);
    empty(OLD_DIR);
    for (p = list + at; (line = next_line(&p)); n++)
    {
        backlight_on();
        numbered(name, sizeof(name), OLD_DIR, n);
        if (file_exists(line) && !copy_file(line, name))
            return false;
    }
    return true;
}

/* Bit n: the file of line n is another one on the card */
static uint8_t differs[1000 / 8];

static bool load(int fd)
{
    static char path[MAX_PATH];
    uint32_t bytes = 0, done = 0, last_end = number(&head.h.total);
    int files = 0, n, count = number(&head.h.files), out = 0;
    sector_t size, room;
    struct entry e;
    char *p, *line, name[40];

    why = NULL;
    if (!read_manifest(fd))
        return false;
    memset(differs, 0, sizeof(differs));
    for (p = list, n = 0; (line = next_line(&p)); n++)
    {
        if (n >= 1000 || !parse(line, &e) || e.at > last_end
            || e.size > last_end - e.at)
            return failed("The list is damaged");
        splash_progress(n, count, "Comparing the files");
        if (cancelled())
            return false;
        if (same_file(e.path, &e))
            continue;
        if (why)
            return false;
        differs[n / 8] |= 1 << (n % 8);
        bytes += e.size;
        files++;
    }
    if (n != count)
        return failed("The list is damaged");
    if (!files)
        return failed("This version is installed already");
    volume_size(IF_MV(0,) &size, &room);
    if (room < bytes / 1024 * 3 + SPARE_KB)
        return failed("The card is full");

    mkdir(UPDATE_DIR);
    mkdir(NEW_DIR);
    empty(NEW_DIR);
    if (!read_manifest(fd))
        return false;
    out = open(UPDATE_DIR "/part", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (out < 0)
        return failed("The card cannot be written");
    fdprintf(out, "%d %d\n", (int)number(&head.h.build), FIIOX5_BUILD);
    for (p = list, n = 0, files = 0; (line = next_line(&p)); n++)
    {
        if (!(differs[n / 8] & 1 << (n % 8)))
            continue;
        parse(line, &e);
        strmemccpy(path, e.path, sizeof(path));
        numbered(name, sizeof(name), NEW_DIR, files++);
        if (!copy(fd, &e, name, &done, bytes))
        {
            close(out);
            return false;
        }
        if (fdprintf(out, "%s\n", path) != (int)strlen(path) + 1)
        {
            close(out);
            return failed("The card cannot be written");
        }
    }
    if (close(out) < 0)
        return failed("The card cannot be written");
    if (!keep_old(UPDATE_DIR "/part"))
        return failed("The card cannot be written");
    if (rename(UPDATE_DIR "/part", READY_FILE) < 0)
        return failed("The card cannot be written");
    return true;
}

static bool battery_ok(void)
{
    if (battery_level() >= 0 && battery_level() < MIN_BATTERY)
    {
        splashf(3 * HZ, "Charge the battery to %d%% first", MIN_BATTERY);
        return false;
    }
    return true;
}

static void restart(void)
{
    backlight_on();
    splash(0, "Restarting to install");
    if (!load_player())
    {
        splash(0, "Hold Shortcuts (upper left) until the player starts");
        wait_shortcuts();
    }
    sys_reboot();
}

static void install(int fd)
{
    if (!battery_ok())
        return;
    audio_stop();
    if (load(fd))
    {
        close(fd);
        restart();
        return;
    }
    empty(NEW_DIR);
    log_line("not loaded:", why);
    /* As large as the box that is there */
    sleep(HZ / 10);
    splash_progress(0, 1, "%s", why);
    sleep(3 * HZ);
}

static enum yesno_res ask(const char *question, const char *more)
{
    const char *lines[] = { question, more };
    const struct text_message m = { lines, 2 };

    return gui_syncyesno_run_defer_usb(&m);
}

bool fiiox5_update_poll(void)
{
    static long next;
    static uint32_t asked;
    char text[48];
    uint32_t build;
    int fd;

    if (TIME_BEFORE(current_tick, next) || !is_backlight_on(false))
        return false;
    next = current_tick + POLL_TIME;
    fd = open(UPDATE_FILE, O_RDONLY);
    if (fd < 0)
        return false;
    build = read_header(fd) > 0 ? number(&head.h.build) : 0;
    if (build <= FIIOX5_BUILD || build == asked
        || (read_text(SKIP_FILE, text, sizeof(text)) > 0
            && strtoul(text, NULL, 10) == build))
    {
        close(fd);
        return false;
    }
    asked = build;
    snprintf(text, sizeof(text), "%s is ready", head.h.name);
    switch (ask(text, "Install it now?"))
    {
    case YESNO_YES:
        install(fd);
        break;
    case YESNO_NO:
        /* System > Update still has it */
        mkdir(UPDATE_DIR);
        write_text(SKIP_FILE, text, snprintf(text, sizeof(text), "%lu\n",
                                             (unsigned long)build));
        break;
    default:
        break;
    }
    close(fd);
    return true;
}

static bool go_back(void)
{
    int to, from, at = read_list(BACK_FILE, &to, &from), len;
    static char first[24];
    char text[48];
    enum yesno_res r;

    if (at < 0)
    {
        splash(2 * HZ, "No update found");
        return false;
    }
    snprintf(text, sizeof(text), "Go back to podbox%d?", from);
    r = ask("No update found", text);
    if (r != YESNO_YES || !battery_ok())
        return r == YESNO_USB;
    len = strlen(list + at);
    snprintf(first, sizeof(first), "%d %d\n", from, to);
    audio_stop();
    empty(NEW_DIR);
    rmdir(NEW_DIR);
    if (rename(OLD_DIR, NEW_DIR) < 0)
    {
        splash(3 * HZ, "The card cannot be written");
        return false;
    }
    at = open(UPDATE_DIR "/part", O_WRONLY | O_CREAT | O_TRUNC, 0666);
    r = at >= 0 && write(at, first, strlen(first)) == (ssize_t)strlen(first)
        && write(at, strchr(list, '\n') + 1, len) == len;
    if (at >= 0 && close(at) < 0)
        r = false;
    if (!r || !keep_old(UPDATE_DIR "/part")
        || rename(UPDATE_DIR "/part", READY_FILE) < 0)
    {
        splash(3 * HZ, "The card cannot be written");
        return false;
    }
    restart();
    return false;
}

bool fiiox5_update_screen(void)
{
    char text[48];
    int fd = open(UPDATE_FILE, O_RDONLY), found = 0;
    uint32_t build;
    enum yesno_res r;

    /* The first look makes X5 Link ask the network */
    for (int i = 0; fd >= 0 && i < 8 && !found; i++)
    {
        if (i)
            sleep(HZ / 2);
        splash(0, "Looking for an update");
        found = read_header(fd);
    }
    if (found <= 0)
    {
        if (fd >= 0)
            close(fd);
        if (!found)
            return go_back();
        splash(3 * HZ, "The update is not signed by its maker");
        return false;
    }
    build = number(&head.h.build);
    snprintf(text, sizeof(text), "Install %s?", head.h.name);
    r = ask(build == FIIOX5_BUILD ? "The same version is ready"
            : build < FIIOX5_BUILD ? "An older version is ready"
            : "A new version is ready", text);
    if (r == YESNO_YES)
        install(fd);
    close(fd);
    return r == YESNO_USB;
}

#endif /* FIIO_X5 && HAVE_USB_HOST */
