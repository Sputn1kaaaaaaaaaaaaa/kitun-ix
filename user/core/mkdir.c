#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
static int mkpath(char *p)
{
    for (char *s = p + 1; *s; s++) {
        if (*s != '/') continue;
        *s = 0;
        struct stat st;
        if (stat(p, &st) < 0 && mkdir(p, 0755) < 0) return -1;
        *s = '/';
    }
    struct stat st;
    if (stat(p, &st) == 0 && S_ISDIR(st.st_type)) return 0;
    return mkdir(p, 0755);
}
int main(int argc, char **argv)
{
    int rc = 0, parents = 0;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p")) { parents = 1; continue; }
        if ((parents ? mkpath(argv[i]) : mkdir(argv[i], 0755)) < 0) {
            fprintf(stderr, "mkdir: %s: %s\n", argv[i], strerror(errno));
            rc = 1;
        }
    }
    if (argc < 2) { fprintf(stderr, "usage: mkdir [-p] DIR...\n"); return 1; }
    return rc;
}
