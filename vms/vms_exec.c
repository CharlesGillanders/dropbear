/* vms_exec.c - implementation of vms_exec.h, the non-pty exec backend.
 * See vms_exec.h and PORTING.md sections 68/70 for the design and the
 * standalone probe that proved the SYS$INPUT sequencing question before
 * any of this was written.
 *
 * Structurally a smaller sibling of vms_pty.c: same AST-filled ring
 * buffer / single-in-flight-write / loopback-socket-self-pipe shape, but
 * genuinely simpler because there's no terminal to emulate (no PTD$, no
 * window size, no echo buffer, no WRITE_PAD_LEN-style driver quirk to
 * work around - untested whether SYS$QIO/mailboxes have anything
 * equivalent, but nothing in the section 70 probe's own very first
 * try suggested it) and no pre-login dialog to stage (the persona switch
 * means LOGINOUT never prints a Username:/Password: prompt at all).
 */
#include "includes.h"
#include "dbutil.h"
#include "dbmalloc.h"
#include "vms_exec.h"

#ifdef __VMS

#include <types.h>
#include <socket.h>
#include <in.h>
#include <descrip.h>
#include <ssdef.h>
#include <prcdef.h>
#include <impdef.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>

#define MY_DVI_DEVNAM 32   /* DVI$_DEVNAM - same item code vms_pty.c uses */
#define IO_READVBLK 49     /* IO$_READVBLK - PORTING.md section 70 */
#define IO_WRITEVBLK 48    /* IO$_WRITEVBLK */

#define STAGE_LEN 4096
#define RING_SIZE 16384

struct getdvi_item { unsigned short buflen, itmcod; void *bufaddr; unsigned short *retlenaddr; };
struct iosb { short status; short count; long dev_depend; };

int SYS$PERSONA_CREATE(long *handle, void *username_dsc, unsigned long flags);
int SYS$PERSONA_ASSUME(long *handle, unsigned long flags);
int SYS$PERSONA_DELETE(long *handle);
int SYS$CREMBX(unsigned long prmflg, unsigned short *chan, unsigned long maxmsg,
               unsigned long bufquo, unsigned long promsk, unsigned long acmode,
               void *lognam_dsc, unsigned long flags);
int SYS$CREPRC(unsigned long *pidadr, void *image, void *input, void *output,
               void *error, void *prvadr, void *quota, void *procname,
               unsigned long uic, long prio, void *itmlst, unsigned long flags,
               unsigned long dummy1, unsigned long dummy2);
int SYS$GETDVIW(unsigned long efn, unsigned short chan, void *devnam, void *itmlst,
                 void *iosb, void *astadr, unsigned long astprm, unsigned long nullarg);
int SYS$QIO(unsigned long efn, unsigned short chan, unsigned long func,
            void *iosb, void *astadr, unsigned long astprm,
            void *p1, unsigned long p2, unsigned long p3, unsigned long p4,
            unsigned long p5, unsigned long p6);
int SYS$DASSGN(unsigned short chan);
int SYS$SETAST(unsigned long enbflg);

struct VmsExec {
    unsigned short in_chan, out_chan;

    char read_buf[STAGE_LEN];
    struct iosb read_iosb;
    unsigned char ring[RING_SIZE];
    unsigned ring_head, ring_tail, ring_count;
    int read_paused;
    int eof;

    char write_buf[STAGE_LEN];
    struct iosb write_iosb;
    int write_busy;

    int pipe_rd, pipe_wr;
    unsigned long pid;

    /* A trailing synthetic command queued by vms_exec_send_eof(), sent as
     * soon as the in-flight write (if any) completes - never dropped the
     * way a plain vms_exec_write() call can be when busy, since there's
     * no caller to retry it. */
    char eof_cmd[32];
    unsigned eof_cmd_len;
    int eof_pending;
};

static void vms_exec_write_ast(unsigned long astprm);
static int vms_exec_write_running(VmsExec *exec, const void *buf, unsigned len);

static void signal_pipe(VmsExec *exec)
{
    char b = 'X';
    write(exec->pipe_wr, &b, 1);
}

/* Same loopback-TCP-socket-pair self-pipe trick as vms_pty.c's
 * vms_make_selfpipe() (no socketpair()/AF_UNIX on this VMS DEC C) -
 * duplicated rather than shared, since the two files don't otherwise
 * depend on each other and this is a handful of lines. */
static int make_selfpipe(int *read_fd_out, int *write_fd_out)
{
    int listen_fd, write_fd, read_fd;
    struct sockaddr_in addr;
    unsigned int addrlen;

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7F000001);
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

static int get_mbx_devname(unsigned short chan, char *devname, unsigned devname_len)
{
    struct getdvi_item item_list[2];
    unsigned short devnam_len = 0;
    int status;
    memset(item_list, 0, sizeof(item_list));
    item_list[0].buflen = (unsigned short)(devname_len - 1);
    item_list[0].itmcod = MY_DVI_DEVNAM;
    item_list[0].bufaddr = devname;
    item_list[0].retlenaddr = &devnam_len;
    status = SYS$GETDVIW(0, chan, 0, item_list, 0, 0, 0, 0);
    if (!(status & 1)) return -1;
    devname[devnam_len < devname_len - 1 ? devnam_len : devname_len - 1] = '\0';
    return 0;
}

/* Same per-listener-lifetime-counter naming vms_pty.c's vms_make_procname()
 * uses (SYS$CREPRC needs a unique name for a detached process; this port
 * serves connections via section 67's per-connection worker processes, so
 * the counter is really only unique within one worker's own lifetime -
 * same pre-existing limitation vms_make_procname() already has, not
 * introduced here). A different prefix just keeps `SHOW SYSTEM` readable
 * (pty-spawned LOGINOUTs vs exec-spawned ones). */
static void make_procname(char *buf, unsigned buflen)
{
    static unsigned counter = 0;
    counter = (counter + 1) % 100;
    snprintf(buf, buflen, "VAXNPE%02u", counter);
}

static void vms_exec_read_ast(unsigned long astprm);

static void queue_read(VmsExec *exec)
{
    int status = SYS$QIO(0, exec->out_chan, IO_READVBLK, &exec->read_iosb,
                          vms_exec_read_ast, (unsigned long)exec,
                          exec->read_buf, STAGE_LEN, 0, 0, 0, 0);
    if (!(status & 1)) {
        exec->eof = 1;
        signal_pipe(exec);
    } else {
        exec->read_paused = 0;
    }
}

/* Mirrors vms_pty_read_ast() exactly, minus the pre-login/spawning-state
 * handling vms_pty.c needs and this doesn't (no login dialog here at
 * all). */
static void vms_exec_read_ast(unsigned long astprm)
{
    VmsExec *exec = (VmsExec *)astprm;
    int datalen, i;

    if (!(exec->read_iosb.status & 1)) {
        exec->eof = 1;
        signal_pipe(exec);
        return;
    }

    datalen = exec->read_iosb.count;
    if (datalen < 0) datalen = 0;
    if (datalen > STAGE_LEN) datalen = STAGE_LEN;

    /* Each completed READVBLK is one mailbox message, which for SYS$OUTPUT
     * fed by DCL/LOGINOUT corresponds to one RMS record (one output line) -
     * the trailing CR/LF is a record boundary, not data in the message, so
     * it never arrives as bytes. Put it back here, or lines run together on
     * the SSH client's side. Skip it for an already-terminated/empty
     * message (e.g. a message that already ends in LF, or carries none of
     * its own - the explicit command-echo path writes its own). */
    for (i = 0; i < datalen && exec->ring_count < RING_SIZE; i++) {
        exec->ring[exec->ring_tail] = exec->read_buf[i];
        exec->ring_tail = (exec->ring_tail + 1) % RING_SIZE;
        exec->ring_count++;
    }
    if (datalen > 0 && exec->read_buf[datalen - 1] != '\n'
            && exec->ring_count + 1 < RING_SIZE) {
        exec->ring[exec->ring_tail] = '\n';
        exec->ring_tail = (exec->ring_tail + 1) % RING_SIZE;
        exec->ring_count++;
    }
    if (i < datalen) {
        dropbear_log(LOG_WARNING, "vms_exec: ring buffer overflow, dropped %d byte(s)",
                     datalen - i);
    }

    signal_pipe(exec);

    if (RING_SIZE - exec->ring_count >= STAGE_LEN) {
        queue_read(exec);
    } else {
        exec->read_paused = 1;
    }
}

static void vms_exec_write_ast(unsigned long astprm)
{
    VmsExec *exec = (VmsExec *)astprm;
    exec->write_busy = 0;
    if (exec->eof_pending && exec->eof_cmd_len > 0) {
        unsigned len = exec->eof_cmd_len;
        exec->eof_cmd_len = 0;
        exec->eof_pending = 0;
        vms_exec_write_running(exec, exec->eof_cmd, len);
    }
    signal_pipe(exec);
}

static int vms_exec_write_running(VmsExec *exec, const void *buf, unsigned len)
{
    int status;
    unsigned n;

    if (exec->write_busy) return 0;
    if (exec->eof) { errno = EIO; return -1; }

    n = len < STAGE_LEN ? len : STAGE_LEN;
    if (n == 0) return 0;

    memcpy(exec->write_buf, buf, n);

    exec->write_busy = 1;
    status = SYS$QIO(0, exec->in_chan, IO_WRITEVBLK, &exec->write_iosb,
                      vms_exec_write_ast, (unsigned long)exec,
                      exec->write_buf, n, 0, 0, 0, 0);
    if (!(status & 1)) {
        exec->write_busy = 0;
        dropbear_log(LOG_WARNING, "vms_exec: SYS$QIO(WRITEVBLK) failed, status=%%X%08lX",
                     (unsigned long)status);
        errno = EIO;
        return -1;
    }
    return (int)n;
}

int vms_exec_start(const char *username, const char *command, VmsExec **exec_out)
{
    long persona = 0;
    int status;
    unsigned short in_chan = 0, out_chan = 0;
    char in_dev[32], out_dev[32];
    struct dsc$descriptor_s user_dsc, image_dsc, indev_dsc, outdev_dsc, procnam_dsc;
    static char image_str[] = "SYS$SYSTEM:LOGINOUT.EXE";
    char procnam_str[16];
    unsigned long pid = 0;
    VmsExec *exec;

    *exec_out = NULL;

    user_dsc.dsc$w_length = (unsigned short)strlen(username);
    user_dsc.dsc$b_dtype = DSC$K_DTYPE_T; user_dsc.dsc$b_class = DSC$K_CLASS_S;
    user_dsc.dsc$a_pointer = (char *)username;

    status = SYS$PERSONA_CREATE(&persona, &user_dsc, 0);
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_exec_start: SYS$PERSONA_CREATE failed, status=%%X%08lX",
                     (unsigned long)status);
        return -1;
    }
    status = SYS$PERSONA_ASSUME(&persona, IMP$M_ASSUME_SECURITY);
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_exec_start: SYS$PERSONA_ASSUME failed, status=%%X%08lX",
                     (unsigned long)status);
        SYS$PERSONA_DELETE(&persona);
        return -1;
    }

    /* Created AFTER the persona switch, same ordering vms_pty.c's pubkey
     * path needs (section 61) - a mailbox created under this listener's
     * own native identity isn't accessible to LOGINOUT running as a
     * different one. */
    status = SYS$CREMBX(0, &in_chan, 4096, 4096, 0, 0, 0, 0);
    if (!(status & 1)) goto fail_persona;
    status = SYS$CREMBX(0, &out_chan, 4096, 4096, 0, 0, 0, 0);
    if (!(status & 1)) goto fail_persona;

    if (get_mbx_devname(in_chan, in_dev, sizeof(in_dev)) < 0) goto fail_persona;
    if (get_mbx_devname(out_chan, out_dev, sizeof(out_dev)) < 0) goto fail_persona;

    image_dsc.dsc$w_length = (unsigned short)strlen(image_str);
    image_dsc.dsc$b_dtype = DSC$K_DTYPE_T; image_dsc.dsc$b_class = DSC$K_CLASS_S;
    image_dsc.dsc$a_pointer = image_str;

    indev_dsc.dsc$w_length = (unsigned short)strlen(in_dev);
    indev_dsc.dsc$b_dtype = DSC$K_DTYPE_T; indev_dsc.dsc$b_class = DSC$K_CLASS_S;
    indev_dsc.dsc$a_pointer = in_dev;

    outdev_dsc.dsc$w_length = (unsigned short)strlen(out_dev);
    outdev_dsc.dsc$b_dtype = DSC$K_DTYPE_T; outdev_dsc.dsc$b_class = DSC$K_CLASS_S;
    outdev_dsc.dsc$a_pointer = out_dev;

    make_procname(procnam_str, sizeof(procnam_str));
    procnam_dsc.dsc$w_length = (unsigned short)strlen(procnam_str);
    procnam_dsc.dsc$b_dtype = DSC$K_DTYPE_T; procnam_dsc.dsc$b_class = DSC$K_CLASS_S;
    procnam_dsc.dsc$a_pointer = procnam_str;

    status = SYS$CREPRC(&pid, &image_dsc, &indev_dsc, &outdev_dsc, &outdev_dsc,
                         0, 0, &procnam_dsc, 0, 0, 0,
                         PRC$M_DETACH | PRC$M_NOUAF, 0, 0);

    /* The child's identity is fixed at SYS$CREPRC time. */
    SYS$PERSONA_ASSUME(&persona, 0);
    SYS$PERSONA_DELETE(&persona);

    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_exec_start: SYS$CREPRC failed, status=%%X%08lX",
                     (unsigned long)status);
        SYS$DASSGN(in_chan);
        SYS$DASSGN(out_chan);
        return -1;
    }

    exec = (VmsExec *)m_malloc(sizeof(*exec));
    memset(exec, 0, sizeof(*exec));
    exec->in_chan = in_chan;
    exec->out_chan = out_chan;
    exec->pid = pid;

    if (make_selfpipe(&exec->pipe_rd, &exec->pipe_wr) < 0) {
        dropbear_log(LOG_WARNING, "vms_exec_start: make_selfpipe failed");
        SYS$DASSGN(in_chan);
        SYS$DASSGN(out_chan);
        m_free(exec);
        return -1;
    }

    queue_read(exec);

    /* The SSH exec/subsystem command string, as the first SYS$INPUT
     * record - any further channel data (the client's own piped stdin,
     * if there is any) follows later via ordinary vms_exec_write() calls.
     * A command is always present for noptycommand() on VMS (checked by
     * the caller - there's no useful "shell, no command, no pty" case
     * here, unlike the pty path). */
    if (command && command[0]) {
        /* Each SYS$QIO WRITEVBLK is its own mailbox message, and DCL/
         * LOGINOUT reads SYS$INPUT message-by-message, the message
         * boundary itself being the line terminator - same reasoning as
         * vms_exec_read_ast()'s synthesized '\n' on the way out, mirrored
         * on the way in: don't also write a literal '\n' byte, or DCL's
         * keyword scanner sees it as trailing garbage appended to the
         * command's last token (confirmed live: "SHOW TIME\n" produced
         * "%DCL-W-IVKEYW ... \nTIME\n" - the embedded '\n' became part of
         * the "TIME" keyword token itself). Strip one off if present,
         * rather than relying on the caller never to have one. */
        unsigned len = (unsigned)strlen(command);
        if (len > 0 && command[len - 1] == '\n') len--;
        /* First write is issued right after SYS$CREPRC, before any AST
         * could possibly have run yet, so write_busy is still 0 - no
         * need to go through the caller-facing retry path for this one. */
        vms_exec_write_running(exec, command, len);

        /* Queue the synthetic LOGOUT right behind the command, rather than
         * waiting for the client's own channel EOF (PORTING.md section 71):
         * unlike a Unix "sh -c command", which exits on its own once the
         * command finishes, a spawned LOGINOUT/DCL session stays sitting at
         * a "$" prompt afterward - and confirmed live, a real ssh client
         * running a one-shot remote command mostly never bothers sending an
         * explicit channel EOF for its own (already fully flushed) stdin,
         * since the server finishing and closing is all it's waiting for
         * anyway. vms_exec_send_eof() already queues behind the command's
         * own write if it's still in flight (write_busy), so this is safe
         * to call unconditionally here - common-channel.c's recv_eof-driven
         * call to the same function is a now-redundant no-op in the common
         * case (vms_exec_is_eof() guards it), kept for a client that forwards
         * further stdin data after the initial command before EOF. */
        vms_exec_send_eof(exec);
    }

    *exec_out = exec;
    return exec->pipe_rd;

fail_persona:
    dropbear_log(LOG_WARNING, "vms_exec_start: mailbox setup failed");
    SYS$PERSONA_ASSUME(&persona, 0);
    SYS$PERSONA_DELETE(&persona);
    if (in_chan) SYS$DASSGN(in_chan);
    if (out_chan) SYS$DASSGN(out_chan);
    return -1;
}

int vms_exec_read(VmsExec *exec, void *buf, unsigned len)
{
    unsigned char *out = (unsigned char *)buf;
    unsigned n = 0;
    char drain[64];

    /* Drain whatever's waiting on the self-pipe, same as vms_pty.c's own
     * read_running() - without this, select() keeps reporting this fd
     * readable forever after the first signal_pipe() byte that nobody
     * ever reads back out, causing a tight busy loop (confirmed live:
     * repeated EAGAIN reads at the same timestamp, no actual progress). */
    while (read(exec->pipe_rd, drain, sizeof(drain)) == sizeof(drain)) { }

    SYS$SETAST(0);
    if (exec->ring_count == 0) {
        SYS$SETAST(1);
        if (exec->eof) return 0;
        errno = EAGAIN;
        return -1;
    }
    while (n < len && exec->ring_count > 0) {
        out[n++] = exec->ring[exec->ring_head];
        exec->ring_head = (exec->ring_head + 1) % RING_SIZE;
        exec->ring_count--;
    }
    SYS$SETAST(1);

    if (exec->read_paused && RING_SIZE - exec->ring_count >= STAGE_LEN) {
        queue_read(exec);
    }

    return (int)n;
}

int vms_exec_write(VmsExec *exec, const void *buf, unsigned len)
{
    return vms_exec_write_running(exec, buf, len);
}

int vms_exec_write_ready(VmsExec *exec)
{
    return !exec->write_busy;
}

void vms_exec_send_eof(VmsExec *exec)
{
    /* LOGOUT ends the spawned LOGINOUT/DCL session cleanly, closing the
     * output mailbox - our EOF signal, same as vms_pty_is_eof(). Queued
     * rather than dropped if a write is already in flight (vms_exec_write_
     * ast() above sends it once that completes), since there's no caller
     * around to retry this one. */
    static const char logout_cmd[] = "LOGOUT";
    if (exec->eof_pending) return;
    if (!exec->write_busy) {
        vms_exec_write_running(exec, logout_cmd, sizeof(logout_cmd) - 1);
    } else {
        memcpy(exec->eof_cmd, logout_cmd, sizeof(logout_cmd) - 1);
        exec->eof_cmd_len = sizeof(logout_cmd) - 1;
        exec->eof_pending = 1;
    }
}

int vms_exec_is_eof(VmsExec *exec)
{
    return exec->eof;
}

unsigned long vms_exec_pid(VmsExec *exec)
{
    return exec->pid;
}

void vms_exec_close(VmsExec *exec)
{
    if (!exec) return;
    SYS$DASSGN(exec->in_chan);
    SYS$DASSGN(exec->out_chan);
    if (exec->pipe_rd >= 0) close(exec->pipe_rd);
    if (exec->pipe_wr >= 0) close(exec->pipe_wr);
    m_free(exec);
}

#endif /* __VMS */
