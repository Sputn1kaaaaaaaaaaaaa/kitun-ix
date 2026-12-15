/* chown USER[:GROUP] FILE... */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <pwd.h>
#include <grp.h>

static int resolve_user(const char *s)
{
    if (!*s) return -1;
    if (s[0] >= '0' && s[0] <= '9') return atoi(s);
    struct passwd *p = getpwnam(s);
    return p ? (int)p->pw_uid : -2;
}

static int resolve_group(const char *s)
{
    if (!*s) return -1;
    if (s[0] >= '0' && s[0] <= '9') return atoi(s);
    struct group *g = getgrnam(s);
    return g ? (int)g->gr_gid : -2;
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: chown USER[:GROUP] FILE...\n"); return 1; }
    char spec[64];
    strncpy(spec, argv[1], sizeof spec - 1);
    spec[sizeof spec - 1] = 0;
    char *colon = strchr(spec, ':');
    if (colon) *colon = 0;
    int uid = resolve_user(spec);
    int gid = colon ? resolve_group(colon + 1) : -1;
    if (uid == -2) { fprintf(stderr, "chown: invalid user '%s'\n", spec); return 1; }
    if (gid == -2) { fprintf(stderr, "chown: invalid group '%s'\n", colon + 1); return 1; }
    int rc = 0;
    for (int i = 2; i < argc; i++)
        if (chown(argv[i], uid, gid) < 0) { fprintf(stderr, "chown: %s: %s\n", argv[i], strerror(errno)); rc = 1; }
    return rc;
}
