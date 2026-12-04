/* pty_probe5.c - PORTING.md section 34. pty_probe4.c (trickled, one
 * character per PTD$WRITE) reached Password: in 6 seconds flat, no stall -
 * refuting the section 33 "environment/SIMH" theory. This narrows down
 * *which* difference between that probe and vms_pty_write() actually
 * matters: pty_probe4.c's PTD$WRITE used astadr=0 (no completion AST) and
 * no echo buffer; vms_pty_write() always supplies both. This probe adds
 * exactly those two things, otherwise identical to pty_probe4.c, to isolate
 * whether supplying a completion AST and/or echo buffer on every PTD$WRITE
 * is itself what breaks the read-wake.
 *
 * Same ground rule as every probe in this directory: never types, reads or
 * sets a VMS password. Sends only the username ("SYSTEM") and stops the
 * instant Password: appears.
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
#define PAGES_PER_REGION 2
#define IOBUF_PAGES (PAGES_PER_REGION * 3)
static char io_region_raw[(IOBUF_PAGES + 1) * PAGE_SIZE];
static char *readbuf;
static char *writebuf;
static char *echobuf;

static unsigned short ft_chan;
static int stopped = 0;
static int selfpipe_write_fd = -1;

/* Trickled-send state, driven from main()'s loop, not from read_ast() -
   mainline can introduce real delays between characters; an AST can't. */
static const char username[] = "SYSTEM\r";
static int send_index = -1;   /* -1 = not sending yet (haven't seen Username:) */
static time_t next_send_at = 0;

static void write_ast(unsigned long astprm)
{
    struct iosb *eio = (struct iosb *)echobuf;
    (void)astprm;
    printf("[t=%ld] write_ast: eio.status=%%X%04X echolen=%d\n",
           (long)time(0), (unsigned)eio->status, eio->count);
}

static void read_ast(unsigned long astprm)
{
    struct iosb *io = (struct iosb *)readbuf;
    int datalen = io->count;
    char *data = readbuf + 4;
    int status;
    char signal_byte = 'X';

    (void)astprm;
    if (datalen < 0) datalen = 0;
    if (datalen > PAGES_PER_REGION * PAGE_SIZE - 12) datalen = PAGES_PER_REGION * PAGE_SIZE - 12;
    data[datalen] = '\0';
    printf("[t=%ld] read_ast: iosb.status=%%X%04X count=%d data=[%s]\n",
           (long)time(0), (unsigned)io->status, io->count, data);

    if (!(io->status & 1)) { stopped = 1; goto signal; }
    if (strstr(data, "Password")) {
        printf("read_ast: saw Password: prompt - stopping (ground rule)\n");
        stopped = 1;
        goto signal;
    }
    if (send_index < 0 && strstr(data, "Username")) {
        printf("[t=%ld] read_ast: saw Username: - starting trickled send\n", (long)time(0));
        send_index = 0;
        next_send_at = time(0);   /* send first character on the next mainline tick */
    }
    status = PTD$READ(0, ft_chan, read_ast, (unsigned long)readbuf, readbuf,
                       (unsigned short)(PAGES_PER_REGION * PAGE_SIZE - 4));
    if (!(status & 1)) { stopped = 1; }

signal:
    {
        int n = write(selfpipe_write_fd, &signal_byte, 1);
        (void)n;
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
    static char procnam_str[] = "VAXSSH05";
    int selfpipe_read_fd;
    time_t start_time;

    if (make_selfpipe(&selfpipe_read_fd, &selfpipe_write_fd) < 0) {
        printf("make_selfpipe failed\n");
        return 0x10000002;
    }

    base = (unsigned long)io_region_raw;
    aligned_start = (base + PAGE_SIZE - 1) & ~((unsigned long)PAGE_SIZE - 1);
    readbuf = (char *)aligned_start;
    writebuf = readbuf + PAGES_PER_REGION * PAGE_SIZE;
    echobuf = writebuf + PAGES_PER_REGION * PAGE_SIZE;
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
                       (unsigned short)(PAGES_PER_REGION * PAGE_SIZE - 4));
    printf("PTD$READ (first, async) queue status=%%X%08lX\n", (unsigned long)status);
    if (!(status & 1)) { PTD$DELETE(ft_chan); return 0x10000002; }

    start_time = time(0);
    while (!stopped) {
        fd_set rfds;
        struct timeval tv;
        int n;

        /* Short mainline tick so trickled sends stay reasonably paced
           without needing a real timer AST - fine for this one-shot test. */
        FD_ZERO(&rfds);
        FD_SET(selfpipe_read_fd, &rfds);
        tv.tv_sec = 0; tv.tv_usec = 300000;   /* ~0.3s tick, one character per tick */

        n = select(selfpipe_read_fd + 1, &rfds, 0, 0, &tv);

        if (n > 0 && FD_ISSET(selfpipe_read_fd, &rfds)) {
            char drain[64];
            int r = read(selfpipe_read_fd, drain, sizeof(drain));
            (void)r;
        }

        if (send_index >= 0 && (size_t)send_index < sizeof(username) - 1
            && time(0) >= next_send_at) {
            writebuf[4] = username[send_index];
            status = PTD$WRITE(ft_chan, write_ast, 0, writebuf, 1,
                                echobuf, (unsigned short)(PAGES_PER_REGION * PAGE_SIZE - 4));
            printf("[t=%ld] sent char '%c' (index %d), PTD$WRITE status=%%X%08lX\n",
                   (long)time(0),
                   username[send_index] == '\r' ? '!' : username[send_index],
                   send_index, (unsigned long)status);
            send_index++;
            next_send_at = time(0) + 1;   /* at least 1s before the next char */
        }

        /* Safety net: this is a one-shot test, not a server - give up after
           a generous margin past the 20s figure we're testing for. */
        if (time(0) - start_time > 40) {
            printf("[t=%ld] giving up after 40s\n", (long)time(0));
            stopped = 1;
        }
    }

    PTD$DELETE(ft_chan);
    printf("RESULT: stopped=%d total elapsed=%ld s\n", stopped, (long)(time(0) - start_time));
    return 1;
}
