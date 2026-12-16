/* as, ld and ar live inside /bin/cc (one binary for the whole C toolchain);
 * these small front-ends just run `cc --as|--ld|--ar ARGS...`. */
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>

static int run_tool(const char *flag, int argc, char **argv)
{
    char **args = malloc(sizeof(char *) * (argc + 2));
    if (!args) return 127;
    args[0] = "cc";
    args[1] = (char *)flag;
    for (int i = 1; i <= argc; i++) args[i + 1] = argv[i];   /* includes the NULL */
    execv("/bin/cc", args);
    perror("/bin/cc");
    return 127;
}
