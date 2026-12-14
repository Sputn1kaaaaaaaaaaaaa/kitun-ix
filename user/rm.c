/* rm [-r] [-f] PATH... */
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <dirent.h>
#include <sys/stat.h>

static int recursive, force;

static int remove_path(const char *p)
{
    struct stat st;
    if (stat(p, &st) < 0) {
        if (force) return 0;
        fprintf(stderr, "rm: %s: %s\n", p, strerror(errno));
        return 1;
    }
    if (S_ISDIR(st.st_type)) {
        if (!recursive) { fprintf(stderr, "rm: %s: is a directory (use -r)\n", p); return 1; }
        int rc = 0;
        for (;;) {   /* re-open each time: removing entries shifts the directory */
            DIR *d = opendir(p);
            if (!d) break;
            struct dirent *e = readdir(d);
            char child[512];
            if (e) snprintf(child, sizeof child, "%s/%s", p, e->d_name);
            closedir(d);
            if (!e) break;
            if (remove_path(child)) { rc = 1; break; }
        }
        if (rmdir(p) < 0) { fprintf(stderr, "rm: %s: %s\n", p, strerror(errno)); return 1; }
        return rc;
    }
    if (unlink(p) < 0) { fprintf(stderr, "rm: %s: %s\n", p, strerror(errno)); return 1; }
    return 0;
}

int main(int argc, char **argv)
{
    int rc = 0, n = 0;
    for (int i = 1; i < argc; i++) {
        if (argv[i][0] == '-' && argv[i][1]) {
            for (char *c = argv[i] + 1; *c; c++) {
                if (*c == 'r' || *c == 'R') recursive = 1;
                else if (*c == 'f') force = 1;
            }
            continue;
        }
        n++;
        rc |= remove_path(argv[i]);
    }
    if (!n) { fprintf(stderr, "usage: rm [-rf] PATH...\n"); return 1; }
    return rc;
}
