/* vms_cli_stdio.c - implementation of vms_cli_stdio.h.
 *
 * Structurally a smaller sibling of vms_exec.c: same AST-filled ring
 * buffer / single-in-flight-write / loopback-socket-self-pipe shape, but
 * assigning channels to SYS$INPUT/SYS$OUTPUT (SYS$ASSIGN) instead of
 * creating mailboxes (SYS$CREMBX), and with no process to spawn and no
 * persona switch. See PORTING.md section 73.
 */
#include "includes.h"
#include "dbutil.h"
#include "dbmalloc.h"
#include "vms_cli_stdio.h"

#ifdef __VMS

#include <types.h>
#include <socket.h>
#include <in.h>
#include <descrip.h>
#include <ssdef.h>
#include <unistd.h>
#include <string.h>
#include <errno.h>

#define IO_READVBLK 49     /* IO$_READVBLK */
#define IO_WRITEVBLK 48    /* IO$_WRITEVBLK */

#define STAGE_LEN 4096
#define RING_SIZE 16384

struct iosb { short status; short count; long dev_depend; };

int SYS$ASSIGN(void *devnam_dsc, unsigned short *chan, unsigned long acmode,
               void *mbxnam_dsc, unsigned long flags);
int SYS$QIO(unsigned long efn, unsigned short chan, unsigned long func,
            void *iosb, void *astadr, unsigned long astprm,
            void *p1, unsigned long p2, unsigned long p3, unsigned long p4,
            unsigned long p5, unsigned long p6);
int SYS$DASSGN(unsigned short chan);
int SYS$SETAST(unsigned long enbflg);

struct VmsCliStdio {
    unsigned short in_chan;   /* SYS$INPUT - we read from this */
    unsigned short out_chan;  /* SYS$OUTPUT - we write to this */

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
};

static void vms_cli_stdio_write_ast(unsigned long astprm);

static void signal_pipe(VmsCliStdio *stdio)
{
    char b = 'X';
    write(stdio->pipe_wr, &b, 1);
}

/* Same loopback-TCP-socket-pair self-pipe trick as vms_pty.c/vms_exec.c
 * (no socketpair()/AF_UNIX on this VMS DEC C) - duplicated again rather
 * than shared, matching vms_exec.c's own precedent for why. */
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

static void vms_cli_stdio_read_ast(unsigned long astprm);

static void queue_read(VmsCliStdio *stdio)
{
    int status;
    status = SYS$QIO(0, stdio->in_chan, IO_READVBLK, &stdio->read_iosb,
                          vms_cli_stdio_read_ast, (unsigned long)stdio,
                          stdio->read_buf, STAGE_LEN, 0, 0, 0, 0);
    if (!(status & 1)) {
        stdio->eof = 1;
        signal_pipe(stdio);
    } else {
        stdio->read_paused = 0;
    }
}

/* Mirrors vms_exec_read_ast(), minus the mailbox message-boundary '\n'
 * reinsertion - a terminal device's IO$_READVBLK returns the line's own
 * CR/LF as real data bytes, not a record boundary the way a mailbox
 * message does, so there's nothing to put back here. Not yet confirmed
 * against a real interactive keystroke stream on this VAX (first cut
 * targets the non-pty "-T host command" case, where the client never
 * actually needs to forward local input) - see PORTING.md section 73. */
static void vms_cli_stdio_read_ast(unsigned long astprm)
{
    VmsCliStdio *stdio = (VmsCliStdio *)astprm;
    int datalen, i;

    if (!(stdio->read_iosb.status & 1)) {
        stdio->eof = 1;
        signal_pipe(stdio);
        return;
    }

    datalen = stdio->read_iosb.count;
    if (datalen < 0) datalen = 0;
    if (datalen > STAGE_LEN) datalen = STAGE_LEN;

    for (i = 0; i < datalen && stdio->ring_count < RING_SIZE; i++) {
        stdio->ring[stdio->ring_tail] = stdio->read_buf[i];
        stdio->ring_tail = (stdio->ring_tail + 1) % RING_SIZE;
        stdio->ring_count++;
    }
    if (i < datalen) {
        dropbear_log(LOG_WARNING, "vms_cli_stdio: ring buffer overflow, dropped %d byte(s)",
                     datalen - i);
    }

    signal_pipe(stdio);

    if (RING_SIZE - stdio->ring_count >= STAGE_LEN) {
        queue_read(stdio);
    } else {
        stdio->read_paused = 1;
    }
}

static void vms_cli_stdio_write_ast(unsigned long astprm)
{
    VmsCliStdio *stdio = (VmsCliStdio *)astprm;
    stdio->write_busy = 0;
    signal_pipe(stdio);
}

int vms_cli_stdio_start(VmsCliStdio **stdio_out)
{
    unsigned short in_chan = 0, out_chan = 0;
    int status;
    struct dsc$descriptor_s indev_dsc, outdev_dsc;
    static char in_name[] = "SYS$INPUT";
    static char out_name[] = "SYS$OUTPUT";
    VmsCliStdio *stdio;

    *stdio_out = NULL;

    indev_dsc.dsc$w_length = (unsigned short)(sizeof(in_name) - 1);
    indev_dsc.dsc$b_dtype = DSC$K_DTYPE_T; indev_dsc.dsc$b_class = DSC$K_CLASS_S;
    indev_dsc.dsc$a_pointer = in_name;

    outdev_dsc.dsc$w_length = (unsigned short)(sizeof(out_name) - 1);
    outdev_dsc.dsc$b_dtype = DSC$K_DTYPE_T; outdev_dsc.dsc$b_class = DSC$K_CLASS_S;
    outdev_dsc.dsc$a_pointer = out_name;

    status = SYS$ASSIGN(&indev_dsc, &in_chan, 0, 0, 0);
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_cli_stdio_start: SYS$ASSIGN(SYS$INPUT) failed, status=%%X%08lX",
                     (unsigned long)status);
        return -1;
    }
    status = SYS$ASSIGN(&outdev_dsc, &out_chan, 0, 0, 0);
    if (!(status & 1)) {
        dropbear_log(LOG_WARNING, "vms_cli_stdio_start: SYS$ASSIGN(SYS$OUTPUT) failed, status=%%X%08lX",
                     (unsigned long)status);
        SYS$DASSGN(in_chan);
        return -1;
    }

    stdio = (VmsCliStdio *)m_malloc(sizeof(*stdio));
    memset(stdio, 0, sizeof(*stdio));
    stdio->in_chan = in_chan;
    stdio->out_chan = out_chan;
    /* Hand the SYS$INPUT channel to vms_cli_tty.c's real $QIO SETMODE/
     * SENSEMODE-based tcgetattr()/tcsetattr() (PORTING.md section 74) -
     * cli_tty_setup()'s raw-mode dance needs a real channel to act on. */
    vms_cli_tty_set_chan(in_chan);

    if (make_selfpipe(&stdio->pipe_rd, &stdio->pipe_wr) < 0) {
        dropbear_log(LOG_WARNING, "vms_cli_stdio_start: make_selfpipe failed");
        SYS$DASSGN(in_chan);
        SYS$DASSGN(out_chan);
        m_free(stdio);
        return -1;
    }

    queue_read(stdio);

    *stdio_out = stdio;
    return stdio->pipe_rd;
}

int vms_cli_stdio_read(VmsCliStdio *stdio, void *buf, unsigned len)
{
    unsigned char *out = (unsigned char *)buf;
    unsigned n = 0;
    char drain[64];

    /* Drain the self-pipe - without this, select() reports it readable
     * forever after the first unread signal_pipe() byte (vms_exec.c's
     * vms_exec_read() has the same step, for the same reason). */
    while (read(stdio->pipe_rd, drain, sizeof(drain)) == sizeof(drain)) { }

    SYS$SETAST(0);
    if (stdio->ring_count == 0) {
        SYS$SETAST(1);
        if (stdio->eof) return 0;
        errno = EAGAIN;
        return -1;
    }
    while (n < len && stdio->ring_count > 0) {
        out[n++] = stdio->ring[stdio->ring_head];
        stdio->ring_head = (stdio->ring_head + 1) % RING_SIZE;
        stdio->ring_count--;
    }
    SYS$SETAST(1);

    if (stdio->read_paused && RING_SIZE - stdio->ring_count >= STAGE_LEN) {
        queue_read(stdio);
    }

    return (int)n;
}

int vms_cli_stdio_write(VmsCliStdio *stdio, const void *buf, unsigned len)
{
    int status;
    unsigned n;

    if (stdio->write_busy) { errno = EAGAIN; return -1; }

    n = len < STAGE_LEN ? len : STAGE_LEN;
    if (n == 0) return 0;

    memcpy(stdio->write_buf, buf, n);

    stdio->write_busy = 1;
    status = SYS$QIO(0, stdio->out_chan, IO_WRITEVBLK, &stdio->write_iosb,
                      vms_cli_stdio_write_ast, (unsigned long)stdio,
                      stdio->write_buf, n, 0, 0, 0, 0);
    if (!(status & 1)) {
        stdio->write_busy = 0;
        dropbear_log(LOG_WARNING, "vms_cli_stdio: SYS$QIO(WRITEVBLK) failed, status=%%X%08lX",
                     (unsigned long)status);
        errno = EIO;
        return -1;
    }
    return (int)n;
}

int vms_cli_stdio_write_ready(VmsCliStdio *stdio)
{
    return !stdio->write_busy;
}

void vms_cli_stdio_close(VmsCliStdio *stdio)
{
    if (!stdio) return;
    SYS$DASSGN(stdio->in_chan);
    SYS$DASSGN(stdio->out_chan);
    if (stdio->pipe_rd >= 0) close(stdio->pipe_rd);
    if (stdio->pipe_wr >= 0) close(stdio->pipe_wr);
    m_free(stdio);
}

#endif /* __VMS */
