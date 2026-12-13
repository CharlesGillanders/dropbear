/* pty_probe11.c - PORTING.md section 50/51. Follow-on to pty_probe10.c
 * (which force-enabled CMKRNL only, with the corrected 14-arg SYS$CREPRC
 * calling convention, and still got the explicit UIC ignored). Web
 * research found that IMPERSONATE was renamed from an older VAX-era
 * privilege called DETACH (VSI OpenVMS Wiki: "The IMPERSONATE privilege
 * was formerly called the DETACH privilege"), confirmed present in this
 * VAX's own PRVDEF.H as PRV$V_DETACH (bit 5, PRV$M_DETACH=32) - distinct
 * from the unrelated PRC$M_DETACH *process-creation flag* this project
 * already uses. Nothing in this project's testing so far has ever force-
 * enabled this specific PRIVILEGE bit via SYS$SETPRV before a SYS$CREPRC
 * call with an explicit UIC. This probe tests exactly that: same as
 * pty_probe10.c, but enabling both CMKRNL and DETACH before the call.
 *
 * No kernel-mode code - SYS$SETPRV, SYS$CREPRC, LIB$GETJPI, PTD$CREATE/
 * READ/WRITE are all ordinary, already-proven-safe system services used
 * throughout this project.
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

/* PORTING.md section 46: TESTSSH's real UIC, confirmed via AUTHORIZE
   (group 0300 octal = 0xC0, member 1). */
#define TESTSSH_UIC 0x00C00001UL

/* PORTING.md section 46's real PRVDEF.H extraction: CMKRNL is bit 0. */
#define PRV_M_CMKRNL 1UL
/* Real PRVDEF.H value, extracted tonight: PRV$V_DETACH=5, PRV$M_DETACH=32.
   Distinct from the unrelated PRC$M_DETACH process-creation flag. */
#define PRV_M_DETACH 32UL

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
/* Correct, 14-argument prototype - confirmed tonight directly from
 * SYS$LIBRARY:STARLET.MLB's own $CREPRCDEF module, matching vms_pty.c's
 * already-fixed declaration exactly. */
int SYS$CREPRC(unsigned long *pidadr, void *image, void *input, void *output,
               void *error, void *prvadr, void *quota, void *procname,
               long baspri, unsigned long uic, void *mbxunt,
               unsigned long stsflg, void *itmlst, void *node);
int LIB$GETJPI(unsigned long *item_code, unsigned long *pidadr, void *prcnam,
               unsigned long *resultant_value, void *resultant_string,
               unsigned short *resultant_length);
int SYS$SETPRV(unsigned long enable, unsigned long *privmask,
               unsigned long permanent, unsigned long *prvadr);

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
static int g_jpi_checked = 0;
static int g_logout_sent = 0;
static time_t g_hold_until = 0;

static int stristr_contains(const char *hay, const char *needle);

static void padded_write(const char *data, int len)
{
    memset(writebuf, 'X', WRITE_PAD_LEN);
    memcpy(writebuf + WRITE_PAD_LEN, data, len);
    PTD$WRITE(ft_chan, 0, 0, writebuf, (unsigned short)(WRITE_PAD_LEN + len), 0, 0);
}

static int ends_with_dollar_prompt(const char *data, int len)
{
    /* PORTING.md section 40's own fix: require a short, trailing "...$ "
       specifically, not merely a chunk containing a dollar sign anywhere
       (SYLOGIN.COM's own echoed "$ Set NoOn" lines would otherwise cause a
       false match). */
    if (len < 2) return 0;
    return (data[len - 1] == ' ' && data[len - 2] == '$');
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

    printf("[t=%ld] *** IDENTITY CHECK: child pid=%%X%08lX uic status=%%X%08lX uic=%%X%08lX user status=%%X%08lX user=[%s] ***\n",
           (long)time(0), g_pid, (unsigned long)status_uic, uic_value,
           (unsigned long)status_user, namebuf);
    printf("[t=%ld] *** Expecting uic=%%X%08lX (TESTSSH) - NOT %%X00010004 (SYSTEM) ***\n",
           (long)time(0), TESTSSH_UIC);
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

    if (!g_jpi_checked && ends_with_dollar_prompt(data, datalen)) {
        printf("[t=%ld] *** GOT A REAL \"$\" PROMPT - checking identity now ***\n", (long)time(0));
        check_child_identity();
        g_jpi_checked = 1;
        g_hold_until = time(0) + 90;
        printf("[t=%ld] HOLDING until t=%ld before LOGOUT (pid=%%X%08lX) - inspect via SDA now\n",
               (long)time(0), (long)g_hold_until, g_pid);
    } else if (g_logout_sent && stristr_contains(data, "logged out")) {
        printf("[t=%ld] *** LOGOUT confirmed - full working session with (hopefully) correct UIC ***\n", (long)time(0));
        stopped = 1;
    }

    status = PTD$READ(0, ft_chan, read_ast, (unsigned long)readbuf, readbuf,
                       (unsigned short)(IOBUF_PAGES * PAGE_SIZE / 2 - 4));
    if (!(status & 1)) { stopped = 1; }

signal:
    {
        int n = write(selfpipe_write_fd, &signal_byte, 1);
        (void)n;
    }
}

static int stristr_contains(const char *hay, const char *needle)
{
    size_t i, j, hlen = strlen(hay), nlen = strlen(needle);
    if (nlen == 0 || nlen > hlen) return 0;
    for (i = 0; i + nlen <= hlen; i++) {
        for (j = 0; j < nlen; j++) {
            char a = hay[i + j], b = needle[j];
            if (a >= 'a' && a <= 'z') a -= 32;
            if (b >= 'a' && b <= 'z') b -= 32;
            if (a != b) break;
        }
        if (j == nlen) return 1;
    }
    return 0;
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
    struct dsc$descriptor_s image_dsc, io_dsc, procnam_dsc;
    static char image_str[] = "SYS$SYSTEM:DCL.EXE";
    static char procnam_str[] = "VAXSSH11";
    int selfpipe_read_fd;
    time_t start_time;
    unsigned long privmask[2], prevmask[2];

    (void)argc; (void)argv;

    if (make_selfpipe(&selfpipe_read_fd, &selfpipe_write_fd) < 0) {
        printf("make_selfpipe failed\n");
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

    /* The actual thing this probe tests: force CMKRNL *and* DETACH ON (not
       just authorized) right before SYS$CREPRC - pty_probe10.c only forced
       CMKRNL and still failed; DETACH (PRV$V_DETACH, the VAX-era name
       IMPERSONATE was renamed from) was never tried. */
    privmask[0] = PRV_M_CMKRNL | PRV_M_DETACH; privmask[1] = 0;
    prevmask[0] = 0; prevmask[1] = 0;
    status = SYS$SETPRV(1, privmask, 0, prevmask);
    printf("SYS$SETPRV(enable CMKRNL|DETACH) status=%%X%08lX prev_mask=%%X%08lX,%%X%08lX\n",
           (unsigned long)status, prevmask[0], prevmask[1]);

    /* DCL.EXE directly (no LOGINOUT.EXE), PRC$M_DETACH only (no
       PRC$M_INTER - section 40 confirmed this combination's "$" prompt
       works), explicit real UIC instead of 0/inherit. Correct 14-argument
       call this time: baspri=0 (default), uic=TESTSSH_UIC (the REAL slot),
       mbxunt=0, stsflg=PRC$M_DETACH (the real flags slot), itmlst=0,
       node=0. */
    status = SYS$CREPRC(&pid, &image_dsc, &io_dsc, &io_dsc, &io_dsc, 0, 0,
                         &procnam_dsc, 0, TESTSSH_UIC, 0,
                         PRC$M_DETACH, 0, 0);
    printf("SYS$CREPRC(DCL.EXE, explicit uic=%%X%08lX, corrected prototype) status=%%X%08lX pid=%%X%08lX\n",
           TESTSSH_UIC, (unsigned long)status, pid);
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

        if (g_hold_until && !g_logout_sent && time(0) >= g_hold_until) {
            printf("[t=%ld] hold window elapsed, sending LOGOUT now\n", (long)time(0));
            padded_write("LOGOUT\r", 7);
            g_logout_sent = 1;
        }

        if (time(0) - start_time > 180) {
            printf("[t=%ld] giving up after 180s\n", (long)time(0));
            stopped = 1;
        }
    }

    PTD$DELETE(ft_chan);
    printf("RESULT: stopped=%d jpi_checked=%d logout_sent=%d total elapsed=%ld s\n",
           stopped, g_jpi_checked, g_logout_sent, (long)(time(0) - start_time));
    return 1;
}
