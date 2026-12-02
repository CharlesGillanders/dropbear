/* snprintf_test.c - compare vms_snprintf's vsnprintf/snprintf against the
 * platform's real ones (on the PC) or against known-good output copied from
 * the PC run (on the VAX, where there is nothing to compare against for
 * %lld etc.). Covers every conversion Dropbear's src/*.c actually passes. */
#include <stdio.h>
#include <string.h>
#include "stdint.h"   /* each .c is preprocessed independently: this is what
                         actually defines VMS_NO_LONG_LONG for THIS file,
                         same as it does for vms_snprintf.c itself. */

#if defined(VMS_BUILD)
/* Force the shim's symbols even though DEC C's own stdio.h is included
   (for FILE/printf, which vms_snprintf.c doesn't touch). */
int vsnprintf(char *, size_t, const char *, va_list);
int snprintf(char *, size_t, const char *, ...);
#endif

static int failed = 0;

static void check(const char *label, const char *got, const char *want, int rlen, int wlen)
{
    int ok = strcmp(got, want) == 0 && rlen == wlen;
    printf("%s %-28s got=[%s] (ret %d)", ok ? "PASS" : "FAIL", label, got, rlen);
    if (!ok) printf("  want=[%s] (ret %d)", want, wlen);
    printf("\n");
    if (!ok) failed++;
}

#define T(label, want, ...) do { \
    char buf[256]; int r = snprintf(buf, sizeof(buf), __VA_ARGS__); \
    check(label, buf, want, r, (int)strlen(want)); \
} while (0)

/* long long: Dropbear's SCP progress line "%3lld.%1lld%c%s" and the
   dropbear_exit path's "%lld". DEC C has no long long literal/type at all
   (%CC-E-NOLONGLONG on the keyword itself), so values are built from two
   known 32-bit halves via mk64(), which returns the right type for whichever
   compiler is in use; see vms_snprintf.c's int64_t/__p1,__p2 handling. */
#ifdef VMS_NO_LONG_LONG
static int64_t mk64(unsigned long hi, unsigned long lo) {
    int64_t v; v.__p1 = (int)lo; v.__p2 = (int)hi; return v;
}
#else
static long long mk64(unsigned long hi, unsigned long lo) {
    return (((long long)hi) << 32) | (unsigned long long)lo;
}
#endif

int main(void)
{
    char buf[8];
    int r;

    T("plain string",        "hello world",        "%s %s", "hello", "world");
    T("int",                 "-42",                 "%d", -42);
    T("int positive",        "42",                  "%d", 42);
    T("unsigned",            "4294967295",          "%u", (unsigned)-1);
    T("precision hex 8 zero", "00000000",           "%.8x", 0);
    T("precision hex 8",     "0000002a",            "%.8x", 42);
    T("D-line (copy semantics)", "D0042 0 \n",      "D%04o %d %.1024s\n", 042, 0, "");
    T("char/string combo",   "/dev/ptyp5",          "/dev/ptyp%d", 5);
    T("pct-c-s",             "/dev/ttyAB",          "/dev/tty%c%c", 'A', 'B');
    T("string precision",    "hel",                 "%.3s", "hello");
    T("field width left",    "ab      ",            "%-8s", "ab");
    T("field width right",   "      ab",            "%8s", "ab");
    T("long",                "123456789",           "%ld", 123456789L);
    T("unsigned long",       "4294967295",          "%lu", 4294967295UL);
    T("octal",               "42",                  "%o", 042);
    T("percent literal",     "100%",                "%d%%", 100);
    T("auth id",             "auth-0000002a-7",     "auth-%.8x-%d", 42, 7);
    T("plus sign",           "+5",                  "%+d", 5);
    T("space sign",          " 5",                  "% d", 5);
    T("hash hex",            "0x2a",                "%#x", 42);
    T("pointer-ish combo",   "[host]:22",           "[%s]:%s", "host", "22");
    T("zero value",          "0",                   "%d", 0);
    T("zero precision zero", "",                    "%.0d", 0);
    T("multi percent",       "a=1 b=2 c=3",          "a=%d b=%d c=%d", 1, 2, 3);
{
    T("lld small",           "42",                  "%lld", mk64(0x00000000UL, 0x0000002AUL));
    T("lld negative",        "-42",                  "%lld", mk64(0xFFFFFFFFUL, 0xFFFFFFD6UL));
    T("lld big",             "1234567890123",        "%lld", mk64(0x0000011FUL, 0x71FB04CBUL));
    T("lld max32plus1",      "4294967296",           "%lld", mk64(0x00000001UL, 0x00000000UL));
    T("llu big",             "18446744073709551615", "%llu", mk64(0xFFFFFFFFUL, 0xFFFFFFFFUL));
    T("llx",                 "123456789abcdef",      "%llx", mk64(0x01234567UL, 0x89ABCDEFUL));
    T("scp-style",           "100.0K",               "%3lld.%1lld%c%s",
                              mk64(0, 100), mk64(0, 0), 'K', "");
}

    /* truncation behaviour: must NUL-terminate within the buffer and report
       the length it WOULD have written, like real snprintf. */
    r = snprintf(buf, sizeof(buf), "%s", "this is too long for the buffer");
    check("truncation content", buf, "this is", r, (int)strlen("this is too long for the buffer"));
    r = snprintf(buf, 0, "%s", "x");
    printf("%s snprintf(size=0) returns %d (want %d), buf unmodified\n",
           r == 1 ? "PASS" : "FAIL", r, 1);
    if (r != 1) failed++;
    {
        char one[1];
        r = snprintf(one, 1, "%s", "xyz");
        printf("%s snprintf(size=1): buf=[%s] (must be empty string) ret=%d\n",
               (one[0] == 0 && r == 3) ? "PASS" : "FAIL", one, r);
        if (!(one[0] == 0 && r == 3)) failed++;
    }

    printf("RESULT %d failed\n", failed);
    return failed ? 0x10000002 : 1;
}
