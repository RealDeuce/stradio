#ifndef RADIO_H
#define RADIO_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#define equal(a, b) (_stricmp((a), (b)) == 0)
#else
#include <strings.h>
#define equal(a, b) (strcasecmp((a), (b)) == 0)
#endif

#define TRACK_LIMIT 128
#define PATH_SIZE 2048
#define NAME_SIZE 256
#define CSI "\033["
#define ST_APC "\033_SyncTERM:"
#define ST "\033\\"

typedef struct {
    char file[NAME_SIZE];
    const char *verb;
} Track;

typedef struct {
    char id[NAME_SIZE], label[NAME_SIZE], group[NAME_SIZE];
    bool shuffle;
    int count;
    Track *tracks;
} Station;

typedef struct {
    int x, y, w, h;
} Rect;

typedef struct {
    char path[PATH_SIZE];
    enum { PLAIN = 1, BIN, JXL } format;
    int w, h;
    Rect menu;
    int normal, selected;
    bool ice, keys;
} Display;

typedef struct {
    int cols, rows, width, height, cw, ch;
    bool jxl, doorway;
} Screen;

typedef struct {
    char root[PATH_SIZE], config[PATH_SIZE];
    Station *stations;
    int count;
    Display *displays;
    int ndisplays;
} Radio;

void log_init(const Radio *, const char *path, bool debug);
void radio_error(const char *format, ...);
void radio_debug(const char *format, ...);

bool setup(Radio *, const char *config);
void load_displays(Radio *);
bool discover(Radio *);
void dispose(Radio *);
bool station_path(const Radio *, const Station *, const char *file, char *path);
void digest(const char *s, char hex[33]);
int preference(const Radio *, const char *user);
bool save(const Radio *, const char *user, int choice);

bool output_ok(void);
void send_bytes(const char *, int);
void finish_output(const char *screen);
void emit(const char *fmt, ...);
bool supported(void);
Screen geometry(void);
int key(void);
bool cache_image(const char *path, char name[128]);
typedef void (*Progress)(const char *file, int done, int total, int queued, int tracks);
bool play(const Radio *, int choice, Progress);
void restore(void);
int interactive(Radio *, const char *user, int saved);
#endif
