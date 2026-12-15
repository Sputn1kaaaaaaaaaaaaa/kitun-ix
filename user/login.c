/* login - authenticate a user on the console and start their shell. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <pwd.h>
#include <kitunix.h>

static void show_file(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return;
    char buf[512];
    int n;
    while ((n = read(fd, buf, sizeof buf)) > 0) write(1, buf, n);
    close(fd);
}

int main(void)
{
    kx_ttymode(TTY_COOKED);
    if (getuid() != 0) { fprintf(stderr, "login: must be started by root\n"); return 1; }
    struct kx_utsname u;
    kx_uname(&u);
    char name[64], pass[128];
    struct passwd *pw;
    int tries = 0;
    show_file("/etc/issue");
    for (;;) {
        printf("%s login: ", u.nodename);
        fflush(stdout);
        if (!fgets(name, sizeof name, stdin)) { sleep(1); return 1; }
        name[strcspn(name, "\n")] = 0;
        if (!name[0]) continue;
        pw = getpwnam(name);
        int ok;
        if (pw && kx_password_empty(name)) ok = 1;
        else {
            kx_read_password("Password: ", pass, sizeof pass);
            ok = pw && kx_check_password(name, pass) == 1;
            memset(pass, 0, sizeof pass);
        }
        if (ok) break;
        sleep(1);
        printf("Login incorrect\n\n");
        if (++tries >= 5) { sleep(3); tries = 0; }
    }

    if (setgid(pw->pw_gid) < 0 || setuid(pw->pw_uid) < 0) { perror("login: setuid"); return 1; }
    if (chdir(pw->pw_dir) < 0) {
        printf("No home directory %s, using /\n", pw->pw_dir);
        chdir("/");
    }
    show_file("/etc/motd");
    const char *shell = pw->pw_shell[0] ? pw->pw_shell : "/bin/sh";
    clearenv();
    setenv("HOME", pw->pw_dir, 1);
    setenv("USER", pw->pw_name, 1);
    setenv("LOGNAME", pw->pw_name, 1);
    setenv("SHELL", shell, 1);
    setenv("PATH", "/bin:/sbin:/usr/bin", 1);
    char *argv[] = { "-sh", NULL };
    execv(shell, argv);
    perror(shell);
    return 1;
}
