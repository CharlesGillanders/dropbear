/* vms_snprintf.c - snprintf/vsnprintf for OpenVMS VAX (DEC C V6.4 has neither).
 *
 * Scoped to what Dropbear 2026.94 actually passes through vsnprintf (grepped
 * across Dropbear's C sources): flags - + space 0 #; a numeric (not '*') width and
 * precision; length modifiers l and ll; conversions d i u o x X c s p %.
 * No floating point (%f/%e/%g): Dropbear's one use of %f is a direct
 * fprintf(stderr,...) in the TRACE() macro, which compiles to nothing when
 * DEBUG_TRACE is 0 (vms/localoptions.h's setting) and so never reaches this
 * file. No '*' width/precision: also only used inside TRACE(). If either
 * limitation is ever hit by a real call, this file is the place to extend.
 *
 * Correctness over everything else: this is the function most calls in the
 * codebase use to build output buffers. Behaviour follows C99/POSIX
 * snprintf: always NUL-terminates when size > 0, returns the number of
 * characters that WOULD have been written (so a caller can detect
 * truncation), never writes past `size`.
 */
#include <stdarg.h>
#include <string.h>

/* vms/include/stdint.h decides and #defines VMS_NO_LONG_LONG itself (under
 * __DECC); it must always be included, unconditionally, BEFORE this file's
 * own "#ifdef VMS_NO_LONG_LONG" checks below can mean anything. (An earlier
 * version of this file had that backwards - checked the macro before the
 * include that defines it, so it always took the "real long long" branch,
 * caught by compiling it with a DEC-C-like stand-in header on the PC before
 * ever reaching the VAX.) */
#include "stdint.h"

struct sink {
    char *buf;
    size_t size;   /* bytes available in buf, including the NUL */
    size_t len;    /* chars written so far, NOT counting the NUL; may exceed size */
};

static void put(struct sink *s, char c)
{
    if (s->len + 1 < s->size) {
        s->buf[s->len] = c;
    }
    s->len++;
}

static void puts_n(struct sink *s, const char *str, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) put(s, str[i]);
}

static void pad(struct sink *s, int n, char c)
{
    while (n-- > 0) put(s, c);
}

/* Minimal, self-contained unsigned 64-bit decimal/hex/octal formatter built
 * from two 32-bit halves (lo, hi), needed for %llu/%llx/%llo on DEC C, which
 * has no 64-bit arithmetic at all (see vms/PORTING.md section 2). Long
 * division by repeated subtraction of shifted divisors - not fast, but these
 * are log lines and short option strings, never a hot path. */
static int fmt_u64(char *out, unsigned long lo, unsigned long hi, int base, int upper)
{
    static const char digs_lo[] = "0123456789abcdef", digs_hi[] = "0123456789ABCDEF";
    const char *set = upper ? digs_hi : digs_lo;
    /* The bit-extraction division below treats rlo/rhi as exactly 32 bits
       each (true for 'unsigned long' on the real VAX target); mask
       defensively so a caller on a wider-'long' host can't corrupt it. */
    unsigned long rlo = lo & 0xFFFFFFFFUL, rhi = hi & 0xFFFFFFFFUL;
    char tmp[64];
    int n = 0;

    if (rhi == 0) {
        if (rlo == 0) { out[0] = '0'; return 1; }
        while (rlo != 0) { tmp[n++] = set[rlo % (unsigned)base]; rlo /= (unsigned)base; }
    } else {
        /* 64-bit value split as hi*2^32 + lo; repeatedly divide (hi,lo) by base. */
        while (rhi != 0 || rlo != 0) {
            unsigned long q_hi = rhi / (unsigned)base;
            unsigned long r_hi = rhi % (unsigned)base;
            /* bring r_hi down as the top bits of a 64-bit value r_hi:lo, divide by base */
            unsigned long acc = r_hi;
            unsigned long q_lo = 0;
            int bit;
            for (bit = 31; bit >= 0; bit--) {
                unsigned long bitval = (rlo >> bit) & 1UL;
                acc = ((acc << 1) | bitval);
                if (acc >= (unsigned long)base) { acc -= (unsigned long)base; q_lo |= (1UL << bit); }
            }
            tmp[n++] = set[acc % (unsigned)base]; /* acc < base here */
            rhi = q_hi;
            rlo = q_lo;
        }
    }
    {
        int i;
        for (i = 0; i < n; i++) out[i] = tmp[n - 1 - i];
    }
    return n;
}

int vsnprintf(char *buf, size_t size, const char *fmt, va_list ap)
{
    struct sink s;
    const char *p = fmt;

    s.buf = buf; s.size = size; s.len = 0;

    while (*p) {
        int left = 0, zero = 0, plus = 0, space = 0, alt = 0;
        int width = 0, prec = -1, longflag = 0, longlongflag = 0;
        char numbuf[80];
        int numlen;
        const char *numstr = numbuf;
        char sign = 0;

        if (*p != '%') { put(&s, *p++); continue; }
        p++;
        if (*p == '%') { put(&s, '%'); p++; continue; }

        for (;;) {
            if (*p == '-') { left = 1; p++; }
            else if (*p == '0') { zero = 1; p++; }
            else if (*p == '+') { plus = 1; p++; }
            else if (*p == ' ') { space = 1; p++; }
            else if (*p == '#') { alt = 1; p++; }
            else break;
        }
        while (*p >= '0' && *p <= '9') { width = width * 10 + (*p - '0'); p++; }
        if (*p == '.') {
            p++; prec = 0;
            while (*p >= '0' && *p <= '9') { prec = prec * 10 + (*p - '0'); p++; }
        }
        if (*p == 'l') { longflag = 1; p++; if (*p == 'l') { longlongflag = 1; p++; } }
        else if (*p == 'h') { p++; if (*p == 'h') p++; }  /* h/hh: ints promote, nothing to do */
        else if (*p == 'z' || *p == 'j' || *p == 't') { longflag = 1; p++; } /* size_t etc: treat as long */

        switch (*p) {
        case 'd': case 'i': {
            long v;
            unsigned long uv;
            if (longlongflag) {
#ifdef VMS_NO_LONG_LONG
                int64_t v64 = va_arg(ap, int64_t);
                /* int64_t on DEC C is SYS$LIBRARY:DECC$RTLDEF.TLB(INTTYPES)'s
                   "typedef struct { int __p1; int __p2; } int64_t;" - its own
                   comment calls it "just a placeholder until the C9X work is
                   done": nothing in the DEC C RTL gives it numeric meaning.
                   This port treats __p1 as the low 32 bits and __p2 as the
                   high 32 bits (declaration/memory order, low word first),
                   the same convention used for tomcrypt_cfg.h's VAX ulong64
                   and verified against GCC's real little-endian long long
                   layout by vms/test/layout.c. __p1/__p2 are 'int' (signed),
                   masked to unsigned 32 bits here before use. */
                unsigned long lo64 = (unsigned long)v64.__p1 & 0xFFFFFFFFUL;
                unsigned long hi64 = (unsigned long)v64.__p2 & 0xFFFFFFFFUL;
                if (hi64 & 0x80000000UL) {
                    sign = '-';
                    lo64 = (~lo64) & 0xFFFFFFFFUL;
                    hi64 = (~hi64) & 0xFFFFFFFFUL;
                    lo64 = (lo64 + 1) & 0xFFFFFFFFUL;
                    if (lo64 == 0) hi64 = (hi64 + 1) & 0xFFFFFFFFUL;
                }
                numlen = fmt_u64(numbuf, lo64, hi64, 10, 0);
#else
                long long v64 = va_arg(ap, long long);
                unsigned long long uv64 = v64 < 0 ? (sign = '-', (unsigned long long)(-v64)) : (unsigned long long)v64;
                numlen = fmt_u64(numbuf, (unsigned long)(uv64 & 0xFFFFFFFFULL),
                                 (unsigned long)(uv64 >> 32), 10, 0);
#endif
            } else {
                v = longflag ? va_arg(ap, long) : (long)va_arg(ap, int);
                uv = v < 0 ? (sign = '-', (unsigned long)(-(v + 1)) + 1UL) : (unsigned long)v;
                numlen = fmt_u64(numbuf, uv, 0, 10, 0);
            }
            if (!sign && plus) sign = '+'; else if (!sign && space) sign = ' ';
            break;
        }
        case 'u': case 'o': case 'x': case 'X': {
            int base = (*p == 'o') ? 8 : (*p == 'u') ? 10 : 16;
            int upper = (*p == 'X');
            unsigned long lo, hi = 0;
            if (longlongflag) {
#ifdef VMS_NO_LONG_LONG
                int64_t v64 = va_arg(ap, int64_t);
                lo = (unsigned long)v64.__p1 & 0xFFFFFFFFUL;
                hi = (unsigned long)v64.__p2 & 0xFFFFFFFFUL;
#else
                unsigned long long v64 = va_arg(ap, unsigned long long);
                lo = (unsigned long)(v64 & 0xFFFFFFFFULL);
                hi = (unsigned long)(v64 >> 32);
#endif
            } else {
                lo = longflag ? va_arg(ap, unsigned long) : (unsigned long)va_arg(ap, unsigned int);
            }
            numlen = fmt_u64(numbuf, lo, hi, base, upper);
            /* '0x'/'0X' prefix (if alt, #) is added in the shared integer
               finishing block below, which still has access to *p. */
            break;
        }
        case 'c': {
            char c = (char)va_arg(ap, int);
            int pad_n = width - 1;
            if (!left) pad(&s, pad_n, ' ');
            put(&s, c);
            if (left) pad(&s, pad_n, ' ');
            p++;
            continue;
        }
        case 's': {
            const char *str = va_arg(ap, const char *);
            size_t len;
            if (!str) str = "(null)";
            len = strlen(str);
            if (prec >= 0 && (size_t)prec < len) len = (size_t)prec;
            if (!left) pad(&s, width - (int)len, ' ');
            puts_n(&s, str, len);
            if (left) pad(&s, width - (int)len, ' ');
            p++;
            continue;
        }
        case 'p': {
            void *ptr = va_arg(ap, void *);
            numlen = fmt_u64(numbuf, (unsigned long)ptr, 0, 16, 0);
            puts_n(&s, "0x", 2);
            pad(&s, width - numlen - 2, '0');
            puts_n(&s, numbuf, (size_t)numlen);
            p++;
            continue;
        }
        default:
            /* Unknown conversion: emit literally, matches glibc's leniency
               closely enough for a log-message formatter. */
            put(&s, '%');
            if (*p) put(&s, *p);
            p++;
            continue;
        }

        /* Integer/unsigned path: pad for precision (leading zeros), then
           sign/prefix, then field width. */
        {
            int digits = numlen;
            int prefix_len;
            /* C99 7.19.6.1p6: precision 0 with value 0 produces no digits. */
            if (prec == 0 && digits == 1 && numbuf[0] == '0') digits = 0;
            prefix_len = (sign ? 1 : 0);
            char hexprefix[2]; int hexprefix_len = 0;
            if (alt && (*p == 'x' || *p == 'X') && !(digits == 1 && numbuf[0] == '0')) {
                hexprefix[0] = '0'; hexprefix[1] = (*p == 'X') ? 'X' : 'x'; hexprefix_len = 2;
            }
            if (prec >= 0 && prec > digits) {
                int zpad = prec - digits;
                if (zpad + digits > (int)sizeof(numbuf) - 1) zpad = (int)sizeof(numbuf) - 1 - digits;
                memmove(numbuf + zpad, numbuf, (size_t)digits);
                memset(numbuf, '0', (size_t)zpad);
                digits += zpad;
            }
            {
                int total = prefix_len + hexprefix_len + digits;
                int padn = width - total;
                if (!left && zero && prec < 0 && padn > 0) {
                    if (sign) put(&s, sign);
                    if (hexprefix_len) puts_n(&s, hexprefix, (size_t)hexprefix_len);
                    pad(&s, padn, '0');
                    puts_n(&s, numbuf, (size_t)digits);
                } else if (!left) {
                    pad(&s, padn, ' ');
                    if (sign) put(&s, sign);
                    if (hexprefix_len) puts_n(&s, hexprefix, (size_t)hexprefix_len);
                    puts_n(&s, numbuf, (size_t)digits);
                } else {
                    if (sign) put(&s, sign);
                    if (hexprefix_len) puts_n(&s, hexprefix, (size_t)hexprefix_len);
                    puts_n(&s, numbuf, (size_t)digits);
                    pad(&s, padn, ' ');
                }
            }
        }
        (void)numstr;
        p++;
    }

    if (size > 0) {
        size_t term = (s.len < size) ? s.len : size - 1;
        buf[term] = '\0';
    }
    return (int)s.len;
}

int snprintf(char *buf, size_t size, const char *fmt, ...)
{
    va_list ap;
    int ret;
    va_start(ap, fmt);
    ret = vsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return ret;
}
