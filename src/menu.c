#include "radio.h"
#include <stdlib.h>
#include <OpenDoor.h>

static bool active, doorway;
static Rect box;
static int normal;

static void move_to(int x, int y) { emit(CSI "%d;%dH", y + 1, x + 1); }

static void colour(int attr, bool ice)
{
    static const int map[] = {0, 4, 2, 6, 1, 5, 3, 7};
    int fg = (attr & 8 ? 90 : 30) + map[attr & 7];
    int bg = (ice && (attr & 128) ? 100 : 40) + map[(attr >> 4) & 7];
    emit(CSI "0;%d;%d%sm", fg, bg, !ice && (attr & 128) ? ";5" : "");
}

void restore(void)
{
    if (!active)
        return;
    active = false;
    emit(CSI "0m" CSI "2J" CSI "H" CSI "=255%c" CSI "?7;25;33u", doorway ? 'h' : 'l');
}

static void clear_display(void) { emit(CSI "0m" CSI "2J" CSI "H"); }

typedef struct {
    int x, y;
    Rect menu;
    double coverage;
} Placement;

static Placement layout(const Display *d, Screen s)
{
    bool pixels = d->format == JXL;
    int w = pixels ? s.width : s.cols, h = pixels ? s.height : s.rows;
    Placement pos = {0};
    if ((pixels && !s.jxl) || d->w > w || d->h > h)
        return pos;
    pos.x = (w - d->w) / 2;
    pos.y = (h - d->h) / 2;
    Rect m = d->menu;
    m.x += pos.x;
    m.y += pos.y;
    if (pixels) {
        // Round inward after centering. A partial cell would paint over the bezel.
        int right = (m.x + m.w) / s.cw, bottom = (m.y + m.h) / s.ch;
        m.x = (m.x + s.cw - 1) / s.cw;
        m.y = (m.y + s.ch - 1) / s.ch;
        m.w = right - m.x;
        m.h = bottom - m.y;
    }
    if (m.w <= 0 || m.h <= 0)
        return pos;
    pos.menu = m;
    pos.coverage = ((double)d->w * d->h) / ((double)w * h);
    return pos;
}

static bool draw_bin(FILE *f, const Display *d, Placement p)
{
    if (fseek(f, 0, SEEK_END) || ftell(f) != 2L * d->w * d->h || fseek(f, 0, SEEK_SET))
        return false;
    emit(CSI "=255h");
    int attr = -1;
    bool ok = true;
    for (int y = 0; y < d->h && ok; y++) {
        move_to(p.x, p.y + y);
        char run[512];
        int n = 0;
        for (int x = 0; x < d->w; x++) {
            int c = fgetc(f), a = fgetc(f);
            if (a == EOF) {
                ok = false;
                break;
            }
            if (a != attr) {
                send_bytes(run, n);
                n = 0;
                attr = a;
                colour(a, d->ice);
            }
            if (c < 32 || c == 127)
                run[n++] = 0;
            run[n++] = (char)c;
        }
        send_bytes(run, n);
    }
    emit(CSI "=255l");
    return ok;
}

static bool draw_text(FILE *f, const Display *d, Placement p)
{
    int x = 0, y = 0, c;
    move_to(p.x, p.y);
    while ((c = fgetc(f)) != EOF) {
        if (c == '\r')
            continue;
        if (c == '\n') {
            if (++y >= d->h)
                break;
            move_to(p.x, p.y + y);
            x = 0;
        } else if (x < d->w) {
            if (c == '\t') {
                do {
                    emit(" ");
                    x++;
                } while (x % 8 && x < d->w);
            } else {
                emit("%c", c < 32 || c == 127 ? ' ' : c);
                x++;
            }
        }
    }
    return !ferror(f);
}

static bool draw(const Display *d, Placement p)
{
    clear_display();
    if (d->format == JXL) {
        char name[128];
        if (!cache_image(d->path, name))
            return false;
        emit(ST_APC "C;DrawJXL;DX=%d;DY=%d;SW=%d;SH=%d;%s" ST, p.x, p.y, d->w, d->h, name);
        return true;
    }
    FILE *f = fopen(d->path, "rb");
    if (!f)
        return false;
    bool ok = d->format == BIN ? draw_bin(f, d, p) : draw_text(f, d, p);
    fclose(f);
    return ok;
}

static void line(int row, int attr, const char *text)
{
    move_to(box.x, box.y + row);
    colour(attr, true);
    emit("%-*.*s", box.w, box.w, text);
}

static int background(Radio *r)
{
    Screen screen = geometry();
    radio_debug("Caller screen %dx%d cells, %dx%d pixels, JXL %s", screen.cols, screen.rows,
                screen.width, screen.height, screen.jxl ? "yes" : "no");
    doorway = screen.doorway;
    active = true;
    emit(CSI "?7;25;33s" CSI "?7;25;33l");
    load_displays(r);
    for (;;) {
        Display *best = NULL;
        Placement pos = {0};
        for (int i = 0; i < r->ndisplays; i++) {
            Display *d = &r->displays[i];
            if (!d->format)
                continue;
            Placement candidate = layout(d, screen);
            if (candidate.coverage > pos.coverage ||
                (best && candidate.coverage == pos.coverage && d->format > best->format)) {
                pos = candidate;
                best = d;
            }
        }
        if (!best)
            break;
        if (draw(best, pos)) {
            radio_debug("Showing menu on %s", best->path);
            box = pos.menu;
            normal = best->normal;
            if (best->keys && box.h > 1) {
                box.h--;
                line(box.h, normal,
                     box.w >= 39 ? "Up/Down: Tune   Enter: Play   Esc: Quit"
                                 : "Enter: Play  Esc: Quit");
            }
            return best->selected;
        }
        radio_error("Cannot display %s, trying next screen", best->path);
        best->format = 0;
    }
    clear_display();
    normal = 11;
    int width = screen.cols < 40 ? screen.cols : 40;
    int height = screen.rows < 14 ? screen.rows : 14;
    box = (Rect){(screen.cols - width) / 2, (screen.rows - height) / 2, width, height};
    if (height > 2) {
        line(0, 15, "SyncTERM Radio");
        line(height - 1, normal, "Up/Down: Tune   Enter: Play   Esc: Quit");
        box.y++;
        box.h -= 2;
    }
    return 176;
}

static void progress(int current, int total)
{
    char msg[80];
    snprintf(msg, sizeof msg, "Uploading file %d of %d...", current, total);
    line(0, normal, msg);
}

int interactive(Radio *r, const char *user, int saved)
{
    int selected = background(r);
    int current = saved < 0 ? 0 : saved, top = 0;
    int previous = -1, previous_top = -1;
    for (;;) {
        if (current < top)
            top = current;
        if (current >= top + box.h)
            top = current - box.h + 1;
        for (int i = 0; i < box.h; i++) {
            int index = top + i;
            // On a slow link a lightbar move should repaint only the two changed rows.
            if (top == previous_top && (previous == current || (index != previous && index != current)))
                continue;
            const char *text = index < r->count    ? r->stations[index].label
                               : index == r->count ? "Off"
                                                   : "";
            line(i, index == current ? selected : normal, text);
        }
        previous = current;
        previous_top = top;
        int k = key();
        switch (k) {
        case 27:
        case 'q':
        case 'Q':
            return 0;
        case 256 + OD_KEY_UP:
            current--;
            break;
        case 256 + OD_KEY_DOWN:
            current++;
            break;
        case 256 + OD_KEY_HOME:
            current = 0;
            break;
        case 256 + OD_KEY_END:
            current = r->count;
            break;
        case 256 + OD_KEY_PGUP:
            current -= box.h;
            break;
        case 256 + OD_KEY_PGDN:
            current += box.h;
            break;
        case '\r':
        case '\n': {
            int choice = current == r->count ? -1 : current;
            if (choice >= 0)
                line(0, normal, "Checking station cache...");
            if (!play(r, choice, progress)) {
                line(0, selected, "Cache update failed. Press a key.");
                key();
                previous_top = -1;
                break;
            }
            bool ok = save(r, user, choice);
            if (!ok) {
                line(0, selected, "Cannot save choice. Press a key.");
                key();
            }
            return ok ? 0 : 1;
        }
        }
        if (current < 0)
            current = 0;
        if (current > r->count)
            current = r->count;
    }
}
