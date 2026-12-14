#ifndef _FCNTL_H
#define _FCNTL_H
#include <kx/abi.h>
#include <sys/types.h>
int open(const char *path, int flags, ...);
#endif
