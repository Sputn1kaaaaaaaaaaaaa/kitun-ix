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

/* users.c: password hashing and /etc/shadow access */
char *kx_crypt(const char *password, const char *salt);   /* "$5k$salt$sha256hex" */
char *kx_new_salt(void);
int kx_check_password(const char *user, const char *password); /* 1 ok, 0 bad, -1 error */
int kx_password_empty(const char *user);                    /* 1 if no password set */
int kx_set_password(const char *user, const char *password); /* NULL password = lock */
int kx_read_password(const char *prompt, char *buf, int n);  /* no-echo prompt */
int kx_filter_lines(const char *path, const char *name);     /* drop "name:" lines */
int kx_append_line(const char *path, const char *line);
#endif
