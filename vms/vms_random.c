/* vms_random.c - entropy source for the OpenVMS VAX Dropbear port.
 * See vms/PORTING.md section 12 for the design and the security reasoning.
 *
 * THE KEY FACT THIS FILE IS BUILT AROUND: Dropbear runs in INETD_MODE here
 * (one fresh VMS process per SSH connection, no fork(), no long-lived
 * daemon). seedrandom() runs exactly once per connection. Unlike Linux,
 * where /dev/urandom is a kernel-maintained CSPRNG that Dropbear's own
 * write_urandom() only ever adds to, VMS has no such thing: the persisted
 * seed file below IS the entire inter-connection state. Its handling is
 * therefore treated as security-critical, more so than exactly which local
 * jitter sources get mixed in on top of it.
 *
 * Two functions are called from src/dbrandom.c (minimal #ifdef __VMS there):
 *   vms_seed_from_file()  - read-mix-REWRITE the persisted seed, exclusively
 *   vms_collect_jitter()  - mix in $GETTIM/LIB$GETJPI jitter (best-effort;
 *                           never the sole source - see PORTING.md)
 * Both call Dropbear's own addrandom()/genrandom() (src/dbrandom.c) for the
 * actual SHA-256 pool mixing - no cryptographic mixing code is duplicated
 * here.
 */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <errno.h>
#include <unistd.h>
#include <jpidef.h>

#ifndef VMS_SEED_FILE
/* The installation procedure creates this logical name pointing somewhere
 * SYSTEM-owned and protected (S:RW,O:RW,G,W - as sensitive as a host key),
 * and is responsible for putting real, host-sourced entropy into the file
 * the FIRST time, before the server is ever exposed to a network. See
 * PORTING.md section 12 point 3: this code refuses to run on a missing
 * seed file rather than silently falling back to VMS-jitter-only entropy.
 */
#define VMS_SEED_FILE "DBRANDOM_SEED:DROPBEAR_SEED.DAT"
#endif

#define VMS_SEED_BYTES 32   /* matches Dropbear's INIT_SEED_SIZE */
#define VMS_LOCK_RETRIES 20
#define VMS_LOCK_RETRY_BASE_US 10000
#define VMS_LOCK_RETRY_JITTER_US 40000

extern void addrandom(const unsigned char *buf, unsigned int len);
extern void genrandom(unsigned char *buf, unsigned int len);
extern void m_burn(void *data, unsigned int len);
extern void dropbear_log(int priority, const char *format, ...);
#define LOG_WARNING 4   /* matches <syslog.h>'s LOG_WARNING; avoids pulling
                           in a header this port doesn't otherwise need */

int LIB$GETJPI(long *item_code, unsigned int *pidadr, void *prcnam,
               void *resultant_value, void *resultant_string,
               unsigned short *resultant_length);
int SYS$GETTIM(void *timadr);

static long vms_getjpi(long item_code)
{
    long jc = item_code;
    long value = 0;
    /* Best-effort: a failed item fetch just contributes less jitter, it
       isn't fatal - unlike the seed file, this is a defence-in-depth
       addition, not the thing actually relied on for security. */
    (void)LIB$GETJPI(&jc, 0, 0, &value, 0, 0);
    return value;
}

/* Mix in $GETTIM/LIB$GETJPI jitter. See PORTING.md section 12: on this
 * single-user, otherwise-idle emulated VAX, these sources are weak on
 * their own (little of the unpredictable other-user activity that made
 * them meaningful on a shared timesharing system) - real security here
 * comes from the host-sourced seed file, not from this. This is additive,
 * not a replacement for vms_seed_from_file(). Always returns having mixed
 * in SOMETHING (even an all-predictable value is harmless to mix in
 * alongside better sources), so it has no failure return. */
void vms_collect_jitter(void)
{
    int i;
    unsigned long sample[2];
    long cputim, pagefaults, pid;

    /* A short loop of real (if pointless) work, sampling the clock each
       time, so the collected timer values reflect actual scheduling/
       interrupt jitter from this run rather than being a fixed function
       of when the process started. */
    for (i = 0; i < 8; i++) {
        volatile unsigned long spin = 0;
        unsigned long n;
        for (n = 0; n < 5000; n++) {
            spin += n ^ (spin << 1);
        }
        SYS$GETTIM(sample);
        addrandom((unsigned char *)sample, sizeof(sample));
        addrandom((unsigned char *)&spin, sizeof(spin));
    }

    pid = vms_getjpi(JPI$_PID);
    cputim = vms_getjpi(JPI$_CPUTIM);
    pagefaults = vms_getjpi(JPI$_PAGEFLTS);
    addrandom((unsigned char *)&pid, sizeof(pid));
    addrandom((unsigned char *)&cputim, sizeof(cputim));
    addrandom((unsigned char *)&pagefaults, sizeof(pagefaults));

    /* End on a fresh timer sample, not a same-process constant (PID): the
       last bytes mixed in should be the ones least likely to repeat if this
       function is ever called twice in the same process. */
    SYS$GETTIM(sample);
    addrandom((unsigned char *)sample, sizeof(sample));
}

/* Open the seed file for exclusive read+write, retrying with randomised
 * backoff if another connection's process currently holds it (confirmed on
 * the VAX: a plain open(O_RDWR) IS denied while another process holds the
 * file open - no SHR= tricks needed - see vms/PORTING.md section 12 and
 * probes_entropy/holder.c+tryopen.c). Deliberately does NOT try to
 * distinguish "locked by someone else" from other open() failures by
 * errno: DEC C's errno for an RMS lock conflict (confirmed: 65535) isn't a
 * standard EACCES/EBUSY value worth special-casing, and either way a
 * failure here is fatal to this connection's randomness, so the caller
 * only needs to know retry-and-eventually-fail, not why. */
static int vms_open_seed_exclusive(void)
{
    int tries;
    for (tries = 0; tries < VMS_LOCK_RETRIES; tries++) {
        int fd = open(VMS_SEED_FILE, O_RDWR);
        if (fd >= 0) {
            return fd;
        }
        if (tries + 1 < VMS_LOCK_RETRIES) {
            struct { long sec, usec; } tv_stub; /* avoid pulling in sys/time.h here */
            unsigned long t[2];
            SYS$GETTIM(t);
            usleep(VMS_LOCK_RETRY_BASE_US + (unsigned)(t[0] % VMS_LOCK_RETRY_JITTER_US));
            (void)tv_stub;
        }
    }
    return -1;
}

/* Read-mix-REWRITE, in that order, all while holding the file open
 * exclusively, before this connection does anything else security-
 * relevant. See PORTING.md section 12 point 1: this is what gives forward
 * secrecy even if a second connection's process opens the file the instant
 * this one releases it - it never sees bytes this connection's own later
 * output depended on, only freshly pool-derived ones.
 * Returns DROPBEAR_SUCCESS (1) or DROPBEAR_FAILURE (0); the caller (this
 * port's seedrandom() hook) must treat failure as fatal - see the "first-run
 * requirement" in PORTING.md. Not calling dropbear_exit() directly from here
 * keeps this file decoupled from Dropbear's exact failure-reporting API. */
int vms_seed_from_file(void)
{
    unsigned char buf[VMS_SEED_BYTES];
    int n;
    int fd = vms_open_seed_exclusive();
    if (fd < 0) {
        dropbear_log(LOG_WARNING,
            "vms_seed_from_file: could not open %s exclusively after %d tries",
            VMS_SEED_FILE, VMS_LOCK_RETRIES);
        return 0;
    }

    n = read(fd, buf, sizeof(buf));
    if (n != sizeof(buf)) {
        dropbear_log(LOG_WARNING,
            "vms_seed_from_file: short/failed read of %s (got %d, want %d)",
            VMS_SEED_FILE, n, (int)sizeof(buf));
        close(fd);
        return 0;
    }
    addrandom(buf, sizeof(buf));
    m_burn(buf, sizeof(buf));

    /* Immediately overwrite with fresh bytes from the now-updated pool,
       BEFORE releasing the lock or doing anything else. */
    genrandom(buf, sizeof(buf));
    if (lseek(fd, 0, SEEK_SET) != 0 || write(fd, buf, sizeof(buf)) != (int)sizeof(buf)) {
        dropbear_log(LOG_WARNING, "vms_seed_from_file: failed to rewrite %s", VMS_SEED_FILE);
        m_burn(buf, sizeof(buf));
        close(fd);
        return 0;
    }
    m_burn(buf, sizeof(buf));
    close(fd);
    return 1;
}
