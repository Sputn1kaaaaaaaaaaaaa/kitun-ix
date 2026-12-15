/* which COMMAND... - show the program PATH lookup would run */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

int main(int argc, char **argv)
{
    int status = 0;
    const char *path = getenv("PATH");
    for (int i = 1; i < argc; i++) {
        int found = 0;
        const char *p = path;
        while (p && *p && !found) {
            const char *e = strchr(p, ':');
            int dl = e ? (int)(e - p) : (int)strlen(p);
            char full[256];
            snprintf(full, sizeof full, "%.*s/%s", dl, p, argv[i]);
            struct stat st;
            if (dl && stat(full, &st) == 0 && S_ISREG(st.st_type) && (st.st_mode & 0111)) {
                printf("%s\n", full);
                found = 1;
            }
            p = e ? e + 1 : NULL;
        }
        if (!found) { fprintf(stderr, "which: no %s in (%s)\n", argv[i], path); status = 1; }
    }
    return status;
}
