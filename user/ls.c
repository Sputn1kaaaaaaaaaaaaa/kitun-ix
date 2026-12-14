#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <errno.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>

static int opt_l, opt_a, opt_1;

static const char *color(unsigned type)
{
    if (type == KX_T_DIR) return "\033[1;34m";
    if (type == KX_T_CHR) return "\033[1;33m";
    return "";
}

static void show(const char *name, unsigned type, unsigned size, unsigned mtime, int tty)
{
    if (opt_l) {
        char t = type == KX_T_DIR ? 'd' : type == KX_T_CHR ? 'c' : '-';
        const char *perm = type == KX_T_DIR ? "rwxr-xr-x" : "rw-r--r--";
        time_t tt = mtime;
        struct tm *tm = gmtime(&tt);
        static const char *mo[] = { "Jan","Feb","Mar","Apr","May","Jun","Jul","Aug","Sep","Oct","Nov","Dec" };
        printf("%c%s root root %8u %s %2d %02d:%02d ", t, perm, size, mo[tm->tm_mon], tm->tm_mday, tm->tm_hour, tm->tm_min);
    }
    if (tty) printf("%s%s\033[0m%s", color(type), name, type == KX_T_DIR ? "/" : "");
    else printf("%s", name);
}

static int list(const char *path, int header)
{
    struct stat st;
    if (stat(path, &st) < 0) { fprintf(stderr, "ls: %s: %s\n", path, strerror(errno)); return 1; }
    int tty = isatty(1);
    if (!S_ISDIR(st.st_type)) {
        show(path, st.st_type, st.st_size, st.st_mtime, tty);
        putchar('\n');
        return 0;
    }
    DIR *d = opendir(path);
    if (!d) { fprintf(stderr, "ls: %s: %s\n", path, strerror(errno)); return 1; }
    if (header) printf("%s:\n", path);
    struct dirent *e;
    int col = 0;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.' && !opt_a) continue;
        if (opt_l || opt_1 || !tty) {
            unsigned mtime = 0;
            if (opt_l) {
                char full[512];
                snprintf(full, sizeof full, "%s/%s", path, e->d_name);
                struct stat s2;
                if (stat(full, &s2) == 0) mtime = s2.st_mtime;
            }
            show(e->d_name, e->d_type, e->d_size, mtime, tty);
            putchar('\n');
        } else {
            int w = (int)strlen(e->d_name) + (e->d_type == KX_T_DIR);
            if (col + 16 > 80) { putchar('\n'); col = 0; }
            show(e->d_name, e->d_type, 0, 0, tty);
            int pad = 16 - w;
            if (pad < 1) pad = 1;
            printf("%*s", pad, "");
            col += w + pad;
        }
    }
    if (col) putchar('\n');
    closedir(d);
    return 0;
}

int main(int argc, char **argv)
{
    int first = 1, rc = 0, nargs = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-') {
            for (char *p = argv[i] + 1; *p; p++) {
                if (*p == 'l') opt_l = 1;
                else if (*p == 'a') opt_a = 1;
                else if (*p == '1') opt_1 = 1;
                else { fprintf(stderr, "ls: unknown option -%c\n", *p); return 2; }
            }
        } else nargs++;
    }
    if (!nargs) return list(".", 0);
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-') continue;
        if (!first) putchar('\n');
        rc |= list(argv[i], nargs > 1);
        first = 0;
    }
    return rc;
}
