#include "radio.h"
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <windows.h>
#include <direct.h>
#include <process.h>
#else
#include <dirent.h>
#include <unistd.h>
#endif

static bool path_type(const char *path, bool dir)
{
#ifdef _WIN32
    struct _stat64 s;
    return _stat64(path, &s) == 0 && (s.st_mode & _S_IFMT) == (dir ? _S_IFDIR : _S_IFREG);
#else
    struct stat s;
    return stat(path, &s) == 0 && (dir ? S_ISDIR(s.st_mode) : S_ISREG(s.st_mode));
#endif
}

static bool join(char *out, const char *base, const char *name)
{
    int n = snprintf(out, PATH_SIZE, "%s/%s", base, name);
    return n > 0 && n < PATH_SIZE;
}

bool setup(Radio *r, const char *config)
{
    if (!*config || strlen(config) >= PATH_SIZE)
        return false;
    strcpy(r->config, config);
    strcpy(r->root, config);
    char *slash = strrchr(r->root, '/');
#ifdef _WIN32
    char *back = strrchr(r->root, '\\');
    if (back && (!slash || back > slash))
        slash = back;
#endif
    if (slash)
        *slash = 0;
    else
        strcpy(r->root, ".");
    return true;
}

static char *trim(char *s)
{
    while (isspace((unsigned char)*s))
        s++;
    size_t n = strlen(s);
    while (n && isspace((unsigned char)s[n - 1]))
        s[--n] = 0;
    return s;
}

static bool printable(const char *s)
{
    for (; *s; s++)
        if ((unsigned char)*s < 32 || *s == 127)
            return false;
    return true;
}

static const char *audio_type(const char *file)
{
    const char *dot = strrchr(file, '.');
    if (dot) {
        if (equal(dot, ".mid") || equal(dot, ".midi") || equal(dot, ".rmi") || equal(dot, ".rmid"))
            return "AmbientMIDI";
        static const char *const modules[] = {".mod", ".s3m", ".xm",  ".it",  ".mptm", ".mtm",
                                              ".stm", ".669", ".med", ".okt", ".far",  ".ult",
                                              ".amf", ".mo3", ".umx", NULL};
        for (int i = 0; modules[i]; i++)
            if (equal(dot, modules[i]))
                return "AmbientModule";
    }
    return "AmbientPCM";
}

bool station_path(const Radio *r, const Station *s, const char *file, char *path)
{
    int n = snprintf(path, PATH_SIZE, "%s/stations/%s/%s", r->root, s->id, file);
    return n > 0 && n < PATH_SIZE && path_type(path, false);
}

static bool parse_station(const Radio *r, Station *s, FILE *f)
{
    char line[1024], path[PATH_SIZE];
    bool mode = false;
    while (fgets(line, sizeof line, f)) {
        if (!strchr(line, '\n') && !feof(f))
            return false;
        char *p = trim(line);
        if (!*p || *p == '#')
            continue;
        if (!mode) {
            if (equal(p, "shuffle"))
                s->shuffle = true;
            else if (!equal(p, "sequence"))
                return false;
            mode = true;
            continue;
        }
        char *sep = strchr(p, '=');
        if (!s->count && sep) {
            char tmp[sizeof line];
            strcpy(tmp, p);
            tmp[sep - p] = 0;
            const char *key = trim(tmp);
            char *field = equal(key, "name") ? s->label : equal(key, "group") ? s->group : NULL;
            if (field) {
                p = trim(sep + 1);
                if (!*p || !printable(p) || strlen(p) >= NAME_SIZE)
                    return false;
                strcpy(field, p);
                continue;
            }
        }
        if (s->count == TRACK_LIMIT)
            return false;
        const char *verb = NULL;
        sep = strchr(p, ':');
        if (sep) {
            *sep = 0;
            p = trim(p);
            if (equal(p, "pcm"))
                verb = "AmbientPCM";
            else if (equal(p, "midi"))
                verb = "AmbientMIDI";
            else if (equal(p, "module"))
                verb = "AmbientModule";
            else
                return false;
            p = trim(sep + 1);
        }
        if (!*p || strlen(p) >= NAME_SIZE || strpbrk(p, "/\\:") || !printable(p) ||
            !station_path(r, s, p, path))
            return false;
        Track *tracks = realloc(s->tracks, (s->count + 1) * sizeof *tracks);
        if (!tracks)
            return false;
        s->tracks = tracks;
        Track *t = &tracks[s->count++];
        strcpy(t->file, p);
        t->verb = verb ? verb : audio_type(p);
    }
    return !ferror(f) && s->count > 0;
}

static void add_station(Radio *r, const char *base, const char *id)
{
    char path[PATH_SIZE];
    Station s = {0};
    if (!strcmp(id, ".") || !strcmp(id, "..") || strlen(id) >= NAME_SIZE || !printable(id) ||
        !join(path, base, id) || !path_type(path, true))
        return;
    strcpy(s.id, id);
    strcpy(s.label, id);
    if (!station_path(r, &s, "station.txt", path)) {
        radio_debug("No usable playlist at %s", path);
        return;
    }
    FILE *f = fopen(path, "r");
    if (!f) {
        radio_error("Cannot open %s (%s)", path, strerror(errno));
        return;
    }
    bool valid = parse_station(r, &s, f);
    fclose(f);
    if (!valid) {
        radio_error("Skipping invalid station %s", path);
        free(s.tracks);
        return;
    }
    Station *list = realloc(r->stations, (r->count + 1) * sizeof s);
    if (!list) {
        free(s.tracks);
        return;
    }
    r->stations = list;
    list[r->count++] = s;
}

static int compare_names(const char *a, const char *b)
{
#ifdef _WIN32
    return _stricmp(a, b);
#else
    return strcasecmp(a, b);
#endif
}

static int compare(const void *a, const void *b)
{
    const Station *s = a, *t = b;
    // Keep each group contiguous even if a standalone station shares its name.
    bool grouped = *s->group != 0, other_grouped = *t->group != 0;
    int n = compare_names(grouped ? s->group : s->label, other_grouped ? t->group : t->label);
    if (!n && grouped != other_grouped)
        return grouped ? 1 : -1;
    if (!n && grouped)
        n = compare_names(s->label, t->label);
    return n ? n : strcmp(s->id, t->id);
}

bool discover(Radio *r)
{
    char base[PATH_SIZE];
    if (!join(base, r->root, "stations") || !path_type(base, true))
        return false;
#ifdef _WIN32
    WIN32_FIND_DATAA entry;
    char glob[PATH_SIZE];
    if (!join(glob, base, "*"))
        return false;
    HANDLE h = FindFirstFileA(glob, &entry);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    do {
        add_station(r, base, entry.cFileName);
    } while (FindNextFileA(h, &entry));
    FindClose(h);
#else
    DIR *d = opendir(base);
    if (!d)
        return false;
    struct dirent *e;
    while ((e = readdir(d)))
        add_station(r, base, e->d_name);
    closedir(d);
#endif
    if (r->count > 1)
        qsort(r->stations, r->count, sizeof(Station), compare);
    return true;
}

static bool numbers(const char *p, int *out, int count, int max, char delim)
{
    for (int i = 0; i < count; i++) {
        char *end;
        long v = strtol(p, &end, 10);
        if (end == p || v < 0 || v > max)
            return false;
        out[i] = (int)v;
        while (isspace((unsigned char)*end))
            end++;
        if (i == count - 1)
            return *end == 0;
        if (*end != delim)
            return false;
        p = end + 1;
    }
    return false;
}

static bool field(const Radio *r, Display *d, char *key, char *value)
{
    int n[4];
    if (equal(key, "file")) {
        const char *ext = strrchr(value, '.');
        if (!ext || !join(d->path, r->root, value))
            return false;
        d->format = equal(ext, ".bin")   ? BIN
                    : equal(ext, ".jxl") ? JXL
                    : equal(ext, ".txt") ? PLAIN
                                         : 0;
        return d->format != 0;
    }
    if (equal(key, "size") && numbers(value, n, 2, 65535, 'x')) {
        d->w = n[0];
        d->h = n[1];
        return true;
    }
    if (equal(key, "menu") && numbers(value, n, 4, 65535, ',')) {
        d->menu = (Rect){n[0], n[1], n[2], n[3]};
        return true;
    }
    if ((equal(key, "normal") || equal(key, "selected")) && numbers(value, n, 2, 15, ',')) {
        int attr = n[0] + 16 * n[1];
        if (equal(key, "normal"))
            d->normal = attr;
        else
            d->selected = attr;
        return true;
    }
    if ((equal(key, "ice") || equal(key, "keys")) && (equal(value, "yes") || equal(value, "no"))) {
        if (equal(key, "ice"))
            d->ice = equal(value, "yes");
        else
            d->keys = equal(value, "yes");
        return true;
    }
    return false;
}

static void add_display(Radio *r, Display d)
{
    if (d.format != JXL) {
        d.menu.x--;
        d.menu.y--;
    }
    Rect m = d.menu;
    if (!d.format || m.x < 0 || m.y < 0 || !m.w || !m.h || m.x + m.w > d.w || m.y + m.h > d.h ||
        !path_type(d.path, false))
        return;
    Display *list = realloc(r->displays, (r->ndisplays + 1) * sizeof d);
    if (!list)
        return;
    r->displays = list;
    list[r->ndisplays++] = d;
}

void load_displays(Radio *r)
{
    FILE *f = fopen(r->config, "r");
    if (!f) {
        radio_error("Cannot open %s (%s). Using built-in menu", r->config, strerror(errno));
        return;
    }
    char line[PATH_SIZE];
    bool valid = false;
    Display d = {0};
    while (fgets(line, sizeof line, f)) {
        char *p = trim(line);
        if (!*p || *p == '#' || *p == ';')
            continue;
        if (*p == '[') {
            if (valid)
                add_display(r, d);
            valid = equal(p, "[display]");
            d = (Display){.normal = 7, .selected = 31, .ice = true};
        } else if (valid) {
            char *eq = strchr(p, '=');
            if (eq)
                *eq = 0;
            valid = eq && field(r, &d, trim(p), trim(eq + 1));
        }
    }
    if (valid && !ferror(f))
        add_display(r, d);
    fclose(f);
}

void dispose(Radio *r)
{
    for (int i = 0; i < r->count; i++)
        free(r->stations[i].tracks);
    free(r->stations);
    free(r->displays);
}

// Store the exact caller ID after the station line. IDs may contain newlines.
static bool user_path(const Radio *r, const char *id, char *path, bool create)
{
    char dir[PATH_SIZE], name[33];
    digest(id, name);
    if (!join(dir, r->root, "users") || !join(path, dir, name)) {
        radio_error("Preference path too long under %s", r->root);
        return false;
    }
    radio_debug("%s preference %s", create ? "Updating" : "Looking up", path);
    if (create) {
#ifdef _WIN32
        int result = _mkdir(dir);
#else
        int result = mkdir(dir, 0700);
#endif
        if (result && errno != EEXIST) {
            radio_error("Cannot create %s (%s)", dir, strerror(errno));
            return false;
        }
        if (result && !path_type(dir, true)) {
            radio_error("Cannot save preference, %s is not a directory", dir);
            return false;
        }
    }
    return true;
}

int preference(const Radio *r, const char *user)
{
    char path[PATH_SIZE], id[NAME_SIZE + 1];
    if (!user_path(r, user, path, false))
        return -1;
    errno = 0;
    FILE *f = path_type(path, false) ? fopen(path, "rb") : NULL;
    if (!f) {
        if (errno == ENOENT)
            radio_debug("No saved preference at %s", path);
        else
            radio_error("Cannot read preference %s (%s)", path, errno ? strerror(errno) : "not a file");
        return -1;
    }
    bool valid = fgets(id, sizeof id, f) && strchr(id, '\n');
    bool match = valid;
    for (const unsigned char *p = (const unsigned char *)user; match && *p; p++)
        match = fgetc(f) == *p;
    match = match && fgetc(f) == EOF;
    if (ferror(f))
        radio_error("Read failed for preference %s (%s)", path, strerror(errno));
    else if (!valid && feof(f) && ftell(f) == 0)
        radio_debug("Preference cleared at %s", path);
    else if (!valid)
        radio_error("Invalid preference format at %s", path);
    else if (!match)
        radio_error("Caller ID mismatch in preference %s", path);
    else {
        fclose(f);
        *strchr(id, '\n') = 0;
        for (int i = 0; i < r->count; i++)
            if (!strcmp(r->stations[i].id, id)) {
                radio_debug("Loaded station %s", id);
                return i;
            }
        radio_error("Saved station %s is unavailable for %s", id, path);
        return -1;
    }
    fclose(f);
    return -1;
}

// Replacing a link with rename() would silently disconnect a shared
// preference file. Write beside its resolved target instead.
static bool preference_target(char *path, bool *linked)
{
    *linked = false;
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    if (attrs == INVALID_FILE_ATTRIBUTES)
        return GetLastError() == ERROR_FILE_NOT_FOUND;
    if (!(attrs & FILE_ATTRIBUTE_REPARSE_POINT))
        return true;
    HANDLE file = CreateFileA(path, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                              OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE)
        return false;
    DWORD n = GetFinalPathNameByHandleA(file, path, PATH_SIZE, FILE_NAME_NORMALIZED);
    CloseHandle(file);
    if (!n || n >= PATH_SIZE)
        return false;
#else
    struct stat st;
    if (lstat(path, &st))
        return errno == ENOENT;
    if (!S_ISLNK(st.st_mode))
        return true;
    char *target = realpath(path, NULL);
    if (!target)
        return false;
    bool ok = strlen(target) < PATH_SIZE;
    if (ok)
        strcpy(path, target);
    free(target);
    if (!ok)
        return false;
#endif
    *linked = true;
    return path_type(path, false);
}

bool save(const Radio *r, const char *user, int choice)
{
    char path[PATH_SIZE], tmp[PATH_SIZE + 32];
    bool linked;
    if (!user_path(r, user, path, true))
        return false;
    if (!preference_target(path, &linked)) {
        radio_error("Cannot resolve preference target %s", path);
        return false;
    }
    if (choice < 0 && !linked) {
        if (remove(path) && errno != ENOENT) {
            radio_error("Cannot remove preference %s (%s)", path, strerror(errno));
            return false;
        }
        radio_debug("Cleared preference %s", path);
        return true;
    }
#ifdef _WIN32
    snprintf(tmp, sizeof tmp, "%s.%d.tmp", path, _getpid());
#else
    snprintf(tmp, sizeof tmp, "%s.%ld.tmp", path, (long)getpid());
#endif
    FILE *f = fopen(tmp, "wbx");
    if (!f) {
        radio_error("Cannot create temporary preference %s (%s)", tmp, strerror(errno));
        return false;
    }
    bool ok = choice < 0 || fprintf(f, "%s\n%s", r->stations[choice].id, user) > 0;
    if (fclose(f))
        ok = false;
    if (!ok)
        radio_error("Cannot write preference %s (%s)", tmp, strerror(errno));
#ifdef _WIN32
    else if (!MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING)) {
        radio_error("Cannot replace preference %s (Windows error %lu)", path,
                    (unsigned long)GetLastError());
        ok = false;
    }
#else
    else if (rename(tmp, path)) {
        radio_error("Cannot replace preference %s (%s)", path, strerror(errno));
        ok = false;
    }
#endif
    if (!ok)
        remove(tmp);
    else
        radio_debug("Saved %s to %s", choice < 0 ? "Off" : r->stations[choice].id, path);
    return ok;
}
