/* chmod MODE FILE...   MODE is octal (755) or symbolic ([ugoa]*[+-=][rwxst]+[,...]) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>

static int apply(const char *spec, unsigned old, unsigned *out)
{
    if (spec[0] >= '0' && spec[0] <= '7') {
        char *end;
        unsigned m = strtoul(spec, &end, 8);
        if (*end || m > 07777) return -1;
        *out = m;
        return 0;
    }
    unsigned m = old;
    const char *p = spec;
    while (*p) {
        unsigned who = 0;
        for (; *p && strchr("ugoa", *p); p++)
            who |= *p == 'u' ? 04700 : *p == 'g' ? 02070 : *p == 'o' ? 01007 : 07777;
        if (!who) who = 07777;
        char op = *p++;
        if (op != '+' && op != '-' && op != '=') return -1;
        unsigned bits = 0;
        for (; *p && *p != ','; p++) {
            if (*p == 'r') bits |= 0444;
            else if (*p == 'w') bits |= 0222;
            else if (*p == 'x') bits |= 0111;
            else if (*p == 's') bits |= 06000;
            else if (*p == 't') bits |= 01000;
            else return -1;
        }
        bits &= who;
        if (op == '+') m |= bits;
        else if (op == '-') m &= ~bits;
        else m = (m & ~(who & 0777)) | bits;
        if (*p == ',') p++;
    }
    *out = m;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: chmod MODE FILE...\n"); return 1; }
    int rc = 0;
    for (int i = 2; i < argc; i++) {
        struct stat st;
        if (stat(argv[i], &st) < 0) { fprintf(stderr, "chmod: %s: %s\n", argv[i], strerror(errno)); rc = 1; continue; }
        unsigned m;
        if (apply(argv[1], st.st_mode, &m) < 0) { fprintf(stderr, "chmod: invalid mode '%s'\n", argv[1]); return 1; }
        if (chmod(argv[i], m) < 0) { fprintf(stderr, "chmod: %s: %s\n", argv[i], strerror(errno)); rc = 1; }
    }
    return rc;
}
