/* vms_detach_launch.c - PORTING.md section 61: starts the Dropbear listener
 * loop as a genuinely DETACHED process (its own job, a single process) -
 * replacing DROPBEAR_STARTUP.COM's old DCL `SPAWN/NOWAIT`, which always
 * creates a SUBPROCESS of whatever job is running at the time (the
 * interactive SYSTEM login SYLOGIN.COM runs under). That mattered for a
 * real reason, not just tidiness: section 60's pubkey-no-password
 * mechanism needs SYS$PERSONA_ASSUME, which VMS correctly refuses
 * (SS$_NOCHJIB, "more than one process in job") whenever the calling
 * process shares its job with anything else - exactly what the listener
 * always was under the old SPAWN-based startup, confirmed by a real failed
 * end-to-end test (section 61).
 *
 * Mechanism: SYS$CREPRC(LOGINOUT.EXE, PRC$M_DETACH|PRC$M_NOUAF) - the exact
 * same combination sections 60/61 proved gives a real DCL session with no
 * password prompt, inheriting the CREATOR's identity (this program's own,
 * i.e. SYSTEM, since DROPBEAR_STARTUP.COM runs as SYSTEM) - but this time
 * the result is a detached process in its own job, not a subprocess, so
 * anything IT later does with $PERSONA_ASSUME for an authenticated SSH
 * user won't hit the same restriction. SYS$INPUT is redirected straight to
 * DROPBEAR_LISTEN_LOOP.COM itself: once LOGINOUT hands off to DCL (no
 * interactive dialog, matching section 60/61), DCL reads its *top-level*
 * command input from there - the same "a batch job's SYS$INPUT is its own
 * submitted command file" idiom VMS batch queues use internally, with
 * $CREPRC supplying the same primitive directly since this system's batch
 * queue manager is disabled (`SHOW QUEUE/BATCH` -> %JBC-E-JOBQUEDIS,
 * confirmed in section 20). No "@" needed - this *is* the top-level input
 * stream, identical in effect to a batch job's.
 *
 * Takes two command-line arguments: the command-procedure file to use as
 * the new detached process's SYS$INPUT, and the output/error log file.
 * Prints the resulting status and pid (informational only - nothing waits
 * on it, matching this project's existing detached-process conventions). */
#include <stdio.h>
#include <string.h>
#include <descrip.h>
#include <ssdef.h>
#include <prcdef.h>

#ifndef PRC$M_NOUAF
#define PRC$M_NOUAF 0x40
#endif

int SYS$CREPRC(unsigned long *pidadr, void *image, void *input, void *output,
               void *error, void *prvadr, void *quota, void *procname,
               unsigned long uic, long prio, void *itmlst, unsigned long flags);

int main(int argc, char **argv)
{
    struct dsc$descriptor_s image_dsc, input_dsc, output_dsc, procnam_dsc;
    static char image_str[] = "SYS$SYSTEM:LOGINOUT.EXE";
    static char procnam_str[] = "DROPBEAR_SSH";
    unsigned long pid = 0;
    int status;

    if (argc < 3) {
        printf("usage: %s <input-command-file> <output-log-file>\n", argv[0]);
        return 0x10000002;
    }

    image_dsc.dsc$w_length = (unsigned short)strlen(image_str);
    image_dsc.dsc$b_dtype = DSC$K_DTYPE_T; image_dsc.dsc$b_class = DSC$K_CLASS_S;
    image_dsc.dsc$a_pointer = image_str;

    input_dsc.dsc$w_length = (unsigned short)strlen(argv[1]);
    input_dsc.dsc$b_dtype = DSC$K_DTYPE_T; input_dsc.dsc$b_class = DSC$K_CLASS_S;
    input_dsc.dsc$a_pointer = argv[1];

    output_dsc.dsc$w_length = (unsigned short)strlen(argv[2]);
    output_dsc.dsc$b_dtype = DSC$K_DTYPE_T; output_dsc.dsc$b_class = DSC$K_CLASS_S;
    output_dsc.dsc$a_pointer = argv[2];

    procnam_dsc.dsc$w_length = (unsigned short)strlen(procnam_str);
    procnam_dsc.dsc$b_dtype = DSC$K_DTYPE_T; procnam_dsc.dsc$b_class = DSC$K_CLASS_S;
    procnam_dsc.dsc$a_pointer = procnam_str;

    status = SYS$CREPRC(&pid, &image_dsc, &input_dsc, &output_dsc, &output_dsc,
                         0, 0, &procnam_dsc, 0, 0, 0,
                         PRC$M_DETACH | PRC$M_NOUAF);

    printf("vms_detach_launch: SYS$CREPRC status=%%X%08lX pid=%%X%08lX\n",
           (unsigned long)status, pid);

    return (status & 1) ? 1 : 0x10000002;
}
