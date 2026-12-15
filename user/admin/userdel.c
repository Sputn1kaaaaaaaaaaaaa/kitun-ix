/* userdel [-r] NAME - delete a user account (-r also removes the home directory). */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>
#include <pwd.h>
#include <kitunix.h>

int main(int argc, char **argv)
{
    int remove_home = 0;
    const char *name = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-r")) remove_home = 1;
        else name = argv[i];
    }
    if (!name) { fprintf(stderr, "usage: userdel [-r] NAME\n"); return 2; }
    if (geteuid() != 0) { fprintf(stderr, "userdel: Permission denied (are you root?)\n"); return 1; }
    struct passwd *pw = getpwnam(name);
    if (!pw) { fprintf(stderr, "userdel: user '%s' does not exist\n", name); return 1; }
    if (pw->pw_uid == 0) { fprintf(stderr, "userdel: refusing to delete the superuser\n"); return 1; }
    int uid = pw->pw_uid;
    char home[128];
    strncpy(home, pw->pw_dir, sizeof home - 1);
    home[sizeof home - 1] = 0;

    struct kx_procinfo pi;
    int idx = 0;
    while ((idx = kx_procinfo(idx, &pi)) > 0)
        if (pi.uid == uid && pi.state != 'Z') {
            fprintf(stderr, "userdel: user %s is currently logged in (pid %d)\n", name, pi.pid);
            return 1;
        }

    kx_filter_lines("/etc/passwd", name);
    kx_filter_lines("/etc/shadow", name);
    kx_filter_lines("/etc/group", name);
    if (remove_home && strncmp(home, "/home/", 6) == 0) {
        pid_t pid = fork();
        if (pid == 0) {
            char *args[] = { "/bin/rm", "-r", home, NULL };
            execv(args[0], args);
            _exit(127);
        }
        int st;
        waitpid(pid, &st, 0);
    }
    printf("userdel: deleted user '%s'%s\n", name, remove_home ? " and its home directory" : "");
    return 0;
}
