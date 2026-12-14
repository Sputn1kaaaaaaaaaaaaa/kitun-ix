#include "kernel.h"

void *memset(void *d, int c, size_t n)
{
    uint8_t *p = d;
    if (((uintptr_t)p & 3) == 0 && (n & 3) == 0) {
        uint32_t v = (uint8_t)c; v |= v << 8; v |= v << 16;
        size_t w = n / 4;
        __asm__ volatile("rep stosl" : "+D"(p), "+c"(w) : "a"(v) : "memory");
        return d;
    }
    while (n--) *p++ = (uint8_t)c;
    return d;
}

void *memcpy(void *d, const void *s, size_t n)
{
    void *ret = d;
    if ((((uintptr_t)d | (uintptr_t)s | n) & 3) == 0) {
        size_t w = n / 4;
        __asm__ volatile("rep movsl" : "+D"(d), "+S"(s), "+c"(w) :: "memory");
        return ret;
    }
    __asm__ volatile("rep movsb" : "+D"(d), "+S"(s), "+c"(n) :: "memory");
    return ret;
}

void *memmove(void *d, const void *s, size_t n)
{
    uint8_t *dp = d; const uint8_t *sp = s;
    if (dp < sp) { while (n--) *dp++ = *sp++; }
    else if (dp > sp) { dp += n; sp += n; while (n--) *--dp = *--sp; }
    return d;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = a, *y = b;
    for (; n; n--, x++, y++) if (*x != *y) return *x - *y;
    return 0;
}

size_t strlen(const char *s) { size_t n = 0; while (s[n]) n++; return n; }

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return (uint8_t)*a - (uint8_t)*b;
}

int strncmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b) return (uint8_t)*a - (uint8_t)*b;
        if (!*a) return 0;
    }
    return 0;
}

char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)); return r; }

char *strncpy(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}

void strlcpy(char *d, const char *s, size_t n)
{
    if (!n) return;
    size_t i = 0;
    for (; i + 1 < n && s[i]; i++) d[i] = s[i];
    d[i] = 0;
}

char *strchr(const char *s, int c)
{
    for (; *s; s++) if (*s == (char)c) return (char *)s;
    return c == 0 ? (char *)s : NULL;
}

char *strrchr(const char *s, int c)
{
    const char *r = NULL;
    for (; *s; s++) if (*s == (char)c) r = s;
    return c == 0 ? (char *)s : (char *)r;
}

int ksnprintf(char *buf, unsigned size, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int n = kx_vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return n;
}

void kprintf(const char *fmt, ...)
{
    char buf[512];
    va_list ap; va_start(ap, fmt);
    int n = kx_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof buf - 1) n = sizeof buf - 1;
    console_write(buf, n);
}

void panic(const char *fmt, ...)
{
    char buf[512];
    cli();
    va_list ap; va_start(ap, fmt);
    kx_vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    kprintf("\n\033[1;31mKERNEL PANIC:\033[0m %s\nSystem halted.\n", buf);
    for (;;) __asm__ volatile("cli; hlt");
}
