/* Small helpers shared by every part of the toolchain. */
#include "cc.h"

const char *progname = "cc";

void *xmalloc(int n)
{
    void *p = malloc(n > 0 ? n : 1);
    if (!p) fatal("out of memory");
    return p;
}

void *xcalloc(int n)
{
    void *p = xmalloc(n);
    memset(p, 0, n > 0 ? n : 1);
    return p;
}

void *xrealloc(void *p, int n)
{
    p = realloc(p, n > 0 ? n : 1);
    if (!p) fatal("out of memory");
    return p;
}

char *xstrdup(const char *s)
{
    return xstrndup(s, strlen(s));
}

char *xstrndup(const char *s, int n)
{
    char *p = xmalloc(n + 1);
    memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static char *vformat(const char *fmt, va_list ap)
{
    char small[256];
    va_list ap2;
    va_copy(ap2, ap);
    int n = vsnprintf(small, sizeof small, fmt, ap2);
    va_end(ap2);
    char *p = xmalloc(n + 1);
    if (n < (int)sizeof small) {
        memcpy(p, small, n + 1);
    } else {
        vsnprintf(p, n + 1, fmt, ap);
    }
    return p;
}

char *format(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *s = vformat(fmt, ap);
    va_end(ap);
    return s;
}

void fatal(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *s = vformat(fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s: %s\n", progname, s);
    exit(1);
}

void warn_msg(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *s = vformat(fmt, ap);
    va_end(ap);
    fprintf(stderr, "%s: warning: %s\n", progname, s);
    free(s);
}

/* ---- growable byte buffers ---- */

void buf_grow(Buf *b, int n)
{
    if (b->len + n <= b->cap) return;
    int cap = b->cap ? b->cap : 256;
    while (cap < b->len + n) cap *= 2;
    b->data = xrealloc(b->data, cap);
    b->cap = cap;
}

void buf_putc(Buf *b, int c)
{
    buf_grow(b, 1);
    b->data[b->len++] = (char)c;
}

void buf_write(Buf *b, const void *p, int n)
{
    if (n <= 0) return;
    buf_grow(b, n);
    memcpy(b->data + b->len, p, n);
    b->len += n;
}

void buf_puts(Buf *b, const char *s)
{
    buf_write(b, s, strlen(s));
}

void buf_printf(Buf *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *s = vformat(fmt, ap);
    va_end(ap);
    buf_puts(b, s);
    free(s);
}

void buf_u8(Buf *b, int v) { buf_putc(b, v & 0xff); }
void buf_u16(Buf *b, int v) { buf_putc(b, v & 0xff); buf_putc(b, (v >> 8) & 0xff); }
void buf_u32(Buf *b, unsigned v)
{
    buf_putc(b, v & 0xff);
    buf_putc(b, (v >> 8) & 0xff);
    buf_putc(b, (v >> 16) & 0xff);
    buf_putc(b, (v >> 24) & 0xff);
}

void buf_zero(Buf *b, int n)
{
    if (n <= 0) return;
    buf_grow(b, n);
    memset(b->data + b->len, 0, n);
    b->len += n;
}

void buf_align(Buf *b, int a)
{
    if (a > 1 && b->len % a) buf_zero(b, a - b->len % a);
}

void put_u16(char *p, int v)
{
    p[0] = (char)(v & 0xff);
    p[1] = (char)((v >> 8) & 0xff);
}

void put_u32(char *p, unsigned v)
{
    p[0] = (char)(v & 0xff);
    p[1] = (char)((v >> 8) & 0xff);
    p[2] = (char)((v >> 16) & 0xff);
    p[3] = (char)((v >> 24) & 0xff);
}

unsigned get_u16(const char *p)
{
    const unsigned char *u = (const unsigned char *)p;
    return u[0] | (u[1] << 8);
}

unsigned get_u32(const char *p)
{
    const unsigned char *u = (const unsigned char *)p;
    return (unsigned)u[0] | ((unsigned)u[1] << 8) | ((unsigned)u[2] << 16) | ((unsigned)u[3] << 24);
}

/* ---- files ---- */

int read_file(const char *path, char **out, int *len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    Buf b = {0};
    char tmp[4096];
    for (;;) {
        int n = (int)fread(tmp, 1, sizeof tmp, f);
        if (n <= 0) break;
        buf_write(&b, tmp, n);
    }
    int bad = ferror(f);
    fclose(f);
    if (bad) { free(b.data); return -1; }
    buf_putc(&b, 0);          /* always NUL-terminated for text users */
    *out = b.data;
    *len = b.len - 1;
    return 0;
}

int write_file(const char *path, const char *data, int len)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -1;
    int ok = len == 0 || (int)fwrite(data, 1, len, f) == len;
    if (fclose(f) != 0) ok = 0;
    return ok ? 0 : -1;
}

int file_exists(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

char *path_dir(const char *path)
{
    const char *s = strrchr(path, '/');
    if (!s) return xstrdup(".");
    if (s == path) return xstrdup("/");
    return xstrndup(path, s - path);
}

char *path_base(const char *path)
{
    const char *s = strrchr(path, '/');
    return xstrdup(s ? s + 1 : path);
}

int ends_with(const char *s, const char *suffix)
{
    int a = strlen(s), b = strlen(suffix);
    return a >= b && !strcmp(s + a - b, suffix);
}

/* ---- hash map (open addressing, FNV-1a) ---- */

static unsigned hash_str(const char *s, int len)
{
    unsigned h = 2166136261u;
    for (int i = 0; i < len; i++) {
        h ^= (unsigned char)s[i];
        h *= 16777619u;
    }
    return h;
}

#define TOMBSTONE ((char *)-1)

static void map_rehash(Map *m)
{
    int ncap = m->cap ? m->cap * 2 : 64;
    char **ok = m->keys;
    void **ov = m->vals;
    int ocap = m->cap;
    m->keys = xcalloc(sizeof(char *) * ncap);
    m->vals = xcalloc(sizeof(void *) * ncap);
    m->cap = ncap;
    m->used = 0;
    for (int i = 0; i < ocap; i++)
        if (ok[i] && ok[i] != TOMBSTONE) map_put(m, ok[i], ov[i]);
    free(ok);
    free(ov);
}

void *map_getn(Map *m, const char *key, int len)
{
    if (!m->cap) return NULL;
    unsigned h = hash_str(key, len);
    for (int i = 0; i < m->cap; i++) {
        int j = (int)((h + (unsigned)i) % (unsigned)m->cap);
        char *k = m->keys[j];
        if (!k) return NULL;
        if (k != TOMBSTONE && (int)strlen(k) == len && !memcmp(k, key, len)) return m->vals[j];
    }
    return NULL;
}

void *map_get(Map *m, const char *key)
{
    return map_getn(m, key, strlen(key));
}

void map_put(Map *m, const char *key, void *val)
{
    if ((m->used + 1) * 10 >= m->cap * 7) map_rehash(m);
    int len = strlen(key);
    unsigned h = hash_str(key, len);
    int tomb = -1;
    for (int i = 0; i < m->cap; i++) {
        int j = (int)((h + (unsigned)i) % (unsigned)m->cap);
        char *k = m->keys[j];
        if (k == TOMBSTONE) { if (tomb < 0) tomb = j; continue; }
        if (!k) {
            if (tomb >= 0) j = tomb;
            else m->used++;
            m->keys[j] = (char *)key;
            m->vals[j] = val;
            return;
        }
        if (!strcmp(k, key)) { m->vals[j] = val; return; }
    }
    fatal("internal error: map full");
}

void map_del(Map *m, const char *key)
{
    if (!m->cap) return;
    int len = strlen(key);
    unsigned h = hash_str(key, len);
    for (int i = 0; i < m->cap; i++) {
        int j = (int)((h + (unsigned)i) % (unsigned)m->cap);
        char *k = m->keys[j];
        if (!k) return;
        if (k != TOMBSTONE && !strcmp(k, key)) { m->keys[j] = TOMBSTONE; return; }
    }
}

void strlist_push(StrList *l, char *s)
{
    if (l->len == l->cap) {
        l->cap = l->cap ? l->cap * 2 : 8;
        l->items = xrealloc(l->items, sizeof(char *) * l->cap);
    }
    l->items[l->len++] = s;
}
