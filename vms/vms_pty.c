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
#include <unistd.h>
#include <string.h>
#include <errno.h>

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
int SYS$CREPRC(unsigned long *pidadr, void *image, void *input, void *output,
               void *error, void *prvadr, void *quota, void *procname,
               unsigned long uic, long prio, void *itmlst, unsigned long flags);

struct getdvi_item { unsigned short buflen, itmcod; void *bufaddr; unsigned short *retlenaddr; };
struct iosb { short status; short count; long dev_depend; };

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
};

static void vms_pty_read_ast(unsigned long astprm);
static void vms_pty_write_ast(unsigned long astprm);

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

VmsPty *vms_pty_create(char *devname, unsigned devname_len)
{
    VmsPty *pty;
    int status;
    unsigned long inadr[2];
    unsigned long base, aligned_start;
    unsigned short devnam_len = 0;
    struct getdvi_item item_list[2];

    pty = (VmsPty *)m_malloc(sizeof(VmsPty));
    memset(pty, 0, sizeof(*pty));
    pty->pipe_rd = pty->pipe_wr = -1;

    base = (unsigned long)pty->io_region_raw;
    aligned_start = (base + PAGE_SIZE - 1) & ~((unsigned long)PAGE_SIZE - 1);
    pty->read_stage = (char *)aligned_start;
    pty->write_stage = pty->read_stage + PAGES_PER_REGION * PAGE_SIZE;
    pty->echo_stage = pty->write_stage + PAGES_PER_REGION * PAGE_SIZE;
    inadr[0] = aligned_start;
    inadr[1] = aligned_start + IOBUF_PAGES * PAGE_SIZE - 1;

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
        dropbear_log(LOG_WARNING, "vms_pty_create: PTD$CREATE failed, status=%%X%08lX",
                     (unsigned long)status);
        m_free(pty);
        return NULL;
    }

    memset(item_list, 0, sizeof(item_list));
    item_list[0].buflen = devname_len - 1;
    item_list[0].itmcod = MY_DVI_DEVNAM;
    item_list[0].bufaddr = devname;
    item_list[0].retlenaddr = &devnam_len;
    status = SYS$GETDVIW(0, pty->chan, 0, item_list, 0, 0, 0, 0);
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_pty_create: SYS$GETDVIW failed, status=%%X%08lX",
                     (unsigned long)status);
        PTD$DELETE(pty->chan);
        m_free(pty);
        return NULL;
    }
    devname[devnam_len < devname_len - 1 ? devnam_len : devname_len - 1] = '\0';

    return pty;
}

int vms_pty_start(VmsPty *pty)
{
    int status;
    struct dsc$descriptor_s image_dsc, io_dsc, procnam_dsc;
    static char image_str[] = "SYS$SYSTEM:LOGINOUT.EXE";
    char devname[65];
    unsigned short devnam_len = 0;
    struct getdvi_item item_list[2];
    static unsigned long proc_counter = 0;
    char procnam_str[16];

    /* Re-fetch the device name here (vms_pty_create already did once, but
       keeping start() self-contained in case that changes) and build the
       descriptors SYS$CREPRC needs. */
    memset(item_list, 0, sizeof(item_list));
    item_list[0].buflen = sizeof(devname) - 1;
    item_list[0].itmcod = MY_DVI_DEVNAM;
    item_list[0].bufaddr = devname;
    item_list[0].retlenaddr = &devnam_len;
    status = SYS$GETDVIW(0, pty->chan, 0, item_list, 0, 0, 0, 0);
    if (!(status & 1)) return -1;
    devname[devnam_len < sizeof(devname) - 1 ? devnam_len : sizeof(devname) - 1] = '\0';

    if (vms_make_selfpipe(&pty->pipe_rd, &pty->pipe_wr) < 0) {
        dropbear_log(LOG_WARNING, "vms_pty_start: make_selfpipe failed");
        return -1;
    }

    image_dsc.dsc$w_length = (unsigned short)strlen(image_str);
    image_dsc.dsc$b_dtype = DSC$K_DTYPE_T; image_dsc.dsc$b_class = DSC$K_CLASS_S;
    image_dsc.dsc$a_pointer = image_str;
    io_dsc.dsc$w_length = (unsigned short)strlen(devname);
    io_dsc.dsc$b_dtype = DSC$K_DTYPE_T; io_dsc.dsc$b_class = DSC$K_CLASS_S;
    io_dsc.dsc$a_pointer = devname;

    /* VAXSSHnn, auto-incrementing - SYS$CREPRC requires an explicit procnam
       for a detached process (auto-naming only works for subprocesses). */
    proc_counter = (proc_counter + 1) % 100;
    snprintf(procnam_str, sizeof(procnam_str), "VAXSSH%02lu", proc_counter);
    procnam_dsc.dsc$w_length = (unsigned short)strlen(procnam_str);
    procnam_dsc.dsc$b_dtype = DSC$K_DTYPE_T; procnam_dsc.dsc$b_class = DSC$K_CLASS_S;
    procnam_dsc.dsc$a_pointer = procnam_str;

    status = SYS$CREPRC(&pty->pid, &image_dsc, &io_dsc, &io_dsc, 0, 0, 0,
                         &procnam_dsc, 0, 0, 0, PRC$M_DETACH | PRC$M_INTER);
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_pty_start: SYS$CREPRC failed, status=%%X%08lX",
                     (unsigned long)status);
        close(pty->pipe_rd); close(pty->pipe_wr);
        pty->pipe_rd = pty->pipe_wr = -1;
        return -1;
    }

    queue_read(pty);
    if (pty->eof) {
        close(pty->pipe_rd); close(pty->pipe_wr);
        pty->pipe_rd = pty->pipe_wr = -1;
        return -1;
    }

    return pty->pipe_rd;
}

int vms_pty_read(VmsPty *pty, void *buf, unsigned len)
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

int vms_pty_write(VmsPty *pty, const void *buf, unsigned len)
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
     * as the actual typed line either. */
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

void vms_pty_close(VmsPty *pty)
{
    if (!pty) return;
    PTD$DELETE(pty->chan);
    if (pty->pipe_rd >= 0) close(pty->pipe_rd);
    if (pty->pipe_wr >= 0) close(pty->pipe_wr);
    m_free(pty);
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

#endif /* __VMS */
