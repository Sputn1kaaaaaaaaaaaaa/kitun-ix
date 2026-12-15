#include <stdio.h>
#include <stdlib.h>
int main(int argc, char **argv)
{
    int a = 1, b;
    if (argc == 2) b = atoi(argv[1]);
    else if (argc == 3) { a = atoi(argv[1]); b = atoi(argv[2]); }
    else { fprintf(stderr, "usage: seq [FIRST] LAST\n"); return 1; }
    for (int i = a; i <= b; i++) printf("%d\n", i);
    return 0;
}
