#ifndef _SYS_WAIT_H
#define _SYS_WAIT_H
#include <kx/abi.h>
#include <sys/types.h>
pid_t waitpid(pid_t pid, int *status, int options);
pid_t wait(int *status);
#endif
