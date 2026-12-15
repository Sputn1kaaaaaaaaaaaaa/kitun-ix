/* mv SRC DEST - rename, or copy + delete when moving between filesystems */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

static int copy_then_delete(const char *src, const char *dst)
{
    struct stat st;
    if (stat(src, &st) < 0) return -1;
    if (!S_ISREG(st.st_type)) { errno = EXDEV; return -1; }   /* directories: not across filesystems */
    int in = open(src, O_RDONLY);
    if (in < 0) return -1;
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC);
    if (out < 0) { close(in); return -1; }
    char buf[4096];
    int n;
    while ((n = read(in, buf, sizeof buf)) > 0)
        if (write(out, buf, n) != n) { close(in); close(out); unlink(dst); return -1; }
    close(in);
    close(out);
    chmod(dst, st.st_mode);
    return unlink(src);
}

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
    if (rename(argv[1], dest) < 0 && (errno != EXDEV || copy_then_delete(argv[1], dest) < 0)) {
        fprintf(stderr, "mv: %s: %s\n", argv[1], strerror(errno));
        return 1;
    }
    return 0;
}
