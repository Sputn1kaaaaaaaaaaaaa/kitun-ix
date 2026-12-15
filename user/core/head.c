#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
int main(int argc, char **argv)
{
    int n = 10, i = 1;
    if (i < argc && !strcmp(argv[i], "-n") && i + 1 < argc) { n = atoi(argv[i + 1]); i += 2; }
    else if (i < argc && argv[i][0] == '-' && argv[i][1]) { n = atoi(argv[i] + 1); i++; }
    FILE *f = stdin;
    if (i < argc) {
        f = fopen(argv[i], "r");
        if (!f) { fprintf(stderr, "head: %s: %s\n", argv[i], strerror(errno)); return 1; }
    }
    char line[1024];
    while (n-- > 0 && fgets(line, sizeof line, f)) fputs(line, stdout);
    return 0;
}
