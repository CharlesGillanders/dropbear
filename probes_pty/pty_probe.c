/* pty_probe.c - first end-to-end test of the VMS pseudo-terminal mechanism
 * for the Dropbear port's PTY/process model (see dropbear/vms/PORTING.md
 * section 13). Tests the whole chain in one program:
 *
 *   PTD$CREATE (create a pty, get the master channel)
 *   -> SYS$GETDVIW(DVI$_DEVNAM) (discover the slave device name, e.g. FTAn:)
 *   -> SYS$CREPRC (spawn LOGINOUT on that slave device as its SYS$INPUT/
 *      SYS$OUTPUT - the memo's planned mechanism for the "double login":
 *      SSH pubkey auth happens first, then the normal VMS Username:/
 *      Password: prompt runs unmodified on the pty)
 *   -> PTD$READW (synchronous read on the MASTER side) to confirm LOGINOUT's
 *      real output (the "Username:" banner) comes back through our pty
 *
 * PTD$CREATE/READ/WRITE argument semantics from the OpenVMS I/O User's
 * Reference Manual, Appendix D (fetched 2026-12-02; see PORTING.md section
 * 13 for the sources). SYS$CREPRC/SYS$GETDVIW are standard, long-documented
 * system services used here in their ordinary form.
 *
 * This is a probe, not finished code: synchronous (PTD$READW, not the real
 * AST-driven PTD$READ the final design needs), no error-path cleanup beyond
 * what's needed to see what went wrong, and a generous fixed timeout rather
 * than real event handling.
 */
#include <stdio.h>
#include <string.h>
#include <descrip.h>
#include <ssdef.h>
#include <prcdef.h>

/* DVI$_DEVNAM, confirmed from SYS$LIBRARY:SYS$STARLET_C.TLB(DVIDEF) */
#define MY_DVI_DEVNAM 32

/* PTD$ facility routines (PTD$SERVICES_SHR, confirmed present in
 * SYS$LIBRARY:IMAGELIB.OLB). Channel is unsigned short per the manual;
 * PTD$CREATE's chan is passed by reference in DEC's own example
 * (SYS$EXAMPLES:LOGGER.C, read for the technique, not copied - see
 * PORTING.md section 13), which this probe follows over a literal reading
 * of the manual's "mechanism: by value" for that one field. */
int PTD$CREATE(unsigned short *chan, unsigned long acmode, void *charbuff,
               unsigned short bufflen, void *astadr, unsigned long astprm,
               unsigned long ast_acmode, void *inadr);
int PTD$READW(unsigned long efn, unsigned short chan, void *astadr,
              unsigned long astprm, void *readbuf, unsigned short readbuf_len);
int PTD$DELETE(unsigned short chan);

int SYS$GETDVIW(unsigned long efn, unsigned short chan, void *devnam,
                void *itmlst, void *iosb, void *astadr, unsigned long astprm,
                void *nullarg);
int SYS$CREPRC(unsigned long *pidadr, void *image, void *input, void *output,
               void *error, void *prvadr, void *quota, void *procname,
               unsigned long uic, long prio, void *itmlst, unsigned long flags);

struct getdvi_item { unsigned short buflen, itmcod; void *bufaddr; unsigned short *retlenaddr; };
struct iosb { short status; short count; long dev_depend; };

/* The page-aligned I/O buffer range PTD$CREATE's inadr requires: every
 * PTD$READ/PTD$WRITE buffer must fall inside it (see Appendix D.2 and
 * PORTING.md section 13). VAX pages are 512 bytes; a generous 4 extra
 * pages of slack guarantee room to align within this static array. */
#define PAGE_SIZE 512
#define IOBUF_PAGES 4
static char io_region_raw[(IOBUF_PAGES + 1) * PAGE_SIZE];

int main(void)
{
    unsigned short ft_chan = 0;
    int status;
    unsigned long inadr[2];
    unsigned long base, aligned_start;
    char devnam[65];
    unsigned short devnam_len = 0;
    struct getdvi_item item_list[2];
    unsigned long pid;
    char *readbuf;                 /* must fall inside the inadr range registered with
                                       PTD$CREATE below (Appendix D.2/D.4) - pointed into
                                       io_region_raw once aligned_start is computed, not a
                                       separate stack buffer (first attempt: ACCVIO). 4-byte
                                       status longword + up to 256 data bytes, per Appendix D.4 */
    struct dsc$descriptor_s image_dsc, io_dsc, procnam_dsc;
    static char image_str[] = "SYS$SYSTEM:LOGINOUT.EXE";
    static char procnam_str[] = "VAXSSH01";

    base = (unsigned long)io_region_raw;
    aligned_start = (base + PAGE_SIZE - 1) & ~((unsigned long)PAGE_SIZE - 1);
    readbuf = (char *)aligned_start;   /* reuse the same registered range for the read buffer */
    inadr[0] = aligned_start;
    inadr[1] = aligned_start + IOBUF_PAGES * PAGE_SIZE - 1;
    printf("io region: raw=%lx aligned=[%lx,%lx]\n", base, inadr[0], inadr[1]);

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

    /* Give LOGINOUT a moment to start and print its banner, then read it
     * back through the pty's master side. A real implementation reads
     * asynchronously (PTD$READ + AST); this probe just wants to see SOME
     * real LOGINOUT output come back, so a synchronous wait is fine here. */
    /* Loop several reads to assemble enough of LOGINOUT's real banner text
     * to see the "Username:" prompt itself, not just its first few bytes. */
    {
        int i;
        for (i = 0; i < 15; i++) {
            struct iosb *io = (struct iosb *)readbuf;
            int datalen;
            char *data = readbuf + 4;
            status = PTD$READW(0, ft_chan, 0, 0, readbuf, IOBUF_PAGES * PAGE_SIZE - 8);
            datalen = io->count;
            if (datalen < 0) datalen = 0;
            if (datalen > IOBUF_PAGES * PAGE_SIZE - 12) datalen = IOBUF_PAGES * PAGE_SIZE - 12;
            data[datalen] = '\0';
            printf("read %d: status=%%X%08lX iosb.status=%%X%04X count=%d data=[%s]\n",
                   i, (unsigned long)status, (unsigned)io->status, io->count, data);
            if (!(status & 1) || !(io->status & 1)) break;
            if (strstr(data, "Username")) break;
        }
    }

    PTD$DELETE(ft_chan);
    printf("RESULT: see above - looking for a real VMS banner/Username: text\n");
    return 1;
}
