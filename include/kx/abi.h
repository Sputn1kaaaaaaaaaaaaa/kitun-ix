/* Kitun-ix kernel <-> userland ABI. Shared by the kernel and libc. */
#ifndef KX_ABI_H
#define KX_ABI_H

/* System call numbers (int 0x80, eax = number, args in ebx ecx edx esi edi). */
#define SYS_EXIT      0
#define SYS_FORK      1
#define SYS_READ      2
#define SYS_WRITE     3
#define SYS_OPEN      4
#define SYS_CLOSE     5
#define SYS_WAITPID   6
#define SYS_EXECVE    7
#define SYS_GETPID    8
#define SYS_SBRK      9
#define SYS_READDIR   10
#define SYS_CHDIR     11
#define SYS_GETCWD    12
#define SYS_STAT      13
#define SYS_FSTAT     14
#define SYS_MKDIR     15
#define SYS_UNLINK    16
#define SYS_PIPE      17
#define SYS_DUP       18
#define SYS_DUP2      19
#define SYS_KILL      20
#define SYS_SLEEPMS   21
#define SYS_UPTIMEMS  22
#define SYS_GETPPID   23
#define SYS_PROCINFO  24
#define SYS_LSEEK     25
#define SYS_REBOOT    26
#define SYS_UNAME     27
#define SYS_MEMINFO   28
#define SYS_SETPGID   29
#define SYS_GETPGID   30
#define SYS_TCSETPGRP 31
#define SYS_TCGETPGRP 32
#define SYS_TIME      33
#define SYS_SIGNAL    34
#define SYS_RENAME    35
#define SYS_RMDIR     36
#define SYS_TTYMODE   37
#define SYS_YIELD     38
#define SYS_TTYSIZE   39
#define SYS_GETUID    40
#define SYS_GETEUID   41
#define SYS_GETGID    42
#define SYS_GETEGID   43
#define SYS_SETUID    44
#define SYS_SETGID    45
#define SYS_CHMOD     46
#define SYS_CHOWN     47
#define SYS_MOUNT     48
#define SYS_UMOUNT    49
#define SYS_SYNC      50
#define SYS_STATFS    51
#define NSYSCALLS     52

/* open() flags (Linux-compatible values). */
#define O_RDONLY   0x0000
#define O_WRONLY   0x0001
#define O_RDWR     0x0002
#define O_ACCMODE  0x0003
#define O_CREAT    0x0040
#define O_EXCL     0x0080
#define O_TRUNC    0x0200
#define O_APPEND   0x0400

#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2

/* waitpid */
#define WNOHANG 1
#define WIFEXITED(s)   (((s) & 0x7f) == 0)
#define WEXITSTATUS(s) (((s) >> 8) & 0xff)
#define WIFSIGNALED(s) (((s) & 0x7f) != 0)
#define WTERMSIG(s)    ((s) & 0x7f)

/* Signals (only termination semantics + ignore). */
#define SIGHUP   1
#define SIGINT   2
#define SIGQUIT  3
#define SIGILL   4
#define SIGABRT  6
#define SIGFPE   8
#define SIGKILL  9
#define SIGSEGV  11
#define SIGPIPE  13
#define SIGTERM  15
#define NSIG     32
#define SIG_DFL_ 0
#define SIG_IGN_ 1

/* reboot() commands */
#define RB_REBOOT   0
#define RB_POWEROFF 1

/* tty modes */
#define TTY_COOKED 0
#define TTY_RAW    1
#define TTY_NOECHO 2      /* cooked line editing without echo (passwords) */

/* permission bits */
#define S_ISUID 04000
#define S_ISGID 02000
#define S_ISVTX 01000

/* File types */
#define KX_T_FILE 1
#define KX_T_DIR  2
#define KX_T_CHR  3
#define KX_T_PIPE 4
#define KX_T_BLK  5

/* mount() flags */
#define MNT_RDONLY 1

struct kx_statfs {
    char fstype[16];
    char source[32];
    unsigned int bsize;
    unsigned int blocks, bfree;
    unsigned int files, ffree;
    unsigned int flags;     /* MNT_RDONLY */
};

struct kx_dirent {
    unsigned int ino;
    unsigned int type;
    unsigned int size;
    char name[60];
};

struct kx_stat {
    unsigned int ino;
    unsigned int type;
    unsigned int size;
    unsigned int mtime;
    unsigned int nlink;
    unsigned int mode;    /* permission bits incl. setuid/sticky */
    unsigned int uid;
    unsigned int gid;
};

struct kx_procinfo {
    int pid;
    int ppid;
    int pgid;
    int state;            /* 'R','S','Z' */
    unsigned int mem_kb;
    unsigned int ticks;   /* CPU ticks consumed */
    int uid;
    char name[32];
};

struct kx_meminfo {
    unsigned int total_kb;
    unsigned int free_kb;
    unsigned int heap_total_kb;
    unsigned int heap_used_kb;
    unsigned int nprocs;
};

struct kx_utsname {
    char sysname[32];
    char nodename[32];
    char release[32];
    char version[64];
    char machine[32];
};

struct kx_winsize {
    unsigned short rows;
    unsigned short cols;
};

/* errno values (Linux-compatible). */
#define EPERM         1
#define ENOENT        2
#define ESRCH         3
#define EINTR         4
#define EIO           5
#define E2BIG         7
#define ENOEXEC       8
#define EBADF         9
#define ECHILD       10
#define EAGAIN       11
#define ENOMEM       12
#define EACCES       13
#define EFAULT       14
#define EBUSY        16
#define EEXIST       17
#define EXDEV        18
#define ENOTDIR      20
#define EISDIR       21
#define EINVAL       22
#define ENFILE       23
#define EMFILE       24
#define ENOTTY       25
#define EFBIG        27
#define ENOSPC       28
#define ESPIPE       29
#define EROFS        30
#define EPIPE        32
#define ERANGE       34
#define ENAMETOOLONG 36
#define ENOSYS       38
#define ENOTEMPTY    39

#endif
