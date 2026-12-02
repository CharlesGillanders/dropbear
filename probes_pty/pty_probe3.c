/* pty_probe3.c - extends pty_probe2.c (PORTING.md section 15) with the
 * self-pipe/loopback-socket trick: the memo's planned way for a single
 * select() loop (watching the TCP socket, as any portable Dropbear-style
 * server does) to also notice pty-side PTD$ ASTs firing, since ASTs don't
 * make a channel "readable" the way select() expects.
 *
 * Mechanism: a pair of connected loopback TCP sockets created within this
 * same process (bind+listen+connect+accept to itself - DEC C's RTL has no
 * socketpair()/AF_UNIX on VMS). read_ast(), instead of pty_probe2.c's
 * SYS$HIBER/SYS$WAKE signalling, writes one byte to the pipe's write end.
 * main()'s select() call blocks on the pipe's read end; if the self-pipe
 * trick works, it should return promptly every time the pty AST fires
 * (confirmed by timing it), not only after some long/default wait.
 *
 * Same ground rule as pty_probe2.c: never types, reads or sets a VMS
 * password. Sends only the username ("SYSTEM") and stops the instant
 * Password: appears.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <types.h>
#include <socket.h>
#include <in.h>
#include <time.h>
#include <descrip.h>
#include <ssdef.h>
#include <prcdef.h>

#define MY_DVI_DEVNAM 32

int PTD$CREATE(unsigned short *chan, unsigned long acmode, void *charbuff,
               unsigned short bufflen, void *astadr, unsigned long astprm,
               unsigned long ast_acmode, void *inadr);
int PTD$READ(unsigned long efn, unsigned short chan, void *astadr,
             unsigned long astprm, void *readbuf, unsigned short readbuf_len);
int PTD$WRITE(unsigned short chan, void *astadr, unsigned long astprm,
              void *wrtbuf, unsigned short wrtbuf_len, void *echobuf,
              unsigned short echobuf_len);
int PTD$DELETE(unsigned short chan);
int SYS$GETDVIW(unsigned long efn, unsigned short chan, void *devnam,
                void *itmlst, void *iosb, void *astadr, unsigned long astprm,
                void *nullarg);
int SYS$CREPRC(unsigned long *pidadr, void *image, void *input, void *output,
               void *error, void *prvadr, void *quota, void *procname,
               unsigned long uic, long prio, void *itmlst, unsigned long flags);

struct getdvi_item { unsigned short buflen, itmcod; void *bufaddr; unsigned short *retlenaddr; };
struct iosb { short status; short count; long dev_depend; };

#define PAGE_SIZE 512
#define IOBUF_PAGES 4
static char io_region_raw[(IOBUF_PAGES + 1) * PAGE_SIZE];
static char *readbuf;
static char *writebuf;

static unsigned short ft_chan;
static int username_sent = 0;
static int stopped = 0;
static int selfpipe_write_fd = -1;   /* the end the AST writes to */

static void read_ast(unsigned long astprm)
{
    struct iosb *io = (struct iosb *)readbuf;
    int datalen = io->count;
    char *data = readbuf + 4;
    int status;
    char signal_byte = 'X';

    (void)astprm;
    if (datalen < 0) datalen = 0;
    if (datalen > IOBUF_PAGES * PAGE_SIZE / 2 - 12) datalen = IOBUF_PAGES * PAGE_SIZE / 2 - 12;
    data[datalen] = '\0';
    printf("read_ast: iosb.status=%%X%04X count=%d data=[%s]\n",
           (unsigned)io->status, io->count, data);

    if (!(io->status & 1)) { stopped = 1; goto signal; }
    if (strstr(data, "Password")) {
        printf("read_ast: saw Password: prompt - stopping (ground rule)\n");
        stopped = 1;
        goto signal;
    }
    if (!username_sent && strstr(data, "Username")) {
        username_sent = 1;
        strcpy(writebuf, "SYSTEM\r");
        PTD$WRITE(ft_chan, 0, 0, writebuf, (unsigned short)strlen(writebuf), 0, 0);
        printf("read_ast: sent username\n");
    }
    status = PTD$READ(0, ft_chan, read_ast, (unsigned long)readbuf, readbuf,
                       (unsigned short)(IOBUF_PAGES * PAGE_SIZE / 2 - 4));
    if (!(status & 1)) { stopped = 1; }

signal:
    /* The self-pipe trick: wake a select() blocked elsewhere by making a
       socket it's watching become readable. write() on a connected TCP
       socket from AST context, one byte, should never block. */
    {
        int n = write(selfpipe_write_fd, &signal_byte, 1);
        printf("read_ast: wrote %d byte(s) to self-pipe\n", n);
    }
}

static int make_selfpipe(int *read_fd_out, int *write_fd_out)
{
    int listen_fd, write_fd, read_fd;
    struct sockaddr_in addr;
    unsigned int addrlen;

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) { perror("socket(listen)"); return -1; }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { perror("bind"); return -1; }
    addrlen = sizeof(addr);
    if (getsockname(listen_fd, (struct sockaddr *)&addr, &addrlen) < 0) { perror("getsockname"); return -1; }
    printf("make_selfpipe: listening on 127.0.0.1:%d\n", ntohs(addr.sin_port));
    if (listen(listen_fd, 1) < 0) { perror("listen"); return -1; }

    write_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (write_fd < 0) { perror("socket(write)"); return -1; }
    if (connect(write_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) { perror("connect"); return -1; }

    addrlen = sizeof(addr);
    read_fd = accept(listen_fd, (struct sockaddr *)&addr, &addrlen);
    if (read_fd < 0) { perror("accept"); return -1; }
    close(listen_fd);

    *read_fd_out = read_fd;
    *write_fd_out = write_fd;
    return 0;
}

int main(void)
{
    int status;
    unsigned long inadr[2];
    unsigned long base, aligned_start;
    char devnam[65];
    unsigned short devnam_len = 0;
    struct getdvi_item item_list[2];
    unsigned long pid;
    struct dsc$descriptor_s image_dsc, io_dsc, procnam_dsc;
    static char image_str[] = "SYS$SYSTEM:LOGINOUT.EXE";
    static char procnam_str[] = "VAXSSH03";
    int selfpipe_read_fd;
    int iterations;

    if (make_selfpipe(&selfpipe_read_fd, &selfpipe_write_fd) < 0) {
        printf("make_selfpipe failed\n");
        return 0x10000002;
    }
    printf("self-pipe: read_fd=%d write_fd=%d\n", selfpipe_read_fd, selfpipe_write_fd);

    base = (unsigned long)io_region_raw;
    aligned_start = (base + PAGE_SIZE - 1) & ~((unsigned long)PAGE_SIZE - 1);
    readbuf = (char *)aligned_start;
    writebuf = readbuf + IOBUF_PAGES * PAGE_SIZE / 2;
    inadr[0] = aligned_start;
    inadr[1] = aligned_start + IOBUF_PAGES * PAGE_SIZE - 1;

    status = PTD$CREATE(&ft_chan, 0, 0, 0, 0, 0, 0, inadr);
    printf("PTD$CREATE status=%%X%08lX ft_chan=%u\n", (unsigned long)status, ft_chan);
    if (!(status & 1)) return 0x10000002;

    memset(item_list, 0, sizeof(item_list));
    item_list[0].buflen = sizeof(devnam) - 1;
    item_list[0].itmcod = MY_DVI_DEVNAM;
    item_list[0].bufaddr = devnam;
    item_list[0].retlenaddr = &devnam_len;
    status = SYS$GETDVIW(0, ft_chan, 0, item_list, 0, 0, 0, 0);
    devnam[devnam_len < sizeof(devnam) - 1 ? devnam_len : sizeof(devnam) - 1] = '\0';
    printf("SYS$GETDVIW status=%%X%08lX devnam='%s'\n", (unsigned long)status, devnam);
    if (!(status & 1)) { PTD$DELETE(ft_chan); return 0x10000002; }

    image_dsc.dsc$w_length = (unsigned short)strlen(image_str);
    image_dsc.dsc$b_dtype = DSC$K_DTYPE_T; image_dsc.dsc$b_class = DSC$K_CLASS_S;
    image_dsc.dsc$a_pointer = image_str;
    io_dsc.dsc$w_length = (unsigned short)strlen(devnam);
    io_dsc.dsc$b_dtype = DSC$K_DTYPE_T; io_dsc.dsc$b_class = DSC$K_CLASS_S;
    io_dsc.dsc$a_pointer = devnam;
    procnam_dsc.dsc$w_length = (unsigned short)strlen(procnam_str);
    procnam_dsc.dsc$b_dtype = DSC$K_DTYPE_T; procnam_dsc.dsc$b_class = DSC$K_CLASS_S;
    procnam_dsc.dsc$a_pointer = procnam_str;

    status = SYS$CREPRC(&pid, &image_dsc, &io_dsc, &io_dsc, 0, 0, 0,
                         &procnam_dsc, 0, 0, 0, PRC$M_DETACH | PRC$M_INTER);
    printf("SYS$CREPRC status=%%X%08lX pid=%%X%08lX\n", (unsigned long)status, pid);
    if (!(status & 1)) { PTD$DELETE(ft_chan); return 0x10000002; }

    status = PTD$READ(0, ft_chan, read_ast, (unsigned long)readbuf, readbuf,
                       (unsigned short)(IOBUF_PAGES * PAGE_SIZE / 2 - 4));
    printf("PTD$READ (first, async) queue status=%%X%08lX\n", (unsigned long)status);
    if (!(status & 1)) { PTD$DELETE(ft_chan); return 0x10000002; }

    /* The real test: block in select() on the self-pipe only (standing in
       for "the TCP socket, in the real design"), and confirm it wakes up
       promptly - timed - every time the pty AST fires, not just once and
       not only after some long wait. */
    iterations = 0;
    while (!stopped) {
        fd_set rfds;
        struct timeval tv;
        time_t t0, t1;
        int n;

        FD_ZERO(&rfds);
        FD_SET(selfpipe_read_fd, &rfds);
        tv.tv_sec = 15; tv.tv_usec = 0;   /* generous: a working self-pipe should return in well under 1s */

        t0 = time(0);
        n = select(selfpipe_read_fd + 1, &rfds, 0, 0, &tv);
        t1 = time(0);
        iterations++;
        printf("select() #%d returned %d after %ld s (readfds set=%d)\n",
               iterations, n, (long)(t1 - t0), FD_ISSET(selfpipe_read_fd, &rfds) ? 1 : 0);

        if (n > 0 && FD_ISSET(selfpipe_read_fd, &rfds)) {
            char drain[64];
            int r = read(selfpipe_read_fd, drain, sizeof(drain));
            printf("  drained %d byte(s) from self-pipe\n", r);
        } else if (n == 0) {
            printf("  select() TIMED OUT - self-pipe wakeup did not happen\n");
            break;
        }
    }

    PTD$DELETE(ft_chan);
    printf("RESULT: %d select() wakeups observed; stopped=%d\n", iterations, stopped);
    return 1;
}
