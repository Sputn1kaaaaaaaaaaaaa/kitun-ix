#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <time.h>
#include <sys/stat.h>
int main(int argc, char **argv)
{
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        struct stat st;
        if (stat(argv[i], &st) < 0) { fprintf(stderr, "stat: %s: %s\n", argv[i], strerror(errno)); rc = 1; continue; }
        const char *t = st.st_type == KX_T_DIR ? "directory" : st.st_type == KX_T_CHR ? "character device" : "regular file";
        time_t mt = st.st_mtime;
        char buf[64];
        strftime_simple(buf, sizeof buf, gmtime(&mt));
        printf("  File: %s\n  Size: %u\tInode: %u\tType: %s\nModify: %s\n", argv[i], st.st_size, st.st_ino, t, buf);
    }
    return rc;
}
