#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: cp SRC DEST\n"); return 1; }
    char dest[512];
    struct stat st;
    strncpy(dest, argv[2], sizeof dest - 1);
    dest[sizeof dest - 1] = 0;
    if (stat(argv[2], &st) == 0 && S_ISDIR(st.st_type)) {
        const char *b = strrchr(argv[1], '/');
        snprintf(dest, sizeof dest, "%s/%s", argv[2], b ? b + 1 : argv[1]);
    }
    int in = open(argv[1], O_RDONLY);
    if (in < 0) { fprintf(stderr, "cp: %s: %s\n", argv[1], strerror(errno)); return 1; }
    if (fstat(in, &st) == 0 && S_ISDIR(st.st_type)) { fprintf(stderr, "cp: %s: is a directory\n", argv[1]); return 1; }
    int out = open(dest, O_WRONLY | O_CREAT | O_TRUNC);
    if (out < 0) { fprintf(stderr, "cp: %s: %s\n", dest, strerror(errno)); return 1; }
    char buf[4096];
    int n;
    while ((n = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, n) != n) { fprintf(stderr, "cp: write: %s\n", strerror(errno)); return 1; }
    close(in);
    close(out);
    return 0;
}
