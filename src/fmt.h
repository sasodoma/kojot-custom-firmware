#ifndef FMT_H
#define FMT_H

#include <stdarg.h>
#include <stdint.h>

typedef void (*fmt_sink)(void *ctx, char c);

void vformat(fmt_sink out, void *ctx, const char *fmt, va_list ap);

/* Bounded output buffer: writes past the end are dropped and counted. */
struct buf {
    char *p;
    uint16_t len, cap;
    uint8_t overflow;
};

void buf_init(struct buf *b, char *mem, uint16_t cap);
void bputc(struct buf *b, char c);
void bputs(struct buf *b, const char *s);
void bprintf(struct buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void bjson_str(struct buf *b, const char *s);   /* "..." with escaping */
void bip(struct buf *b, const uint8_t *ip);       /* a.b.c.d */

/* small libc replacements */
void *memcpy(void *d, const void *s, unsigned n);
void *memset(void *d, int c, unsigned n);
int  memcmp(const void *a, const void *b, unsigned n);
unsigned strlen(const char *s);
int  streq(const char *a, const char *b);
int  strprefix(const char *s, const char *prefix);
void strlcpy_(char *d, const char *s, unsigned n);
int  parse_u32(const char *s, uint32_t *out);     /* dec or 0x hex, 0 = ok */
int  parse_ip(const char *s, uint8_t *ip);        /* 0 = ok */

#endif
