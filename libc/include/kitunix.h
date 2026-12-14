/* Kitun-ix specific system calls. */
#ifndef _KITUNIX_H
#define _KITUNIX_H
#include <kx/abi.h>
int kx_procinfo(int idx, struct kx_procinfo *pi);
int kx_meminfo(struct kx_meminfo *m);
int kx_uname(struct kx_utsname *u);
int kx_reboot(int cmd);
unsigned kx_uptime_ms(void);
int kx_ttymode(int mode);
int kx_ttysize(struct kx_winsize *w);
int kx_yield(void);
#endif
