/* edit - a small full-screen text editor (uses the tty raw mode).
 * Keys: arrows/Home/End/PgUp/PgDn move, ^S save, ^Q quit, ^K cut line.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <kitunix.h>

typedef struct { char *s; int len, cap; } line_t;

static line_t *lines;
static int nlines, capl;
static int cx, cy, rowoff, coloff;
static int rows = 25, cols = 80;
static int dirty;
static char filename[256];
static char status[128];

static char obuf[16384];
static int olen;
static void out(const char *s, int n) { if (olen + n > (int)sizeof obuf) { write(1, obuf, olen); olen = 0; } memcpy(obuf + olen, s, n); olen += n; }
static void outs(const char *s) { out(s, strlen(s)); }
static void oflush(void) { write(1, obuf, olen); olen = 0; }

static void line_insert(int at, const char *s, int len)
{
    if (nlines == capl) { capl = capl ? capl * 2 : 64; lines = realloc(lines, capl * sizeof(line_t)); }
    memmove(&lines[at + 1], &lines[at], (nlines - at) * sizeof(line_t));
    line_t *l = &lines[at];
    l->cap = len + 16;
    l->s = malloc(l->cap);
    memcpy(l->s, s, len);
    l->len = len;
    nlines++;
}

static void line_delete(int at)
{
    free(lines[at].s);
    memmove(&lines[at], &lines[at + 1], (nlines - at - 1) * sizeof(line_t));
    nlines--;
}

static void line_reserve(line_t *l, int need)
{
    if (need <= l->cap) return;
    while (l->cap < need) l->cap *= 2;
    l->s = realloc(l->s, l->cap);
}

static void load(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) { line_insert(0, "", 0); snprintf(status, sizeof status, "New file"); return; }
    char buf[4096], cur[4096];
    int cl = 0, n;
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        for (int i = 0; i < n; i++) {
            if (buf[i] == '\n') { line_insert(nlines, cur, cl); cl = 0; }
            else if (cl < (int)sizeof cur) cur[cl++] = buf[i];
        }
    }
    if (cl || nlines == 0) line_insert(nlines, cur, cl);
    close(fd);
    snprintf(status, sizeof status, "Read %d lines", nlines);
}

static void save(void)
{
    int fd = open(filename, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0) { snprintf(status, sizeof status, "Save failed: %s", strerror(errno)); return; }
    int bytes = 0;
    for (int i = 0; i < nlines; i++) {
        write(fd, lines[i].s, lines[i].len);
        write(fd, "\n", 1);
        bytes += lines[i].len + 1;
    }
    close(fd);
    dirty = 0;
    snprintf(status, sizeof status, "Wrote %d lines, %d bytes to %s", nlines, bytes, filename);
}

static void draw(void)
{
    int textrows = rows - 2;
    if (cy < rowoff) rowoff = cy;
    if (cy >= rowoff + textrows) rowoff = cy - textrows + 1;
    if (cx < coloff) coloff = cx;
    if (cx >= coloff + cols) coloff = cx - cols + 1;
    outs("\033[?25l\033[H");
    for (int y = 0; y < textrows; y++) {
        int i = y + rowoff;
        if (i < nlines) {
            int len = lines[i].len - coloff;
            if (len < 0) len = 0;
            if (len > cols) len = cols;
            out(lines[i].s + coloff, len);
        } else outs("\033[34m~\033[0m");
        outs("\033[K\r\n");
    }
    char bar[256];
    int n = snprintf(bar, sizeof bar, " %s%s  |  line %d/%d, col %d  |  ^S save  ^Q quit  ^K cut",
                     filename, dirty ? " [modified]" : "", cy + 1, nlines, cx + 1);
    if (n > cols) n = cols;
    outs("\033[7m");
    out(bar, n);
    for (int i = n; i < cols; i++) out(" ", 1);
    outs("\033[0m\r\n\033[K");
    out(status, strlen(status) > (size_t)cols ? cols : strlen(status));
    char pos[32];
    snprintf(pos, sizeof pos, "\033[%d;%dH\033[?25h", cy - rowoff + 1, cx - coloff + 1);
    outs(pos);
    oflush();
}

static int readkey(void)
{
    char c;
    if (read(0, &c, 1) != 1) return -1;
    if (c != 27) return (unsigned char)c;
    char seq[3];
    if (read(0, &seq[0], 1) != 1 || seq[0] != '[') return 27;
    if (read(0, &seq[1], 1) != 1) return 27;
    if (seq[1] >= '0' && seq[1] <= '9') {
        if (read(0, &seq[2], 1) != 1) return 27;
        if (seq[1] == '3') return 1003;   /* Delete */
        if (seq[1] == '5') return 1005;   /* PgUp */
        if (seq[1] == '6') return 1006;   /* PgDn */
        if (seq[1] == '1' || seq[1] == '7') return 1007;  /* Home */
        if (seq[1] == '4' || seq[1] == '8') return 1008;  /* End */
        return 27;
    }
    switch (seq[1]) {
    case 'A': return 1000 + 'A';
    case 'B': return 1000 + 'B';
    case 'C': return 1000 + 'C';
    case 'D': return 1000 + 'D';
    case 'H': return 1007;
    case 'F': return 1008;
    }
    return 27;
}

static void clamp(void)
{
    if (cy >= nlines) cy = nlines - 1;
    if (cy < 0) cy = 0;
    if (cx > lines[cy].len) cx = lines[cy].len;
}

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: edit FILE\n"); return 1; }
    strncpy(filename, argv[1], sizeof filename - 1);
    struct kx_winsize ws;
    if (kx_ttysize(&ws) == 0) { rows = ws.rows; cols = ws.cols; }
    load(filename);
    int oldmode = kx_ttymode(TTY_RAW);
    int quit_confirm = 0;
    outs("\033[2J");
    for (;;) {
        draw();
        int k = readkey();
        if (k < 0) break;
        line_t *l = &lines[cy];
        if (k != 17) quit_confirm = 0;
        switch (k) {
        case 17:   /* ^Q */
            if (dirty && !quit_confirm) {
                snprintf(status, sizeof status, "Unsaved changes! Press ^Q again to quit without saving.");
                quit_confirm = 1;
                break;
            }
            goto done;
        case 19: save(); break;   /* ^S */
        case 11:   /* ^K: cut line */
            if (nlines > 1) line_delete(cy); else l->len = 0;
            dirty = 1; clamp(); break;
        case 1000 + 'A': cy--; clamp(); break;
        case 1000 + 'B': cy++; clamp(); break;
        case 1000 + 'C':
            if (cx < l->len) cx++;
            else if (cy < nlines - 1) { cy++; cx = 0; }
            break;
        case 1000 + 'D':
            if (cx > 0) cx--;
            else if (cy > 0) { cy--; cx = lines[cy].len; }
            break;
        case 1007: cx = 0; break;
        case 1008: cx = l->len; break;
        case 1005: cy -= rows - 2; clamp(); break;
        case 1006: cy += rows - 2; clamp(); break;
        case '\r': case '\n':
            line_insert(cy + 1, l->s + cx, lines[cy].len - cx);
            lines[cy].len = cx;
            cy++; cx = 0; dirty = 1;
            break;
        case 8: case 127:
            if (cx > 0) {
                memmove(l->s + cx - 1, l->s + cx, l->len - cx);
                l->len--; cx--; dirty = 1;
            } else if (cy > 0) {
                line_t *p = &lines[cy - 1];
                int plen = p->len;
                line_reserve(p, p->len + l->len + 1);
                memcpy(p->s + p->len, l->s, l->len);
                p->len += l->len;
                line_delete(cy);
                cy--; cx = plen; dirty = 1;
            }
            break;
        case 1003:
            if (cx < l->len) { memmove(l->s + cx, l->s + cx + 1, l->len - cx - 1); l->len--; dirty = 1; }
            else if (cy < nlines - 1) {
                line_t *nx = &lines[cy + 1];
                line_reserve(l, l->len + nx->len + 1);
                memcpy(l->s + l->len, nx->s, nx->len);
                l->len += nx->len;
                line_delete(cy + 1);
                dirty = 1;
            }
            break;
        default:
            if (k == '\t' || (k >= 32 && k < 127)) {
                line_reserve(l, l->len + 2);
                memmove(l->s + cx + 1, l->s + cx, l->len - cx);
                l->s[cx++] = (char)k;
                l->len++;
                dirty = 1;
            }
        }
    }
done:
    kx_ttymode(oldmode < 0 ? TTY_COOKED : oldmode);
    outs("\033[2J\033[H");
    oflush();
    return 0;
}
