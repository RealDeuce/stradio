#include "radio.h"
#include <stdlib.h>
#include <OpenDoor.h>

static bool active, doorway, hints;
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
    char screen[64];
    if (active)
        snprintf(screen, sizeof screen, CSI "0m" CSI "2J" CSI "H" CSI "=255%c" CSI "?7;25;33u",
                 doorway ? 'h' : 'l');
    finish_output(active ? screen : NULL);
    active = false;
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
            hints = best->keys && box.h > 1;
            if (hints)
                box.h--;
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
        hints = true;
        box.y++;
        box.h -= 2;
    }
    return 176;
}

// Reuse the menu and its key hints for the transfer, leaving the artwork intact.
static int status_row(void)
{
    int height = box.h + hints;
    return height > 4 ? (height - 3) / 2 : 0;
}

static void checking(const Station *s, int selected)
{
    int row = status_row();
    for (int i = 0; i < box.h + hints; i++) {
        if (i == row)
            line(i, normal, "Checking station cache...");
        else if (i == 0)
            line(i, selected, s->label);
        else
            line(i, normal, "");
    }
}

// Only called between complete APC commands. Count verified files, including
// credits, separately from playlist entries, which may repeat a file.
static void progress(const char *file, int done, int total, int queued, int tracks)
{
    int row = status_row(), rows = box.h + hints - row;
    char msg[NAME_SIZE + 64];
    if (!file)
        strcpy(msg, "Cache ready");
    else if (box.w < 25 || rows == 1)
        snprintf(msg, sizeof msg, "%d/%d %s", done + 1, total, rows == 1 ? file : "");
    else
        snprintf(msg, sizeof msg, "Uploading file %d of %d", done + 1, total);
    line(row, normal, msg);
    if (rows > 1)
        line(row + 1, normal, file ? file : "");
    if (rows > 2) {
        if (box.w >= 12 && (size_t)box.w < sizeof msg) {
            int width = box.w - 7;
            int filled = width * done / total;
            msg[0] = '[';
            memset(msg + 1, '#', filled);
            memset(msg + 1 + filled, '-', width - filled);
            snprintf(msg + 1 + width, sizeof msg - 1 - width, "] %3d%%", 100 * done / total);
        } else
            snprintf(msg, sizeof msg, "%d%%", 100 * done / total);
        line(row + 2, normal, msg);
    }
    if (rows > 3) {
        snprintf(msg, sizeof msg, box.w >= 28 ? "%d of %d tracks queued" : "%d/%d queued", queued,
                 tracks);
        line(row + 3, normal, msg);
    }
}

// The main menu indexes the first station of each group or standalone station,
// followed by r->count for Off. A submenu covers a contiguous range of stations.
typedef struct {
    int *entries;
    int first, count, current, top;
} Menu;

static int station_index(const Menu *m, int row)
{
    return m->entries ? m->entries[row] : m->first + row;
}

static Menu submenu(const Menu *root, int saved)
{
    int first = root->entries[root->current];
    int end = root->entries[root->current + 1];
    return (Menu){.first = first,
                  .count = end - first,
                  .current = saved >= first && saved < end ? saved - first : 0};
}

static void menu_row(const Radio *r, const Menu *m, int row, int attr)
{
    int index = m->top + row;
    if (index >= m->count) {
        line(row, attr, "");
        return;
    }
    int choice = station_index(m, index);
    if (choice == r->count) {
        line(row, attr, "Off");
        return;
    }
    const Station *s = &r->stations[choice];
    if (m->entries && *s->group) {
        char label[NAME_SIZE + 2];
        snprintf(label, sizeof label, "[%.*s]", box.w > 2 ? box.w - 2 : 1, s->group);
        line(row, attr, label);
    } else
        line(row, attr, s->label);
}

enum Action { MENU_ENTER, MENU_BACK, MENU_QUIT };

static enum Action choose(const Radio *r, Menu *m, int selected, bool groups)
{
    if (hints) {
        const char *help;
        if (!m->entries)
            help = box.w >= 31 ? "Enter: Play  Esc: Back  Q: Quit" : "Esc: Back  Q: Quit";
        else if (groups)
            help = "Enter: Select  Esc/Q: Quit";
        else
            help = box.w >= 39 ? "Up/Down: Tune   Enter: Play   Esc: Quit" : "Enter: Play  Esc: Quit";
        line(box.h, normal, help);
    }
    int previous = -1, previous_top = -1;
    for (;;) {
        if (m->current < m->top)
            m->top = m->current;
        if (m->current >= m->top + box.h)
            m->top = m->current - box.h + 1;
        for (int i = 0; i < box.h; i++) {
            int index = m->top + i;
            // On a slow link a lightbar move should repaint only the two changed rows.
            if (m->top == previous_top &&
                (previous == m->current || (index != previous && index != m->current)))
                continue;
            menu_row(r, m, i, index == m->current ? selected : normal);
        }
        previous = m->current;
        previous_top = m->top;
        switch (key()) {
        case 27:
            return MENU_BACK;
        case 'q':
        case 'Q':
            return MENU_QUIT;
        case 256 + OD_KEY_UP:
            m->current--;
            break;
        case 256 + OD_KEY_DOWN:
            m->current++;
            break;
        case 256 + OD_KEY_HOME:
            m->current = 0;
            break;
        case 256 + OD_KEY_END:
            m->current = m->count - 1;
            break;
        case 256 + OD_KEY_PGUP:
            m->current -= box.h;
            break;
        case 256 + OD_KEY_PGDN:
            m->current += box.h;
            break;
        case '\r':
        case '\n':
            return MENU_ENTER;
        }
        if (m->current < 0)
            m->current = 0;
        if (m->current >= m->count)
            m->current = m->count - 1;
    }
}

int interactive(Radio *r, const char *user, int saved)
{
    Menu root = {0}, group;
    root.entries = malloc(((size_t)r->count + 1) * sizeof *root.entries);
    if (!root.entries) {
        radio_error("Cannot allocate station menu");
        return 1;
    }
    bool groups = false;
    for (int i = 0; i < r->count; i++) {
        const char *name = r->stations[i].group;
        if (*name)
            groups = true;
        if (!*name || !i || !equal(name, r->stations[i - 1].group))
            root.entries[root.count++] = i;
        if (i == saved)
            root.current = root.count - 1;
    }
    root.entries[root.count++] = r->count;
    Menu *menu = &root;
    if (saved >= 0 && *r->stations[saved].group) {
        group = submenu(&root, saved);
        menu = &group;
    }
    BOOL previous = od_enable_unsolicited_output(FALSE);
    int selected = background(r);
    od_enable_unsolicited_output(previous);
    int status = 0;
    while (output_ok()) {
        enum Action action = choose(r, menu, selected, groups);
        if (action == MENU_QUIT || (action == MENU_BACK && menu == &root))
            break;
        if (action == MENU_BACK) {
            menu = &root;
            continue;
        }
        int choice = station_index(menu, menu->current);
        if (choice == r->count)
            choice = -1;
        else if (menu == &root && *r->stations[choice].group) {
            group = submenu(&root, saved);
            menu = &group;
            continue;
        }
        if (choice >= 0)
            checking(&r->stations[choice], selected);
        if (!play(r, choice, progress)) {
            if (output_ok()) {
                line(status_row(), selected, "Cache update failed. Press a key to exit.");
                key();
            }
            status = 1;
            break;
        }
        if (!save(r, user, choice)) {
            line(0, selected, "Cannot save choice. Press a key.");
            key();
            status = 1;
        }
        break;
    }
    free(root.entries);
    return status;
}
