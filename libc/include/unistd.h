#ifndef _UNISTD_H
#define _UNISTD_H
#include <sys/types.h>
#include <kx/abi.h>
#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
ssize_t read(int fd, void *buf, size_t n);
ssize_t write(int fd, const void *buf, size_t n);
int close(int fd);
off_t lseek(int fd, off_t off, int whence);
pid_t fork(void);
int execve(const char *path, char *const argv[], char *const envp[]);
int execv(const char *path, char *const argv[]);
int execvp(const char *file, char *const argv[]);
void _exit(int code) __attribute__((noreturn));
pid_t getpid(void);
pid_t getppid(void);
int setpgid(pid_t pid, pid_t pgid);
pid_t getpgid(pid_t pid);
pid_t getpgrp(void);
int tcsetpgrp(int fd, pid_t pgrp);
pid_t tcgetpgrp(int fd);
void *sbrk(int incr);
int chdir(const char *path);
char *getcwd(char *buf, size_t n);
int unlink(const char *path);
int rmdir(const char *path);
int pipe(int fds[2]);
int dup(int fd);
int dup2(int fd, int nfd);
unsigned sleep(unsigned sec);
int usleep(unsigned usec);
int isatty(int fd);
uid_t getuid(void);
uid_t geteuid(void);
gid_t getgid(void);
gid_t getegid(void);
int setuid(uid_t uid);
int setgid(gid_t gid);
int chown(const char *path, int uid, int gid);
int mount(const char *src, const char *dst, int flags);
int umount(const char *dst);
void sync(void);
int statfs(const char *path, struct kx_statfs *st);
#endif
