/* printf-style formatter, bounded buffers and a few libc helpers. */
#include "fmt.h"

/* *v /= base, returns the remainder. In 16-bit steps, because no libgcc
 * (64-bit division) is linked. base <= 0xFFFF. */
static unsigned divmod64(uint64_t *v, unsigned base)
{
    uint32_t hi = (uint32_t)(*v >> 32), lo = (uint32_t)*v;
    uint32_t mid = ((hi % base) << 16) | (lo >> 16);
    uint32_t low = ((mid % base) << 16) | (lo & 0xFFFFu);

    *v = ((uint64_t)(hi / base) << 32) + ((uint64_t)(mid / base) << 16) + low / base;
    return low % base;
}

static void put_num(fmt_sink out, void *ctx, uint64_t v64, unsigned base,
                    int width, char pad, int neg, int upper)
{
    char tmp[24];
    int i = 0;
    uint32_t v;
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";

    while (v64 >> 32)
        tmp[i++] = digits[divmod64(&v64, base)];
    v = (uint32_t)v64;                  /* the usual case: 32-bit division only */
    do {
        tmp[i++] = digits[v % base];
        v /= base;
    } while (v);
    if (neg) {
        if (pad == '0') {
            out(ctx, '-');
            width--;
        } else {
            tmp[i++] = '-';
        }
    }
    while (i < width--)
        out(ctx, pad);
    while (i)
        out(ctx, tmp[--i]);
}

void vformat(fmt_sink out, void *ctx, const char *fmt, va_list ap)
{
    for (; *fmt; fmt++) {
        int width = 0, left = 0, longs = 0;
        char pad = ' ';

        if (*fmt != '%') {
            out(ctx, *fmt);
            continue;
        }
        fmt++;
        if (*fmt == '-') { left = 1; fmt++; }
        if (*fmt == '0') { pad = '0'; fmt++; }
        while (*fmt >= '0' && *fmt <= '9')
            width = width * 10 + (*fmt++ - '0');
        while (*fmt == 'l') {
            longs++;
            fmt++;
        }

        switch (*fmt) {
        case 'd': {
            int32_t v = va_arg(ap, int32_t);
            put_num(out, ctx, v < 0 ? (uint32_t)-v : (uint32_t)v, 10, width, pad, v < 0, 0);
            break;
        }
        case 'u':                       /* %llu takes a uint64_t */
            put_num(out, ctx, longs >= 2 ? va_arg(ap, uint64_t) : va_arg(ap, uint32_t),
                    10, width, pad, 0, 0);
            break;
        case 'x': put_num(out, ctx, va_arg(ap, uint32_t), 16, width, pad, 0, 0); break;
        case 'X': put_num(out, ctx, va_arg(ap, uint32_t), 16, width, pad, 0, 1); break;
        case 'p':
            out(ctx, '0');
            out(ctx, 'x');
            put_num(out, ctx, va_arg(ap, uint32_t), 16, 8, '0', 0, 0);
            break;
        case 'c': out(ctx, (char)va_arg(ap, int)); break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            int n = 0;
            if (!s)
                s = "(null)";
            while (s[n])
                n++;
            if (!left)
                while (n < width--)
                    out(ctx, ' ');
            while (*s)
                out(ctx, *s++);
            if (left)
                while (n < width--)
                    out(ctx, ' ');
            break;
        }
        case '%': out(ctx, '%'); break;
        default:  out(ctx, '%'); out(ctx, *fmt); break;
        }
        if (!*fmt)
            break;
    }
}

/* ------------------------------------------------------------ buffers */

void buf_init(struct buf *b, char *mem, uint16_t cap)
{
    b->p = mem;
    b->len = 0;
    b->cap = cap;
    b->overflow = 0;
}

void bputc(struct buf *b, char c)
{
    if (b->len < b->cap)
        b->p[b->len++] = c;
    else
        b->overflow = 1;
}

void bputs(struct buf *b, const char *s)
{
    while (*s)
        bputc(b, *s++);
}

static void buf_sink(void *ctx, char c)
{
    bputc((struct buf *)ctx, c);
}

void bprintf(struct buf *b, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vformat(buf_sink, b, fmt, ap);
    va_end(ap);
}

void bjson_str(struct buf *b, const char *s)
{
    bputc(b, '"');
    for (; *s; s++) {
        char c = *s;
        if (c == '"' || c == '\\') {
            bputc(b, '\\');
            bputc(b, c);
        } else if ((unsigned char)c < 0x20) {
            bputc(b, ' ');
        } else {
            bputc(b, c);
        }
    }
    bputc(b, '"');
}

void bip(struct buf *b, const uint8_t *ip)
{
    bprintf(b, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

/* -------------------------------------------------------------- libc */

void *memcpy(void *d, const void *s, unsigned n)
{
    uint8_t *dp = d;
    const uint8_t *sp = s;
    while (n--)
        *dp++ = *sp++;
    return d;
}

void *memset(void *d, int c, unsigned n)
{
    uint8_t *dp = d;
    while (n--)
        *dp++ = (uint8_t)c;
    return d;
}

int memcmp(const void *a, const void *b, unsigned n)
{
    const uint8_t *x = a, *y = b;
    for (; n; n--, x++, y++)
        if (*x != *y)
            return *x < *y ? -1 : 1;
    return 0;
}

unsigned strlen(const char *s)
{
    unsigned n = 0;
    while (s[n])
        n++;
    return n;
}

int streq(const char *a, const char *b)
{
    while (*a && *a == *b)
        a++, b++;
    return *a == *b;
}

int strprefix(const char *s, const char *prefix)
{
    while (*prefix)
        if (*s++ != *prefix++)
            return 0;
    return 1;
}

void strlcpy_(char *d, const char *s, unsigned n)
{
    if (!n)
        return;
    while (--n && *s)
        *d++ = *s++;
    *d = 0;
}

int parse_u32(const char *s, uint32_t *out)
{
    uint32_t v = 0;
    unsigned base = 10;

    if (!s || !*s)
        return -1;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        base = 16;
        s += 2;
        if (!*s)
            return -1;
    }
    for (; *s; s++) {
        unsigned d;
        if (*s >= '0' && *s <= '9') d = (unsigned)(*s - '0');
        else if (base == 16 && *s >= 'a' && *s <= 'f') d = (unsigned)(*s - 'a' + 10);
        else if (base == 16 && *s >= 'A' && *s <= 'F') d = (unsigned)(*s - 'A' + 10);
        else return -1;
        v = v * base + d;
    }
    *out = v;
    return 0;
}

int parse_ip(const char *s, uint8_t *ip)
{
    int i;

    for (i = 0; i < 4; i++) {
        uint32_t v = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9') {
            v = v * 10 + (uint32_t)(*s++ - '0');
            if (++digits > 3)
                return -1;
        }
        if (!digits || v > 255)
            return -1;
        ip[i] = (uint8_t)v;
        if (i < 3) {
            if (*s != '.')
                return -1;
            s++;
        }
    }
    return *s ? -1 : 0;
}
