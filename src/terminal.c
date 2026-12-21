#include "radio.h"
#include "st_base64.h"
#include "st_md5.h"
#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdlib.h>
#include <OpenDoor.h>

void send_bytes(const void *p, size_t n)
{
    if (n)
        od_disp(p, (int)n, FALSE);
}

void emit(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > 0 && (size_t)n < sizeof buf)
        send_bytes(buf, n);
}

typedef struct {
    DWORD sec;
    WORD ms;
} Deadline;

static Deadline timeout(unsigned seconds)
{
    Deadline d;
    od_get_time(&d.sec, &d.ms);
    d.sec += seconds;
    return d;
}

static int read_byte(Deadline d)
{
    tODInputEvent event;
    while (od_get_input_until(&event, d.sec, d.ms, GETIN_RAW))
        if (event.bFromRemote && event.EventType == EVENT_CHARACTER)
            return (unsigned char)event.chKeyPress;
    return -1;
}

static bool find_prefix(Deadline d, const char *s)
{
    const char *p = s;
    while (*p) {
        int c = read_byte(d);
        if (c < 0)
            return false;
        if (c == *p)
            p++;
        else
            p = s + (c == *s);
    }
    return true;
}

static bool csi(Deadline d, char buf[64])
{
    if (!find_prefix(d, CSI))
        return false;
    for (int i = 0; i < 63; i++) {
        int c = read_byte(d);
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
    Deadline d = timeout(3);
    while (csi(d, buf)) {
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
    Deadline d = timeout(3);
    bool got_jxl = false;
    while (csi(d, buf)) {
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
    if (!od_get_input(&e, OD_NO_TIMEOUT, GETIN_NORMAL))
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
    size_t n;
    emit(ST_APC "C;S;%s;", a->name);
    while ((n = fread(data, 1, sizeof data, f))) {
        if (!st_base64_encode(encoded, sizeof encoded, data, n))
            break;
        send_bytes(encoded, ((n + 2) / 3) * 4);
    }
    emit(ST);
    bool ok = feof(f) && !ferror(f);
    if (!ok)
        radio_error("Failed to read or encode %s during upload", path);
    fclose(f);
    return ok;
}

static bool read_listing(const char *pattern, Asset *files, int count)
{
    for (int i = 0; i < count; i++)
        files[i].matched = false;
    emit(ST_APC "C;L;%s" ST, pattern);
    Deadline d = timeout(30);
    // Synchronet's RLogin gateway can drop any LF at a read boundary (#1528).
    // Use the tab and fixed-width checksum to frame each entry instead.
    if (!find_prefix(d, ST_APC "C;L"))
        return false;
    int c = read_byte(d);
    for (;;) {
        if (c == '\n')
            c = read_byte(d);
        if (c == 27)
            return read_byte(d) == '\\';

        char name[512], sum[33];
        size_t n = 0;
        while (c != '\t') {
            if (c <= 0 || c == 27 || c == '\n' || n == sizeof name - 1)
                return false;
            name[n++] = (char)c;
            c = read_byte(d);
        }
        if (!n)
            return false;
        name[n] = 0;

        // CTerm leaves the checksum empty if it couldn't open a cache entry.
        c = read_byte(d);
        if (c == '\n')
            continue;
        for (size_t i = 0; i < sizeof sum - 1; i++) {
            if (c < 0 || !isxdigit(c))
                return false;
            sum[i] = (char)c;
            c = read_byte(d);
        }
        sum[sizeof sum - 1] = 0;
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
    radio_debug("Requesting SyncTERM cache listing %s", pattern);
    if (read_listing(pattern, files, count))
        return true;
    radio_error("Missing or invalid SyncTERM cache listing for %s", pattern);
    return false;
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
    for (int i = 0; i < s->count; i++) {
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
        list->pending[i] = NULL;
        list->queued++;
    }
    if (!started && list->queued) {
        const char *mode = s->shuffle ? "Shuffle" : "Sequence";
        emit(ST_APC "A;Ambient%s" ST, mode);
        radio_debug("Sent Ambient%s for station %s on channel 16", mode, s->id);
    }
}

bool play(const Radio *r, int choice, Progress progress)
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
