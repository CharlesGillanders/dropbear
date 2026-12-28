/* vms_compat.h - small C-level gaps DEC C V6.4's own headers leave on VMS
 * 7.3, pulled in once from src/includes.h under #ifdef __VMS. See
 * vms/PORTING.md section 18.
 */
#ifndef VMS_COMPAT_H
#define VMS_COMPAT_H

/* <time.h> doesn't define struct timespec (no clock_gettime() either -
 * dbutil.c's gettime_wrapper() falls back to gettimeofday()+timeval, which
 * only ever needs tv_sec/tv_nsec here). */
struct timespec {
	time_t tv_sec;
	long   tv_nsec;
};

/* <sys/time.h> doesn't define suseconds_t (loginrec.h's struct logininfo). */
typedef long suseconds_t;

/* No <syslog.h> (probes/rtl/) - dbutil.c logs to a file instead of syslog()
 * (PORTING.md open item), but still compares/passes these priority
 * constants around, so the values themselves (standard syslog numbering)
 * are supplied here even though openlog()/syslog() themselves are not. */
#define LOG_EMERG   0
#define LOG_ALERT   1
#define LOG_CRIT    2
#define LOG_ERR     3
#define LOG_WARNING 4
#define LOG_NOTICE  5
#define LOG_INFO    6
#define LOG_DEBUG   7
/* LOG_PID/LOG_AUTHPRIV deliberately not defined: their only use
 * (dbutil.c's startsyslog/openlog call) is compiled out by DISABLE_SYSLOG,
 * and at least one already conflicts with a VAX C RTL header's own
 * definition (DEC C: "MACROREDEF"). */

/* <fcntl.h> has no O_NOFOLLOW (BSD-ism; no symlinks on VMS's ODS-2 anyway) -
 * dbutil.c's buf_writefile() ORs it into its open() flags. */
#define O_NOFOLLOW 0

/* This VAX's TCP/IP stack's <sys/socket.h> predates POSIX socklen_t - its
 * accept()/getsockname()/getpeername()/getsockopt() use a plain int length,
 * which is what socklen_t always was on every platform that has never
 * needed a wider one. */
typedef int socklen_t;

/* <netinet/tcp.h> doesn't exist (HAVE_NETINET_TCP_H never defined, src/
 * includes.h). 1 is TCP_NODELAY's value on every sockets stack this port
 * has checked (BSD-derived and Linux) - NOT independently confirmed against
 * this VAX's own TCP/IP Services headers. netio.c's set_sock_nodelay()
 * ignores setsockopt()'s return value, so a wrong value here degrades
 * silently to "Nagle's algorithm still on" rather than failing loudly;
 * worth confirming for real once a session is actually up and this can be
 * measured (PORTING.md open item), not a correctness/security risk either way. */
#define TCP_NODELAY 1

#ifdef VMS_NO_LONG_LONG
/* DEC C's uint64_t (vms/include/stdint.h) is a two-int struct - no numeric
 * literal can represent UINT64_MAX the way the GCC branch's #define does.
 * The struct's real field names/order (low word first) are
 * SYS$LIBRARY:DECC$RTLDEF.TLB(INTTYPES)'s __p1/__p2 - see PORTING.md section
 * 8's snprintf writeup, where the same layout was confirmed on the VAX. All
 * bits set in both words is UINT64_MAX; rsa.c's exponent-blinding countermeasure
 * is the only user in this build. */
static const uint64_t vms_uint64_max = { -1, -1 };
#define UINT64_MAX vms_uint64_max
#endif

/* vms_snprintf.c supplies the implementations (named plainly snprintf()/
 * vsnprintf(), not renamed) - DEC C has neither in its own headers, so
 * nothing declares them without this. */
int snprintf(char *str, size_t size, const char *format, ...);
int vsnprintf(char *str, size_t size, const char *format, va_list ap);

/* ---- SSH client support (vms/PORTING.md section 73) -------------------- */
/* No <termios.h>/<sys/ioctl.h> at all on this DEC C (confirmed: not even
 * parseable, let alone linkable - see PORTING.md section 73's probe), unlike
 * the server side, which never needed them (vms_pty.c talks to the pty
 * driver directly via IO$_SETMODE instead). src/cli-chansession.c's termios
 * code is only ever reached when a pty was actually requested
 * (cli_opts.wantpty, itself only true for an interactive -t session) - for
 * the non-pty one-shot client this port starts with, none of it runs, so
 * tcgetattr()/tcsetattr()/ioctl() below are compile-satisfying stubs only
 * (vms/vms_cli_tty.c), not yet real terminal control. The flag/VINTR-style
 * constant VALUES are placeholders (distinct bit positions/indices, nothing
 * more) - once a real $QIO/TT$-driver-based cli_tty_setup() exists, these
 * need real semantics to round-trip correctly into the SSH pty-req TTY_OP
 * encoding (termcodes.c); not attempted yet. */
struct termios {
	unsigned long c_iflag;
	unsigned long c_oflag;
	unsigned long c_cflag;
	unsigned long c_lflag;
	unsigned char c_cc[32];
};
struct winsize {
	unsigned short ws_row;
	unsigned short ws_col;
	unsigned short ws_xpixel;
	unsigned short ws_ypixel;
};
#define TIOCGWINSZ 0x5413

#define IGNPAR  0x0001
#define ISTRIP  0x0002
#define INLCR   0x0004
#define IGNCR   0x0008
#define ICRNL   0x0010
#define IXON    0x0020
#define IXANY   0x0040
#define IXOFF   0x0080
#define IUCLC   0x0100

#define ISIG    0x0001
#define ICANON  0x0002
#define ECHO    0x0004
#define ECHOE   0x0008
#define ECHOK   0x0010
#define ECHONL  0x0020
#define IEXTEN  0x0040

#define OPOST   0x0001

#define VINTR     0
#define VQUIT     1
#define VERASE    2
#define VKILL     3
#define VEOF      4
#define VEOL      5
#define VSTART    6
#define VSTOP     7
#define VSUSP     8
#define VREPRINT  9
#define VDISCARD  10
#define VWERASE   11
#define VLNEXT    12
#define VMIN      13
#define VTIME     14

#define TCSADRAIN 1

int tcgetattr(int fd, struct termios *tio);
int tcsetattr(int fd, int action, const struct termios *tio);
int ioctl(int fd, int request, ...);

#endif /* VMS_COMPAT_H */
