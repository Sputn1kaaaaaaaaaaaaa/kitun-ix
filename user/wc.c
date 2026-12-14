/* wc [-lwc] [FILE...] */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>

static unsigned tl, tw, tc;
static int show_l, show_w, show_c;

static void report(unsigned l, unsigned w, unsigned c, const char *name)
{
    const char *sep = "";
    if (show_l) { printf("%s%7u", sep, l); sep = " "; }
    if (show_w) { printf("%s%7u", sep, w); sep = " "; }
    if (show_c) { printf("%s%7u", sep, c); sep = " "; }
    if (name) printf(" %s", name);
    printf("\n");
}

static void count(int fd, const char *name)
{
    char buf[4096];
    unsigned l = 0, w = 0, c = 0;
    int inword = 0, n;
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        for (int i = 0; i < n; i++) {
            c++;
            if (buf[i] == '\n') l++;
            int sp = buf[i] == ' ' || buf[i] == '\n' || buf[i] == '\t' || buf[i] == '\r';
            if (sp) inword = 0;
            else if (!inword) { inword = 1; w++; }
        }
    }
    report(l, w, c, name);
    tl += l; tw += w; tc += c;
}

int main(int argc, char **argv)
{
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
        for (char *p = argv[i] + 1; *p; p++) {
            if (*p == 'l') show_l = 1;
            else if (*p == 'w') show_w = 1;
            else if (*p == 'c') show_c = 1;
            else { fprintf(stderr, "wc: unknown option -%c\n", *p); return 2; }
        }
    if (!show_l && !show_w && !show_c) show_l = show_w = show_c = 1;
    if (i >= argc) { count(0, NULL); return 0; }
    int rc = 0, files = argc - i;
    for (; i < argc; i++) {
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) { fprintf(stderr, "wc: %s: %s\n", argv[i], strerror(errno)); rc = 1; continue; }
        count(fd, argv[i]);
        close(fd);
    }
    if (files > 1) report(tl, tw, tc, "total");
    return rc;
}
