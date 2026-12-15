/* more [FILE]... - page through text one screen at a time.
 * Space: next page, Enter: next line, q: quit. */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <kitunix.h>

static int rows = 25, cols = 80, shown, quit;
static int ttyfd = -1;

static int ask(void)
{
    printf("\033[7m--More--\033[0m");
    fflush(stdout);
    kx_ttymode(TTY_RAW);
    char c = 'q';
    read(ttyfd, &c, 1);
    kx_ttymode(TTY_COOKED);
    printf("\r        \r");
    if (c == 'q' || c == 'Q' || c == 3) return -1;
    if (c == '\n' || c == '\r') return rows - 2;   /* one more line */
    return 0;                                       /* a whole page */
}

static void page(int fd)
{
    char buf[1024];
    int n, col = 0;
    while (!quit && (n = read(fd, buf, sizeof buf)) > 0) {
        for (int i = 0; i < n && !quit; i++) {
            putchar(buf[i]);
            if (buf[i] == '\n' || ++col >= cols) {
                col = 0;
                if (++shown >= rows - 1 && ttyfd >= 0) {
                    int r = ask();
                    if (r < 0) quit = 1;
                    else shown = r;
                }
            }
        }
    }
    fflush(stdout);
}

int main(int argc, char **argv)
{
    struct kx_winsize ws;
    if (kx_ttysize(&ws) == 0) { rows = ws.rows; cols = ws.cols; }
    if (isatty(1)) ttyfd = isatty(0) ? 0 : open("/dev/tty", O_RDONLY);
    if (argc < 2) { page(0); return 0; }
    int status = 0;
    for (int i = 1; i < argc && !quit; i++) {
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) { fprintf(stderr, "more: %s: %s\n", argv[i], strerror(errno)); status = 1; continue; }
        if (argc > 2) { printf("::::::::::::::\n%s\n::::::::::::::\n", argv[i]); shown += 3; }
        page(fd);
        close(fd);
    }
    return status;
}
