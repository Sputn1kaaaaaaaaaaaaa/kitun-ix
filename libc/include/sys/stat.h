#ifndef _SYS_STAT_H
#define _SYS_STAT_H
#include <kx/abi.h>
#include <sys/types.h>
struct stat {
    unsigned int st_ino;
    unsigned int st_type;
    unsigned int st_size;
    unsigned int st_mtime;
    unsigned int st_nlink;
    unsigned int st_mode;
    unsigned int st_uid;
    unsigned int st_gid;
};
#define S_ISDIR(t) ((t) == KX_T_DIR)
#define S_ISREG(t) ((t) == KX_T_FILE)
#define S_ISCHR(t) ((t) == KX_T_CHR)
int stat(const char *path, struct stat *st);
int fstat(int fd, struct stat *st);
int mkdir(const char *path, mode_t mode);
int chmod(const char *path, mode_t mode);
#endif
