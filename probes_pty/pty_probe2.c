/* pty_probe2.c - extends pty_probe.c (PORTING.md section 14) from a single
 * synchronous PTD$READW into the real AST-driven design: PTD$READ queues an
 * asynchronous read; its completion AST inspects the data, chains another
 * PTD$READ to keep consuming LOGINOUT's output, and (once "Username:" is
 * seen) queues an async PTD$WRITE to answer it - all untested in
 * pty_probe.c, which only proved PTD$CREATE/GETDVIW/CREPRC/a single
 * blocking read.
 *
 * Ground rule: this project never types, reads or sets VMS passwords
 * (CLAUDE.md). This probe sends only the USERNAME ("SYSTEM", not a secret)
 * and stops the instant "Password:" appears - exactly where vaxctl itself
 * always stops - never attempting to go further. SYS$HIBER/SYS$WAKE
 * (the same pattern used in SYS$COMMON:[SYSHLP.EXAMPLES]LOGGER.C, read for
 * technique only - see PORTING.md section 13) lets main() sleep between
 * AST deliveries rather than busy-poll.
 */
#include <stdio.h>
#include <string.h>
#include <descrip.h>
#include <ssdef.h>
#include <prcdef.h>

#define MY_DVI_DEVNAM 32   /* DVI$_DEVNAM, confirmed from SYS$STARLET_C.TLB(DVIDEF) */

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
int SYS$HIBER(void);
int SYS$WAKE(void *pidadr, void *procname);

struct getdvi_item { unsigned short buflen, itmcod; void *bufaddr; unsigned short *retlenaddr; };
struct iosb { short status; short count; long dev_depend; };

#define PAGE_SIZE 512
#define IOBUF_PAGES 4
static char io_region_raw[(IOBUF_PAGES + 1) * PAGE_SIZE];
static char *readbuf;     /* inside the registered inadr range (see pty_probe.c's
                              ACCVIO finding: buffers for PTD$READ/WRITE must point
                              there, never a separate stack/global-outside buffer) */
static char *writebuf;    /* also inside the range, a second slice of it */

static unsigned short ft_chan;
static int username_sent = 0;
static int stopped = 0;

static void read_ast(unsigned long astprm)
{
    struct iosb *io = (struct iosb *)readbuf;
    int datalen = io->count;
    char *data = readbuf + 4;
    int status;

    if (datalen < 0) datalen = 0;
    if (datalen > IOBUF_PAGES * PAGE_SIZE / 2 - 12) datalen = IOBUF_PAGES * PAGE_SIZE / 2 - 12;
    data[datalen] = '\0';
    printf("read_ast: iosb.status=%%X%04X count=%d data=[%s]\n",
           (unsigned)io->status, io->count, data);

    if (!(io->status & 1)) {
        printf("read_ast: read failed, stopping\n");
        stopped = 1;
        SYS$WAKE(0, 0);
        return;
    }

    if (strstr(data, "Password")) {
        /* The boundary this project never crosses. Stop here, cleanly. */
        printf("read_ast: saw Password: prompt - stopping here (ground rule: "
               "never type/read/set VMS passwords)\n");
        stopped = 1;
        SYS$WAKE(0, 0);
        return;
    }

    if (!username_sent && strstr(data, "Username")) {
        username_sent = 1;
        strcpy(writebuf, "SYSTEM\r");
        printf("read_ast: saw Username: prompt - sending username via PTD$WRITE\n");
        status = PTD$WRITE(ft_chan, 0, 0, writebuf, (unsigned short)strlen(writebuf), 0, 0);
        printf("read_ast: PTD$WRITE queue status=%%X%08lX\n", (unsigned long)status);
    }

    /* Chain the next read so we keep consuming output (one PTD$READ call
       returns one chunk, same as pty_probe.c found with PTD$READW). */
    (void)astprm;
    status = PTD$READ(0, ft_chan, read_ast, (unsigned long)readbuf, readbuf,
                       (unsigned short)(IOBUF_PAGES * PAGE_SIZE / 2 - 4));
    if (!(status & 1)) {
        printf("read_ast: re-queue PTD$READ failed status=%%X%08lX, stopping\n",
               (unsigned long)status);
        stopped = 1;
        SYS$WAKE(0, 0);
    }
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
    static char procnam_str[] = "VAXSSH02";

    base = (unsigned long)io_region_raw;
    aligned_start = (base + PAGE_SIZE - 1) & ~((unsigned long)PAGE_SIZE - 1);
    readbuf = (char *)aligned_start;
    writebuf = readbuf + IOBUF_PAGES * PAGE_SIZE / 2;
    inadr[0] = aligned_start;
    inadr[1] = aligned_start + IOBUF_PAGES * PAGE_SIZE - 1;
    printf("io region: aligned=[%lx,%lx] readbuf=%lx writebuf=%lx\n",
           inadr[0], inadr[1], (unsigned long)readbuf, (unsigned long)writebuf);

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

    while (!stopped) {
        SYS$HIBER();
    }

    PTD$DELETE(ft_chan);
    printf("RESULT: stopped cleanly at/after the Password: boundary, as intended\n");
    return 1;
}
