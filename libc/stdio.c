#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>

int kx_vsnprintf(char *buf, unsigned size, const char *fmt, va_list ap);

static FILE f_in = { .fd = 0, .mode = 0, .ungot = -1 };
static FILE f_out = { .fd = 1, .mode = 1, .ungot = -1 };
static FILE f_err = { .fd = 2, .mode = 1, .ungot = -1 };
FILE *stdin = &f_in, *stdout = &f_out, *stderr = &f_err;

#define MAXF 16
static FILE *open_files[MAXF];

static int flush_w(FILE *f)
{
    unsigned off = 0;
    while (off < f->wlen) {
        int r = write(f->fd, f->wbuf + off, f->wlen - off);
        if (r <= 0) { f->err = 1; f->wlen = 0; return EOF; }
        off += r;
    }
    f->wlen = 0;
    return 0;
}

int fflush(FILE *f)
{
    if (!f) { fflush(stdout); fflush(stderr); for (int i = 0; i < MAXF; i++) if (open_files[i]) fflush(open_files[i]); return 0; }
    return f->wlen ? flush_w(f) : 0;
}

void __stdio_flush(void) { fflush(NULL); }

static int out_bytes(FILE *f, const char *s, unsigned n)
{
    /* stderr is unbuffered; stdout is line-buffered; files fully buffered */
    if (f == stderr) {
        int r = write(f->fd, s, n);
        return r < 0 ? EOF : r;
    }
    for (unsigned i = 0; i < n; i++) {
        f->wbuf[f->wlen++] = s[i];
        if (f->wlen == BUFSIZ || (f == stdout && s[i] == '\n'))
            if (flush_w(f) == EOF) return EOF;
    }
    return (int)n;
}

int vfprintf(FILE *f, const char *fmt, va_list ap)
{
    char buf[1024];
    va_list ap2;
    va_copy(ap2, ap);
    int n = kx_vsnprintf(buf, sizeof buf, fmt, ap);
    if (n < (int)sizeof buf) { va_end(ap2); return out_bytes(f, buf, n) < 0 ? -1 : n; }
    char *big = malloc(n + 1);
    if (!big) { va_end(ap2); return -1; }
    kx_vsnprintf(big, n + 1, fmt, ap2);
    va_end(ap2);
    int r = out_bytes(f, big, n);
    free(big);
    return r < 0 ? -1 : n;
}

int vprintf(const char *fmt, va_list ap) { return vfprintf(stdout, fmt, ap); }
int printf(const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vfprintf(stdout, fmt, ap); va_end(ap); return r; }
int fprintf(FILE *f, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = vfprintf(f, fmt, ap); va_end(ap); return r; }
int vsnprintf(char *b, size_t n, const char *fmt, va_list ap) { return kx_vsnprintf(b, n, fmt, ap); }
int snprintf(char *b, size_t n, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = kx_vsnprintf(b, n, fmt, ap); va_end(ap); return r; }
int sprintf(char *b, const char *fmt, ...) { va_list ap; va_start(ap, fmt); int r = kx_vsnprintf(b, 0x7fffffff, fmt, ap); va_end(ap); return r; }

int dprintf(int fd, const char *fmt, ...)
{
    char buf[1024];
    va_list ap; va_start(ap, fmt);
    int n = kx_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof buf - 1) n = sizeof buf - 1;
    return write(fd, buf, n);
}

int fputs(const char *s, FILE *f) { return out_bytes(f, s, strlen(s)); }
int puts(const char *s) { if (fputs(s, stdout) < 0) return EOF; return out_bytes(stdout, "\n", 1); }
int fputc(int c, FILE *f) { char ch = (char)c; return out_bytes(f, &ch, 1) < 0 ? EOF : (unsigned char)c; }
int putchar(int c) { return fputc(c, stdout); }

int fgetc(FILE *f)
{
    if (f->ungot >= 0) { int c = f->ungot; f->ungot = -1; return c; }
    if (f->rpos >= f->rlen) {
        if (f == stdin) fflush(stdout);
        int r = read(f->fd, f->rbuf, BUFSIZ);
        if (r <= 0) { if (r == 0) f->eof = 1; else f->err = 1; return EOF; }
        f->rpos = 0;
        f->rlen = r;
    }
    return (unsigned char)f->rbuf[f->rpos++];
}

int getchar(void) { return fgetc(stdin); }
int ungetc(int c, FILE *f) { f->ungot = c; f->eof = 0; return c; }

char *fgets(char *buf, int n, FILE *f)
{
    int i = 0;
    while (i < n - 1) {
        int c = fgetc(f);
        if (c == EOF) break;
        buf[i++] = (char)c;
        if (c == '\n') break;
    }
    if (i == 0) return NULL;
    buf[i] = 0;
    return buf;
}

size_t fread(void *p, size_t sz, size_t n, FILE *f)
{
    size_t total = sz * n, got = 0;
    char *d = p;
    while (got < total) {
        int c = fgetc(f);
        if (c == EOF) break;
        d[got++] = (char)c;
    }
    return sz ? got / sz : 0;
}

size_t fwrite(const void *p, size_t sz, size_t n, FILE *f)
{
    if (out_bytes(f, p, sz * n) < 0) return 0;
    return n;
}

int feof(FILE *f) { return f->eof; }
int ferror(FILE *f) { return f->err; }
int fileno(FILE *f) { return f->fd; }

static FILE *mkfile(int fd, int mode)
{
    FILE *f = calloc(1, sizeof *f);
    if (!f) return NULL;
    f->fd = fd;
    f->mode = mode;
    f->ungot = -1;
    for (int i = 0; i < MAXF; i++) if (!open_files[i]) { open_files[i] = f; break; }
    return f;
}

FILE *fopen(const char *path, const char *mode)
{
    int flags;
    if (mode[0] == 'r') flags = strchr(mode, '+') ? O_RDWR : O_RDONLY;
    else if (mode[0] == 'w') flags = (strchr(mode, '+') ? O_RDWR : O_WRONLY) | O_CREAT | O_TRUNC;
    else if (mode[0] == 'a') flags = (strchr(mode, '+') ? O_RDWR : O_WRONLY) | O_CREAT | O_APPEND;
    else { errno = EINVAL; return NULL; }
    int fd = open(path, flags);
    if (fd < 0) return NULL;
    FILE *f = mkfile(fd, mode[0] != 'r');
    if (!f) close(fd);
    return f;
}

FILE *fdopen(int fd, const char *mode) { return mkfile(fd, mode[0] != 'r'); }

int fclose(FILE *f)
{
    fflush(f);
    int r = close(f->fd);
    for (int i = 0; i < MAXF; i++) if (open_files[i] == f) open_files[i] = NULL;
    if (f != stdin && f != stdout && f != stderr) free(f);
    return r;
}

void perror(const char *s)
{
    if (s && *s) fprintf(stderr, "%s: %s\n", s, strerror(errno));
    else fprintf(stderr, "%s\n", strerror(errno));
}

int remove(const char *path)
{
    if (unlink(path) == 0) return 0;
    if (errno == EISDIR) return rmdir(path);
    return -1;
}
