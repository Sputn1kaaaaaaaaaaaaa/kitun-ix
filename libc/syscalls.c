/* System call wrappers. */
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <dirent.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <kitunix.h>

int errno;

static inline int sc(int n, int a, int b, int c)
{
    int r;
    __asm__ volatile("int $0x80" : "=a"(r) : "a"(n), "b"(a), "c"(b), "d"(c) : "memory");
    return r;
}

static inline int ret(int r)
{
    if (r < 0 && r > -4096) { errno = -r; return -1; }
    return r;
}

#define SC(n, a, b, c) ret(sc((n), (int)(a), (int)(b), (int)(c)))

void _exit(int code) { sc(SYS_EXIT, code, 0, 0); for (;;) ; }
ssize_t read(int fd, void *buf, size_t n) { return SC(SYS_READ, fd, buf, n); }
ssize_t write(int fd, const void *buf, size_t n) { return SC(SYS_WRITE, fd, buf, n); }
int open(const char *path, int flags, ...) { return SC(SYS_OPEN, path, flags, 0); }
int close(int fd) { return SC(SYS_CLOSE, fd, 0, 0); }
off_t lseek(int fd, off_t off, int whence) { return SC(SYS_LSEEK, fd, off, whence); }
pid_t fork(void) { return SC(SYS_FORK, 0, 0, 0); }
int execve(const char *p, char *const argv[], char *const envp[]) { return SC(SYS_EXECVE, p, argv, envp); }
pid_t waitpid(pid_t pid, int *st, int opt) { return SC(SYS_WAITPID, pid, st, opt); }
pid_t wait(int *st) { return waitpid(-1, st, 0); }
pid_t getpid(void) { return sc(SYS_GETPID, 0, 0, 0); }
pid_t getppid(void) { return sc(SYS_GETPPID, 0, 0, 0); }
int setpgid(pid_t pid, pid_t pgid) { return SC(SYS_SETPGID, pid, pgid, 0); }
pid_t getpgid(pid_t pid) { return SC(SYS_GETPGID, pid, 0, 0); }
pid_t getpgrp(void) { return getpgid(0); }
int tcsetpgrp(int fd, pid_t pg) { (void)fd; return SC(SYS_TCSETPGRP, pg, 0, 0); }
pid_t tcgetpgrp(int fd) { (void)fd; return SC(SYS_TCGETPGRP, 0, 0, 0); }
int chdir(const char *p) { return SC(SYS_CHDIR, p, 0, 0); }
int unlink(const char *p) { return SC(SYS_UNLINK, p, 0, 0); }
int rmdir(const char *p) { return SC(SYS_RMDIR, p, 0, 0); }
int rename(const char *a, const char *b) { return SC(SYS_RENAME, a, b, 0); }
int mkdir(const char *p, mode_t m) { (void)m; return SC(SYS_MKDIR, p, 0, 0); }
int pipe(int fds[2]) { return SC(SYS_PIPE, fds, 0, 0); }
int dup(int fd) { return SC(SYS_DUP, fd, 0, 0); }
int dup2(int fd, int nfd) { return SC(SYS_DUP2, fd, nfd, 0); }
int kill(pid_t pid, int sig) { return SC(SYS_KILL, pid, sig, 0); }
int usleep(unsigned us) { return SC(SYS_SLEEPMS, us / 1000, 0, 0); }
unsigned sleep(unsigned s) { return SC(SYS_SLEEPMS, s * 1000, 0, 0) < 0 ? s : 0; }
time_t time(time_t *t) { time_t v = sc(SYS_TIME, 0, 0, 0); if (t) *t = v; return v; }

char *getcwd(char *buf, size_t n)
{
    return SC(SYS_GETCWD, buf, n, 0) < 0 ? NULL : buf;
}

void *sbrk(int incr)
{
    int r = sc(SYS_SBRK, incr, 0, 0);
    if (r < 0 && r > -4096) { errno = -r; return (void *)-1; }
    return (void *)r;
}

int stat(const char *p, struct stat *st) { return SC(SYS_STAT, p, st, 0); }
int fstat(int fd, struct stat *st) { return SC(SYS_FSTAT, fd, st, 0); }

int isatty(int fd)
{
    struct stat st;
    return fstat(fd, &st) == 0 && st.st_type == KX_T_CHR;
}

sighandler_t signal(int sig, sighandler_t h)
{
    if (h != SIG_DFL && h != SIG_IGN) { errno = EINVAL; return (sighandler_t)-1; }
    int r = SC(SYS_SIGNAL, sig, h == SIG_IGN ? SIG_IGN_ : SIG_DFL_, 0);
    if (r < 0) return (sighandler_t)-1;
    return r ? SIG_IGN : SIG_DFL;
}

uid_t getuid(void) { return sc(SYS_GETUID, 0, 0, 0); }
uid_t geteuid(void) { return sc(SYS_GETEUID, 0, 0, 0); }
gid_t getgid(void) { return sc(SYS_GETGID, 0, 0, 0); }
gid_t getegid(void) { return sc(SYS_GETEGID, 0, 0, 0); }
int setuid(uid_t u) { return SC(SYS_SETUID, u, 0, 0); }
int setgid(gid_t g) { return SC(SYS_SETGID, g, 0, 0); }
int chmod(const char *p, mode_t m) { return SC(SYS_CHMOD, p, m, 0); }
int chown(const char *p, int u, int g) { return SC(SYS_CHOWN, p, u, g); }

int kx_procinfo(int idx, struct kx_procinfo *pi) { return SC(SYS_PROCINFO, idx, pi, 0); }
int kx_meminfo(struct kx_meminfo *m) { return SC(SYS_MEMINFO, m, 0, 0); }
int kx_uname(struct kx_utsname *u) { return SC(SYS_UNAME, u, 0, 0); }
int kx_reboot(int cmd) { return SC(SYS_REBOOT, cmd, 0, 0); }
unsigned kx_uptime_ms(void) { return (unsigned)sc(SYS_UPTIMEMS, 0, 0, 0); }
int kx_ttymode(int mode) { return SC(SYS_TTYMODE, mode, 0, 0); }
int kx_ttysize(struct kx_winsize *w) { return SC(SYS_TTYSIZE, w, 0, 0); }
int kx_yield(void) { return SC(SYS_YIELD, 0, 0, 0); }

/* ---- dirent ---- */
DIR *opendir(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) < 0 || st.st_type != KX_T_DIR) { close(fd); errno = ENOTDIR; return NULL; }
    DIR *d = malloc(sizeof *d);
    if (!d) { close(fd); return NULL; }
    d->fd = fd;
    return d;
}

struct dirent *readdir(DIR *d)
{
    int r = SC(SYS_READDIR, d->fd, &d->ent, 0);
    return r > 0 ? &d->ent : NULL;
}

int closedir(DIR *d)
{
    int r = close(d->fd);
    free(d);
    return r;
}

/* ---- exec helpers ---- */
static char *empty_env[] = { NULL };

int execv(const char *path, char *const argv[]) { return execve(path, argv, empty_env); }

int execvp(const char *file, char *const argv[])
{
    if (strchr(file, '/')) return execv(file, argv);
    static const char *dirs[] = { "/bin", "/sbin", "/usr/bin" };
    char buf[256];
    int err = ENOENT;
    for (unsigned i = 0; i < sizeof dirs / sizeof *dirs; i++) {
        size_t dl = strlen(dirs[i]), fl = strlen(file);
        if (dl + fl + 2 > sizeof buf) continue;
        memcpy(buf, dirs[i], dl);
        buf[dl] = '/';
        memcpy(buf + dl + 1, file, fl + 1);
        execv(buf, argv);
        if (errno != ENOENT) err = errno;
    }
    errno = err;
    return -1;
}

#include <pwd.h>
char *getenv(const char *name)
{
    if (!strcmp(name, "PATH")) return "/bin:/sbin:/usr/bin";
    if (!strcmp(name, "HOME") || !strcmp(name, "USER")) {
        static char home[128], user[32];
        struct passwd *pw = getpwuid(geteuid());
        if (!pw) return !strcmp(name, "HOME") ? "/" : NULL;
        strncpy(home, pw->pw_dir, sizeof home - 1);
        strncpy(user, pw->pw_name, sizeof user - 1);
        return !strcmp(name, "HOME") ? home : user;
    }
    return NULL;
}
