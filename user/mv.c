#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: mv SRC DEST\n"); return 1; }
    char dest[512];
    struct stat st;
    strncpy(dest, argv[2], sizeof dest - 1);
    dest[sizeof dest - 1] = 0;
    if (stat(argv[2], &st) == 0 && S_ISDIR(st.st_type)) {
        const char *b = strrchr(argv[1], '/');
        snprintf(dest, sizeof dest, "%s/%s", argv[2], b ? b + 1 : argv[1]);
    }
    if (rename(argv[1], dest) < 0) { fprintf(stderr, "mv: %s: %s\n", argv[1], strerror(errno)); return 1; }
    return 0;
}
