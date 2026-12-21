#include "radio.h"
#include "st_base64.h"
#include "st_md5.h"
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <OpenDoor.h>

static enum { OUT_OK, OUT_STALLED, OUT_ERROR } output;
static bool uploading;

bool output_ok(void) { return output == OUT_OK; }

// Give the command terminator and screen restore one short try each, even
// after a stall. A hard transport error rules out any further writes.
static void cleanup_send(const char *s)
{
    if (output == OUT_ERROR)
        return;
    INT sent;
    tODSendResult result = od_send(s, (INT)strlen(s), &sent, 5000);
    if (result != OD_SEND_OK) {
        output = result == OD_SEND_TIMEOUT ? OUT_STALLED : OUT_ERROR;
        radio_error("Could not finish terminal cleanup");
    }
}

// od_send counts input bytes, even when OpenDoors escapes them for Telnet.
// Give up after a minute with no progress, not a minute per file.
static bool send_block(const char *data, int size)
{
    int idle = 0;
    while (size > 0 && output_ok()) {
        INT sent;
        tODSendResult result = od_send(data, size, &sent, 1000);
        if (result == OD_SEND_OK)
            return true;
        if (result != OD_SEND_TIMEOUT) {
            output = OUT_ERROR;
            radio_error("OpenDoors send failed (error %d)", od_control.od_error);
            break;
        }
        data += sent;
        size -= sent;
        idle = sent ? 0 : idle + 1;
        if (idle == 60) {
            output = OUT_STALLED;
            radio_error("Connection accepted no output for 60 seconds");
            // Close a possibly truncated APC before resuming operator output.
            cleanup_send(ST);
        }
    }
    return output_ok();
}

// od_send takes already encoded bytes. Preserve od_disp's CP437 translation
// for menu text and artwork on UTF-8 connections.
void send_bytes(const char *data, int size)
{
    if (!od_control.od_cp437_to_utf8_out) {
        send_block(data, size);
        return;
    }
    static const char utf8[128][4] = {
        u8"\u00c7", u8"\u00fc", u8"\u00e9", u8"\u00e2", u8"\u00e4", u8"\u00e0", u8"\u00e5", u8"\u00e7",
        u8"\u00ea", u8"\u00eb", u8"\u00e8", u8"\u00ef", u8"\u00ee", u8"\u00ec", u8"\u00c4", u8"\u00c5",
        u8"\u00c9", u8"\u00e6", u8"\u00c6", u8"\u00f4", u8"\u00f6", u8"\u00f2", u8"\u00fb", u8"\u00f9",
        u8"\u00ff", u8"\u00d6", u8"\u00dc", u8"\u00a2", u8"\u00a3", u8"\u00a5", u8"\u20a7", u8"\u0192",
        u8"\u00e1", u8"\u00ed", u8"\u00f3", u8"\u00fa", u8"\u00f1", u8"\u00d1", u8"\u00aa", u8"\u00ba",
        u8"\u00bf", u8"\u2310", u8"\u00ac", u8"\u00bd", u8"\u00bc", u8"\u00a1", u8"\u00ab", u8"\u00bb",
        u8"\u2591", u8"\u2592", u8"\u2593", u8"\u2502", u8"\u2524", u8"\u2561", u8"\u2562", u8"\u2556",
        u8"\u2555", u8"\u2563", u8"\u2551", u8"\u2557", u8"\u255d", u8"\u255c", u8"\u255b", u8"\u2510",
        u8"\u2514", u8"\u2534", u8"\u252c", u8"\u251c", u8"\u2500", u8"\u253c", u8"\u255e", u8"\u255f",
        u8"\u255a", u8"\u2554", u8"\u2569", u8"\u2566", u8"\u2560", u8"\u2550", u8"\u256c", u8"\u2567",
        u8"\u2568", u8"\u2564", u8"\u2565", u8"\u2559", u8"\u2558", u8"\u2552", u8"\u2553", u8"\u256b",
        u8"\u256a", u8"\u2518", u8"\u250c", u8"\u2588", u8"\u2584", u8"\u258c", u8"\u2590", u8"\u2580",
        u8"\u03b1", u8"\u00df", u8"\u0393", u8"\u03c0", u8"\u03a3", u8"\u03c3", u8"\u00b5", u8"\u03c4",
        u8"\u03a6", u8"\u0398", u8"\u03a9", u8"\u03b4", u8"\u221e", u8"\u03c6", u8"\u03b5", u8"\u2229",
        u8"\u2261", u8"\u00b1", u8"\u2265", u8"\u2264", u8"\u2320", u8"\u2321", u8"\u00f7", u8"\u2248",
        u8"\u00b0", u8"\u2219", u8"\u00b7", u8"\u221a", u8"\u207f", u8"\u00b2", u8"\u25a0", u8"\u00a0",
    };
    char buf[1024];
    int n = 0;
    for (int i = 0; i < size; i++) {
        unsigned char c = data[i];
        // Keep CR LF together for the Telnet encoder.
        if (n > (int)sizeof buf - 3 && !(c == '\n' && buf[n - 1] == '\r')) {
            if (!send_block(buf, n))
                return;
            n = 0;
        }
        if (c < 128)
            buf[n++] = c;
        else {
            const char *p = utf8[c - 128];
            while (*p)
                buf[n++] = *p++;
        }
    }
    send_block(buf, n);
}

void emit(const char *fmt, ...)
{
    if (!output_ok())
        return;
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0 && (size_t)n < sizeof buf)
        send_bytes(buf, n);
}

// OpenDoors may call the exit hook from inside od_send, even in silent mode.
void finish_output(const char *screen)
{
    if (uploading)
        cleanup_send(ST);
    if (screen)
        cleanup_send(screen);
}

typedef struct {
    DWORD sec;
    WORD ms;
    size_t bytes;
    bool timed_out;
} Reply;

static void set_deadline(Reply *r, unsigned seconds)
{
    od_get_time(&r->sec, &r->ms);
    r->sec += seconds;
}

static int read_byte(Reply *r)
{
    tODInputEvent event;
    if (!output_ok())
        return -1;
    while (od_get_input_until(&event, r->sec, r->ms, GETIN_RAW))
        if (event.bFromRemote && event.EventType == EVENT_CHARACTER) {
            r->bytes++;
            return (unsigned char)event.chKeyPress;
        }
    r->timed_out = true;
    return -1;
}

static bool find_prefix(Reply *r, const char *s)
{
    const char *p = s;
    while (*p) {
        int c = read_byte(r);
        if (c < 0)
            return false;
        if (c == *p)
            p++;
        else
            p = s + (c == *s);
    }
    return true;
}

static bool csi(Reply *r, char buf[64])
{
    if (!find_prefix(r, CSI))
        return false;
    for (int i = 0; i < 63; i++) {
        int c = read_byte(r);
        if (c < 32 || c > 126)
            return false;
        buf[i] = (char)c;
        if (c >= 64) {
            buf[i + 1] = 0;
            return true;
        }
    }
    return false;
}

bool supported(void)
{
    char buf[64];
    emit(CSI "=7;16n");
    Reply reply = {0};
    set_deadline(&reply, 3);
    while (csi(&reply, buf)) {
        if (!strcmp(buf, "=7;16;0n") || !strcmp(buf, "=7;16;1n"))
            return true;
        if (!strcmp(buf, "=7n"))
            break;
    }
    return false;
}

Screen geometry(void)
{
    Screen s = {0};
    char buf[64];
    emit(CSI "=255$p" CSI "18t" CSI "14t" CSI "16t" ST_APC "Q;JXL" ST);
    Reply reply = {0};
    set_deadline(&reply, 3);
    bool got_jxl = false;
    while (csi(&reply, buf)) {
        int code, h, w, n = 0;
        if (sscanf(buf, "%1d;%5d;%5dt%n", &code, &h, &w, &n) == 3 && n && !buf[n] && w > 0 && h > 0) {
            if (code == 8 && w <= 255 && h <= 255) {
                s.cols = w;
                s.rows = h;
            }
            if (code == 4) {
                s.width = w;
                s.height = h;
            }
            if (code == 6) {
                s.cw = w;
                s.ch = h;
            }
        } else if (!strcmp(buf, "=255;1$y")) {
            s.doorway = true;
        } else if (!strcmp(buf, "=1;1-n") || !strcmp(buf, "=1;0-n")) {
            got_jxl = true;
            s.jxl = buf[3] == '1';
        }
        if (got_jxl && s.cols && s.width && s.cw)
            break;
    }
    if (!s.cols) {
        s.cols = od_control.user_screenwidth ? od_control.user_screenwidth : 80;
        s.rows = od_control.user_screen_length && od_control.user_screen_length <= 255
                     ? od_control.user_screen_length
                     : 24;
        s.jxl = false;
    }
    if (!s.width || !s.cw)
        s.jxl = false;
    if (s.jxl) {
        // XTWINOPS reports the full raster, including the reserved status row.
        if (s.width > s.cols * s.cw)
            s.width = s.cols * s.cw;
        if (s.height > s.rows * s.ch)
            s.height = s.rows * s.ch;
    }
    return s;
}

int key(void)
{
    tODInputEvent e;
    if (!output_ok() || !od_get_input(&e, OD_NO_TIMEOUT, GETIN_NORMAL))
        return 27;
    return (unsigned char)e.chKeyPress + (e.EventType == EVENT_EXTENDED_KEY ? 256 : 0);
}

static void finish(struct st_md5 *ctx, char hex[33])
{
    uint8_t bytes[16];
    st_md5_finish(ctx, bytes);
    for (int i = 0; i < 16; i++)
        snprintf(hex + 2 * i, 3, "%02x", (unsigned)bytes[i]);
}

void digest(const char *s, char hex[33])
{
    struct st_md5 ctx;
    st_md5_init(&ctx);
    st_md5_update(&ctx, s, strlen(s));
    finish(&ctx, hex);
}

typedef struct {
    const char *file;
    char name[128], sum[33];
    bool matched;
} Asset;

static bool checksum(Asset *a, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        radio_error("Cannot open %s (%s)", path, strerror(errno));
        return false;
    }
    struct st_md5 ctx;
    st_md5_init(&ctx);
    unsigned char block[32768];
    size_t n, total = 0;
    // Base64 plus the APC envelope must fit SyncTERM's 512 MiB string buffer.
    while ((n = fread(block, 1, sizeof block, f))) {
        total += n;
        if (total > 384u * 1024 * 1024 - 256)
            break;
        st_md5_update(&ctx, block, n);
    }
    bool ok = total && feof(f) && !ferror(f) && total <= 384u * 1024 * 1024 - 256;
    fclose(f);
    if (ok)
        finish(&ctx, a->sum);
    else
        radio_error("Cannot checksum %s (empty, too large or read failed)", path);
    return ok;
}

static bool upload(const Asset *a, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        radio_error("Cannot open %s (%s)", path, strerror(errno));
        return false;
    }
    // Only the last chunk may have Base64 padding. Never interleave screen output.
    uint8_t data[3072];
    char encoded[4097];
    BOOL disabled = od_control.od_disable_inactivity;
    od_control.od_disable_inactivity = TRUE;
    uploading = true;
    emit(ST_APC "C;S;%s;", a->name);
    size_t n;
    while (output_ok() && (n = fread(data, 1, sizeof data, f))) {
        if (!st_base64_encode(encoded, sizeof encoded, data, n))
            break;
        send_block(encoded, (int)((n + 2) / 3) * 4);
    }
    emit(ST);
    uploading = false;
    bool ok = output_ok() && feof(f) && !ferror(f);
    if (!ok)
        radio_error("Failed to upload %s", path);
    fclose(f);
    if (!disabled && !od_reset_inactivity()) {
        radio_error("Cannot reset the OpenDoors inactivity timer");
        ok = false;
    }
    od_control.od_disable_inactivity = disabled;
    return ok;
}

static bool read_listing(Reply *r, Asset *files, int count, size_t *entries)
{
    set_deadline(r, 30);
    // Synchronet's RLogin gateway can drop any LF at a read boundary (#1528).
    // Use the tab and fixed-width checksum to frame each entry instead.
    if (!find_prefix(r, ST_APC "C;L"))
        return false;
    for (;;) {
        // Allow 30 seconds per record, including the first byte of its name.
        set_deadline(r, 30);
        int c = read_byte(r);
        if (c == '\n')
            c = read_byte(r);
        if (c == 27)
            return read_byte(r) == '\\';

        char name[512], sum[33];
        size_t n = 0;
        while (c != '\t') {
            if (c <= 0 || c == 27 || c == '\n' || n == sizeof name - 1)
                return false;
            name[n++] = (char)c;
            c = read_byte(r);
        }
        if (!n)
            return false;
        name[n] = 0;

        // CTerm leaves the checksum empty if it couldn't open a cache entry.
        c = read_byte(r);
        if (c == '\n') {
            (*entries)++;
            continue;
        }
        for (size_t i = 0; i < sizeof sum - 1; i++) {
            if (i)
                c = read_byte(r);
            if (c < 0 || !isxdigit(c))
                return false;
            sum[i] = (char)c;
        }
        sum[sizeof sum - 1] = 0;
        (*entries)++;
        // CTerm returns only the basename, even for patterns in a subdirectory.
        for (int i = 0; i < count; i++) {
            const char *base = strrchr(files[i].name, '/') + 1;
            if (!strcmp(base, name) && equal(sum, files[i].sum))
                files[i].matched = true;
        }
    }
}

static bool listing(const char *pattern, Asset *files, int count)
{
    for (int i = 0; i < count; i++)
        files[i].matched = false;
    radio_debug("Requesting SyncTERM cache listing %s", pattern);
    emit(ST_APC "C;L;%s" ST, pattern);
    if (!output_ok())
        return false;
    Reply reply = {0};
    size_t entries = 0;
    DWORD start, end;
    WORD start_ms, end_ms;
    od_get_time(&start, &start_ms);
    bool ok = read_listing(&reply, files, count, &entries);
    od_get_time(&end, &end_ms);
    radio_debug("Cache listing received %zu bytes, %zu entries in %lu ms", reply.bytes, entries,
                (unsigned long)(end - start) * 1000 + end_ms - start_ms);
    if (!ok) {
        radio_error(
            "Missing or invalid SyncTERM cache listing for %s (%s after %zu bytes, %zu entries)",
            pattern, reply.timed_out ? "timeout" : "malformed reply", reply.bytes, entries);
        emit(ST);
        // Keep the tail of a damaged or late reply out of the menu and BBS.
        set_deadline(&reply, 1);
        find_prefix(&reply, ST);
    }
    return ok;
}

bool cache_image(const char *path, char name[128])
{
    Asset image = {0};
    char hash[33];
    digest(path, hash);
    snprintf(image.name, sizeof image.name, "stradio/art/%s.jxl", hash);
    if (!checksum(&image, path) || !listing(image.name, &image, 1))
        return false;
    if (!image.matched && (!upload(&image, path) || !listing(image.name, &image, 1) || !image.matched))
        return false;
    strcpy(name, image.name);
    return true;
}

// Keep a readable name in SyncTERM's playlist viewer. The suffix keeps
// names distinct even when the remote filesystem folds case.
static void cache_name(Asset *a, const char *dir)
{
    char hash[33], title[48];
    digest(a->file, hash);
    size_t j = 0;
    for (; a->file[j] && j < sizeof title - 1; j++) {
        char c = a->file[j];
        title[j] =
            strchr("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-_", c) ? c : '_';
    }
    title[j] = 0;
    // Avoid a leading dot (hidden from glob) and reserved DOS device names.
    snprintf(a->name, sizeof a->name, "stradio/%s/t-%s-%s", dir, title, hash);
}

typedef struct {
    const Asset *pending[TRACK_LIMIT];
    int queued;
} Playlist;

// A running channel accepts more tracks without another start command. Sequence
// must wait at the first gap. Shuffle can use any verified track immediately.
static void queue_ready(const Station *s, Playlist *list)
{
    bool started = list->queued != 0;
    for (int i = 0; i < s->count && output_ok(); i++) {
        const Asset *a = list->pending[i];
        if (!a)
            continue;
        if (!a->matched) {
            if (!s->shuffle)
                break;
            continue;
        }
        if (!list->queued)
            emit(ST_APC "A;Flush;C=16" ST);
        emit(ST_APC "A;%s;%s" ST, s->tracks[i].verb, a->name);
        if (!output_ok())
            return;
        list->pending[i] = NULL;
        list->queued++;
    }
    if (!started && list->queued && output_ok()) {
        const char *mode = s->shuffle ? "Shuffle" : "Sequence";
        emit(ST_APC "A;Ambient%s" ST, mode);
        if (output_ok())
            radio_debug("Sent Ambient%s for station %s on channel 16", mode, s->id);
    }
}

static bool play_station(const Radio *r, int choice, Progress progress)
{
    if (choice < 0) {
        radio_debug("Stopping channel 16");
        emit(ST_APC "A;Flush;C=16" ST);
        return true;
    }
    const Station *s = &r->stations[choice];
    radio_debug("Checking station %s (%d tracks)", s->id, s->count);
    Asset files[TRACK_LIMIT + 1] = {0};
    Playlist list = {0};
    int count = 0;
    char dir[33], pattern[64], path[PATH_SIZE];
    digest(s->id, dir);
    snprintf(pattern, sizeof pattern, "stradio/%s/*", dir);

    // Send the station's attribution with its music, never as a playlist item.
    bool credits = station_path(r, s, "CREDITS.txt", path);
    if (credits) {
        files[0].file = "CREDITS.txt";
        snprintf(files[0].name, sizeof files[0].name, "stradio/%s/CREDITS.txt", dir);
        count++;
    }
    for (int i = 0; i < s->count; i++) {
        const char *file = s->tracks[i].file;
        int index = 0;
        while (index < count && strcmp(files[index].file, file))
            index++;
        if (index == count) {
            files[index].file = file;
            cache_name(&files[index], dir);
            count++;
        }
        list.pending[i] = &files[index];
    }
    for (int i = 0; i < count; i++) {
        if (!station_path(r, s, files[i].file, path)) {
            radio_error("Station file unavailable %s", path);
            return false;
        }
        if (!checksum(&files[i], path))
            return false;
    }
    if (!listing(pattern, files, count))
        return false;
    int missing = 0, done = 0;
    for (int i = 0; i < count; i++)
        if (!files[i].matched)
            missing++;
    radio_debug("Cache needs %d of %d files", missing, count);
    // Deliver attribution before starting even when the music is already cached.
    if (!credits || files[0].matched)
        queue_ready(s, &list);
    for (int i = 0; i < count; i++) {
        Asset *a = &files[i];
        if (a->matched)
            continue;
        if (progress)
            progress(a->file, done, missing, list.queued, s->count);
        if (!output_ok())
            return false;
        if (!station_path(r, s, a->file, path)) {
            radio_error("Station file unavailable %s", path);
            return false;
        }
        radio_debug("Uploading %s", path);
        // Store has no acknowledgement. Check just this file before queuing it.
        if (!upload(a, path) || !listing(a->name, a, 1))
            return false;
        if (!a->matched) {
            radio_error("Cache verification failed for station %s file %s", s->id, a->file);
            return false;
        }
        done++;
        queue_ready(s, &list);
    }
    if (progress && missing)
        progress(NULL, done, missing, list.queued, s->count);
    return true;
}

bool play(const Radio *r, int choice, Progress progress)
{
    BOOL previous = od_enable_unsolicited_output(FALSE);
    bool ok = output_ok() && play_station(r, choice, progress);
    od_enable_unsolicited_output(previous);
    return ok && output_ok();
}
