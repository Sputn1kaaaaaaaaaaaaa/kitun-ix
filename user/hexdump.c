#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    int fd = 0;
    if (argc > 1 && (fd = open(argv[1], O_RDONLY)) < 0) { fprintf(stderr, "hexdump: %s: %s\n", argv[1], strerror(errno)); return 1; }
    unsigned char buf[16];
    unsigned off = 0;
    int n;
    for (;;) {
        n = 0;
        int r;
        while (n < 16 && (r = read(fd, buf + n, 16 - n)) > 0) n += r;
        if (n <= 0) break;
        printf("%08x  ", off);
        for (int i = 0; i < 16; i++) {
            if (i < n) printf("%02x ", buf[i]); else printf("   ");
            if (i == 7) putchar(' ');
        }
        printf(" |");
        for (int i = 0; i < n; i++) putchar(buf[i] >= 32 && buf[i] < 127 ? buf[i] : '.');
        printf("|\n");
        off += n;
        if (n < 16) break;
    }
    printf("%08x\n", off);
    return 0;
}
