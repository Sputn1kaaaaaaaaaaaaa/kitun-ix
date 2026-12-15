/* useradd [-p PASSWORD] [-s SHELL] [-c COMMENT] NAME - create a user account. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <pwd.h>
#include <grp.h>
#include <sys/stat.h>
#include <kitunix.h>

static int valid_name(const char *n)
{
    int len = strlen(n);
    if (len < 1 || len > 31) return 0;
    if (!((n[0] >= 'a' && n[0] <= 'z') || n[0] == '_')) return 0;
    for (int i = 1; i < len; i++)
        if (!((n[i] >= 'a' && n[i] <= 'z') || (n[i] >= '0' && n[i] <= '9') || n[i] == '_' || n[i] == '-'))
            return 0;
    return 1;
}

int main(int argc, char **argv)
{
    const char *pass = NULL, *shell = "/bin/sh", *comment = "", *name = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-p") && i + 1 < argc) pass = argv[++i];
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) shell = argv[++i];
        else if (!strcmp(argv[i], "-c") && i + 1 < argc) comment = argv[++i];
        else if (argv[i][0] == '-') { fprintf(stderr, "useradd: unknown option %s\n", argv[i]); return 2; }
        else name = argv[i];
    }
    if (!name) { fprintf(stderr, "usage: useradd [-p PASSWORD] [-s SHELL] [-c COMMENT] NAME\n"); return 2; }
    if (geteuid() != 0) { fprintf(stderr, "useradd: Permission denied (are you root?)\n"); return 1; }
    if (!valid_name(name)) { fprintf(stderr, "useradd: invalid user name '%s'\n", name); return 1; }
    if (getpwnam(name)) { fprintf(stderr, "useradd: user '%s' already exists\n", name); return 1; }
    if (getgrnam(name)) { fprintf(stderr, "useradd: group '%s' already exists\n", name); return 1; }
    if (strchr(comment, ':')) { fprintf(stderr, "useradd: comment may not contain ':'\n"); return 1; }

    /* next free id >= 1000, used for both the user and its private group */
    int id = 1000;
    struct passwd *p;
    setpwent();
    while ((p = getpwent())) if (p->pw_uid >= id) id = p->pw_uid + 1;
    struct group *g;
    setgrent();
    while ((g = getgrent())) if (g->gr_gid >= id) id = g->gr_gid + 1;

    char password[128];
    if (!pass && isatty(0)) {
        char again[128];
        kx_read_password("New password: ", password, sizeof password);
        kx_read_password("Retype new password: ", again, sizeof again);
        if (strcmp(password, again)) { fprintf(stderr, "useradd: passwords do not match\n"); return 1; }
        pass = password[0] ? password : NULL;
    }

    char home[64], line[256];
    snprintf(home, sizeof home, "/home/%s", name);
    snprintf(line, sizeof line, "%s:x:%d:", name, id);
    if (kx_append_line("/etc/group", line) < 0) { perror("useradd: /etc/group"); return 1; }
    snprintf(line, sizeof line, "%s:x:%d:%d:%s:%s:%s", name, id, id, comment, home, shell);
    if (kx_append_line("/etc/passwd", line) < 0) { perror("useradd: /etc/passwd"); return 1; }
    if (kx_set_password(name, pass) < 0) { perror("useradd: /etc/shadow"); return 1; }

    struct stat st;
    if (stat("/home", &st) < 0) mkdir("/home", 0755);
    if (mkdir(home, 0700) < 0 && errno != EEXIST) { fprintf(stderr, "useradd: %s: %s\n", home, strerror(errno)); return 1; }
    chown(home, id, id);
    chmod(home, 0700);
    printf("useradd: created user '%s' (uid %d, gid %d), home %s%s\n", name, id, id, home,
           pass ? "" : " - account locked until you run 'passwd'");
    return 0;
}
