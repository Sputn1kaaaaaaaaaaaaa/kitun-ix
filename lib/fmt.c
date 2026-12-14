/* Minimal vsnprintf shared by the kernel and libc. No floating point. */
#include <stdarg.h>

struct out { char *buf; unsigned size; unsigned pos; };

static void put(struct out *o, char c)
{
    if (o->pos + 1 < o->size)
        o->buf[o->pos] = c;
    o->pos++;
}

static void put_num(struct out *o, unsigned long v, int base, int upper, int neg,
                    int width, int zero, int left, int plus)
{
    char tmp[24];
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    if (v == 0) tmp[n++] = '0';
    while (v) { tmp[n++] = digits[v % (unsigned)base]; v /= (unsigned)base; }
    int sign = neg || plus;
    int len = n + sign;
    if (!left && !zero) while (width-- > len) put(o, ' ');
    if (neg) put(o, '-'); else if (plus) put(o, '+');
    if (!left && zero) while (width-- > len) put(o, '0');
    while (n) put(o, tmp[--n]);
    if (left) while (width-- > len) put(o, ' ');
}

int kx_vsnprintf(char *buf, unsigned size, const char *fmt, va_list ap)
{
    struct out o = { buf, size, 0 };
    for (; *fmt; fmt++) {
        if (*fmt != '%') { put(&o, *fmt); continue; }
        fmt++;
        int left = 0, zero = 0, plus = 0, width = 0, prec = -1;
        for (;; fmt++) {
            if (*fmt == '-') left = 1;
            else if (*fmt == '0') zero = 1;
            else if (*fmt == '+') plus = 1;
            else if (*fmt == ' ') ;
            else break;
        }
        if (*fmt == '*') { width = va_arg(ap, int); if (width < 0) { left = 1; width = -width; } fmt++; }
        else while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        if (*fmt == '.') {
            fmt++; prec = 0;
            if (*fmt == '*') { prec = va_arg(ap, int); fmt++; }
            else while (*fmt >= '0' && *fmt <= '9') prec = prec * 10 + (*fmt++ - '0');
        }
        while (*fmt == 'l' || *fmt == 'h' || *fmt == 'z') fmt++;
        switch (*fmt) {
        case 'd': case 'i': {
            int v = va_arg(ap, int);
            put_num(&o, v < 0 ? -(unsigned)v : (unsigned)v, 10, 0, v < 0, width, zero, left, plus);
            break;
        }
        case 'u': put_num(&o, va_arg(ap, unsigned), 10, 0, 0, width, zero, left, 0); break;
        case 'x': put_num(&o, va_arg(ap, unsigned), 16, 0, 0, width, zero, left, 0); break;
        case 'X': put_num(&o, va_arg(ap, unsigned), 16, 1, 0, width, zero, left, 0); break;
        case 'o': put_num(&o, va_arg(ap, unsigned), 8, 0, 0, width, zero, left, 0); break;
        case 'p':
            put(&o, '0'); put(&o, 'x');
            put_num(&o, (unsigned)va_arg(ap, void *), 16, 0, 0, 8, 1, 0, 0);
            break;
        case 'c': {
            char c = (char)va_arg(ap, int);
            if (!left) while (width-- > 1) put(&o, ' ');
            put(&o, c);
            if (left) while (width-- > 1) put(&o, ' ');
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            int len = 0;
            while (s[len] && (prec < 0 || len < prec)) len++;
            if (!left) while (width-- > len) put(&o, ' ');
            for (int i = 0; i < len; i++) put(&o, s[i]);
            if (left) while (width-- > len) put(&o, ' ');
            break;
        }
        case '%': put(&o, '%'); break;
        case 0: fmt--; break;
        default: put(&o, '%'); put(&o, *fmt); break;
        }
    }
    if (o.size) o.buf[o.pos < o.size ? o.pos : o.size - 1] = 0;
    return (int)o.pos;
}
