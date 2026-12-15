#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <time.h>
#include <errno.h>
#include <signal.h>

/* ---- malloc: first-fit free list on top of sbrk ---- */
typedef struct blk { size_t size; int free; struct blk *next; } blk_t;
static blk_t *head, *tail;

void *malloc(size_t n)
{
    if (n == 0) n = 1;
    n = (n + 15) & ~15u;
    for (blk_t *b = head; b; b = b->next) {
        if (b->free && b->size >= n) {
            if (b->size >= n + sizeof(blk_t) + 32) {
                blk_t *nb = (blk_t *)((char *)(b + 1) + n);
                nb->size = b->size - n - sizeof(blk_t);
                nb->free = 1;
                nb->next = b->next;
                b->next = nb;
                b->size = n;
                if (tail == b) tail = nb;
            }
            b->free = 0;
            return b + 1;
        }
    }
    size_t need = n + sizeof(blk_t);
    size_t grow = need < 16384 ? 16384 : (need + 4095) & ~4095u;
    blk_t *b = sbrk(grow);
    if (b == (void *)-1) { errno = ENOMEM; return NULL; }
    b->size = grow - sizeof(blk_t);
    b->free = 0;
    b->next = NULL;
    if (tail) tail->next = b; else head = b;
    tail = b;
    if (b->size >= n + sizeof(blk_t) + 32) {
        blk_t *nb = (blk_t *)((char *)(b + 1) + n);
        nb->size = b->size - n - sizeof(blk_t);
        nb->free = 1;
        nb->next = NULL;
        b->next = nb;
        b->size = n;
        tail = nb;
    }
    return b + 1;
}

void free(void *p)
{
    if (!p) return;
    blk_t *b = (blk_t *)p - 1;
    b->free = 1;
    /* coalesce adjacent free blocks that are contiguous in memory */
    for (blk_t *c = head; c && c->next; ) {
        if (c->free && c->next->free && (char *)(c + 1) + c->size == (char *)c->next) {
            if (tail == c->next) tail = c;
            c->size += sizeof(blk_t) + c->next->size;
            c->next = c->next->next;
        } else c = c->next;
    }
}

void *calloc(size_t n, size_t sz)
{
    void *p = malloc(n * sz);
    if (p) memset(p, 0, n * sz);
    return p;
}

void *realloc(void *p, size_t n)
{
    if (!p) return malloc(n);
    blk_t *b = (blk_t *)p - 1;
    if (b->size >= n) return p;
    void *np = malloc(n);
    if (!np) return NULL;
    memcpy(np, p, b->size);
    free(p);
    return np;
}

/* ---- process ---- */
extern int main(int argc, char **argv, char **envp);
extern void __stdio_flush(void);

void exit(int code)
{
    __stdio_flush();
    _exit(code);
}

void abort(void) { kill(getpid(), SIGABRT); _exit(134); }

void __libc_init_env(char **envp);
void __libc_start(int argc, char **argv, char **envp)
{
    __libc_init_env(envp);
    exit(main(argc, argv, envp));
}

/* ---- conversions ---- */
long strtol(const char *s, char **end, int base)
{
    while (*s == ' ' || *s == '\t') s++;
    int neg = 0;
    if (*s == '-') { neg = 1; s++; } else if (*s == '+') s++;
    unsigned long v = strtoul(s, end, base);
    return neg ? -(long)v : (long)v;
}

unsigned long strtoul(const char *s, char **end, int base)
{
    while (*s == ' ' || *s == '\t') s++;
    if ((base == 0 || base == 16) && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) { s += 2; base = 16; }
    else if (base == 0 && s[0] == '0' && s[1]) { s++; base = 8; }
    else if (base == 0) base = 10;
    unsigned long v = 0;
    for (;; s++) {
        int d;
        if (*s >= '0' && *s <= '9') d = *s - '0';
        else if (*s >= 'a' && *s <= 'z') d = *s - 'a' + 10;
        else if (*s >= 'A' && *s <= 'Z') d = *s - 'A' + 10;
        else break;
        if (d >= base) break;
        v = v * base + d;
    }
    if (end) *end = (char *)s;
    return v;
}

int atoi(const char *s) { return (int)strtol(s, NULL, 10); }
int abs(int x) { return x < 0 ? -x : x; }

static unsigned rnd = 1;
void srand(unsigned s) { rnd = s ? s : 1; }
int rand(void) { rnd = rnd * 1103515245u + 12345u; return (int)((rnd >> 1) & RAND_MAX); }

void qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    /* insertion sort: fine for small n */
    char *b = base;
    char tmp[256];
    if (sz > sizeof tmp) return;
    for (size_t i = 1; i < n; i++) {
        memcpy(tmp, b + i * sz, sz);
        size_t j = i;
        while (j > 0 && cmp(b + (j - 1) * sz, tmp) > 0) { memcpy(b + j * sz, b + (j - 1) * sz, sz); j--; }
        memcpy(b + j * sz, tmp, sz);
    }
}

/* ---- time ---- */
struct tm *gmtime(const time_t *t)
{
    static struct tm tm;
    unsigned v = (unsigned)*t;
    unsigned days = v / 86400, rem = v % 86400;
    tm.tm_hour = rem / 3600; tm.tm_min = rem % 3600 / 60; tm.tm_sec = rem % 60;
    tm.tm_wday = (days + 4) % 7;
    /* civil_from_days */
    int z = (int)days + 719468;
    int era = z / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int y = (int)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    tm.tm_year = y - 1900; tm.tm_mon = m - 1; tm.tm_mday = d;
    tm.tm_isdst = 0;
    return &tm;
}

int strftime_simple(char *buf, size_t n, const struct tm *tm)
{
    static const char *wd[] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
    static const char *mo[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
    return snprintf(buf, n, "%s %s %2d %02d:%02d:%02d UTC %d", wd[tm->tm_wday], mo[tm->tm_mon],
                    tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec, tm->tm_year + 1900);
}
