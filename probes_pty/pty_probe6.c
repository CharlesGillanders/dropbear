/* pty_probe6.c - PORTING.md section 38. Same minimal, standalone shape as
 * pty_probe4.c/pty_probe5.c (no dropbear code at all) - this one drives a
 * *complete* login (username, then password, then LOGOUT) to test whether
 * the section 37 "instant Password: -> failure -> Username:" cycle (seen
 * through dropbear's own vms_pty.c, with correct, byte-perfect credentials,
 * confirmed independently fine via telnet) also happens through the bare
 * PTD$ mechanism with no dropbear involved at all.
 *
 * The username is a literal ("TESTSSH" - already a disposable test account
 * name, not sensitive). The PASSWORD IS NEVER IN THIS SOURCE FILE: it's
 * read from argv[1] at runtime only, so nothing here needs to change for
 * this project's standing "never type/read/set a VMS password" rule - the
 * exception already granted for TESTSSH specifically covers running this
 * probe with its password passed on the command line, the same way
 * real_login_repro.py takes it via an environment variable instead of a
 * hardcoded literal.
 *
 * Applies the section 37 write-padding fix inline (WRITE_PAD_LEN=4,
 * disposable 'X' prefix in the same PTD$WRITE call) so both fields reach
 * LOGINOUT intact, matching what vms_pty.c now also does.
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
int SYS$ASSIGN(void *devnam, unsigned short *chan, unsigned long acmode,
               void *mbxnam, unsigned long flags);
int SYS$DASSGN(unsigned short chan);
int PTD$SET_EVENT_NOTIFICATION(unsigned short chan, void *astadr,
               unsigned long astprm, unsigned long acmode, unsigned long type);
int SYS$QIOW(unsigned long efn, unsigned short chan, unsigned long func,
             void *iosb, void *astadr, unsigned long astprm,
             void *p1, unsigned long p2, unsigned long p3, unsigned long p4,
             unsigned long p5, unsigned long p6);

/* PORTING.md section 38: the EARLIER "IO$_SENSEMODE=26" test (which
 * returned SS$_BADPARAM, taken at the time as proof PTD$ channels don't
 * answer generic $QIO at all) was wrong - 26 (0x1A) is actually
 * IO$_SETCHAR's real value, confirmed from a real VMS GCC iodef.h
 * mirror; real IO$_SENSEMODE is 0x27 (39), real IO$_SETMODE is 0x23
 * (35). That earlier test called the wrong function with a
 * SENSEMODE-shaped buffer by accident - it never actually tested
 * whether $QIO works on a PTD$ channel at all. Retesting properly, and
 * trying IO$_SETCHAR to set DEV$M_RTT (0x4) directly: SDA found a
 * WORKING telnet session's pty has this device characteristic bit set
 * (not a TT_CHAR/terminal characteristic - a UCB-level device
 * characteristic, "nnm" on this port's own pty vs "rtt" on a working
 * one), which can't go through PTD$CREATE's terminal characteristics
 * buffer at all. */
#define IO$_SENSEMODE 0x27
#define IO$_SETMODE   0x23
#define IO$_SETCHAR   0x1A
#define DEV$M_RTT     0x4

/* PORTING.md section 38: real $PTDDEF values, from dropbear/vms/test/PTDDEF.H
 * (0-based; an earlier 1-based guess from the I/O User's Reference
 * Manual's Table D-2 - which gives no numbers, only symbol names - was
 * wrong and silently registered for the wrong events). SDA, attached to
 * the live hung process, found DCL genuinely has a terminal read queued
 * against this same pty (SHOW PROCESS/CHANNELS showed channel 0040 to
 * the pty "Busy", with a live IRP). A real terminal read's prompt string
 * is commonly sent as part of issuing the read itself - and per this
 * same manual, that's relayed via a *separate* "read event notification"
 * mechanism (PTD$C_START_READ/MIDDLE_READ/END_READ), off by default,
 * turned on via PTD$C_ENABLE_READ - not through ordinary PTD$WRITE data
 * at all. If DCL's "$" prompt is being sent this way, our PTD$READ loop
 * would never see it without enabling this - which would fully explain
 * the stall. */
#define PTD$C_SEND_XON      0
#define PTD$C_SEND_BELL     1
#define PTD$C_SEND_XOFF     2
#define PTD$C_STOP_OUTPUT   3
#define PTD$C_RESUME_OUTPUT 4
#define PTD$C_CHAR_CHANGED  5
#define PTD$C_ABORT_OUTPUT  6
#define PTD$C_START_READ    7
#define PTD$C_MIDDLE_READ   8
#define PTD$C_END_READ      9
#define PTD$C_ENABLE_READ   10
#define PTD$C_DISABLE_READ  11
int SYS$QIOW(unsigned long efn, unsigned short chan, unsigned long func,
             void *iosb, void *astadr, unsigned long astprm,
             void *p1, unsigned long p2, unsigned long p3, unsigned long p4,
             unsigned long p5, unsigned long p6);

struct getdvi_item { unsigned short buflen, itmcod; void *bufaddr; unsigned short *retlenaddr; };
struct iosb { short status; short count; long dev_depend; };

/* PORTING.md section 38: PTD$CREATE's 3rd/4th args ("charbuff"/"bufflen",
 * always passed as 0,0 by this port until now) are the pty's terminal
 * characteristics at creation time - xterm's VMS port (vms.c) builds this
 * exact 12-byte block from a real FTA0: device's own defaults before
 * calling ptd$create. Passing 0,0 instead gives a pty with class=type=
 * width=page=0 - not a valid terminal class at all - which is the real
 * cause of LOGINOUT/DCL's fatal RMS-F-RER crash shortly after login,
 * confirmed happening on every single PTD$-based login this whole
 * investigation (section 38), independent of SYLOGIN.COM, credentials, or
 * timing. (A direct $QIO IO$_SENSEMODE on our own just-created channel to
 * confirm this returned SS$_BADPARAM - PTD$ channels don't answer generic
 * $QIO at all, only PTD$READ/WRITE/DELETE and GETDVI - so this had to be
 * fixed at PTD$CREATE time, not patched afterward.) */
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

/* Drives: username -> (expect Password:) -> password -> (expect DCL $ or
   failure) -> LOGOUT, entirely from main()'s own state machine so we can
   use real select()-driven pacing between stages, same as pty_probe4/5. */
static char g_username[32];
static char g_password[64];
/* PORTING.md section 41: PRC$M_NOPASSWORD skips Username:/Password:
   entirely - start straight at stage 2 to watch for "$" directly. */
static int stage = 2; /* 0=wait for Username:, 1=sent user, wait Password:,
                          2=sent pass, wait $/failure, 3=logged in, sent LOGOUT */

static void noop_event_ast(unsigned long astprm)
{
    (void)astprm;
}

static void xon_ast(unsigned long astprm)
{
    (void)astprm;
    printf("[t=%ld] *** PTD$C_SEND_XON fired (ready to accept input) ***\n", (long)time(0));
}

static void xoff_ast(unsigned long astprm)
{
    (void)astprm;
    printf("[t=%ld] *** PTD$C_SEND_XOFF fired (wants to stop input) ***\n", (long)time(0));
}

static void stop_output_ast(unsigned long astprm)
{
    (void)astprm;
    printf("[t=%ld] *** PTD$C_STOP_OUTPUT fired ***\n", (long)time(0));
}

static void resume_output_ast(unsigned long astprm)
{
    (void)astprm;
    printf("[t=%ld] *** PTD$C_RESUME_OUTPUT fired ***\n", (long)time(0));
}

static void abort_output_ast(unsigned long astprm)
{
    (void)astprm;
    printf("[t=%ld] *** PTD$C_ABORT_OUTPUT fired ***\n", (long)time(0));
}

static void start_read_ast(unsigned long astprm)
{
    (void)astprm;
    printf("[t=%ld] *** PTD$C_START_READ fired ***\n", (long)time(0));
}

static void middle_read_ast(unsigned long astprm)
{
    (void)astprm;
    printf("[t=%ld] *** PTD$C_MIDDLE_READ fired (prompt string sent) ***\n", (long)time(0));
}

static void end_read_ast(unsigned long astprm)
{
    (void)astprm;
    printf("[t=%ld] *** PTD$C_END_READ fired ***\n", (long)time(0));
}

static void padded_write(const char *data, int len)
{
    /* Matches vms_pty_write()'s actual, working convention exactly: no +4
       header offset on the WRITE side (that's only a PTD$READ completion
       thing) - padding at offset 0, real data right after it. */
    memset(writebuf, 'X', WRITE_PAD_LEN);
    memcpy(writebuf + WRITE_PAD_LEN, data, len);
    PTD$WRITE(ft_chan, 0, 0, writebuf, (unsigned short)(WRITE_PAD_LEN + len), 0, 0);
}

/* PORTING.md section 38: forcing real terminal characteristics changes
   case handling (TT$M_LOWER), so prompts can arrive as "Username:" or
   "USERNAME:" depending on what ends up set - match case-insensitively. */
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

    if (stage == 0 && stristr(data, "Username:")) {
        char line[128];
        int n;
        /* PORTING.md section 40: now testing the REALISTIC flow (separate
           username then password, like a real SSH client would send,
           each only after seeing its own prompt) now that PRC$M_INTER
           has been identified as the actual cause of the DCL stall -
           Bug A's pre-staging workaround may no longer be needed at all. */
        sprintf(line, "%s\r", g_username);
        n = (int)strlen(line);
        printf("[t=%ld] sending username\n", (long)time(0));
        padded_write(line, n);
        stage = 1;
    } else if (stage == 1 && stristr(data, "Password:")) {
        char line[80];
        int n;
        sprintf(line, "%s\r", g_password);
        n = (int)strlen(line);
        printf("[t=%ld] sending password\n", (long)time(0));
        padded_write(line, n);
        stage = 2;
    } else if (stage == 2 && stristr(data, "Last interactive login")) {
        /* PORTING.md section 38: confirmed via a fixed SENSEMODE call that
           $QIO genuinely works on PTD$ channels (an earlier test calling
           the wrong function code by accident wrongly concluded it
           didn't). Force the device's characteristics to exactly match a
           WORKING telnet session's live values (SDA-captured: low 3
           bytes of DEVDEPEND 0xA0,0x12,0x00 - same as what we set at
           creation - but DEVDEPND2/extended 0x1004, and note our own
           creation-time low byte reads back as 0xB0 not 0xA0 via
           SENSEMODE once login is under way, so something changes it
           mid-session) right before DCL would issue its first prompt. */
        struct iosb set_iosb;
        unsigned long set_buf[2];
        int set_status;
        memset(&set_iosb, 0, sizeof(set_iosb));
        set_buf[0] = 0x00500042;   /* class=66,type=0,page_width=80 - unchanged */
        set_buf[1] = 0x180012A0;   /* DEVDEPEND matching TNA3's live value exactly */
        set_status = SYS$QIOW(0, ft_chan, IO$_SETMODE, &set_iosb, 0, 0,
                               set_buf, sizeof(set_buf), 0, 0, 0, 0);
        printf("[t=%ld] forcing SETMODE to match working telnet pty: qio_status=%%X%08lX iosb.status=%%X%04X\n",
               (long)time(0), (unsigned long)set_status, (unsigned)set_iosb.status);
    } else if (stage == 2 && stristr(data, "authorization failure")) {
        printf("[t=%ld] *** LOGIN FAILED - authorization failure ***\n", (long)time(0));
        stopped = 1;
    } else if (stage == 2 && datalen >= 2 && datalen <= 6 &&
               data[datalen - 1] == ' ' && data[datalen - 2] == '$') {
        /* PORTING.md section 40: SYLOGIN.COM echoes its own commands
           (e.g. "$ Set NoOn") when VERIFY is on for this context - a
           naive stristr(data,"$") false-matched on that. Require a
           short, trailing "$ " specifically (a real idle prompt chunk),
           not any chunk merely containing a dollar sign. */
        printf("[t=%ld] *** LOGIN SUCCEEDED - got DCL prompt - checking identity ***\n", (long)time(0));
        padded_write("SHOW USERS\r", 11);
        stage = 4;
    } else if (stage == 4 && datalen >= 2 && datalen <= 6 &&
               data[datalen - 1] == ' ' && data[datalen - 2] == '$') {
        printf("[t=%ld] *** sending LOGOUT ***\n", (long)time(0));
        padded_write("LOGOUT\r", 7);
        stage = 3;
    } else if (stage == 3 && stristr(data, "logged out")) {
        printf("[t=%ld] *** LOGOUT CONFIRMED ***\n", (long)time(0));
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
    /* PORTING.md section 41: testing xterm's vms.c exact flag combination
     * (PRC$M_INTER | PRC$M_NOPASSWORD | PRC$M_DETACH) - found in its
     * source back in section 38 but never actually tried. The theory:
     * PRC$M_NOPASSWORD tells LOGINOUT to skip the interactive
     * Username:/Password: prompted-read dialog entirely (the caller is
     * expected to have validated credentials some other way - e.g. via
     * SYS$GETUAI+SYS$HASH_PASSWORD, confirmed linkable on this VAX),
     * while still doing everything else LOGINOUT normally does (UIC,
     * quotas, LOGIN.COM, accounting). If the PRC$M_INTER-induced stall is
     * specifically tied to that prompted-read mechanism (as section 38's
     * PTD$C_MIDDLE_READ findings suggest), skipping it entirely might
     * avoid the stall while still running the real LOGINOUT image. */
    static char image_str[] = "SYS$SYSTEM:LOGINOUT.EXE";
    static char procnam_str[] = "VAXSSH06";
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

    /* PORTING.md section 38: get a real terminal's default class/type/
     * characteristics from TT: (our own console's real terminal device -
     * FTA0: turned out not to exist/resolve as a bare GETDVI target on
     * this system, %X14/BADPARAM), same idea as xterm's VMS port querying
     * a real device, so our pty isn't created as class=type=0 (not a
     * valid terminal class at all - confirmed the actual cause of
     * LOGINOUT/DCL's fatal RMS-F-RER crash shortly after login, happening
     * on every single PTD$-based login this whole investigation, whether
     * SYLOGIN.COM runs or not). */
    {
        static $DESCRIPTOR(tt_dsc, "FTA0:");
        struct tt_chars_s tt_chars;
        struct getdvi_item dvi_items[4];
        unsigned short tt_chan2 = 0;
        int assign_status;

        {
        unsigned long raw_type = 0, raw_class = 0, raw_devdepend = 0;

        memset(&tt_chars, 0, sizeof(tt_chars));
        memset(dvi_items, 0, sizeof(dvi_items));
        /* DVI$_DEVTYPE/DEVCLASS/DEVDEPEND are documented as full unsigned
           longwords, not bytes - a 1/3-byte truncated buffer (what xterm's
           own 12-byte struct layout implies) triggered SS$_BADPARAM here,
           so fetch full 4-byte values and narrow them ourselves below. */
        dvi_items[0].buflen = 4; dvi_items[0].itmcod = DVI$_DEVTYPE;
        dvi_items[0].bufaddr = &raw_type;
        dvi_items[1].buflen = 4; dvi_items[1].itmcod = DVI$_DEVCLASS;
        dvi_items[1].bufaddr = &raw_class;
        dvi_items[2].buflen = 4; dvi_items[2].itmcod = DVI$_DEVDEPEND;
        dvi_items[2].bufaddr = &raw_devdepend;
        dvi_items[3].buflen = 4; dvi_items[3].itmcod = DVI$_DEVDEPEND2;
        dvi_items[3].bufaddr = &tt_chars.tt_extended;

        /* Name-based GETDVIW on "FTA0:"/"TT:" both returned SS$_BADPARAM -
           assign a real channel to our own controlling terminal first and
           query through that instead (the same channel-based pattern our
           own PTD$READ/WRITE channel already uses successfully below). */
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
        printf("GETDVIW(TT:) status=%%X%08lX type=%u class=%u char=%02X%02X%02X extended=%%X%08lX\n",
               (unsigned long)status, tt_chars.tt_type, tt_chars.tt_class,
               tt_chars.tt_characteristics[0], tt_chars.tt_characteristics[1],
               tt_chars.tt_characteristics[2], (unsigned long)tt_chars.tt_extended);
        }

        tt_chars.tt_page_width = 80;
        tt_chars.tt_length = 24;

        /* PORTING.md section 38: SDA-captured live DEVDEPND2 from a WORKING
         * telnet session's pty (TNA3:, mid-session, right after it printed
         * "$" successfully) was %X00001004 - not %X00001002, what FTA0:'s
         * own GETDVI reports and what this port has been using. Testing
         * the real, proven-working value directly, overriding FTA0:'s. */
        tt_chars.tt_extended = 0x00001004;

        {
            unsigned char *rawp = (unsigned char *)&tt_chars;
            printf("sizeof(tt_chars)=%lu raw=%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X\n",
                   (unsigned long)sizeof(tt_chars), rawp[0], rawp[1], rawp[2], rawp[3],
                   rawp[4], rawp[5], rawp[6], rawp[7], rawp[8], rawp[9], rawp[10], rawp[11]);
        }

        status = PTD$CREATE(&ft_chan, 0, &tt_chars, sizeof(tt_chars), 0, 0, 0, inadr);
        printf("PTD$CREATE status=%%X%08lX ft_chan=%u\n", (unsigned long)status, ft_chan);
        if (!(status & 1)) return 0x10000002;
    }

    {
        struct iosb sense_iosb, setchar_iosb;
        unsigned long sense_buf[2];
        unsigned long setchar_buf[2];
        int sense_status, setchar_status;

        memset(&sense_iosb, 0, sizeof(sense_iosb));
        memset(sense_buf, 0, sizeof(sense_buf));
        sense_status = SYS$QIOW(0, ft_chan, IO$_SENSEMODE, &sense_iosb, 0, 0,
                                 sense_buf, sizeof(sense_buf), 0, 0, 0, 0);
        printf("SENSEMODE(real %%X27) qio_status=%%X%08lX iosb.status=%%X%04X buf=%%X%08lX,%%X%08lX\n",
               (unsigned long)sense_status, (unsigned)sense_iosb.status,
               sense_buf[0], sense_buf[1]);

        /* Try to set DEV$M_RTT. IO$_SETCHAR's P1/P2 buffer format isn't
           confirmed - trying a few plausible layouts, each a fresh QIO,
           since a wrong guess just fails cleanly with SS$_BADPARAM. */
        setchar_buf[0] = 0; setchar_buf[1] = DEV$M_RTT;
        setchar_status = SYS$QIOW(0, ft_chan, IO$_SETCHAR, &setchar_iosb, 0, 0,
                                   setchar_buf, sizeof(setchar_buf), 0, 0, 0, 0);
        printf("SETCHAR try1 (clear,set pair) qio_status=%%X%08lX iosb.status=%%X%04X\n",
               (unsigned long)setchar_status, (unsigned)setchar_iosb.status);

        setchar_buf[0] = DEV$M_RTT; setchar_buf[1] = 0;
        setchar_status = SYS$QIOW(0, ft_chan, IO$_SETCHAR, &setchar_iosb, 0, 0,
                                   setchar_buf, sizeof(setchar_buf), 0, 0, 0, 0);
        printf("SETCHAR try2 (set,clear pair) qio_status=%%X%08lX iosb.status=%%X%04X\n",
               (unsigned long)setchar_status, (unsigned)setchar_iosb.status);

        setchar_buf[0] = DEV$M_RTT;
        setchar_status = SYS$QIOW(0, ft_chan, IO$_SETCHAR, &setchar_iosb, 0, 0,
                                   setchar_buf, 4, 0, 0, 0, 0);
        printf("SETCHAR try3 (single longword) qio_status=%%X%08lX iosb.status=%%X%04X\n",
               (unsigned long)setchar_status, (unsigned)setchar_iosb.status);

        {
            unsigned long three_buf[3];
            three_buf[0] = 0; three_buf[1] = DEV$M_RTT; three_buf[2] = 0;
            setchar_status = SYS$QIOW(0, ft_chan, IO$_SETCHAR, &setchar_iosb, 0, 0,
                                       three_buf, sizeof(three_buf), 0, 0, 0, 0);
            printf("SETCHAR try4 (3 longwords, RTT in 2nd) qio_status=%%X%08lX iosb.status=%%X%04X\n",
                   (unsigned long)setchar_status, (unsigned)setchar_iosb.status);
        }
    }

    {
        int s1, s2, s3, s4, s9, s10, s11;
        s1 = PTD$SET_EVENT_NOTIFICATION(ft_chan, xon_ast, 0, 0, PTD$C_SEND_XON);
        s2 = PTD$SET_EVENT_NOTIFICATION(ft_chan, xoff_ast, 0, 0, PTD$C_SEND_XOFF);
        s3 = PTD$SET_EVENT_NOTIFICATION(ft_chan, noop_event_ast, 0, 0, PTD$C_SEND_BELL);
        s4 = PTD$SET_EVENT_NOTIFICATION(ft_chan, noop_event_ast, 0, 0, PTD$C_CHAR_CHANGED);
        s9 = PTD$SET_EVENT_NOTIFICATION(ft_chan, stop_output_ast, 0, 0, PTD$C_STOP_OUTPUT);
        s10 = PTD$SET_EVENT_NOTIFICATION(ft_chan, resume_output_ast, 0, 0, PTD$C_RESUME_OUTPUT);
        s11 = PTD$SET_EVENT_NOTIFICATION(ft_chan, abort_output_ast, 0, 0, PTD$C_ABORT_OUTPUT);
        printf("SET_EVENT_NOTIFICATION XON=%%X%08X XOFF=%%X%08X BELL=%%X%08X CHAR_CHANGED=%%X%08X STOP=%%X%08X RESUME=%%X%08X ABORT=%%X%08X\n",
               s1, s2, s3, s4, s9, s10, s11);
    }

    {
        int s5, s6, s7, s8;
        /* Per the manual: PTD$C_ENABLE_READ/DISABLE_READ must NOT be given
           an astadr - it just turns the mechanism on/off. The actual
           prompt-string delivery comes through START_READ/MIDDLE_READ/
           END_READ once enabled. */
        s5 = PTD$SET_EVENT_NOTIFICATION(ft_chan, start_read_ast, 0, 0, PTD$C_START_READ);
        s6 = PTD$SET_EVENT_NOTIFICATION(ft_chan, middle_read_ast, 0, 0, PTD$C_MIDDLE_READ);
        s7 = PTD$SET_EVENT_NOTIFICATION(ft_chan, end_read_ast, 0, 0, PTD$C_END_READ);
        s8 = PTD$SET_EVENT_NOTIFICATION(ft_chan, 0, 0, 0, PTD$C_ENABLE_READ);
        printf("READ EVENT NOTIFICATION START=%%X%08X MIDDLE=%%X%08X END=%%X%08X ENABLE=%%X%08X\n",
               s5, s6, s7, s8);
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

    /* PORTING.md section 39/40: DEC's own LOGGER.EXE, run directly on this
     * system, proved a bare PTD$ pty CAN host a fully interactive DCL
     * session (ran SHOW TIME, SHOW SYSTEM, LOGOUT - all printed correctly,
     * $ prompt included) - but LOGGER uses LIB$SPAWN, which creates a
     * NON-detached subprocess, not PRC$M_DETACH. Testing whether dropping
     * PRC$M_DETACH (keeping everything else, including running
     * LOGINOUT.EXE for the real authentication this port actually needs)
     * is the real difference. */
    /* PORTING.md section 41: TESTSSH's real UIC is [000300,000001] (shown
       by AUTHORIZE) - group 0300 octal = 0xC0, member 1 -> 0x00C00001.
       PRC$M_NOPASSWORD inherits the caller's own UIC (SYSTEM) unless we
       supply one explicitly - testing whether supplying the target
       user's real UIC here makes LOGINOUT pick up their actual account
       environment (home directory, quotas) despite skipping the
       interactive dialog. */
    status = SYS$CREPRC(&pid, &image_dsc, &io_dsc, &io_dsc, &io_dsc, 0, 0,
                         &procnam_dsc, 0x00C00001, 0, 0, PRC$M_DETACH | PRC$M_INTER | PRC$M_NOPASSWORD);
    printf("SYS$CREPRC status=%%X%08lX pid=%%X%08lX\n", (unsigned long)status, pid);
    if (!(status & 1)) { PTD$DELETE(ft_chan); return 0x10000002; }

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

        if (time(0) - start_time > 60) {
            printf("[t=%ld] giving up after 60s\n", (long)time(0));
            stopped = 1;
        }
    }

    PTD$DELETE(ft_chan);
    printf("RESULT: stopped=%d stage=%d total elapsed=%ld s\n",
           stopped, stage, (long)(time(0) - start_time));
    return 1;
}
