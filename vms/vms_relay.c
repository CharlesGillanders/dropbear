/* vms_relay.c - PORTING.md section 67: multi-session support.
 *
 * Background: this port's listener serves exactly one connection at a time
 * (NON_INETD_MODE + DEBUG_NOFORK, since there's no fork() - PORTING.md
 * section 20), restarted by an external DCL loop after each session ends.
 * Section 66 found that a detached worker process CAN receive a live
 * connection (a handed-off socket, or a plain VMS mailbox - both proven),
 * but Dropbear's shared select()-based event loop can't run on a handed-off
 * fd of either kind: select()/getsockname()/decc$get_sdc() all reject it
 * with ENOTSOCK, because on this platform select() only ever works on a
 * socket descriptor the CALLING process created itself via its own
 * socket()/accept()/connect() call.
 *
 * The fix used here avoids that limitation entirely instead of working
 * around it: rather than handing the real client socket (or a mailbox) to
 * the worker, the listener opens a throwaway loopback TCP listening socket
 * on 127.0.0.1 (an ephemeral port), detach-launches a worker process, and
 * the WORKER connects() to that port ITSELF, in its own code - exactly the
 * case already proven to work normally with select() (section 66's own
 * "a socket this process creates and accepts/connects itself" finding).
 * From the worker's point of view this loopback socket IS just a normal,
 * self-created socket fd, so svr_session() and the whole of
 * common-channel.c/common-session.c run completely unmodified - no changes
 * to any shared, non-VMS-specific code at all.
 *
 * The listener accept()s the worker's loopback connection (getting a second
 * self-created socket, also perfectly select()-able in the listener's own
 * process) and from then on just relays raw bytes between the real client
 * socket and the loopback socket, multiplexed into its own single select()
 * loop alongside the main listening socket - so it's free to accept new
 * connections (and relay existing ones) while any number of workers are
 * mid-session. See svr-main.c's #ifdef __VMS block in main_noinetd() for
 * the relay bookkeeping and byte-shuffling itself; this file only has the
 * two small VMS-specific primitives either side of that loopback socket
 * needs: launching the worker, and (in the worker) discovering which port
 * to connect to.
 *
 * Passing the port number to the worker: SYS$CREPRC gives a brand new
 * process no command-line argv (that's a DCL-foreign-command convenience,
 * not something $CREPRC itself provides), and job logicals don't help
 * either - PRC$M_DETACH creates a genuinely separate job, so the worker
 * doesn't inherit the listener's LNM$JOB table (confirmed the hard way,
 * this session: an earlier draft of this design tried exactly that and the
 * worker's SYS$TRNLNM came back SS$_NOLOGNAM). The fix: encode the port
 * directly in the worker's own process name ("SSHWxxxx", xxxx = 4 hex
 * digits), which $CREPRC takes as a plain argument and which the worker can
 * read back about itself via LIB$GETJPI(JPI$_PRCNAM) - no logicals, no
 * shared job state, and it is naturally unique per connection (VMS process
 * names are unique system-wide), so concurrent connections never collide
 * launching each other's workers. JPI$_PRCNAM's real value (796) was
 * extracted from <jpidef.h> on the VAX, not guessed, matching this
 * project's standing convention; LIB$GETJPI's string-output calling
 * convention was verified with a throwaway test program before use here. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <descrip.h>
#include <ssdef.h>
#include <prcdef.h>

#ifndef PRC$M_NOUAF
#define PRC$M_NOUAF 0x40
#endif

#define JPI_PRCNAM 796

int LIB$GETJPI(long *item_code, unsigned int *pidadr, void *prcnam,
               void *resultant_value, void *resultant_string,
               unsigned short *resultant_length);
int SYS$CREPRC(unsigned long *pidadr, void *image, void *input, void *output,
               void *error, void *prvadr, void *quota, void *procname,
               unsigned long uic, long prio, void *itmlst, unsigned long flags);

/* Hardcoded, matching vms/vms_detach_launch.c's own precedent of hardcoding
 * the image path it launches rather than deriving it at runtime. */
static const char worker_image[] = "DUA1:[DB.OBJ]DROPBEAR.EXE";
static const char worker_log[] = "DUA1:[DB]DROPBEAR_WORKERS.LOG";

int vms_relay_worker_port(void)
{
	long jc = JPI_PRCNAM;
	struct dsc$descriptor_s str_dsc;
	char buf[16];
	unsigned short retlen = 0;
	int status;
	unsigned int port;

	memset(buf, 0, sizeof(buf));
	str_dsc.dsc$w_length = sizeof(buf) - 1;
	str_dsc.dsc$b_dtype = DSC$K_DTYPE_T;
	str_dsc.dsc$b_class = DSC$K_CLASS_S;
	str_dsc.dsc$a_pointer = buf;

	status = LIB$GETJPI(&jc, 0, 0, 0, &str_dsc, &retlen);
	if (!(status & 1) || retlen != 8) {
		return -1;
	}
	buf[retlen] = '\0';

	if (strncmp(buf, "SSHW", 4) != 0) {
		return -1;
	}
	if (sscanf(buf + 4, "%4x", &port) != 1) {
		return -1;
	}
	return (int)port;
}

int vms_relay_launch_worker(int port)
{
	struct dsc$descriptor_s image_dsc, io_dsc, procnam_dsc;
	char procnam_str[9];
	unsigned long pid = 0;
	int status;

	/* 4 hex digits: ports are 16-bit, so this always fits exactly. */
	sprintf(procnam_str, "SSHW%04X", (unsigned int)port & 0xFFFF);

	image_dsc.dsc$w_length = (unsigned short)strlen(worker_image);
	image_dsc.dsc$b_dtype = DSC$K_DTYPE_T;
	image_dsc.dsc$b_class = DSC$K_CLASS_S;
	image_dsc.dsc$a_pointer = (void *)worker_image;

	io_dsc.dsc$w_length = (unsigned short)strlen(worker_log);
	io_dsc.dsc$b_dtype = DSC$K_DTYPE_T;
	io_dsc.dsc$b_class = DSC$K_CLASS_S;
	io_dsc.dsc$a_pointer = (void *)worker_log;

	procnam_dsc.dsc$w_length = (unsigned short)strlen(procnam_str);
	procnam_dsc.dsc$b_dtype = DSC$K_DTYPE_T;
	procnam_dsc.dsc$b_class = DSC$K_CLASS_S;
	procnam_dsc.dsc$a_pointer = procnam_str;

	status = SYS$CREPRC(&pid, &image_dsc, 0, &io_dsc, &io_dsc, 0, 0,
	                     &procnam_dsc, 0, 4, 0,
	                     PRC$M_DETACH | PRC$M_NOUAF);

	return (status & 1) ? 0 : -1;
}
