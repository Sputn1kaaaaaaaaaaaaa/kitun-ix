/* memtest - exercise the memory system and show that protection works.
 *   memtest heap     allocate and verify a few MiB through malloc/sbrk
 *   memtest stack    deep recursion (stack grows on demand)
 *   memtest kernel   try to write kernel memory  -> killed with SIGSEGV
 *   memtest null     dereference NULL            -> killed with SIGSEGV
 *   memtest fork     fork children that each scribble on their own copy
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

static int depth(int n) { volatile char pad[512]; pad[0] = (char)n; return n ? depth(n - 1) + pad[0] - (char)n + 1 : 0; }

int main(int argc, char **argv)
{
    const char *t = argc > 1 ? argv[1] : "";
    if (!strcmp(t, "heap")) {
        int mb = argc > 2 ? atoi(argv[2]) : 4;
        unsigned n = (unsigned)mb * 1024 * 1024 / 4;
        unsigned *p = malloc(n * 4);
        if (!p) { printf("malloc failed\n"); return 1; }
        for (unsigned i = 0; i < n; i++) p[i] = i * 2654435761u;
        for (unsigned i = 0; i < n; i++) if (p[i] != i * 2654435761u) { printf("mismatch at %u\n", i); return 1; }
        printf("heap: %d MiB allocated and verified OK\n", mb);
        free(p);
        return 0;
    }
    if (!strcmp(t, "stack")) {
        printf("stack: recursion depth %d OK (~%d KiB of stack)\n", depth(4000), 4000 * 540 / 1024);
        return 0;
    }
    if (!strcmp(t, "kernel")) {
        printf("writing to kernel memory at 0x00100000...\n");
        fflush(stdout);
        *(volatile int *)0x00100000 = 42;
        printf("ERROR: still alive\n");
        return 1;
    }
    if (!strcmp(t, "null")) {
        printf("dereferencing NULL...\n");
        fflush(stdout);
        return *(volatile int *)0;
    }
    if (!strcmp(t, "fork")) {
        static int shared = 100;
        for (int i = 0; i < 4; i++) {
            if (fork() == 0) {
                shared += i;
                for (volatile int k = 0; k < 2000000; k++) ;
                printf("child %d (pid %d): my copy = %d\n", i, getpid(), shared);
                exit(i);
            }
        }
        int st, sum = 0;
        while (wait(&st) > 0) sum += WEXITSTATUS(st);
        printf("parent: my copy = %d, children exit codes sum = %d\n", shared, sum);
        return 0;
    }
    fprintf(stderr, "usage: memtest heap [MiB] | stack | kernel | null | fork\n");
    return 2;
}
