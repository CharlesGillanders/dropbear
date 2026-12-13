/* vta_probe2.c - PORTING.md section 47 (pending). Standalone (no dropbear
 * code), follow-on to vta_probe1.c and pty_probe7.c.
 *
 * Question: does spawning LOGINOUT.EXE via SYS$CREPRC(PRC$M_INTER) pointed
 * at a genuine SYSGEN-CONNECT'd VTA0: (a real TTDRIVER terminal device,
 * not a PTD$-created FTA pseudo-terminal) avoid the "$ prompt never
 * arrives" stall documented in section 40? Side question this probe also
 * answers empirically: can this process keep its own SYS$ASSIGN channel on
 * VTA0: open at the same time CREPRC points a brand-new LOGINOUT process's
 * SYS$INPUT/OUTPUT/ERROR at the very same device name, or does VMS refuse
 * the second (would-be exclusive) access?
 *
 * No kernel-mode code - SYS$ASSIGN, SYS$QIOW, SYS$CREPRC, LIB$GETJPI are
 * all ordinary, already-proven-safe system services used throughout this
 * project.
 *
 * Username is the literal "TESTSSH" (disposable test account, not
 * sensitive). Password read from argv[1] at runtime only, never hardcoded,
 * per this project's standing TESTSSH exception.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <descrip.h>
#include <ssdef.h>
#include <prcdef.h>
#include <iodef.h>

int SYS$CREPRC(unsigned long *pidadr, void *image, void *input, void *output,
               void *error, void *prvadr, void *quota, void *procname,
               unsigned long uic, long prio, void *itmlst, unsigned long flags);
int LIB$GETJPI(unsigned long *item_code, unsigned long *pidadr, void *prcnam,
               unsigned long *resultant_value, void *resultant_string,
               unsigned short *resultant_length);

struct iosb_s { short status; short count; long dev_depend; };

#define JPI$_UIC 772
#define JPI$_USERNAME 514

static unsigned long g_pid = 0;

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

    printf("IDENTITY CHECK: child pid=%%X%08lX uic status=%%X%08lX uic=%%X%08lX user status=%%X%08lX user=[%s]\n",
           g_pid, (unsigned long)status_uic, uic_value, (unsigned long)status_user, namebuf);
}

static void dump(const char *label, char *buf, int len)
{
    char saved;
    if (len < 0) len = 0;
    if (len > 400) len = 400;
    saved = buf[len];
    buf[len] = '\0';
    printf("%s: len=%d data=[%s]\n", label, len, buf);
    buf[len] = saved;
}

int main(int argc, char **argv)
{
    static $DESCRIPTOR(vta_dsc, "VTA0:");
    unsigned short vta_chan = 0;
    int status;
    unsigned long pid;
    struct dsc$descriptor_s image_dsc, io_dsc, procnam_dsc;
    static char image_str[] = "SYS$SYSTEM:LOGINOUT.EXE";
    static char procnam_str[] = "VAXSSH08";
    char username_line[32];
    char line[200];
    struct iosb_s iosb;
    char readbuf[512];
    int i;
    time_t t0;

    if (argc < 2) {
        printf("usage: %s <password>\n", argv[0]);
        return 0x10000002;
    }

    status = SYS$ASSIGN(&vta_dsc, &vta_chan, 0, 0, 0);
    printf("SYS$ASSIGN(VTA0:) status=%%X%08lX chan=%u\n", (unsigned long)status, vta_chan);
    if (!(status & 1)) {
        printf("Can't even get our own channel on VTA0: - stopping here.\n");
        return 0x10000002;
    }

    image_dsc.dsc$w_length = (unsigned short)strlen(image_str);
    image_dsc.dsc$b_dtype = DSC$K_DTYPE_T; image_dsc.dsc$b_class = DSC$K_CLASS_S;
    image_dsc.dsc$a_pointer = image_str;
    io_dsc.dsc$w_length = (unsigned short)strlen("VTA0:");
    io_dsc.dsc$b_dtype = DSC$K_DTYPE_T; io_dsc.dsc$b_class = DSC$K_CLASS_S;
    io_dsc.dsc$a_pointer = "VTA0:";
    procnam_dsc.dsc$w_length = (unsigned short)strlen(procnam_str);
    procnam_dsc.dsc$b_dtype = DSC$K_DTYPE_T; procnam_dsc.dsc$b_class = DSC$K_CLASS_S;
    procnam_dsc.dsc$a_pointer = procnam_str;

    status = SYS$CREPRC(&pid, &image_dsc, &io_dsc, &io_dsc, &io_dsc, 0, 0,
                         &procnam_dsc, 0, 0, 0, PRC$M_DETACH | PRC$M_INTER);
    printf("SYS$CREPRC(VTA0: as I/O) status=%%X%08lX pid=%%X%08lX\n",
           (unsigned long)status, pid);
    if (!(status & 1)) {
        printf("CREPRC refused to use VTA0: while we hold our own channel on it "
               "(this itself is the answer to the share-access question).\n");
        SYS$DASSGN(vta_chan);
        return 0x10000002;
    }
    g_pid = pid;

    /* Give LOGINOUT a moment to print the welcome banner + Username: prompt
       before we try reading, same ordering as pty_probe6/7. */
    sleep(2);

    for (i = 0; i < 5; i++) {
        memset(readbuf, 0, sizeof(readbuf));
        status = SYS$QIOW(0, vta_chan, IO$_READVBLK | IO$M_TIMED, &iosb, 0, 0,
                           readbuf, sizeof(readbuf) - 1, 3, 0, 0, 0);
        printf("[attempt %d] QIOW(READVBLK) status=%%X%08lX iosb.status=%%X%04X iosb.count=%d\n",
               i, (unsigned long)status, (unsigned)iosb.status, iosb.count);
        if ((status & 1) && (iosb.status & 1) && iosb.count > 0) {
            dump("  got", readbuf, iosb.count);
        }
    }

    sprintf(username_line, "TESTSSH\r");
    status = SYS$QIOW(0, vta_chan, IO$_WRITEVBLK, &iosb, 0, 0,
                       username_line, (unsigned short)strlen(username_line), 0, 0, 0, 0);
    printf("QIOW(WRITEVBLK username) status=%%X%08lX iosb.status=%%X%04X iosb.count=%d\n",
           (unsigned long)status, (unsigned)iosb.status, iosb.count);

    sleep(1);
    sprintf(line, "%s\r", argv[1]);
    status = SYS$QIOW(0, vta_chan, IO$_WRITEVBLK, &iosb, 0, 0,
                       line, (unsigned short)strlen(line), 0, 0, 0, 0);
    printf("QIOW(WRITEVBLK password) status=%%X%08lX iosb.status=%%X%04X iosb.count=%d\n",
           (unsigned long)status, (unsigned)iosb.status, iosb.count);

    t0 = time(0);
    for (i = 0; i < 20; i++) {
        memset(readbuf, 0, sizeof(readbuf));
        status = SYS$QIOW(0, vta_chan, IO$_READVBLK | IO$M_TIMED, &iosb, 0, 0,
                           readbuf, sizeof(readbuf) - 1, 2, 0, 0, 0);
        printf("[t=%ld post-login attempt %d] QIOW(READVBLK) status=%%X%08lX iosb.status=%%X%04X iosb.count=%d\n",
               (long)(time(0) - t0), i, (unsigned long)status, (unsigned)iosb.status, iosb.count);
        if ((status & 1) && (iosb.status & 1) && iosb.count > 0) {
            dump("  got", readbuf, iosb.count);
        }
    }

    check_child_identity();

    SYS$DASSGN(vta_chan);
    printf("RESULT: done\n");
    return 1;
}
