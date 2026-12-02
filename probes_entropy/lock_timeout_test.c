/* lock_timeout_test.c - confirm vms_seed_from_file() fails CLEANLY (not a
 * hang, not a crash) when the seed file is held by another process for
 * longer than the retry budget. Run holder.c (10s hold) via SPAWN/NOWAIT
 * first, then immediately run this. */
#include <stdio.h>
#include <stdarg.h>
#define VMS_SEED_FILE "RTEST_SEED.DAT"

/* Link-satisfying stubs; real mixing is covered by random_test.c. This test
   is only about open()/retry timing, which never reaches these unless the
   lock happens to clear before the retry budget runs out. */
void addrandom(const unsigned char *buf, unsigned int len) { (void)buf; (void)len; }
void genrandom(unsigned char *buf, unsigned int len) { unsigned int i; for (i = 0; i < len; i++) buf[i] = 0; }
void m_burn(void *data, unsigned int len) { volatile unsigned char *p = data; while (len--) *p++ = 0; }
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

#include "vms_random.c"

int main(void)
{
    unsigned long t0[2], t1[2];
    int rc;
    double secs;

    SYS$GETTIM(t0);
    rc = vms_seed_from_file();
    SYS$GETTIM(t1);
    /* GETTIM units are 100ns; low word wraps at ~429s so fine for this */
    secs = (double)(t1[0] - t0[0]) / 10000000.0;

    printf("vms_seed_from_file() returned %d after %.2f seconds\n", rc, secs);
    printf("%s: returned failure (0), not hung or crashed, within a bounded time\n",
           (rc == 0 && secs < 5.0) ? "PASS" : "FAIL");
    return 1;
}
