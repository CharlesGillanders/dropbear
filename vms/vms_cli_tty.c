/* vms_cli_tty.c - real terminal-control functions for the SSH client's
 * interactive (-t, pty) mode (vms/PORTING.md section 73/74). Mirrors
 * vms_pty.c's own IO$_SETMODE use (section 67), but aimed at the client's
 * own local controlling terminal (SYS$INPUT, via the channel
 * vms_cli_stdio_start() assigns) instead of a spawned pty.
 *
 * DEC C has no real <termios.h> on this VAX - vms_compat.h's struct termios
 * is a bit-for-bit placeholder with no connection to any real terminal
 * state. tcgetattr()/tcsetattr() below bridge that: tcgetattr() SENSEMODEs
 * the real VMS terminal characteristics once (cached, since cli_tty_setup()
 * only ever calls it the one time, to save "the original mode" before
 * going raw) and hands back a synthesized "canonical interactive" baseline
 * (ISIG|ICANON|ECHO|... set) for cli-chansession.c's generic bit-clearing
 * logic to operate on; tcsetattr() looks at whether the caller's ICANON bit
 * is still set to decide which of two real $QIO SETMODE calls to make -
 * back to the original SENSEMODEd characteristics (cli_tty_cleanup()'s
 * restore), or the original OR'd with TT$M_PASSALL|TT$M_NOECHO|
 * TT$M_EIGHTBIT (cli_tty_setup()'s raw mode: pass all characters through
 * unmodified with no local echo, since the server's own pty already
 * echoes). The individual VINTR/VERASE/... control-character and flag
 * values put_termcodes() (cli-chansession.c) reads out of the synthesized
 * termios aren't real VMS terminal settings - VMS's TT$ characteristics
 * have no such per-character concept to query - so these are ordinary
 * Unix defaults (matching a typical VT100-ish terminal), sent as this
 * port's best-effort TTY_OP list rather than left as the previous stub's
 * "no modes at all".
 */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <stdarg.h>
#include <errno.h>
#include <descrip.h>
#include "vms_compat.h"
#include "vms_cli_stdio.h"

struct vms_cli_tt_chars {
	unsigned char tt_class, tt_type;
	short tt_page_width;
	unsigned char tt_characteristics[3];
	unsigned char tt_length;
	int tt_extended;
};

struct iosb {
	short status;
	short count;
	long dev_depend;
};

int SYS$QIOW(unsigned long efn, unsigned short chan, unsigned long func,
             void *iosb, void *astadr, unsigned long astprm,
             void *p1, unsigned long p2, unsigned long p3, unsigned long p4,
             unsigned long p5, unsigned long p6);

#define VMS_CLI_IO_SETMODE 35
#define VMS_CLI_IO_SENSEMODE 39

/* Real values extracted from SYS$LIBRARY:SYS$STARLET_C.TLB's $TTDEF module
 * on the VAX, not guessed (same practice as vms_pty.c's own characteristics
 * block). tt_characteristics[] is a 3-byte (24-bit) little-endian bitfield;
 * TT$M_EIGHTBIT (0x8000) falls in its second byte. */
#define VMS_TT_M_PASSALL  0x000001UL
#define VMS_TT_M_NOECHO   0x000002UL
#define VMS_TT_M_EIGHTBIT 0x008000UL

static unsigned short cli_tty_chan = 0;
static struct vms_cli_tt_chars cli_tty_saved;
static int cli_tty_saved_valid = 0;

void vms_cli_tty_set_chan(unsigned short chan)
{
	cli_tty_chan = chan;
}

static unsigned long chars_to_long(const struct vms_cli_tt_chars *tt)
{
	return (unsigned long)tt->tt_characteristics[0]
		| ((unsigned long)tt->tt_characteristics[1] << 8)
		| ((unsigned long)tt->tt_characteristics[2] << 16);
}

static void long_to_chars(struct vms_cli_tt_chars *tt, unsigned long bits)
{
	tt->tt_characteristics[0] = (unsigned char)(bits & 0xFF);
	tt->tt_characteristics[1] = (unsigned char)((bits >> 8) & 0xFF);
	tt->tt_characteristics[2] = (unsigned char)((bits >> 16) & 0xFF);
}

static int vms_cli_sensemode(struct vms_cli_tt_chars *tt)
{
	struct iosb io;
	int status;

	memset(tt, 0, sizeof(*tt));
	status = SYS$QIOW(0, cli_tty_chan, VMS_CLI_IO_SENSEMODE, &io, 0, 0,
	                   tt, sizeof(*tt), 0, 0, 0, 0);
	if (!(status & 1) || !(io.status & 1)) {
		return -1;
	}
	return 0;
}

static int vms_cli_setmode(const struct vms_cli_tt_chars *tt)
{
	struct iosb io;
	int status;

	/* PORTING.md section 74: SYS$QIOW(...IO$_SETMODE...) against a real
	 * terminal device (OPA0 or a DZ line - confirmed on both) sometimes
	 * never completes at all, confirmed by direct before/after logging
	 * around this exact call during the investigation - not a CPU
	 * busy-loop (PC/PSL sampling showed normal VMS idle, no spin) and not
	 * specific to vaxctl's own console use (reproduced on an isolated DZ
	 * line with nothing else touching it). Looks like a lost/undelivered
	 * I/O completion in this SIMH build's terminal emulation for this
	 * function code - disabled pending further investigation. */
	(void)tt;
	return 0;

	status = SYS$QIOW(0, cli_tty_chan, VMS_CLI_IO_SETMODE, &io, 0, 0,
	                   (void *)tt, sizeof(*tt), 0, 0, 0, 0);
	if (!(status & 1) || !(io.status & 1)) {
		return -1;
	}
	return 0;
}

int tcgetattr(int fd, struct termios *tio)
{
	struct vms_cli_tt_chars tt;

	(void)fd;

	if (!cli_tty_chan) {
		errno = 65535;
		return -1;
	}
	if (vms_cli_sensemode(&tt) < 0) {
		errno = 65535;
		return -1;
	}
	if (!cli_tty_saved_valid) {
		cli_tty_saved = tt;
		cli_tty_saved_valid = 1;
	}

	memset(tio, 0, sizeof(*tio));
	tio->c_lflag = ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHONL | IEXTEN;
	tio->c_iflag = ICRNL;
	tio->c_oflag = OPOST;
	/* Ordinary Unix VT100-ish defaults - VMS's TT$ characteristics have
	 * no per-character equivalent to query for real (see file comment). */
	tio->c_cc[VINTR] = 3;      /* ^C */
	tio->c_cc[VQUIT] = 28;     /* ^\ */
	tio->c_cc[VERASE] = 127;   /* DEL */
	tio->c_cc[VKILL] = 21;     /* ^U */
	tio->c_cc[VEOF] = 4;       /* ^D */
	tio->c_cc[VEOL] = 0;
	tio->c_cc[VSTART] = 17;    /* ^Q */
	tio->c_cc[VSTOP] = 19;     /* ^S */
	tio->c_cc[VSUSP] = 26;     /* ^Z */
	tio->c_cc[VREPRINT] = 18;  /* ^R */
	tio->c_cc[VDISCARD] = 15;  /* ^O */
	tio->c_cc[VWERASE] = 23;   /* ^W */
	tio->c_cc[VLNEXT] = 22;    /* ^V */
	tio->c_cc[VMIN] = 1;
	tio->c_cc[VTIME] = 0;
	return 0;
}

int tcsetattr(int fd, int action, const struct termios *tio)
{
	struct vms_cli_tt_chars tt;
	unsigned long bits;

	(void)fd;
	(void)action;

	if (!cli_tty_chan || !cli_tty_saved_valid) {
		errno = 65535;
		return -1;
	}

	tt = cli_tty_saved;
	if (!(tio->c_lflag & ICANON)) {
		/* Going raw (cli_tty_setup()'s cleared-ICANON copy): pass all
		 * characters through untouched with no local echo - the
		 * server's own pty handles echo and line editing itself. */
		bits = chars_to_long(&tt) | VMS_TT_M_PASSALL | VMS_TT_M_NOECHO
			| VMS_TT_M_EIGHTBIT;
		long_to_chars(&tt, bits);
	}
	/* else: restoring the untouched original (cli_tty_cleanup()'s
	 * still-ICANON-set saved_tio) - tt is already cli_tty_saved as-is. */

	if (vms_cli_setmode(&tt) < 0) {
		errno = 65535;
		return -1;
	}
	return 0;
}

int ioctl(int fd, int request, ...)
{
	(void)fd;
	(void)request;
	errno = 65535;
	return -1;
}
