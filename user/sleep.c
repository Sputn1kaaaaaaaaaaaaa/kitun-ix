#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: sleep SECONDS\n"); return 1; }
    /* accept decimals like 0.5 */
    char *end;
    unsigned ms = strtoul(argv[1], &end, 10) * 1000;
    if (*end == '.') {
        unsigned scale = 100;
        for (end++; *end >= '0' && *end <= '9' && scale; end++, scale /= 10) ms += (*end - '0') * scale;
    }
    return usleep(ms * 1000) < 0;
}
