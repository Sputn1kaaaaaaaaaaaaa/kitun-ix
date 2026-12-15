#include <stdio.h>
#include <string.h>
int main(int argc, char **argv)
{
    int i = 1, nl = 1, esc = 0;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "-n")) nl = 0;
        else if (!strcmp(argv[i], "-e")) esc = 1;
        else break;
    }
    for (int first = 1; i < argc; i++, first = 0) {
        if (!first) putchar(' ');
        for (const char *s = argv[i]; *s; s++) {
            if (esc && *s == '\\' && s[1]) {
                s++;
                switch (*s) {
                case 'n': putchar('\n'); break;
                case 't': putchar('\t'); break;
                case 'e': putchar(033); break;
                case '\\': putchar('\\'); break;
                default: putchar('\\'); putchar(*s);
                }
            } else putchar(*s);
        }
    }
    if (nl) putchar('\n');
    return 0;
}
