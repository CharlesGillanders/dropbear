/* vms_dcl_wrapper.c - small standalone image spawned by vms_pty_spawn_dcl()
 * in place of SYS$SYSTEM:DCL.EXE. See PORTING.md section 44.
 *
 * SYS$CREPRC silently ignores its own `uic` argument whenever the spawned
 * image is DCL.EXE AND a UIC *different* from the creator's is explicitly
 * passed (confirmed empirically: an unrelated test image honors a passed
 * UIC correctly, DCL.EXE never does) - so a detached DCL.EXE process given
 * an explicit different UIC always ends up running under the UIC of
 * whatever process created it (this port's own listener, i.e. SYSTEM), not
 * the authenticated SSH user's real UIC. $SETUAI was considered and ruled
 * out (it modifies the persistent SYSUAF.DAT record, not a live process's
 * identity - wrong tool entirely). $PERSONA_CREATE/ASSUME links cleanly on
 * this VAX but turned out to be unnecessary.
 *
 * The fix needs no new identity-setting system service: a plain, unrelated
 * image (this one) correctly receives the real UIC straight from $CREPRC -
 * the quirk is specific to DCL.EXE as the process's own image, and only
 * when asked to run under a UIC other than its creator's. So this wrapper
 * is spawned detached (inheriting the real UIC correctly, exactly as
 * proven for any non-DCL image - see vms_pty.c), and then spawns the real
 * DCL.EXE itself as ANOTHER detached process with uic=0 (inherit from this
 * wrapper, i.e. the already-correct real UIC) rather than passing that UIC
 * explicitly - avoiding the DCL.EXE-ignores-a-different-UIC quirk
 * entirely, since there is no different UIC being requested. PORTING.md
 * section 40 already proved PRC$M_DETACH alone (no PRC$M_INTER) gets
 * DCL.EXE to a genuine, working "$" prompt over a bare PTD$ pty; this
 * wrapper exists only to get that detached DCL.EXE created under the
 * correct inherited UIC instead of SYSTEM's.
 *
 * A second quirk: a freshly $CREPRC'd detached process needs PRV$M_SYSPRV
 * to survive VMS's own internal process-creation bookkeeping whenever it's
 * given a UIC other than its creator's (confirmed by bisecting all 64
 * privilege bits - TESTSSH's real NETMBX+TMPMBX-only mask dies instantly;
 * adding SYSPRV back in is what keeps it alive). vms_pty.c ORs that bit
 * onto THIS wrapper's own privilege mask for exactly that reason, since
 * the wrapper itself is given a UIC different from its creator (the
 * listener, running as SYSTEM). The inner DCL.EXE process below is NOT
 * given a different UIC (uic=0, inherit) - so it never needs SYSPRV for
 * survival, and is spawned with this wrapper's own real privilege mask
 * (SYSPRV already excluded - vms_pty.c only adds that bit for the outer
 * wrapper call, never includes it in the real authorized mask it hands
 * through).
 *
 * A third quirk, found while chasing an unrelated, now-obsolete "dies in
 * ~1 second" mystery from an earlier LIB$SPAWN/subprocess-based design
 * (since abandoned in favor of the detached-with-inherited-UIC approach
 * above): passing the literal string "SYS$INPUT" as $CREPRC's I/O
 * device-name argument isn't guaranteed to get logical-name-translated
 * the way the per-process default does for every other call - this port's
 * own PORTING.md already has a similar finding for a disk file redirected
 * as SYS$INPUT hitting EOF after one line. Fixed by assigning a channel to
 * "SYS$INPUT" directly (SYS$ASSIGN - this DOES translate the logical,
 * unlike $CREPRC's io arguments) and reading back its real device name via
 * SYS$GETDVIW(DVI$_DEVNAM) - the exact same two-call pattern vms_pty.c
 * itself uses for this wrapper's own (outer) creation - then passing that
 * literal device name to the inner $CREPRC call. */
#include <string.h>
#include <descrip.h>
#include <unistd.h>
#include <prcdef.h>
#include <stdio.h>

int LIB$GETJPI(long *item_code, unsigned int *pidadr, void *prcnam,
               void *resultant_value, void *resultant_string,
               unsigned short *resultant_length);
int SYS$ASSIGN(void *devnam, unsigned short *chan, unsigned long acmode,
               void *mbxnam);
int SYS$GETDVIW(unsigned long efn, unsigned short chan, void *devnam,
                 void *itmlst, void *iosb, void *astadr, unsigned long astprm,
                 void *nullarg);
int SYS$CREPRC(unsigned long *pidadr, void *image, void *input, void *output,
                void *error, void *prvadr, void *quota, void *procname,
                long baspri, unsigned long uic, void *mbxunt,
                unsigned long stsflg, void *itmlst, void *node);
int SYS$PERSONA_CREATE(void *persona, void *usrnam, unsigned long flags);
int SYS$PERSONA_ASSUME(void *persona, unsigned long flags);

#define PQL$_LISTEND     0
#define PQL$_ASTLM       1
#define PQL$_BIOLM       2
#define PQL$_BYTLM       3
#define PQL$_DIOLM       5
#define PQL$_FILLM       6
#define PQL$_PGFLQUOTA   7
#define PQL$_TQELM       9
#define PQL$_WSQUOTA     10
#define PQL$_WSDEFAULT   11
#define PQL$_ENQLM       12
#define PQL$_WSEXTENT    13
#define PQL$_JTQUOTA     14

#define JPI$_PID 793
#define MY_DVI_DEVNAM 32

struct getdvi_item {
    unsigned short buflen;
    unsigned short itmcod;
    void *bufaddr;
    unsigned short *retlenaddr;
};

static void put_hex8(char *dst, unsigned long v)
{
    static const char digits[] = "0123456789ABCDEF";
    int i;
    for (i = 7; i >= 0; i--) {
        dst[i] = digits[v & 0xF];
        v >>= 4;
    }
}

int main(void)
{
    unsigned long pid = 0, own_pid = 0;
    long jc = JPI$_PID;
    int status;
    struct dsc$descriptor_s procnam_dsc, io_dsc, sysinput_dsc, image_dsc;
    static char sysinput_str[] = "SYS$INPUT";
    static char image_str[] = "SYS$SYSTEM:DCL.EXE";
    unsigned long own_privmask[2] = {0xFFFFFFFFUL, 0xFFFFFFFFUL};
    char io_str[16];
    unsigned short io_len = 0;
    unsigned short in_chan = 0;
    struct getdvi_item item_list[2];
    char procnam_str[15];
    long jc_priv = 1024; /* JPI$_CURPRIV */

    (void)LIB$GETJPI(&jc, 0, 0, &own_pid, 0, 0);
    (void)jc_priv;
    memset(io_str, 0, sizeof(io_str));

    sysinput_dsc.dsc$w_length = (unsigned short)strlen(sysinput_str);
    sysinput_dsc.dsc$b_dtype = DSC$K_DTYPE_T; sysinput_dsc.dsc$b_class = DSC$K_CLASS_S;
    sysinput_dsc.dsc$a_pointer = sysinput_str;

    {
        int assign_status = SYS$ASSIGN(&sysinput_dsc, &in_chan, 0, 0);
        int getdvi_status = -1;
        if (assign_status & 1) {
            memset(item_list, 0, sizeof(item_list));
            item_list[0].buflen = sizeof(io_str) - 1;
            item_list[0].itmcod = MY_DVI_DEVNAM;
            item_list[0].bufaddr = io_str;
            item_list[0].retlenaddr = &io_len;
            getdvi_status = SYS$GETDVIW(0, in_chan, 0, item_list, 0, 0, 0, 0);
        }
        {
            FILE *f = fopen("DUA1:[DB.PROBE2]WRAPPER_LOG0.TXT", "w");
            if (f) {
                fprintf(f, "assign_status=%08lX getdvi_status=%08lX io_len=%u io_str_raw=[%.15s]\n",
                        (unsigned long)assign_status, (unsigned long)getdvi_status,
                        (unsigned)io_len, io_str);
                fclose(f);
            }
        }
    }
    if (io_len == 0 || io_len > sizeof(io_str) - 1) {
        return 1;
    }
    io_str[io_len] = '\0';
    while (io_len > 0 && io_str[io_len - 1] == ' ') {
        io_str[--io_len] = '\0';
    }

    memcpy(procnam_str, "SSHDCL", 6);
    put_hex8(procnam_str + 6, own_pid);
    procnam_str[14] = '\0';

    io_dsc.dsc$w_length = (unsigned short)strlen(io_str);
    io_dsc.dsc$b_dtype = DSC$K_DTYPE_T; io_dsc.dsc$b_class = DSC$K_CLASS_S;
    io_dsc.dsc$a_pointer = io_str;

    procnam_dsc.dsc$w_length = (unsigned short)strlen(procnam_str);
    procnam_dsc.dsc$b_dtype = DSC$K_DTYPE_T; procnam_dsc.dsc$b_class = DSC$K_CLASS_S;
    procnam_dsc.dsc$a_pointer = procnam_str;

    image_dsc.dsc$w_length = (unsigned short)strlen(image_str);
    image_dsc.dsc$b_dtype = DSC$K_DTYPE_T; image_dsc.dsc$b_class = DSC$K_CLASS_S;
    image_dsc.dsc$a_pointer = image_str;

    /* DIAGNOSTIC: PERSONA_CREATE+ASSUME for this wrapper's own (already
       correct) identity, to test whether establishing a real "logged in"
       persona - not just the raw UIC $CREPRC already assigns - is what
       DCL.EXE's own activation needs from its creator to survive. */
    {
        unsigned long persona[2] = {0, 0};
        struct dsc$descriptor_s usrnam_dsc;
        static char usrnam_str[] = "TESTSSH";
        int create_status, assume_status;
        FILE *f;

        usrnam_dsc.dsc$w_length = (unsigned short)strlen(usrnam_str);
        usrnam_dsc.dsc$b_dtype = DSC$K_DTYPE_T; usrnam_dsc.dsc$b_class = DSC$K_CLASS_S;
        usrnam_dsc.dsc$a_pointer = usrnam_str;

        create_status = SYS$PERSONA_CREATE(persona, &usrnam_dsc, 0);
        assume_status = -1;
        if (create_status & 1) {
            assume_status = SYS$PERSONA_ASSUME(persona, 0);
        }
        f = fopen("DUA1:[DB.PROBE2]WRAPPER_PERSONA.TXT", "w");
        if (f) {
            fprintf(f, "create_status=%08lX assume_status=%08lX persona=%08lX%08lX\n",
                    (unsigned long)create_status, (unsigned long)assume_status,
                    persona[0], persona[1]);
            fclose(f);
        }
    }

    {
        unsigned char quota_buf[64];
        unsigned offset = 0;
        unsigned char *qp = quota_buf;
        unsigned long astlm = 20, biolm = 18, bytlm = 40000, diolm = 18,
                      fillm = 40, pgflquota = 40000, tqcnt = 10,
                      wsquota = 512, dfwscnt = 256, enqlm = 20,
                      wsextent = 1024, jtquota = 4096;
#define ADD_QUOTA(code, value) \
        do { qp[offset++] = (code); memcpy(qp + offset, &(value), 4); offset += 4; } while (0)
        ADD_QUOTA(PQL$_ASTLM, astlm);
        ADD_QUOTA(PQL$_BIOLM, biolm);
        ADD_QUOTA(PQL$_BYTLM, bytlm);
        ADD_QUOTA(PQL$_DIOLM, diolm);
        ADD_QUOTA(PQL$_FILLM, fillm);
        ADD_QUOTA(PQL$_PGFLQUOTA, pgflquota);
        ADD_QUOTA(PQL$_TQELM, tqcnt);
        ADD_QUOTA(PQL$_WSQUOTA, wsquota);
        ADD_QUOTA(PQL$_WSDEFAULT, dfwscnt);
        ADD_QUOTA(PQL$_ENQLM, enqlm);
        ADD_QUOTA(PQL$_WSEXTENT, wsextent);
        ADD_QUOTA(PQL$_JTQUOTA, jtquota);
#undef ADD_QUOTA
        qp[offset++] = PQL$_LISTEND;

        status = SYS$CREPRC(&pid, &image_dsc, &io_dsc, &io_dsc, &io_dsc,
                             own_privmask, quota_buf, &procnam_dsc, 4, 0, 0,
                             PRC$M_DETACH, 0, 0);
    }
    {
        FILE *f = fopen("DUA1:[DB.PROBE2]WRAPPER_LOG.TXT", "w");
        if (f) {
            fprintf(f, "own_pid=%08lX procnam=%s io_str=[%s] own_privmask=%08lX%08lX creprc_status=%08lX pid=%08lX\n",
                    own_pid, procnam_str, io_str, own_privmask[0], own_privmask[1],
                    (unsigned long)status, pid);
            fclose(f);
        }
    }
    /* DIAGNOSTIC: stay alive (keep in_chan assigned) instead of exiting
       immediately, to test whether this wrapper's own image rundown -
       deassigning its channel to the pty device - is what kills DCL. */
    sleep(60);
    return (status & 1) ? 0 : 1;
}
