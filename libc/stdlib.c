#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdio.h>
#include <time.h>
#include <errno.h>
#include <signal.h>

/* ---- malloc: segregated free lists with boundary tags, on top of sbrk ----
 *
 * Every block has a 4-byte header and footer holding its size (a multiple
 * of 8) and an "allocated" bit, so neighbours can be found and merged in
 * O(1) when a block is freed. Free blocks sit on one of NBINS doubly linked
 * lists by size class; the links live in the free block's payload.
 * Payloads are 8-byte aligned. Each sbrk region starts with a padding word
 * and an allocated "prologue" block and ends with an allocated size-0
 * "epilogue" header, so merging never runs off either end.
 */
#define WSIZE 4u
#define DSIZE 8u
#define MINBLK 16u
#define NBINS 24
#define PACK(sz, a) ((sz) | (a))
#define GETW(p) (*(unsigned *)(p))
#define PUTW(p, v) (*(unsigned *)(p) = (v))
#define BSIZE(p) (GETW(p) & ~7u)
#define BUSED(p) (GETW(p) & 1u)
#define HDRP(bp) ((char *)(bp) - WSIZE)
#define FTRP(bp) ((char *)(bp) + BSIZE(HDRP(bp)) - DSIZE)
#define NEXT_BLKP(bp) ((char *)(bp) + BSIZE((char *)(bp) - WSIZE))
#define PREV_BLKP(bp) ((char *)(bp) - BSIZE((char *)(bp) - DSIZE))
#define PRED(bp) (((char **)(bp))[0])
#define SUCC(bp) (((char **)(bp))[1])

static char *bins[NBINS];
static char *heap_end;          /* just past the current region's epilogue */

static int bin_index(unsigned size)
{
    int i = 0;
    while (i < NBINS - 1 && size > (32u << i)) i++;
    return i;
}

static void list_insert(char *bp)
{
    int i = bin_index(BSIZE(HDRP(bp)));
    PRED(bp) = NULL;
    SUCC(bp) = bins[i];
    if (bins[i]) PRED(bins[i]) = bp;
    bins[i] = bp;
}

static void list_remove(char *bp)
{
    int i = bin_index(BSIZE(HDRP(bp)));
    if (PRED(bp)) SUCC(PRED(bp)) = SUCC(bp);
    else bins[i] = SUCC(bp);
    if (SUCC(bp)) PRED(SUCC(bp)) = PRED(bp);
}

static void set_block(char *bp, unsigned size, unsigned used)
{
    PUTW(HDRP(bp), PACK(size, used));
    PUTW((char *)bp + size - DSIZE, PACK(size, used));
}

/* Merge a free block with free neighbours and put it on a list. */
static char *coalesce(char *bp)
{
    unsigned size = BSIZE(HDRP(bp));
    char *next = NEXT_BLKP(bp);
    if (!BUSED(HDRP(next))) {
        list_remove(next);
        size += BSIZE(HDRP(next));
    }
    if (!BUSED((char *)bp - DSIZE)) {
        char *prev = PREV_BLKP(bp);
        list_remove(prev);
        size += BSIZE(HDRP(prev));
        bp = prev;
    }
    set_block(bp, size, 0);
    list_insert(bp);
    return bp;
}

static char *extend_heap(unsigned need)
{
    unsigned grow = need + 64 < 65536 ? 65536 : (need + 64 + 4095) & ~4095u;
    char *p = sbrk(grow);
    if (p == (char *)-1) return NULL;
    char *bp;
    unsigned size;
    if (heap_end && p == heap_end) {
        /* contiguous: the old epilogue header becomes this block's header */
        bp = p;
        size = grow;
        heap_end = p + grow;
    } else {
        char *q = (char *)(((unsigned)p + 7) & ~7u);
        unsigned region = (grow - (unsigned)(q - p)) & ~7u;
        PUTW(q, 0);                              /* padding */
        PUTW(q + WSIZE, PACK(DSIZE, 1));         /* prologue header */
        PUTW(q + 2 * WSIZE, PACK(DSIZE, 1));     /* prologue footer */
        bp = q + 4 * WSIZE;
        size = region - 4 * WSIZE;
        heap_end = q + region;
    }
    set_block(bp, size, 0);
    PUTW(HDRP(NEXT_BLKP(bp)), PACK(0, 1));        /* new epilogue */
    return coalesce(bp);
}

/* Mark a free block allocated, splitting off the unused tail. */
static void place(char *bp, unsigned asize)
{
    unsigned csize = BSIZE(HDRP(bp));
    list_remove(bp);
    if (csize - asize >= MINBLK) {
        set_block(bp, asize, 1);
        char *rest = NEXT_BLKP(bp);
        set_block(rest, csize - asize, 0);
        list_insert(rest);
    } else {
        set_block(bp, csize, 1);
    }
}

static unsigned adjust_size(size_t n)
{
    if (n <= DSIZE) return MINBLK;
    return (unsigned)((n + DSIZE + 7) & ~7u);
}

void *malloc(size_t n)
{
    if (n == 0) n = 1;
    if (n > 0x7fff0000u) { errno = ENOMEM; return NULL; }
    unsigned asize = adjust_size(n);
    for (int i = bin_index(asize); i < NBINS; i++) {
        for (char *bp = bins[i]; bp; bp = SUCC(bp)) {
            if (BSIZE(HDRP(bp)) >= asize) {
                place(bp, asize);
                return bp;
            }
        }
    }
    char *bp = extend_heap(asize);
    if (!bp) { errno = ENOMEM; return NULL; }
    place(bp, asize);
    return bp;
}

void free(void *p)
{
    if (!p) return;
    char *bp = p;
    set_block(bp, BSIZE(HDRP(bp)), 0);
    coalesce(bp);
}

void *calloc(size_t n, size_t sz)
{
    if (sz && n > 0xffffffffu / sz) { errno = ENOMEM; return NULL; }
    void *p = malloc(n * sz);
    if (p) memset(p, 0, n * sz);
    return p;
}

void *realloc(void *p, size_t n)
{
    if (!p) return malloc(n);
    if (n == 0) n = 1;
    if (n > 0x7fff0000u) { errno = ENOMEM; return NULL; }
    char *bp = p;
    unsigned asize = adjust_size(n);
    unsigned csize = BSIZE(HDRP(bp));
    if (csize >= asize) return p;
    /* grow in place into a free neighbour */
    char *next = NEXT_BLKP(bp);
    if (!BUSED(HDRP(next)) && csize + BSIZE(HDRP(next)) >= asize) {
        unsigned total = csize + BSIZE(HDRP(next));
        list_remove(next);
        if (total - asize >= MINBLK) {
            set_block(bp, asize, 1);
            char *rest = NEXT_BLKP(bp);
            set_block(rest, total - asize, 0);
            list_insert(rest);
        } else {
            set_block(bp, total, 1);
        }
        return p;
    }
    void *np = malloc(n);
    if (!np) return NULL;
    memcpy(np, p, csize - DSIZE);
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
