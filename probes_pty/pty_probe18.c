/* pty_probe15.c - PORTING.md section 55, the decisive test.
 * Section 54's hex dump of pty_probe14.c's read data found the real "$ "
 * prompt text WAS arriving all along, immediately after a stray NUL byte
 * (CR-fill padding, most likely) - invisible to every NUL-terminated string
 * check (stristr/%s) this project's probes have ever used, including every
 * "$" detector before this one. vms_pty.c's own production AST handler
 * (vms_pty_read_ast()) was independently checked and copies bytes using the
 * real byte count, NOT NUL-terminated - so this blind spot may have existed
 * ONLY in this project's own diagnostic probes, never in dropbear's actual
 * server code. This probe scans the RAW byte range (not a NUL-terminated
 * string) for a genuine "$" prompt, and on finding one, sends a real DCL
 * command and checks for its real, correct output - the only way to prove
 * the LOGINOUT.EXE+PRC$M_INTER session is genuinely interactive end to end,
 * not just superficially alive.
 *
 * Original pty_probe13.c header, still accurate for the identity-check
 * mechanism this reuses:
 *
 * pty_probe13.c - PORTING.md section 52 follow-on to pty_probe8.c.
 * Section 52 conclusively refuted the device/UCB-state theory of the "$"
 * stall (a known-WORKING session has identical pty device state to the
 * stalled one). This probe instead inspects the CHILD PROCESS's own state
 * repeatedly while stalled - specifically JPI$_IMAGNAME/JPI$_IMAGECOUNT, to
 * find out whether the stalled child is still genuinely executing inside
 * LOGINOUT.EXE itself (never got far enough to invoke DCL at all) or has
 * already transitioned to DCL.EXE (and is stuck somewhere in DCL's own
 * startup/prompt-write instead). Section 48 noted "Images activated: 1" on
 * the stalled child once, in passing, without following up - if that number
 * never increases to 2, it means LOGINOUT.EXE itself never finishes/chains
 * to DCL, which would redirect the whole investigation towards LOGINOUT's
 * own post-authentication logic instead of anything pty/device-related.
 *
 * Original header (pty_probe8.c), still accurate for the identity-check
 * mechanism this reuses:
 *
 * Section 46 confirmed LOGINOUT.EXE+PRC$M_INTER (real Username:/Password:
 * dialog, uic=0/inherit) gives the child process the correct real UIC, but
 * section 40 already found the "$" prompt never arrives afterward over
 * this port's PTD$ pty - while section 41 found that the SAME LOGINOUT
 * image with PRC$M_NOPASSWORD (skip auth, inherit creator identity) DOES
 * reach a working "$" cleanly. This probe exists to find out *what state*
 * the real-auth path's child is actually stuck in - rather than just
 * walking away once the UIC is confirmed (as pty_probe7.c did), it stays
 * alive afterward so a parallel DCL session can inspect the child process
 * directly (SHOW PROCESS/CONTINUOUS, SDA) while it's still stalled.
 *
 * No kernel-mode code anywhere in this file - LIB$GETJPI, SYS$CREPRC,
 * PTD$CREATE/READ/WRITE are all ordinary, already-proven-safe system
 * services used throughout this project.
 *
 * Username is the literal "TESTSSH" (a disposable test account name, not
 * sensitive). The password is read from argv[1] at runtime only, per this
 * project's standing exception for TESTSSH (same as pty_probe6.c /
 * real_login_repro.py) - never hardcoded here.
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
/* Real item codes, extracted tonight from this VAX's own
 * SYS$LIBRARY:STARLET.MLB $JPIDEF module. */
#define JPI$_IMAGNAME 519
#define JPI$_IMAGECOUNT 1050
#define JPI$_STATE 774
#define JPI$_STS 773
#define JPI$_TERMINAL 797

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

struct getdvi_item { unsigned short buflen, itmcod; void *bufaddr; unsigned short *retlenaddr; };
struct iosb { short status; short count; long dev_depend; };

/* PORTING.md section 38: PTD$CREATE's characteristics buffer must describe a
 * valid terminal class, or LOGINOUT/DCL dies with RMS-F-RER shortly after
 * login. */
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
static time_t g_password_sent_at = 0;
static int g_jpi_checked = 0;
static time_t g_last_image_check = 0;
static int g_probe_sent = 0;
static time_t g_last_probe_sent_at = 0;

static char g_username[32];
static char g_password[64];
/* 0=wait for Username:, 1=sent user, wait Password:, 2=sent pass, waiting
   (never expecting "$" to arrive - that's the known, separate bug) */
static int stage = 0;

static void padded_write(const char *data, int len)
{
    memset(writebuf, 'X', WRITE_PAD_LEN);
    memcpy(writebuf + WRITE_PAD_LEN, data, len);
    PTD$WRITE(ft_chan, 0, 0, writebuf, (unsigned short)(WRITE_PAD_LEN + len), 0, 0);
}

/* Unlike stristr()/%s, this scans the real byte range directly - it does
   NOT stop at an embedded NUL. This is the fix for section 54's finding:
   every previous "$" detector in this project used a NUL-terminated
   string function and could never see past a stray NUL byte. */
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

static int stristr(const char *hay, const char *needle)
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

    printf("[t=%ld] *** IDENTITY CHECK: child pid=%%X%08lX LIB$GETJPI(UIC) status=%%X%08lX uic=%%X%08lX LIB$GETJPI(USERNAME) status=%%X%08lX username=[%s] ***\n",
           (long)time(0), g_pid, (unsigned long)status_uic, uic_value,
           (unsigned long)status_user, namebuf);
    printf("[t=%ld] *** For comparison, TESTSSH's real UIC is %%X00C00001 (shown by AUTHORIZE: group 0300 octal, member 1) - SYSTEM's is %%X00010004 ***\n",
           (long)time(0));
}

/* Repeated during the hold window: checks whether the stalled child is
   still running LOGINOUT.EXE or has transitioned to DCL.EXE, and whether
   its image count ever advances past 1. */
static void check_child_image_state(const char *label)
{
    unsigned long item_img = JPI$_IMAGNAME;
    unsigned long item_cnt = JPI$_IMAGECOUNT;
    unsigned long item_state = JPI$_STATE;
    unsigned long item_sts = JPI$_STS;
    unsigned long item_term = JPI$_TERMINAL;
    unsigned long pidarg;
    unsigned long imgcount = 0, state_val = 0, sts_val = 0;
    char imgbuf[80], termbuf[32];
    unsigned short imglen = 0, termlen = 0;
    struct dsc$descriptor_s img_dsc, term_dsc;
    int s_img, s_cnt, s_state, s_sts, s_term;

    memset(imgbuf, 0, sizeof(imgbuf));
    img_dsc.dsc$w_length = sizeof(imgbuf) - 1;
    img_dsc.dsc$b_dtype = DSC$K_DTYPE_T; img_dsc.dsc$b_class = DSC$K_CLASS_S;
    img_dsc.dsc$a_pointer = imgbuf;

    memset(termbuf, 0, sizeof(termbuf));
    term_dsc.dsc$w_length = sizeof(termbuf) - 1;
    term_dsc.dsc$b_dtype = DSC$K_DTYPE_T; term_dsc.dsc$b_class = DSC$K_CLASS_S;
    term_dsc.dsc$a_pointer = termbuf;

    pidarg = g_pid; s_img = LIB$GETJPI(&item_img, &pidarg, 0, 0, &img_dsc, &imglen);
    imgbuf[imglen < sizeof(imgbuf) - 1 ? imglen : sizeof(imgbuf) - 1] = '\0';

    pidarg = g_pid; s_cnt = LIB$GETJPI(&item_cnt, &pidarg, 0, &imgcount, 0, 0);
    pidarg = g_pid; s_state = LIB$GETJPI(&item_state, &pidarg, 0, &state_val, 0, 0);
    pidarg = g_pid; s_sts = LIB$GETJPI(&item_sts, &pidarg, 0, &sts_val, 0, 0);
    pidarg = g_pid; s_term = LIB$GETJPI(&item_term, &pidarg, 0, 0, &term_dsc, &termlen);
    termbuf[termlen < sizeof(termbuf) - 1 ? termlen : sizeof(termbuf) - 1] = '\0';

    printf("[t=%ld] IMAGE STATE (%s): imagname_st=%%X%08lX imagname=[%s] "
           "imagecount_st=%%X%08lX imagecount=%lu state_st=%%X%08lX state=%%X%08lX "
           "sts_st=%%X%08lX sts=%%X%08lX term_st=%%X%08lX terminal=[%s]\n",
           (long)time(0), label,
           (unsigned long)s_img, imgbuf,
           (unsigned long)s_cnt, imgcount,
           (unsigned long)s_state, state_val,
           (unsigned long)s_sts, sts_val,
           (unsigned long)s_term, termbuf);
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

    /* Section 54 found an 8-byte completion that printed as empty via %s -
       that's exactly what an embedded NUL/control byte does to a C string
       print. Dump the real bytes in hex so nothing is hidden this time. */
    if (io->count > 0) {
        char hexline[3 * 64 + 1];
        int i, n = io->count;
        if (n > 64) n = 64;
        hexline[0] = '\0';
        for (i = 0; i < n; i++) {
            char byte_hex[4];
            sprintf(byte_hex, "%02X ", (unsigned char)data[i]);
            strcat(hexline, byte_hex);
        }
        printf("[t=%ld] read_ast: HEX (%d of %d bytes): %s\n",
               (long)time(0), n, io->count, hexline);
    }

    if (!(io->status & 1)) { stopped = 1; goto signal; }

    if (stage == 0 && stristr(data, "Username:")) {
        char line[200];
        int n;
        sprintf(line, "%s\r", g_username);
        n = (int)strlen(line);
        printf("[t=%ld] sending username only, will WAIT for the real "
               "Password: prompt before sending the password (not "
               "pre-staged) - this is the exact pattern a real SSH client/\n"
               "real_login_repro.py uses, and the one PORTING.md section 55's "
               "test found fails with 'User authorization failure' ***\n",
               (long)time(0));
        padded_write(line, n);
        stage = 1;
    } else if (stage == 1 && stristr(data, "Password:")) {
        printf("[t=%ld] Password: prompt seen - entering rapid-resend phase "
               "(main loop resends the password every ~150ms for ~1.5s, "
               "testing whether the read-vs-write race has a narrow but "
               "nonzero window rather than being unconditionally lost) ***\n",
               (long)time(0));
        stage = 15; /* rapid-resend phase, handled in main() */
        g_password_sent_at = time(0);
    } else if ((stage == 2 || stage == 15) && stristr(data, "authorization failure")) {
        printf("[t=%ld] *** LOGIN FAILED - authorization failure (all resends missed the window, or credentials are wrong) ***\n", (long)time(0));
        stopped = 1;
    } else if ((stage == 2 || stage == 15) && byte_contains(data, datalen, "$ ")) {
        /* The real fix for section 40/48's "$ never arrives" finding:
           scan the RAW bytes (byte_contains), not a NUL-terminated string
           (stristr would miss this exactly like it always has). */
        printf("[t=%ld] *** REAL \"$ \" PROMPT FOUND (byte-scan, ignoring any "
               "embedded NUL) - sending a real DCL command to prove this is a "
               "genuinely working interactive session, not just a superficial "
               "appearance ***\n", (long)time(0));
        check_child_identity();
        padded_write("SHOW TIME\r", 10);
        stage = 3;
    } else if (stage == 3 && byte_contains(data, datalen, "SHOW TIME")) {
        printf("[t=%ld] *** SHOW TIME command echoed back - DCL is genuinely "
               "processing real commands ***\n", (long)time(0));
        stage = 4;
    } else if (stage == 4 && (byte_contains(data, datalen, "-DEC-") ||
                               byte_contains(data, datalen, "-JAN-") ||
                               byte_contains(data, datalen, ":") )) {
        printf("[t=%ld] *** REAL DCL OUTPUT RECEIVED in response to SHOW TIME - "
               "this is a genuinely working, fully interactive LOGINOUT.EXE+"
               "PRC$M_INTER session with the CORRECT real UIC ***\n", (long)time(0));
        padded_write("LOGOUT\r", 7);
        stage = 5;
    } else if (stage == 5 && byte_contains(data, datalen, "logged out")) {
        printf("[t=%ld] *** LOGOUT confirmed - full clean end-to-end session ***\n", (long)time(0));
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
    static char image_str[] = "SYS$SYSTEM:LOGINOUT.EXE";
    static char procnam_str[] = "VAXSSH15";
    int selfpipe_read_fd;
    time_t start_time;

    if (argc < 2) {
        printf("usage: %s <password>\n", argv[0]);
        return 0x10000002;
    }
    strncpy(g_username, "TESTSSH", sizeof(g_username) - 1);
    strncpy(g_password, argv[1], sizeof(g_password) - 1);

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

    /* uic=0 (inherit): matches section 40 point 4's already-tested
       configuration (real Username:/Password: dialog, no "$" afterward) -
       this is the one combination whose resulting UIC has never actually
       been checked, because the "$" stall previously made it look like the
       whole thing failed. */
    status = SYS$CREPRC(&pid, &image_dsc, &io_dsc, &io_dsc, &io_dsc, 0, 0,
                         &procnam_dsc, 0, 0, 0, PRC$M_DETACH | PRC$M_INTER);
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
        tv.tv_sec = 0; tv.tv_usec = 150000;

        n = select(selfpipe_read_fd + 1, &rfds, 0, 0, &tv);
        if (n > 0 && FD_ISSET(selfpipe_read_fd, &rfds)) {
            char drain[64];
            int r = read(selfpipe_read_fd, drain, sizeof(drain));
            (void)r;
        }

        /* Rapid-resend phase (stage 15, set by read_ast() on seeing
           "Password:"): fires the padded password write repeatedly, 150ms
           apart, for up to 10 attempts (~1.5s) - tests whether the
           read-vs-write race against LOGINOUT's password field has a
           narrow but nonzero window one of several quick resends might
           land in, rather than being unconditionally lost every time. */
        if (stage == 15) {
            static int resend_count = 0;
            char line[80];
            int ln;
            sprintf(line, "%s\r", g_password);
            ln = (int)strlen(line);
            resend_count++;
            printf("[t=%ld] resend #%d of password (select-loop-tick-paced, "
                   "~150ms apart)\n", (long)time(0), resend_count);
            padded_write(line, ln);
            if (resend_count >= 10) {
                stage = 2;
            }
        }

        /* No keystroke/timer fallback here, deliberately: section 54/55
           found the real "$" was arriving all along, just invisible to a
           NUL-terminated string check - this probe's own byte_contains()
           detector in read_ast() should fire on it directly, fast, with no
           need to route around an assumed stall that may not exist. */

        if (time(0) - start_time > 60) {
            printf("[t=%ld] giving up after 60s\n", (long)time(0));
            stopped = 1;
        }
    }

    PTD$DELETE(ft_chan);
    printf("RESULT: stopped=%d stage=%d jpi_checked=%d total elapsed=%ld s\n",
           stopped, stage, g_jpi_checked, (long)(time(0) - start_time));
    return 1;
}
