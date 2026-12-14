#ifndef _DIRENT_H
#define _DIRENT_H
#include <kx/abi.h>
#define DT_REG KX_T_FILE
#define DT_DIR KX_T_DIR
#define DT_CHR KX_T_CHR
struct dirent {
    unsigned int d_ino;
    unsigned int d_type;
    unsigned int d_size;
    char d_name[60];
};
typedef struct { int fd; struct dirent ent; } DIR;
DIR *opendir(const char *path);
struct dirent *readdir(DIR *d);
int closedir(DIR *d);
#endif
