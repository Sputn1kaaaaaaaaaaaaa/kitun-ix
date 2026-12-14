#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    int fds[16], n = 0, flags = O_WRONLY | O_CREAT | O_TRUNC, i = 1;
    if (i < argc && !strcmp(argv[i], "-a")) { flags = O_WRONLY | O_CREAT | O_APPEND; i++; }
    for (; i < argc && n < 16; i++) {
        int fd = open(argv[i], flags);
        if (fd < 0) fprintf(stderr, "tee: %s: %s\n", argv[i], strerror(errno));
        else fds[n++] = fd;
    }
    char buf[4096];
    int r;
    while ((r = read(0, buf, sizeof buf)) > 0) {
        write(1, buf, r);
        for (int k = 0; k < n; k++) write(fds[k], buf, r);
    }
    return 0;
}
