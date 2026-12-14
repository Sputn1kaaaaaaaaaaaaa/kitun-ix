/* grep: fixed-string search with -i -v -n -c */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <ctype.h>
static int icase, invert, number, countonly;
static const char *pat;
static int match(const char *line)
{
    if (!icase) return strstr(line, pat) != NULL;
    size_t pl = strlen(pat);
    for (; *line; line++) {
        size_t k = 0;
        while (k < pl && line[k] && tolower(line[k]) == tolower(pat[k])) k++;
        if (k == pl) return 1;
    }
    return pl == 0;
}
static int grep(FILE *f, const char *name, int multi)
{
    char line[2048];
    int ln = 0, hits = 0;
    while (fgets(line, sizeof line, f)) {
        ln++;
        if (match(line) == invert) continue;
        hits++;
        if (countonly) continue;
        if (multi) printf("\033[35m%s\033[0m:", name);
        if (number) printf("\033[32m%d\033[0m:", ln);
        fputs(line, stdout);
        if (line[strlen(line) - 1] != '\n') putchar('\n');
    }
    if (countonly) { if (multi) printf("%s:", name); printf("%d\n", hits); }
    return hits;
}
int main(int argc, char **argv)
{
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
        for (char *p = argv[i] + 1; *p; p++) {
            if (*p == 'i') icase = 1; else if (*p == 'v') invert = 1;
            else if (*p == 'n') number = 1; else if (*p == 'c') countonly = 1;
        }
    if (i >= argc) { fprintf(stderr, "usage: grep [-ivnc] PATTERN [FILE...]\n"); return 2; }
    pat = argv[i++];
    int hits = 0;
    if (i >= argc) hits = grep(stdin, "-", 0);
    int multi = argc - i > 1;
    for (; i < argc; i++) {
        FILE *f = fopen(argv[i], "r");
        if (!f) { fprintf(stderr, "grep: %s: %s\n", argv[i], strerror(errno)); continue; }
        hits += grep(f, argv[i], multi);
        fclose(f);
    }
    return hits ? 0 : 1;
}
