/* /sbin/init: run /etc/rc, then keep a login shell alive and reap orphans. */
#include <stdio.h>
#include <unistd.h>
#include <signal.h>
#include <sys/wait.h>

static int spawn(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0) { perror("init: fork"); return -1; }
    if (pid == 0) {
        setpgid(0, 0);
        tcsetpgrp(0, getpid());
        signal(SIGINT, SIG_DFL);
        execv(argv[0], argv);
        perror(argv[0]);
        _exit(127);
    }
    setpgid(pid, pid);
    return pid;
}

static void wait_for(pid_t pid)
{
    int st;
    for (;;) {
        pid_t r = wait(&st);
        if (r < 0 || r == pid) return;   /* other results are reaped orphans */
    }
}

int main(void)
{
    signal(SIGINT, SIG_IGN);

    char *rc[] = { "/bin/sh", "/etc/rc", NULL };
    pid_t pid = spawn(rc);
    if (pid > 0) wait_for(pid);

    for (;;) {
        char *sh[] = { "/bin/sh", NULL };
        pid = spawn(sh);
        if (pid < 0) { sleep(1); continue; }
        wait_for(pid);
        tcsetpgrp(0, 0);
        printf("\ninit: shell exited, respawning...\n\n");
    }
}
