#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <signal.h>
int main(int argc, char **argv)
{
    int sig = SIGTERM, i = 1, rc = 0;
    if (i < argc && argv[i][0] == '-') {
        const char *s = argv[i] + 1;
        if (!strcmp(s, "KILL")) sig = SIGKILL;
        else if (!strcmp(s, "INT")) sig = SIGINT;
        else if (!strcmp(s, "TERM")) sig = SIGTERM;
        else sig = atoi(s);
        i++;
    }
    if (i >= argc) { fprintf(stderr, "usage: kill [-SIG] PID...\n"); return 1; }
    for (; i < argc; i++)
        if (kill(atoi(argv[i]), sig) < 0) { fprintf(stderr, "kill: %s: %s\n", argv[i], strerror(errno)); rc = 1; }
    return rc;
}
