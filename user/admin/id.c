/* id [USER] */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pwd.h>
#include <grp.h>
int main(int argc, char **argv)
{
    int uid, gid, euid, egid;
    char name[32] = "?";
    if (argc > 1) {
        struct passwd *pw = getpwnam(argv[1]);
        if (!pw) { fprintf(stderr, "id: %s: no such user\n", argv[1]); return 1; }
        uid = euid = pw->pw_uid; gid = egid = pw->pw_gid;
    } else {
        uid = getuid(); euid = geteuid(); gid = getgid(); egid = getegid();
    }
    struct passwd *pw = getpwuid(uid);
    if (pw) strncpy(name, pw->pw_name, sizeof name - 1);
    struct group *g = getgrgid(gid);
    printf("uid=%d(%s) gid=%d(%s)", uid, name, gid, g ? g->gr_name : "?");
    if (euid != uid) { pw = getpwuid(euid); printf(" euid=%d(%s)", euid, pw ? pw->pw_name : "?"); }
    if (egid != gid) { g = getgrgid(egid); printf(" egid=%d(%s)", egid, g ? g->gr_name : "?"); }
    g = getgrgid(gid);
    printf(" groups=%d(%s)", gid, g ? g->gr_name : "?");
    setgrent();
    while ((g = getgrent()))
        for (char **m = g->gr_mem; *m; m++)
            if (!strcmp(*m, name) && g->gr_gid != gid) printf(",%d(%s)", g->gr_gid, g->gr_name);
    printf("\n");
    return 0;
}
