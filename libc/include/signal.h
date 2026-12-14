#ifndef _SIGNAL_H
#define _SIGNAL_H
#include <kx/abi.h>
#include <sys/types.h>
typedef void (*sighandler_t)(int);
#define SIG_DFL ((sighandler_t)0)
#define SIG_IGN ((sighandler_t)1)
sighandler_t signal(int sig, sighandler_t h);
int kill(pid_t pid, int sig);
#endif
