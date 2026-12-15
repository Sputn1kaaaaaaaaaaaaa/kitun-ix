#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
int main(int argc, char **argv)
{
    int n = 10, i = 1;
    if (i < argc && !strcmp(argv[i], "-n") && i + 1 < argc) { n = atoi(argv[i + 1]); i += 2; }
    else if (i < argc && argv[i][0] == '-' && argv[i][1]) { n = atoi(argv[i] + 1); i++; }
    if (n <= 0) return 0;
    FILE *f = stdin;
    if (i < argc) {
        f = fopen(argv[i], "r");
        if (!f) { fprintf(stderr, "tail: %s: %s\n", argv[i], strerror(errno)); return 1; }
    }
    char **ring = calloc(n, sizeof(char *));
    int count = 0;
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        free(ring[count % n]);
        ring[count % n] = strdup(line);
        count++;
    }
    int start = count > n ? count - n : 0;
    for (int k = start; k < count; k++) fputs(ring[k % n], stdout);
    return 0;
}
