/* su [-] [USER] - run a shell as another user (installed set-user-ID root). */
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <pwd.h>
#include <kitunix.h>

int main(int argc, char **argv)
{
    int login = 0;
    const char *target = "root";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-") || !strcmp(argv[i], "-l")) login = 1;
        else target = argv[i];
    }
    struct passwd *pw = getpwnam(target);
    if (!pw) { fprintf(stderr, "su: user %s does not exist\n", target); return 1; }
    uid_t uid = pw->pw_uid;
    gid_t gid = pw->pw_gid;
    char home[128], shell[128];
    strncpy(home, pw->pw_dir, sizeof home - 1); home[sizeof home - 1] = 0;
    strncpy(shell, pw->pw_shell[0] ? pw->pw_shell : "/bin/sh", sizeof shell - 1); shell[sizeof shell - 1] = 0;

    if (getuid() != 0 && !kx_password_empty(target)) {
        char pass[128];
        kx_read_password("Password: ", pass, sizeof pass);
        int ok = kx_check_password(target, pass);
        memset(pass, 0, sizeof pass);
        if (ok != 1) { sleep(1); fprintf(stderr, "su: Authentication failure\n"); return 1; }
    }
    if (setgid(gid) < 0 || setuid(uid) < 0) { perror("su: setuid"); return 1; }
    if (login && chdir(home) < 0) chdir("/");
    if (login) { clearenv(); setenv("PATH", "/bin:/sbin:/usr/bin", 1); }
    setenv("HOME", home, 1);
    setenv("USER", target, 1);
    setenv("LOGNAME", target, 1);
    setenv("SHELL", shell, 1);
    char *args[] = { login ? "-sh" : "sh", NULL };
    execv(shell, args);
    perror(shell);
    return 1;
}
