/* vms_pty.c - implementation of the VMS pty/process backend declared in
 * vms_pty.h. Generalizes probes_pty/pty_probe3.c's proven single-shot
 * mechanism (PTD$CREATE/SYS$CREPRC/async PTD$READ+WRITE with AST chaining/
 * self-pipe select() trick) into a reusable, multi-instance API for
 * svr-chansession.c and common-channel.c. See PORTING.md sections 13-17.
 *
 * Two differences from the probes, both needed for real session traffic
 * rather than a fixed test script:
 *
 *  - A ring buffer decouples "data arrived via an AST" from "the event loop
 *    got around to reading it", since real sessions don't read every chunk
 *    immediately. The next PTD$READ is only re-queued once there's room for
 *    another chunk, giving real backpressure instead of silently dropping
 *    data if the ring ever filled (it's sized generously relative to one
 *    read chunk, so this is a safety net, not the common case).
 *  - Writes track a single "in flight" PTD$WRITE with a completion AST
 *    (the probes used astadr=0, fire-and-forget, fine for one scripted
 *    write; real sessions need to know when it's safe to reuse the write
 *    buffer). A write attempted while one is already in flight returns 0
 *    (nothing accepted) rather than corrupting the in-flight buffer; the
 *    caller's data stays queued and retries next event-loop pass.
 */
#include "includes.h"
#include "dbutil.h"
#include "dbmalloc.h"
#include "vms_pty.h"

#ifdef __VMS

#include <types.h>
#include <socket.h>
#include <in.h>
#include <descrip.h>
#include <ssdef.h>
#include <prcdef.h>
#include <prvdef.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>
#include <time.h>

#define MY_DVI_DEVNAM 32   /* DVI$_DEVNAM - PORTING.md section 14 */

/* PORTING.md section 38: PTD$CREATE's characteristics block. Hardcoded
 * from a real FTA0: device's own DVI$_DEVTYPE/DEVCLASS/DEVDEPEND/
 * DEVDEPEND2 (captured via probes_pty/pty_probe6.c, byte-verified against
 * what actually got passed to PTD$CREATE) rather than queried live here:
 * this server runs detached, with no real controlling terminal of its
 * own to query sensibly. Passing 0,0 instead (what this port did before)
 * creates a pty with class=type=width=page=0 - not a valid terminal
 * class at all, confirmed to force uppercase-only echo (TT$M_LOWER off)
 * and implicated (though not proven solely responsible - see section 38's
 * "Still open") in the final post-login DCL stall. */
struct vms_tt_chars {
    unsigned char tt_class, tt_type;
    short tt_page_width;
    unsigned char tt_characteristics[3];
    unsigned char tt_length;
    int tt_extended;
};

int PTD$CREATE(unsigned short *chan, unsigned long acmode, void *charbuff,
               unsigned short bufflen, void *astadr, unsigned long astprm,
               unsigned long ast_acmode, void *inadr);
int PTD$READ(unsigned long efn, unsigned short chan, void *astadr,
             unsigned long astprm, void *readbuf, unsigned short readbuf_len);
int PTD$WRITE(unsigned short chan, void *astadr, unsigned long astprm,
              void *wrtbuf, unsigned short wrtbuf_len, void *echobuf,
              unsigned short echobuf_len);
int PTD$DELETE(unsigned short chan);
int SYS$SETAST(unsigned long enbflg);
int SYS$GETDVIW(unsigned long efn, unsigned short chan, void *devnam,
                void *itmlst, void *iosb, void *astadr, unsigned long astprm,
                void *nullarg);
/* PORTING.md: real argument order per the OpenVMS System Services
 * Reference Manual is pidadr,image,input,output,error,prvadr,quota,
 * prcnam,baspri,uic,mbxunt,stsflg,itmlst,node (14 args) - an earlier
 * version of this declaration had only 12, with uic and baspri
 * swapped and mbxunt missing entirely (silently shifting every
 * argument after it by one position). That meant the real baspri slot
 * got this port's UIC value, the real uic slot got the priority value
 * instead, and PRC$M_DETACH landed in the itmlst slot rather than
 * stsflg - the detached session's actual UIC (confirmed via SDA
 * SHOW PROCESS/PCB) came out wrong because of this, not because of
 * anything wrong with how the UIC itself was fetched from SYSUAF. */
int SYS$CREPRC(unsigned long *pidadr, void *image, void *input, void *output,
               void *error, void *prvadr, void *quota, void *procname,
               long baspri, unsigned long uic, void *mbxunt,
               unsigned long stsflg, void *itmlst, void *node);
int SYS$QIOW(unsigned long efn, unsigned short chan, unsigned long func,
             void *iosb, void *astadr, unsigned long astprm,
             void *p1, unsigned long p2, unsigned long p3, unsigned long p4,
             unsigned long p5, unsigned long p6);
int SYS$PERSONA_CREATE(long *handle, void *username_dsc, unsigned long flags);
int SYS$PERSONA_ASSUME(long *handle, unsigned long flags);
int SYS$PERSONA_DELETE(long *handle);
struct getdvi_item { unsigned short buflen, itmcod; void *bufaddr; unsigned short *retlenaddr; };
struct iosb { short status; short count; long dev_depend; };

/* PORTING.md section 55: real LOGINOUT.EXE authentication under
 * PRC$M_INTER was long believed to never deliver its own "$" prompt over
 * this pty (sections 40-54) - that was wrong. Every "$" detector this
 * project ever wrote used a NUL-terminated string function and was blind
 * to a stray NUL byte (terminal-driver CR-fill padding) sitting right
 * before the real prompt text. A byte-count-based probe
 * (probes_pty/pty_probe15.c) proved LOGINOUT.EXE+PRC$M_INTER gives both
 * the correct real UIC AND a fully working interactive session - this
 * file's own read path (vms_pty_read_ast(), below) was already
 * byte-count based and never had the bug. This port now spawns a real
 * LOGINOUT.EXE instead of doing its own authentication and spawning
 * DCL.EXE directly - LOGINOUT's normal login sequence sets the real UIC,
 * privileges, quotas, and home directory itself, from SYSUAF, exactly
 * like any other VMS network daemon. */

/* From probes_pty/pty_probe20.c, matching WASD's persona.c - PORTING.md
 * section 59/60. */
#define IMP$M_ASSUME_SECURITY 1

#define PAGE_SIZE 512
/* The aligned region is split into three equal-sized staging buffers: the
 * PTD$READ target, the PTD$WRITE source, and (PORTING.md section 31) a
 * PTD$WRITE echo buffer - DEC's own SYS$EXAMPLES:LOGGER.C always supplies
 * one for this exact access pattern (feeding a pty a few bytes at a time),
 * not as an optimization but because without it, per the OpenVMS I/O User's
 * Reference Manual (section 30), immediately-echoed characters fall back to
 * whatever PTD$READ happens to be pending instead of riding the write's own
 * completion - same split shape as pty_probe2/3.c's original read/write
 * halves, just three now instead of two. */
#define PAGES_PER_REGION 2
#define IOBUF_PAGES (PAGES_PER_REGION * 3)
#define STAGE_LEN (PAGES_PER_REGION * PAGE_SIZE - 4)

/* PORTING.md section 37: every PTD$WRITE into this pty loses its first
 * WRITE_PAD_LEN bytes - confirmed directly via PTD$READ's own io->count,
 * not an indexing bug in this file. vms_pty_write() prepends this many
 * disposable bytes to every write to absorb the loss. */
#define WRITE_PAD_LEN 4

/* Generous relative to one STAGE_LEN chunk, so the ring only fills up if the
 * event loop falls well behind - a safety net against lost data, not the
 * expected case. */
#define RING_SIZE 8192

/* PORTING.md section 56 ("Bug A, confirmed real"): a real LOGINOUT.EXE's
 * password-field read on this VAX's PTD$ pty resolves instantly against
 * whatever's already buffered - it does not wait for asynchronously-
 * arriving input. Confirmed four independent ways (zero delay, 1s delay,
 * 10 rapid resends over 1.5s, two separate back-to-back writes with no
 * prompt wait at all - every one landed on the NEXT retry's username
 * field instead of the live password read) and cross-checked against a
 * real telnet session with identical wait-then-type timing, which works
 * fine - this is specific to this VAX's PTD$ implementation, not general
 * VMS/LOGINOUT behavior, and not fixable from outside without VMS kernel
 * source. The only mechanism ever proven to work (probes_pty/pty_probe15.c)
 * is pre-staging: both the username and password already sitting in the
 * pty's buffer before LOGINOUT ever issues a read for either. A fully
 * transparent relay can't do that - it doesn't have the password until
 * the remote user types it, after seeing the prompt - so this port keeps
 * a minimal line-collecting dialog of its own (no authentication logic,
 * unlike the old pre-section-55 design) purely to buffer both lines
 * before handing them to a freshly spawned LOGINOUT.EXE in one write.
 * Once that's done, everything is the same transparent relay described
 * above - this only affects the first exchange before a process exists. */
#define VMS_LOGIN_LINE_MAX 32

struct VmsPty {
    unsigned short chan;
    char io_region_raw[(IOBUF_PAGES + 1) * PAGE_SIZE];
    char *read_stage;   /* PTD$READ target, inside the registered inadr range */
    char *write_stage;  /* PTD$WRITE source, also inside inadr */
    char *echo_stage;   /* PTD$WRITE echo-buffer target, also inside inadr */

    /* Read side: AST-filled ring buffer, drained by vms_pty_read(). ring_count
     * is mutated by BOTH vms_pty_read_ast() (++) and vms_pty_read() (--) - a
     * VMS AST is delivered inline on the mainline's own stack and can land
     * mid-instruction in the middle of a non-atomic read-modify-write, so
     * every mainline touch of ring_head/ring_count is bracketed with
     * SYS$SETAST(0)/(1) below (the AST side needs no such bracket - ASTs for
     * one process are delivered serially, never nested, so it can't race
     * against itself). Found by inspection while investigating the section
     * 27/28 real-login hang (PORTING.md section 29) - a genuine latent race
     * regardless, though it turned out NOT to be that hang's actual cause
     * (section 29 measured identical behavior before and after this fix). */
    unsigned char ring[RING_SIZE];
    unsigned ring_head, ring_tail, ring_count;
    int read_paused;   /* true if the ring was too full to re-queue PTD$READ;
                           vms_pty_read() re-queues once there's room again */
    int eof;           /* PTD$READ's AST saw an I/O error - pty/LOGINOUT gone */

    /* Write side: at most one PTD$WRITE in flight. */
    int write_busy;

    int pipe_rd, pipe_wr;  /* loopback TCP socket pair standing in for a
                               Unix self-pipe (no socketpair()/AF_UNIX here) */

    unsigned long pid;     /* LOGINOUT's pid, informational only for now -
                               see PORTING.md on exit-status simplifications */

    char devname[32];      /* slave device name (e.g. "_FTA5:"), saved by
                               vms_pty_create() for vms_pty_start() to spawn
                               LOGINOUT against - SYS$CREPRC's own input/
                               output descriptors need it, not just the
                               caller's copy. */

    /* Minimal pre-spawn credential collection (PORTING.md section 56) -
       no authentication logic, just enough line buffering to hand both
       values to a freshly spawned LOGINOUT.EXE pre-staged in one write.
       Before logged_in, vms_pty_read()/write() work against synth_out/
       the line-collection state here instead of real PTD$READ/WRITE. */
    int logged_in;
    int collecting_password;
    char line_buf[VMS_LOGIN_LINE_MAX + 1];
    unsigned line_len;
    char pending_username[33];
    char synth_out[256];
    unsigned synth_head, synth_len;

    /* True between SYS$CREPRC succeeding and the freshly spawned LOGINOUT's
       own "Username:" prompt being seen in its output - matching
       probes_pty/pty_probe15.c's proven mechanism exactly (wait for that
       echo, then send the pre-staged credential line), rather than firing
       the write synchronously right after SYS$CREPRC (untested, and wrong -
       see PORTING.md section 57). Output seen while spawning is true is
       LOGINOUT's own prompt dialog, which this port's prelogin collector
       already asked for separately - it's scanned for "Username:" but not
       copied into the ring buffer, so the remote user never sees it twice. */
    int spawning;
    char spawn_credline[VMS_LOGIN_LINE_MAX * 2 + 4];
    unsigned spawn_credline_len;
};

static void vms_pty_read_ast(unsigned long astprm);
static void vms_pty_write_ast(unsigned long astprm);
static int vms_pty_write_running(VmsPty *pty, const void *buf, unsigned len);

static void signal_pipe(VmsPty *pty)
{
    char b = 'X';
    /* A connected loopback TCP socket write of one byte doesn't block;
       errors here just mean the pipe is already torn down (teardown race),
       nothing more to do. */
    write(pty->pipe_wr, &b, 1);
}

static void queue_read(VmsPty *pty)
{
    int status = PTD$READ(0, pty->chan, vms_pty_read_ast, (unsigned long)pty,
                           pty->read_stage, (unsigned short)STAGE_LEN);
    if (!(status & 1)) {
        pty->eof = 1;
        signal_pipe(pty);
    } else {
        pty->read_paused = 0;
    }
}

/* Appends to the pre-spawn synthetic output buffer (prompts/echo) that
   vms_pty_read() drains before a real LOGINOUT process exists. Silently
   truncates on overflow - every caller only ever appends a short, fixed
   message, so this is a safety net, not an expected path. */
static void synth_append(VmsPty *pty, const char *s, unsigned len)
{
    unsigned i;
    for (i = 0; i < len && pty->synth_len < sizeof(pty->synth_out); i++) {
        pty->synth_out[(pty->synth_head + pty->synth_len) % sizeof(pty->synth_out)] = s[i];
        pty->synth_len++;
    }
}

static void synth_append_str(VmsPty *pty, const char *s)
{
    synth_append(pty, s, (unsigned)strlen(s));
}

/* Case-insensitive byte-range substring scan - deliberately not a
   NUL-terminated string function (PORTING.md section 55: a stray NUL byte
   in terminal-driver output hid a real prompt from every strstr-based
   detector this project used to write). */
static int bytes_contain_ci(const char *haystack, int hlen, const char *needle)
{
    int nlen = (int)strlen(needle);
    int i, j;
    if (nlen == 0 || hlen < nlen) return 0;
    for (i = 0; i <= hlen - nlen; i++) {
        for (j = 0; j < nlen; j++) {
            unsigned char a = haystack[i + j], b = needle[j];
            if (a >= 'A' && a <= 'Z') a += 'a' - 'A';
            if (b >= 'A' && b <= 'Z') b += 'a' - 'A';
            if (a != b) break;
        }
        if (j == nlen) return 1;
    }
    return 0;
}

/* AST completion for PTD$READ. Appends the chunk to the ring buffer, wakes
 * the event loop via the self-pipe, and re-queues the next read - unless
 * the ring doesn't have room for another full chunk, in which case
 * vms_pty_read() re-queues it once the caller has drained some data. */
static void vms_pty_read_ast(unsigned long astprm)
{
    VmsPty *pty = (VmsPty *)astprm;
    struct iosb *io = (struct iosb *)pty->read_stage;
    int datalen = io->count;
    char *data = pty->read_stage + 4;
    int i;

    if (!(io->status & 1)) {
        /* LOGINOUT exited / pty torn down - same meaning as a Unix pty
           master read() returning 0. */
        pty->eof = 1;
        signal_pipe(pty);
        return;
    }

    if (datalen < 0) datalen = 0;
    if (datalen > STAGE_LEN) datalen = STAGE_LEN;

    if (pty->spawning) {
        /* Still waiting for LOGINOUT's own "Username:" prompt - this chunk
           is its banner/prompt dialog, not real session output, so it's
           scanned but not copied into the ring (the remote user already
           answered this port's own synthetic prompts; echoing LOGINOUT's
           too would just show a confusing duplicate). */
        if (bytes_contain_ci(data, datalen, "Username:")) {
            pty->spawning = 0;
            vms_pty_write_running(pty, pty->spawn_credline, pty->spawn_credline_len);
            memset(pty->spawn_credline, 0, sizeof(pty->spawn_credline));
            pty->logged_in = 1;
        }
        queue_read(pty);
        return;
    }

    /* PORTING.md section 55: no "SET DEFAULT" injection needed any more -
       a real LOGINOUT.EXE sets the account's actual home directory itself,
       from SYSUAF, as part of its normal login sequence. The old
       DCL.EXE-direct-spawn path (sections 41-44) needed this because
       nothing ever ran LOGINOUT to do that lookup. */
    for (i = 0; i < datalen && pty->ring_count < RING_SIZE; i++) {
        pty->ring[pty->ring_tail] = data[i];
        pty->ring_tail = (pty->ring_tail + 1) % RING_SIZE;
        pty->ring_count++;
    }
    /* If the ring filled before consuming the whole chunk, the remainder is
       lost - the backpressure check below should make this rare (it only
       happens if a single chunk plus however much was already queued
       exceeds RING_SIZE), not silent in the sense of being undiagnosable:
       logged once rather than per-byte. */
    if (i < datalen) {
        dropbear_log(LOG_WARNING, "vms_pty: ring buffer overflow, dropped %d byte(s)",
                     datalen - i);
    }

    signal_pipe(pty);

    if (RING_SIZE - pty->ring_count >= STAGE_LEN) {
        queue_read(pty);
    } else {
        pty->read_paused = 1;
    }
}

/* AST completion for PTD$WRITE: just clears the in-flight flag.
 *
 * PORTING.md section 31/32 tried supplying PTD$WRITE's echobuf here
 * (matching DEC's own SYS$EXAMPLES:LOGGER.C) and draining it into the ring
 * - built, tested, confirmed to make no difference to the actual bug
 * (section 32), then left in on the theory it was harmless. Section 36
 * found it wasn't harmless after all: with it in, a fresh regression
 * appeared in the previously-reliable *fast/bulk* login path too, not just
 * the already-broken slow one. Reverted back to this simpler, originally-
 * proven form while section 35/36's real fixes (vms_pty_write_ready(),
 * and not closing the channel on a spurious EAGAIN) are isolated and
 * verified on their own. */
static void vms_pty_write_ast(unsigned long astprm)
{
    VmsPty *pty = (VmsPty *)astprm;
    pty->write_busy = 0;
    /* Wake the event loop so it notices it can write more - our writefd is
       always select()-writable regardless, so this isn't strictly required
       for correctness, only for prompt latency. */
    signal_pipe(pty);
}

int vms_make_selfpipe(int *read_fd_out, int *write_fd_out)
{
    int listen_fd, write_fd, read_fd;
    struct sockaddr_in addr;
    unsigned int addrlen;

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { close(listen_fd); return -1; }
    addrlen = sizeof(addr);
    if (getsockname(listen_fd, (struct sockaddr *)&addr, &addrlen) < 0) { close(listen_fd); return -1; }
    if (listen(listen_fd, 1) < 0) { close(listen_fd); return -1; }

    write_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (write_fd < 0) { close(listen_fd); return -1; }
    if (connect(write_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(listen_fd); close(write_fd); return -1;
    }

    addrlen = sizeof(addr);
    read_fd = accept(listen_fd, (struct sockaddr *)&addr, &addrlen);
    close(listen_fd);
    if (read_fd < 0) { close(write_fd); return -1; }

    *read_fd_out = read_fd;
    *write_fd_out = write_fd;
    return 0;
}

/* Does the actual PTD$CREATE + SYS$GETDVIW(DVI$_DEVNAM) against an already-
 * allocated VmsPty's page-aligned I/O buffers, filling in pty->chan/
 * pty->devname. Factored out of vms_pty_create() below so
 * vms_pty_spawn_loginout_pubkey() (PORTING.md section 61) can call it a
 * second time, after SYS$PERSONA_ASSUME, to get a device actually created
 * under the target user's own identity - see that function's own comment
 * for why the device created the first time (under this listener's native
 * SYSTEM identity, well before any persona switch) isn't good enough.
 * Returns 0/-1 like the rest of this file's internal helpers. */
static int create_pty_device(VmsPty *pty, char *devname, unsigned devname_len)
{
    int status;
    unsigned long inadr[2];
    unsigned short devnam_len = 0;
    struct getdvi_item item_list[2];

    inadr[0] = (unsigned long)pty->read_stage;
    inadr[1] = (unsigned long)pty->read_stage + IOBUF_PAGES * PAGE_SIZE - 1;

    {
        struct vms_tt_chars tt_chars;
        memset(&tt_chars, 0, sizeof(tt_chars));
        tt_chars.tt_class = 66;
        tt_chars.tt_type = 0;
        tt_chars.tt_characteristics[0] = 0xA0;
        tt_chars.tt_characteristics[1] = 0x12;
        tt_chars.tt_characteristics[2] = 0x00;
        tt_chars.tt_extended = 0x00001002;
        tt_chars.tt_page_width = 80;
        tt_chars.tt_length = 24;
        status = PTD$CREATE(&pty->chan, 0, &tt_chars, sizeof(tt_chars), 0, 0, 0, inadr);
    }
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "create_pty_device: PTD$CREATE failed, status=%%X%08lX",
                     (unsigned long)status);
        return -1;
    }

    memset(item_list, 0, sizeof(item_list));
    item_list[0].buflen = devname_len - 1;
    item_list[0].itmcod = MY_DVI_DEVNAM;
    item_list[0].bufaddr = devname;
    item_list[0].retlenaddr = &devnam_len;
    status = SYS$GETDVIW(0, pty->chan, 0, item_list, 0, 0, 0, 0);
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "create_pty_device: SYS$GETDVIW failed, status=%%X%08lX",
                     (unsigned long)status);
        PTD$DELETE(pty->chan);
        return -1;
    }
    devname[devnam_len < devname_len - 1 ? devnam_len : devname_len - 1] = '\0';

    strncpy(pty->devname, devname, sizeof(pty->devname) - 1);
    pty->devname[sizeof(pty->devname) - 1] = '\0';

    return 0;
}

VmsPty *vms_pty_create(char *devname, unsigned devname_len)
{
    VmsPty *pty;
    unsigned long base, aligned_start;

    pty = (VmsPty *)m_malloc(sizeof(VmsPty));
    memset(pty, 0, sizeof(*pty));
    pty->pipe_rd = pty->pipe_wr = -1;

    base = (unsigned long)pty->io_region_raw;
    aligned_start = (base + PAGE_SIZE - 1) & ~((unsigned long)PAGE_SIZE - 1);
    pty->read_stage = (char *)aligned_start;
    pty->write_stage = pty->read_stage + PAGES_PER_REGION * PAGE_SIZE;
    pty->echo_stage = pty->write_stage + PAGES_PER_REGION * PAGE_SIZE;

    if (create_pty_device(pty, devname, devname_len) < 0) {
        m_free(pty);
        return NULL;
    }

    return pty;
}

/* Generates a short, unique-enough VMS process name for SYS$CREPRC - a
 * detached process (unlike a subprocess) has no auto-naming, so this is
 * required, not cosmetic. This port currently serves one connection at a
 * time (NON_INETD_MODE, no fork()), so a simple per-listener-lifetime
 * counter is enough to avoid colliding with a still-exiting previous
 * session's process name. */
static void vms_make_procname(char *buf, unsigned buflen)
{
    static unsigned counter = 0;
    counter = (counter + 1) % 100;
    snprintf(buf, buflen, "VAXSSH%02u", counter);
}

/* Spawns a real LOGINOUT.EXE on the pty's slave device (PORTING.md section
 * 55) and immediately pre-stages both the username and password into it
 * in one single write (section 56 - the only mechanism ever proven to
 * work around Bug A, since LOGINOUT's password read on this pty doesn't
 * wait for input arriving after the read is issued). No fork(), no
 * DCL.EXE spawned directly - SYS$CREPRC redirects LOGINOUT's SYS$INPUT/
 * SYS$OUTPUT/SYS$ERROR to the pty, PRC$M_INTER makes it run its normal
 * interactive dialog, PRC$M_DETACH makes it a genuinely separate process.
 * uic=0 (inherit, from this listener's own SYSTEM identity at spawn time)
 * is correct here: LOGINOUT's own login sequence - not this port - sets
 * the real UIC, privileges, quotas, and home directory once it validates
 * the credentials against SYSUAF, exactly like any other VMS network
 * daemon (TELNETSYM, LAT, etc). Once this returns successfully, the
 * session is a plain transparent relay from then on - this is the only
 * place this port's own code still touches a real SSH user's password,
 * and only for the single write below; the caller zeroes its own copy
 * immediately after this returns. Returns 0 on success, -1 on failure
 * (SYS$CREPRC itself failing - a system resource issue, not a wrong
 * password, which LOGINOUT only discovers after this returns). */
static int vms_pty_spawn_loginout(VmsPty *pty, const char *username, const char *password)
{
    struct dsc$descriptor_s image_dsc, io_dsc, procnam_dsc;
    static char image_str[] = "SYS$SYSTEM:LOGINOUT.EXE";
    char procnam_str[16];
    int status, n;

    vms_make_procname(procnam_str, sizeof(procnam_str));

    image_dsc.dsc$w_length = (unsigned short)strlen(image_str);
    image_dsc.dsc$b_dtype = DSC$K_DTYPE_T; image_dsc.dsc$b_class = DSC$K_CLASS_S;
    image_dsc.dsc$a_pointer = image_str;

    io_dsc.dsc$w_length = (unsigned short)strlen(pty->devname);
    io_dsc.dsc$b_dtype = DSC$K_DTYPE_T; io_dsc.dsc$b_class = DSC$K_CLASS_S;
    io_dsc.dsc$a_pointer = pty->devname;

    procnam_dsc.dsc$w_length = (unsigned short)strlen(procnam_str);
    procnam_dsc.dsc$b_dtype = DSC$K_DTYPE_T; procnam_dsc.dsc$b_class = DSC$K_CLASS_S;
    procnam_dsc.dsc$a_pointer = procnam_str;

    status = SYS$CREPRC(&pty->pid, &image_dsc, &io_dsc, &io_dsc, &io_dsc,
                         0, 0, &procnam_dsc, 0, 0, 0,
                         PRC$M_DETACH | PRC$M_INTER, 0, 0);
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_pty_spawn_loginout: SYS$CREPRC failed, status=%%X%08lX",
                     (unsigned long)status);
        pty->pid = 0;
        return -1;
    }

    /* Deferred, not sent here: matches probes_pty/pty_probe15.c's proven
       mechanism exactly - wait for this fresh LOGINOUT's own "Username:"
       prompt to actually appear (vms_pty_read_ast() below) before sending
       the pre-staged line, rather than racing its own startup. */
    n = snprintf(pty->spawn_credline, sizeof(pty->spawn_credline), "%s\r%s\r", username, password);
    pty->spawn_credline_len = (unsigned)n;
    pty->spawning = 1;

    queue_read(pty);

    return 0;
}

/* Spawns LOGINOUT.EXE with no VMS password dialog at all, for an already
 * pubkey-authenticated session - PORTING.md section 60. Unlike
 * vms_pty_spawn_loginout() above, there is no "Username:"/"Password:"
 * prompt to wait for or pre-stage credentials into: SYS$PERSONA_ASSUME
 * switches this process's own identity to `username` first, so
 * SYS$CREPRC's PRC$M_NOUAF (no PRC$M_INTER) makes LOGINOUT inherit that
 * identity directly and go straight to setting up DCL - confirmed via
 * LIB$GETJPI in probes_pty/pty_probe24.c/pty_probe26.c against a real
 * TESTSSH login. Returns 0 on success, -1 on failure. */
static int vms_pty_spawn_loginout_pubkey(VmsPty *pty, const char *username)
{
    struct dsc$descriptor_s image_dsc, io_dsc, procnam_dsc, username_dsc;
    static char image_str[] = "SYS$SYSTEM:LOGINOUT.EXE";
    char procnam_str[16];
    long persona_handle = 0;
    int status;

    username_dsc.dsc$w_length = (unsigned short)strlen(username);
    username_dsc.dsc$b_dtype = DSC$K_DTYPE_T; username_dsc.dsc$b_class = DSC$K_CLASS_S;
    username_dsc.dsc$a_pointer = (char *)username;

    status = SYS$PERSONA_CREATE(&persona_handle, &username_dsc, 0);
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_pty_spawn_loginout_pubkey: SYS$PERSONA_CREATE failed, status=%%X%08lX",
                     (unsigned long)status);
        return -1;
    }
    status = SYS$PERSONA_ASSUME(&persona_handle, IMP$M_ASSUME_SECURITY);
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_pty_spawn_loginout_pubkey: SYS$PERSONA_ASSUME failed, status=%%X%08lX",
                     (unsigned long)status);
        SYS$PERSONA_DELETE(&persona_handle);
        return -1;
    }

    /* The pty device vms_pty_create() made earlier (shared with the
     * password path) was created under this listener's own native SYSTEM
     * identity, before any persona switch - LOGINOUT, now about to run
     * impersonating `username`, can't actually use its own SYS$INPUT/
     * OUTPUT/ERROR on that device (confirmed via a real end-to-end test:
     * RMS-E-PRV, logged in ACCOUNTING as the login's own exit status,
     * with no corresponding dropbear_log() message since SYS$CREPRC
     * itself reports success - the failure is inside LOGINOUT's own
     * image activation). Recreate the device now, while impersonating
     * `username`, exactly matching probes_pty/pty_probe26.c's own proven-
     * working order (persona assumed BEFORE PTD$CREATE, not after). */
    PTD$DELETE(pty->chan);
    {
        char new_devname[32];
        if (create_pty_device(pty, new_devname, sizeof(new_devname)) < 0) {
            dropbear_log(LOG_WARNING, "vms_pty_spawn_loginout_pubkey: create_pty_device (under persona) failed");
            SYS$PERSONA_ASSUME(&persona_handle, 0);
            SYS$PERSONA_DELETE(&persona_handle);
            return -1;
        }
    }

    vms_make_procname(procnam_str, sizeof(procnam_str));

    image_dsc.dsc$w_length = (unsigned short)strlen(image_str);
    image_dsc.dsc$b_dtype = DSC$K_DTYPE_T; image_dsc.dsc$b_class = DSC$K_CLASS_S;
    image_dsc.dsc$a_pointer = image_str;

    io_dsc.dsc$w_length = (unsigned short)strlen(pty->devname);
    io_dsc.dsc$b_dtype = DSC$K_DTYPE_T; io_dsc.dsc$b_class = DSC$K_CLASS_S;
    io_dsc.dsc$a_pointer = pty->devname;

    procnam_dsc.dsc$w_length = (unsigned short)strlen(procnam_str);
    procnam_dsc.dsc$b_dtype = DSC$K_DTYPE_T; procnam_dsc.dsc$b_class = DSC$K_CLASS_S;
    procnam_dsc.dsc$a_pointer = procnam_str;

    status = SYS$CREPRC(&pty->pid, &image_dsc, &io_dsc, &io_dsc, &io_dsc,
                         0, 0, &procnam_dsc, 0, 0, 0,
                         PRC$M_DETACH | PRC$M_NOUAF, 0, 0);

    /* The child's identity is fixed at SYS$CREPRC time - this process
       doesn't need to stay impersonated any longer than that one call. */
    SYS$PERSONA_ASSUME(&persona_handle, 0);
    SYS$PERSONA_DELETE(&persona_handle);

    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_pty_spawn_loginout_pubkey: SYS$CREPRC failed, status=%%X%08lX",
                     (unsigned long)status);
        pty->pid = 0;
        return -1;
    }
    queue_read(pty);

    return 0;
}

int vms_pty_start_pubkey(VmsPty *pty, const char *username)
{
    if (vms_make_selfpipe(&pty->pipe_rd, &pty->pipe_wr) < 0) {
        dropbear_log(LOG_WARNING, "vms_pty_start_pubkey: make_selfpipe failed");
        return -1;
    }

    /* No prelogin dialog at all - go straight to "running" mode, matching
       vms_pty_read()/write()'s own logged_in check. */
    pty->logged_in = 1;
    pty->collecting_password = 0;
    pty->line_len = 0;
    pty->pid = 1; /* sentinel until vms_pty_spawn_loginout_pubkey() sets the real one */

    if (vms_pty_spawn_loginout_pubkey(pty, username) < 0) {
        close(pty->pipe_rd); close(pty->pipe_wr);
        pty->pipe_rd = pty->pipe_wr = -1;
        return -1;
    }

    return pty->pipe_rd;
}

int vms_pty_start_password(VmsPty *pty, const char *username, const char *password)
{
    if (vms_make_selfpipe(&pty->pipe_rd, &pty->pipe_wr) < 0) {
        dropbear_log(LOG_WARNING, "vms_pty_start_password: make_selfpipe failed");
        return -1;
    }

    /* Like vms_pty_start_pubkey(): no synthetic Username:/Password: dialog
       here - vms_verify_password() already got a real yes from LOGINOUT
       for these exact credentials. pty->logged_in starts false (matching
       vms_pty_spawn_loginout()'s own expectation - its "Username:" scan in
       vms_pty_read_ast() is what flips it true once the fresh LOGINOUT
       below actually echoes its own prompt), not forced true up front like
       the pubkey path, which has no such dialog to wait for at all. */
    pty->logged_in = 0;
    pty->collecting_password = 0;
    pty->line_len = 0;
    pty->pid = 1; /* sentinel until vms_pty_spawn_loginout() sets the real one */

    if (vms_pty_spawn_loginout(pty, username, password) < 0) {
        close(pty->pipe_rd); close(pty->pipe_wr);
        pty->pipe_rd = pty->pipe_wr = -1;
        return -1;
    }

    return pty->pipe_rd;
}

int vms_pty_start(VmsPty *pty)
{
    if (vms_make_selfpipe(&pty->pipe_rd, &pty->pipe_wr) < 0) {
        dropbear_log(LOG_WARNING, "vms_pty_start: make_selfpipe failed");
        return -1;
    }

    pty->logged_in = 0;
    pty->collecting_password = 0;
    pty->line_len = 0;

    /* svr-chansession.c's sesscheckclose() treats chansess->pid == 0 (from
       vms_pty_pid(), below) as "the session already exited" - a dummy
       nonzero sentinel here keeps that contract true until
       vms_pty_spawn_loginout() overwrites it with the real pid. */
    pty->pid = 1;

    synth_append_str(pty, "\r\nUsername: ");
    signal_pipe(pty);

    return pty->pipe_rd;
}

/* Drains the pre-spawn synthetic output buffer (prompts/echo written by
   vms_login_process_byte() below) - used in place of the real PTD$READ-
   fed ring buffer until logged_in. */
static int vms_pty_read_prelogin(VmsPty *pty, void *buf, unsigned len)
{
    char drain[64];
    unsigned copied = 0;

    while (read(pty->pipe_rd, drain, sizeof(drain)) == sizeof(drain)) { }

    if (pty->synth_len == 0) {
        if (pty->eof) return 0;
        errno = EAGAIN;
        return -1;
    }

    while (copied < len && pty->synth_len > 0) {
        ((unsigned char *)buf)[copied++] = pty->synth_out[pty->synth_head];
        pty->synth_head = (pty->synth_head + 1) % sizeof(pty->synth_out);
        pty->synth_len--;
    }

    if (pty->synth_len > 0 || pty->eof) {
        signal_pipe(pty);
    }

    return (int)copied;
}

/* Processes one byte of remote-user keyboard input before a real LOGINOUT
   exists: basic line editing (backspace), echo for the username line only
   (matches NOECHO on a real VMS password prompt), and on completing the
   password line, spawns LOGINOUT.EXE with both lines pre-staged (section
   56). No authentication logic here at all - LOGINOUT is the sole
   authority on whether the credentials are actually correct; if they're
   wrong, its own retry dialog shows through the transparent relay from
   this point on (a known, accepted limitation - see PORTING.md section
   56 on why a *retry* typed normally can hit Bug A again). */
static void vms_login_process_byte(VmsPty *pty, unsigned char c)
{
    /* Ignore anything arriving while a spawned LOGINOUT hasn't yet echoed
       its own "Username:" (vms_pty_read_ast() below) - the credential line
       is already queued to send then; collecting another line here would
       race a second SYS$CREPRC against the first. */
    if (pty->spawning) return;

    if (c == '\r' || c == '\n') {
        pty->line_buf[pty->line_len] = '\0';
        if (!pty->collecting_password) {
            if (pty->line_len == 0) {
                synth_append_str(pty, "\r\nUsername: ");
                return;
            }
            memcpy(pty->pending_username, pty->line_buf, pty->line_len + 1);
            pty->collecting_password = 1;
            pty->line_len = 0;
            synth_append_str(pty, "\r\nPassword: ");
        } else {
            pty->line_len = 0;
            synth_append_str(pty, "\r\n");
            if (vms_pty_spawn_loginout(pty, pty->pending_username, pty->line_buf) < 0) {
                synth_append_str(pty, "\r\n%LOGIN-F-NOSPAWN, could not start session\r\n");
                pty->eof = 1;
            }
            memset(pty->pending_username, 0, sizeof(pty->pending_username));
        }
        memset(pty->line_buf, 0, sizeof(pty->line_buf));
        return;
    }

    if (c == 0x7f || c == 0x08) { /* DEL or BS */
        if (pty->line_len > 0) {
            pty->line_len--;
            if (!pty->collecting_password) synth_append_str(pty, "\b \b");
        }
        return;
    }

    if (c < 0x20 || c >= 0x7f) return; /* ignore other control characters */

    if (pty->line_len < VMS_LOGIN_LINE_MAX) {
        pty->line_buf[pty->line_len++] = (char)c;
        if (!pty->collecting_password) synth_append(pty, (char *)&c, 1);
    }
}

static int vms_pty_write_prelogin(VmsPty *pty, const void *buf, unsigned len)
{
    const unsigned char *p = (const unsigned char *)buf;
    unsigned i;

    for (i = 0; i < len; i++) {
        vms_login_process_byte(pty, p[i]);
        if (pty->logged_in || pty->eof) { i++; break; }
    }
    signal_pipe(pty);

    /* If the spawn completed mid-buffer (a fast/scripted client sent more
       than the two lines in one packet), forward whatever's left to the
       now-real session instead of dropping it. */
    if (pty->logged_in && i < len) {
        vms_pty_write_running(pty, p + i, len - i);
    }

    return (int)len;
}

static int vms_pty_read_running(VmsPty *pty, void *buf, unsigned len)
{
    char drain[64];
    unsigned copied;
    int is_eof, need_requeue, more_left;

    /* Always drain whatever's waiting on the self-pipe - level-triggered
       select() will fire again immediately if more than this is left, so a
       partial drain here is harmless, just an extra loop iteration. */
    while (read(pty->pipe_rd, drain, sizeof(drain)) == sizeof(drain)) { }

    /* Critical section: ring_head/ring_count (and read_paused) are also
       touched by vms_pty_read_ast(), which can be delivered mid-instruction
       in the middle of this function's own non-atomic updates to the same
       fields (see the struct comment above). Disabling ASTs for the
       calling access mode makes this function atomic with respect to that
       AST - it can still fire, just not until SYS$SETAST(1) re-enables it. */
    SYS$SETAST(0);

    if (pty->ring_count == 0) {
        is_eof = pty->eof;
        SYS$SETAST(1);
        if (is_eof) return 0;
        errno = EAGAIN;
        return -1;
    }

    copied = 0;
    while (copied < len && pty->ring_count > 0) {
        ((unsigned char *)buf)[copied++] = pty->ring[pty->ring_head];
        pty->ring_head = (pty->ring_head + 1) % RING_SIZE;
        pty->ring_count--;
    }

    need_requeue = pty->read_paused && RING_SIZE - pty->ring_count >= STAGE_LEN;
    if (need_requeue) {
        pty->read_paused = 0;
    }
    more_left = pty->ring_count > 0;

    SYS$SETAST(1);

    /* queue_read() issues a system service call - fine to do with ASTs
       back on, no need to hold the critical section open for it. */
    if (need_requeue) {
        queue_read(pty);
    }
    /* If there's still buffered data this call didn't return (len was
       smaller than what was available), make sure the event loop comes
       back for it even though we've just drained the signal that would
       otherwise have told it to. A new chunk arriving between the check
       above and here would also have called signal_pipe() itself, so at
       worst this is a harmless redundant wakeup, never a missed one. */
    if (more_left) {
        signal_pipe(pty);
    }

    return (int)copied;
}

static int vms_pty_write_running(VmsPty *pty, const void *buf, unsigned len)
{
    int status;
    unsigned n;

    if (pty->write_busy) return 0;
    if (pty->eof) { errno = EIO; return -1; }

    n = len < (STAGE_LEN - WRITE_PAD_LEN) ? len : (STAGE_LEN - WRITE_PAD_LEN);
    if (n == 0) return 0;

    /* PORTING.md section 37: every PTD$WRITE to this pty genuinely loses
     * its first WRITE_PAD_LEN bytes - confirmed directly via PTD$READ's
     * own io->count being exactly WRITE_PAD_LEN bytes short of what was
     * written (e.g. an 8-byte write echoes only 5 - "SSH\r\n", the first 4
     * of "TESTSSH\r" gone), not an indexing bug in this file: the real
     * data the caller asked us to send is copied intact, past a
     * disposable WRITE_PAD_LEN-byte prefix that absorbs the loss. The
     * prefix itself never appears in echo, and - confirmed via a real
     * end-to-end login reaching a genuine Password: prompt with the full,
     * untruncated username - never becomes part of what LOGINOUT treats
     * as the actual typed line either.
     *
     * A second, related quirk found this session (the hybrid-login fix's
     * end-to-end test): a short write issued after a longer one picked up
     * stale bytes from the *previous* write sitting past its own real
     * length in this same reused buffer (e.g. a 7-byte "LOGOUT\r" write
     * right after a 19-byte pre-staged credential write actually arrived
     * at LOGINOUT/DCL with leftover password bytes glued onto the front).
     * Whatever the driver actually transfers isn't bounded by the length
     * this file passes it any more precisely than WRITE_PAD_LEN's own
     * off-by-a-fixed-amount loss is - clearing the whole staging buffer
     * first, not just the bytes this write is about to use, is what
     * actually stops it from being there to leak. */
    memset(pty->write_stage, 0, STAGE_LEN);
    memset(pty->write_stage, 'X', WRITE_PAD_LEN);
    memcpy(pty->write_stage + WRITE_PAD_LEN, buf, n);

    pty->write_busy = 1;
    status = PTD$WRITE(pty->chan, vms_pty_write_ast, (unsigned long)pty,
                        pty->write_stage, (unsigned short)(n + WRITE_PAD_LEN), 0, 0);
    if (!(status & 1)) {
        pty->write_busy = 0;
        dropbear_log(LOG_WARNING, "vms_pty_write: PTD$WRITE failed, status=%%X%08lX",
                     (unsigned long)status);
        errno = EIO;
        return -1;
    }

    return (int)n;
}

/* PORTING.md section 56: a minimal credential-collection dialog runs only
   until a real LOGINOUT.EXE is spawned (pre-staged with both lines, to
   work around Bug A) - after that, both sides are a plain transparent
   relay over the ring buffer / single-in-flight-write machinery, same as
   section 55's design: real LOGINOUT.EXE/DCL output and input are just
   bytes flowing through the pty, nothing synthesized or intercepted. */
int vms_pty_read(VmsPty *pty, void *buf, unsigned len)
{
    if (!pty->logged_in) {
        return vms_pty_read_prelogin(pty, buf, len);
    }
    return vms_pty_read_running(pty, buf, len);
}

int vms_pty_write(VmsPty *pty, const void *buf, unsigned len)
{
    if (!pty->logged_in) {
        if (pty->eof) { errno = EIO; return -1; }
        return vms_pty_write_prelogin(pty, buf, len);
    }
    return vms_pty_write_running(pty, buf, len);
}

void vms_pty_close(VmsPty *pty)
{
    if (!pty) return;
    PTD$DELETE(pty->chan);
    if (pty->pipe_rd >= 0) close(pty->pipe_rd);
    if (pty->pipe_wr >= 0) close(pty->pipe_wr);
    m_free(pty);
}

/* PORTING.md section 67 (Phase 2): real terminal resize support, via
 * IO$_SETMODE on the pty's own PTD$ channel. Flagged unimplemented since
 * section 17 - turned out to be low-risk once tried directly: section 39
 * already found (chasing an unrelated stall, long since fixed in section
 * 55) that $QIO genuinely works on a PTD$CREATE channel once the real
 * IO$_SETMODE function code (35, from <iodef.h>, not the wrong value an
 * earlier section guessed) is used - confirmed again here with a
 * standalone probe before wiring this in: SETMODE with an updated
 * characteristics buffer succeeds, and a following SENSEMODE reads back
 * the new tt_page_width/tt_length. The other characteristics fields are
 * resent unchanged (SETMODE replaces the whole buffer, not a partial
 * update) - same hardcoded values create_pty_device() used, since nothing
 * in this port varies them after creation. */
int vms_pty_set_winsize(VmsPty *pty, int width, int height)
{
    struct vms_tt_chars tt;
    struct iosb io;
    int status;

    if (!pty) return -1;

    memset(&tt, 0, sizeof(tt));
    tt.tt_class = 66;
    tt.tt_type = 0;
    tt.tt_characteristics[0] = 0xA0;
    tt.tt_characteristics[1] = 0x12;
    tt.tt_characteristics[2] = 0x00;
    tt.tt_extended = 0x00001002;
    tt.tt_page_width = (short)width;
    tt.tt_length = (unsigned char)height;

    status = SYS$QIOW(0, pty->chan, 35 /* IO$_SETMODE */, &io, 0, 0,
                       &tt, sizeof(tt), 0, 0, 0, 0);
    if (!(status & 1) || !(io.status & 1)) {
        TRACE(("vms_pty_set_winsize: SETMODE failed, status=%%X%08lX iosb=%%X%04X",
               (unsigned long)status, (unsigned)io.status))
        return -1;
    }
    return 0;
}

int vms_pty_is_eof(VmsPty *pty)
{
    return pty->eof;
}

int vms_pty_write_ready(VmsPty *pty)
{
    return !pty->write_busy;
}

unsigned long vms_pty_pid(VmsPty *pty)
{
    return pty->pid;
}

/* PORTING.md section 65: one-shot password verification for
 * svr_auth_password() - see vms_pty.h's own comment for the full design.
 * Reuses vms_pty_create()/vms_pty_spawn_loginout()/vms_pty_read() exactly
 * as vms_pty_start() does; the only new logic here is the scan loop that
 * watches the resulting byte stream for a real "$ " prompt vs LOGINOUT's
 * own rejection, instead of handing the fd off to common-channel.c. */
#define VMS_VERIFY_TIMEOUT_SECS 15
#define VMS_VERIFY_SCANBUF_LEN 512

int vms_verify_password(const char *username, const char *password)
{
    VmsPty *pty;
    char devname[32];
    char scanbuf[VMS_VERIFY_SCANBUF_LEN];
    unsigned scanlen = 0;
    int result = 0;
    time_t start;

    pty = vms_pty_create(devname, sizeof(devname));
    if (!pty) {
        dropbear_log(LOG_WARNING, "vms_verify_password: vms_pty_create failed");
        return 0;
    }

    if (vms_make_selfpipe(&pty->pipe_rd, &pty->pipe_wr) < 0) {
        dropbear_log(LOG_WARNING, "vms_verify_password: make_selfpipe failed");
        PTD$DELETE(pty->chan);
        m_free(pty);
        return 0;
    }

    if (vms_pty_spawn_loginout(pty, username, password) < 0) {
        close(pty->pipe_rd); close(pty->pipe_wr);
        PTD$DELETE(pty->chan);
        m_free(pty);
        return 0;
    }

    start = time(NULL);
    while (time(NULL) - start < VMS_VERIFY_TIMEOUT_SECS) {
        fd_set rfds;
        struct timeval tv;
        char chunk[256];
        int got;

        FD_ZERO(&rfds);
        FD_SET(pty->pipe_rd, &rfds);
        tv.tv_sec = 1; tv.tv_usec = 0;
        if (select(pty->pipe_rd + 1, &rfds, 0, 0, &tv) > 0) {
            char drain[64];
            while (read(pty->pipe_rd, drain, sizeof(drain)) == sizeof(drain)) { }
        }

        if (vms_pty_is_eof(pty)) {
            /* LOGINOUT exited without ever reaching a "$ " prompt - a
               failure (wrong password, locked/disabled account, or any
               other SYSUAF-level rejection - all the same "no" to the
               SSH client either way). */
            break;
        }

        while ((got = vms_pty_read(pty, chunk, sizeof(chunk))) > 0) {
            unsigned copy = (unsigned)got;
            if (copy > sizeof(scanbuf) - scanlen) {
                copy = sizeof(scanbuf) - scanlen;
            }
            memcpy(scanbuf + scanlen, chunk, copy);
            scanlen += copy;

            if (bytes_contain_ci(scanbuf, (int)scanlen, "$ ")) {
                result = 1;
                goto done;
            }
            if (bytes_contain_ci(scanbuf, (int)scanlen, "authorization failure")) {
                result = 0;
                goto done;
            }

            /* Keep only a short tail once the scan buffer is nearly full -
               long enough that neither needle above can straddle the
               discarded/kept boundary (both are well under 64 bytes). */
            if (scanlen >= sizeof(scanbuf) - 64) {
                memmove(scanbuf, scanbuf + scanlen - 64, 64);
                scanlen = 64;
            }
        }
    }

done:
    PTD$DELETE(pty->chan);
    close(pty->pipe_rd);
    close(pty->pipe_wr);
    m_free(pty);
    return result;
}

#endif /* __VMS */
