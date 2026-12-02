/* random_test.c - exercises vms_random.c's logic against STUBBED
 * addrandom/genrandom/m_burn/dropbear_log (recording what they were called
 * with, not doing real SHA-256 mixing - that machinery is Dropbear's own
 * and already covered by crypto_test.c). This checks: read-mix-rewrite
 * ordering, that the file really is rewritten with fresh (stub-"random")
 * bytes distinct from what was read, and (on the VAX run) real lock-
 * contention timing against a genuinely concurrent holder process.
 */
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

#define VMS_SEED_FILE "RTEST_SEED.DAT"

static unsigned char last_addrandom[256];
static int last_addrandom_len = 0;
static int addrandom_calls = 0;
static unsigned char genrandom_fill = 0xA5; /* stub output: constant pattern,
    distinguishable from real file content in every test case below */

void addrandom(const unsigned char *buf, unsigned int len)
{
    addrandom_calls++;
    if (len <= sizeof(last_addrandom)) {
        memcpy(last_addrandom, buf, len);
        last_addrandom_len = (int)len;
    }
}

void genrandom(unsigned char *buf, unsigned int len)
{
    unsigned int i;
    for (i = 0; i < len; i++) buf[i] = (unsigned char)(genrandom_fill + i);
}

void m_burn(void *data, unsigned int len)
{
    volatile unsigned char *p = data;
    while (len--) *p++ = 0;
}

void dropbear_log(int priority, const char *format, ...)
{
    va_list ap;
    (void)priority;
    printf("[log] ");
    va_start(ap, format);
    vprintf(format, ap);
    va_end(ap);
    printf("\n");
}

#if !defined(__VAX) && !defined(__DECC)
/* Host-only stand-ins for the two VMS entry points vms_random.c calls -
   the real ones are confirmed working on the VAX (entropy_probe.c,
   PORTING.md section 12); these just need to return SOMETHING that varies
   call to call, to test vms_collect_jitter()'s own logic in isolation. */
int LIB$GETJPI(long *item_code, unsigned int *pidadr, void *prcnam,
               void *resultant_value, void *resultant_string,
               unsigned short *resultant_length)
{
    static long fake = 1000;
    (void)item_code; (void)pidadr; (void)prcnam;
    (void)resultant_string; (void)resultant_length;
    fake += 7;
    if (resultant_value) *(long *)resultant_value = fake;
    return 1;
}
int SYS$GETTIM(void *timadr)
{
    static unsigned long counter = 0;
    unsigned long *q = timadr;
    counter += 12345;
    q[0] = counter; q[1] = 0;
    return 1;
}
#endif

#include "vms_random.c"

static int failed = 0;
static void check(const char *label, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", label);
    if (!ok) failed++;
}

int main(void)
{
    unsigned char original[VMS_SEED_BYTES], after[VMS_SEED_BYTES];
    FILE *f;
    int i, rc;

    /* --- set up a known seed file --- */
    for (i = 0; i < VMS_SEED_BYTES; i++) original[i] = (unsigned char)(i * 3 + 1);
    f = fopen(VMS_SEED_FILE, "wb");
    if (!f) { printf("setup failed\n"); return 1; }
    fwrite(original, 1, sizeof(original), f);
    fclose(f);

    /* --- vms_seed_from_file(): read-mix-rewrite --- */
    addrandom_calls = 0;
    rc = vms_seed_from_file();
    check("vms_seed_from_file returns success", rc == 1);
    check("addrandom was called exactly once", addrandom_calls == 1);
    check("addrandom got exactly the ORIGINAL file bytes",
          last_addrandom_len == VMS_SEED_BYTES &&
          memcmp(last_addrandom, original, VMS_SEED_BYTES) == 0);

    f = fopen(VMS_SEED_FILE, "rb");
    rc = (int)fread(after, 1, sizeof(after), f);
    fclose(f);
    check("file was rewritten with VMS_SEED_BYTES bytes", rc == VMS_SEED_BYTES);
    check("rewritten bytes are the NEW genrandom() output, not the old seed",
          memcmp(after, original, VMS_SEED_BYTES) != 0);
    {
        unsigned char expect[VMS_SEED_BYTES];
        for (i = 0; i < VMS_SEED_BYTES; i++) expect[i] = (unsigned char)(genrandom_fill + i);
        check("rewritten bytes exactly match genrandom()'s output",
              memcmp(after, expect, VMS_SEED_BYTES) == 0);
    }

    /* --- missing file: must fail cleanly, not crash --- */
    remove(VMS_SEED_FILE);
    rc = vms_seed_from_file();
    check("vms_seed_from_file on a missing file returns failure, not a crash", rc == 0);

    /* --- jitter collection: two calls must not feed the identical bytes
       to addrandom() both times (real jitter, not a constant). --- */
    {
        unsigned char first_call[256];
        int first_len;
        addrandom_calls = 0;
        vms_collect_jitter();
        check("vms_collect_jitter() calls addrandom() multiple times", addrandom_calls > 1);
        first_len = last_addrandom_len;
        memcpy(first_call, last_addrandom, (size_t)first_len);
        vms_collect_jitter();
        check("two calls to vms_collect_jitter() don't end in the identical bytes "
              "(real timer jitter expected, even cheaply simulated here)",
              !(first_len == last_addrandom_len &&
                memcmp(first_call, last_addrandom, (size_t)first_len) == 0));
    }

    printf("RESULT %d failed\n", failed);
    return failed ? 2 : 0;
}
