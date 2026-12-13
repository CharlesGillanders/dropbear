/* pty_probe27.c - follow-up to pty_probe24.c/pty_probe26.c (PORTING.md
 * section 60): those probes proved SYS$CREPRC(LOGINOUT.EXE, PRC$M_DETACH|
 * PRC$M_NOUAF) skips the VMS password dialog and gives the correct real
 * UIC, PROVIDED this process has already called SYS$PERSONA_ASSUME to
 * switch its own identity first. Wiring that into vms_pty.c and testing it
 * against the REAL dropbear listener (not a standalone probe run directly
 * from an interactive DCL session) found a new, real problem:
 * SYS$PERSONA_ASSUME failed with SS$_NOCHJIB ("more than one process in
 * job; JIB not changed") - because the real listener process is a SPAWNed
 * subprocess (DROPBEAR_STARTUP.COM's SPAWN/NOWAIT), sharing its job with
 * the interactive login that spawned it, whereas every persona probe so
 * far (20-26) was run directly via RUN from a single-process interactive
 * job, which never hit this restriction. SYS$PERSONA_ASSUME changes a
 * JOB-wide identity (the JIB), so VMS correctly refuses to do it silently
 * in a job with more than one process.
 *
 * This probe tests a different, persona-free mechanism: SYS$GETUAI the
 * target username's real UIC directly from SYSUAF (item code UAI$_UIC,
 * confirmed this session via SYS$STARLET_C.TLB(UAIDEF) extraction - not
 * guessed), then pass that UIC value directly as SYS$CREPRC's own `uic`
 * argument (instead of 0/inherit), still with PRC$M_DETACH|PRC$M_NOUAF,
 * with NO persona call anywhere - sidestepping the JIB restriction
 * entirely, since nothing about this process's own identity is touched.
 *
 * No ILEDEF module exists in this VAX's SYS$STARLET_C.TLB (checked this
 * session) - the item-list-3 struct is built by hand, same word/word/long/
 * long shape as this project's own existing getdvi_item struct (vms_pty.c)
 * already uses for SYS$GETDVIW's item lists.
 *
 * Username is the literal "TESTSSH" (a disposable test account name, not
 * sensitive) - this probe needs NO password at all. No kernel-mode code
 * anywhere in this file.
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
#define DVI$_DEVCLASS 4
#define DVI$_DEVTYPE 6
#define DVI$_DEVDEPEND 10
#define DVI$_DEVDEPEND2 28
#define WRITE_PAD_LEN 4
#define JPI$_UIC 772
#define JPI$_USERNAME 514

#ifndef PRC$M_NOUAF
#define PRC$M_NOUAF 0x40
#endif

/* Confirmed this session: SYS$STARLET_C.TLB(UAIDEF), real value 6. */
#define UAI$_UIC 6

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
int LIB$GETJPI(unsigned long *item_code, unsigned long *pidadr, void *prcnam,
               unsigned long *resultant_value, void *resultant_string,
               unsigned short *resultant_length);
int SYS$GETUAI(unsigned long efn, long *contxt, void *usrnam_dsc,
               void *itmlst, void *iosb, void *astadr, unsigned long astprm);

struct getdvi_item { unsigned short buflen, itmcod; void *bufaddr; unsigned short *retlenaddr; };
struct iosb { short status; short count; long dev_depend; };

struct tt_chars_s {
    unsigned char tt_class, tt_type;
    short tt_page_width;
    unsigned char tt_characteristics[3];
    unsigned char tt_length;
    int tt_extended;
};

#define PAGE_SIZE 512
#define IOBUF_PAGES 4
static char io_region_raw[(IOBUF_PAGES + 1) * PAGE_SIZE];
static char *readbuf;
static char *writebuf;

static unsigned short ft_chan;
static int stopped = 0;
static int selfpipe_write_fd = -1;
static unsigned long g_pid = 0;
static int stage = 0;

static void padded_write(const char *data, int len)
{
    memset(writebuf, 'X', WRITE_PAD_LEN);
    memcpy(writebuf + WRITE_PAD_LEN, data, len);
    PTD$WRITE(ft_chan, 0, 0, writebuf, (unsigned short)(WRITE_PAD_LEN + len), 0, 0);
}

static int byte_contains(const char *buf, int len, const char *needle)
{
    int nlen = (int)strlen(needle);
    int i, j;
    if (nlen == 0 || nlen > len) return 0;
    for (i = 0; i + nlen <= len; i++) {
        for (j = 0; j < nlen; j++) {
            char a = buf[i + j], b = needle[j];
            if (a >= 'a' && a <= 'z') a -= 32;
            if (b >= 'a' && b <= 'z') b -= 32;
            if (a != b) break;
        }
        if (j == nlen) return 1;
    }
    return 0;
}

static void check_child_identity(void)
{
    unsigned long item_uic = JPI$_UIC;
    unsigned long item_user = JPI$_USERNAME;
    unsigned long pidarg;
    unsigned long uic_value = 0;
    char namebuf[16];
    unsigned short namelen = 0;
    struct dsc$descriptor_s name_dsc;
    int status_uic, status_user;

    memset(namebuf, 0, sizeof(namebuf));
    name_dsc.dsc$w_length = 12;
    name_dsc.dsc$b_dtype = DSC$K_DTYPE_T;
    name_dsc.dsc$b_class = DSC$K_CLASS_S;
    name_dsc.dsc$a_pointer = namebuf;

    pidarg = g_pid;
    status_uic = LIB$GETJPI(&item_uic, &pidarg, 0, &uic_value, 0, 0);
    pidarg = g_pid;
    status_user = LIB$GETJPI(&item_user, &pidarg, 0, 0, &name_dsc, &namelen);
    namebuf[namelen < sizeof(namebuf) - 1 ? namelen : sizeof(namebuf) - 1] = '\0';

    printf("[t=%ld] *** IDENTITY CHECK: child pid=%%X%08lX uic_status=%%X%08lX uic=%%X%08lX user_status=%%X%08lX username=[%s] ***\n",
           (long)time(0), g_pid, (unsigned long)status_uic, uic_value,
           (unsigned long)status_user, namebuf);
}

static void read_ast(unsigned long astprm)
{
    struct iosb *io = (struct iosb *)readbuf;
    int datalen = io->count;
    char *data = readbuf + 4;
    int status;
    char signal_byte = 'X';
    char saved;

    (void)astprm;
    if (datalen < 0) datalen = 0;
    if (datalen > IOBUF_PAGES * PAGE_SIZE / 2 - 12) datalen = IOBUF_PAGES * PAGE_SIZE / 2 - 12;
    saved = data[datalen];
    data[datalen] = '\0';
    printf("[t=%ld] read_ast: iosb.status=%%X%04X count=%d data=[%s]\n",
           (long)time(0), (unsigned)io->status, io->count, data);
    data[datalen] = saved;

    if (!(io->status & 1)) { stopped = 1; goto signal; }

    if (byte_contains(data, datalen, "Username:")) {
        printf("[t=%ld] *** HYPOTHESIS REFUTED: LOGINOUT still prompted for Username: ***\n", (long)time(0));
        stopped = 1;
        goto requeue;
    }
    if (stage == 0 && byte_contains(data, datalen, "$ ")) {
        printf("[t=%ld] *** REAL \"$ \" PROMPT FOUND with NO password prompt - checking identity ***\n", (long)time(0));
        check_child_identity();
        padded_write("SHOW TIME\r", 10);
        stage = 1;
    } else if (stage == 1 && byte_contains(data, datalen, "SHOW TIME")) {
        stage = 2;
    } else if (stage == 2 && (byte_contains(data, datalen, "-DEC-") ||
                               byte_contains(data, datalen, "-JAN-") ||
                               byte_contains(data, datalen, ":"))) {
        printf("[t=%ld] *** REAL DCL OUTPUT RECEIVED ***\n", (long)time(0));
        padded_write("LOGOUT\r", 7);
        stage = 3;
    } else if (stage == 3 && byte_contains(data, datalen, "logged out")) {
        printf("[t=%ld] *** LOGOUT confirmed ***\n", (long)time(0));
        stopped = 1;
        goto requeue;
    }

requeue:
    status = PTD$READ(0, ft_chan, read_ast, (unsigned long)readbuf, readbuf,
                       (unsigned short)(IOBUF_PAGES * PAGE_SIZE / 2 - 4));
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

int main(int argc, char **argv)
{
    int status;
    unsigned long inadr[2];
    unsigned long base, aligned_start;
    char devnam[65];
    unsigned short devnam_len = 0;
    struct getdvi_item item_list[2];
    unsigned long pid;
    struct dsc$descriptor_s image_dsc, io_dsc, procnam_dsc, username_dsc;
    static char image_str[] = "SYS$SYSTEM:LOGINOUT.EXE";
    static char procnam_str[] = "VAXSSH27";
    static char username_str[] = "TESTSSH";
    int selfpipe_read_fd;
    time_t start_time;
    long contxt = -1;
    unsigned long real_uic = 0;
    unsigned short uic_retlen = 0;
    struct getdvi_item uai_item[2]; /* [1] stays all-zero: the terminator
                                        entry the item list format needs -
                                        a single non-array struct here left
                                        GETUAI reading garbage past it,
                                        confirmed via SS$_BADPARAM despite
                                        the real item still being filled in
                                        correctly first. */
    (void)argc; (void)argv;

    if (make_selfpipe(&selfpipe_read_fd, &selfpipe_write_fd) < 0) {
        printf("make_selfpipe failed\n");
        return 0x10000002;
    }

    username_dsc.dsc$w_length = (unsigned short)strlen(username_str);
    username_dsc.dsc$b_dtype = DSC$K_DTYPE_T; username_dsc.dsc$b_class = DSC$K_CLASS_S;
    username_dsc.dsc$a_pointer = username_str;

    memset(uai_item, 0, sizeof(uai_item));
    uai_item[0].buflen = sizeof(real_uic);
    uai_item[0].itmcod = UAI$_UIC;
    uai_item[0].bufaddr = &real_uic;
    uai_item[0].retlenaddr = &uic_retlen;

    status = SYS$GETUAI(0, &contxt, &username_dsc, uai_item, 0, 0, 0);
    printf("SYS$GETUAI(\"TESTSSH\", UAI$_UIC) status=%%X%08lX uic=%%X%08lX\n",
           (unsigned long)status, real_uic);
    if (!(status & 1)) {
        printf("*** SYS$GETUAI FAILED - stopping here. ***\n");
        return 0x10000002;
    }

    base = (unsigned long)io_region_raw;
    aligned_start = (base + PAGE_SIZE - 1) & ~((unsigned long)PAGE_SIZE - 1);
    readbuf = (char *)aligned_start;
    writebuf = readbuf + IOBUF_PAGES * PAGE_SIZE / 2;
    inadr[0] = aligned_start;
    inadr[1] = aligned_start + IOBUF_PAGES * PAGE_SIZE - 1;

    {
        static $DESCRIPTOR(tt_dsc, "FTA0:");
        struct tt_chars_s tt_chars;
        struct getdvi_item dvi_items[4];
        unsigned short tt_chan2 = 0;
        int assign_status;
        unsigned long raw_type = 0, raw_class = 0, raw_devdepend = 0;

        memset(&tt_chars, 0, sizeof(tt_chars));
        memset(dvi_items, 0, sizeof(dvi_items));
        dvi_items[0].buflen = 4; dvi_items[0].itmcod = DVI$_DEVTYPE;
        dvi_items[0].bufaddr = &raw_type;
        dvi_items[1].buflen = 4; dvi_items[1].itmcod = DVI$_DEVCLASS;
        dvi_items[1].bufaddr = &raw_class;
        dvi_items[2].buflen = 4; dvi_items[2].itmcod = DVI$_DEVDEPEND;
        dvi_items[2].bufaddr = &raw_devdepend;
        dvi_items[3].buflen = 4; dvi_items[3].itmcod = DVI$_DEVDEPEND2;
        dvi_items[3].bufaddr = &tt_chars.tt_extended;

        assign_status = SYS$ASSIGN(&tt_dsc, &tt_chan2, 0, 0, 0);
        printf("SYS$ASSIGN(TT:) status=%%X%08lX chan=%u\n", (unsigned long)assign_status, tt_chan2);
        if (assign_status & 1) {
            status = SYS$GETDVIW(0, tt_chan2, 0, dvi_items, 0, 0, 0, 0);
            SYS$DASSGN(tt_chan2);
        } else {
            status = assign_status;
        }
        tt_chars.tt_type = (unsigned char)raw_type;
        tt_chars.tt_class = (unsigned char)raw_class;
        memcpy(tt_chars.tt_characteristics, &raw_devdepend, 3);
        tt_chars.tt_page_width = 80;
        tt_chars.tt_length = 24;
        tt_chars.tt_extended = 0x00001004;

        status = PTD$CREATE(&ft_chan, 0, &tt_chars, sizeof(tt_chars), 0, 0, 0, inadr);
        printf("PTD$CREATE status=%%X%08lX ft_chan=%u\n", (unsigned long)status, ft_chan);
        if (!(status & 1)) return 0x10000002;
    }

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

    /* No persona call anywhere - the real UIC, looked up via SYS$GETUAI
       above, is passed directly as SYS$CREPRC's own uic argument. */
    status = SYS$CREPRC(&pid, &image_dsc, &io_dsc, &io_dsc, &io_dsc, 0, 0,
                         &procnam_dsc, real_uic, 0, 0,
                         PRC$M_DETACH | PRC$M_NOUAF);
    printf("SYS$CREPRC status=%%X%08lX pid=%%X%08lX\n", (unsigned long)status, pid);
    if (!(status & 1)) { PTD$DELETE(ft_chan); return 0x10000002; }
    g_pid = pid;

    status = PTD$READ(0, ft_chan, read_ast, (unsigned long)readbuf, readbuf,
                       (unsigned short)(IOBUF_PAGES * PAGE_SIZE / 2 - 4));
    printf("PTD$READ (first, async) queue status=%%X%08lX\n", (unsigned long)status);
    if (!(status & 1)) { PTD$DELETE(ft_chan); return 0x10000002; }

    start_time = time(0);
    while (!stopped) {
        fd_set rfds;
        struct timeval tv;
        int n;

        FD_ZERO(&rfds);
        FD_SET(selfpipe_read_fd, &rfds);
        tv.tv_sec = 1; tv.tv_usec = 0;

        n = select(selfpipe_read_fd + 1, &rfds, 0, 0, &tv);
        if (n > 0 && FD_ISSET(selfpipe_read_fd, &rfds)) {
            char drain[64];
            int r = read(selfpipe_read_fd, drain, sizeof(drain));
            (void)r;
        }

        if (time(0) - start_time > 30) {
            printf("[t=%ld] giving up after 30s\n", (long)time(0));
            stopped = 1;
        }
    }

    PTD$DELETE(ft_chan);
    printf("RESULT: stopped=%d stage=%d total elapsed=%ld s\n",
           stopped, stage, (long)(time(0) - start_time));
    return 1;
}
