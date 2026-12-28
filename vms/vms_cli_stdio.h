/* vms_cli_stdio.h - VMS async local terminal I/O for the SSH client's own
 * stdin/stdout. See vms_cli_stdio.c and PORTING.md section 73 for the
 * design: VMS's UCX select() can't mix a real socket fd with the console
 * device fd, so channel->readfd/writefd point at a loopback-socket
 * self-pipe instead, with the real transfer done out-of-band through
 * these functions - same shape as vms_pty.h/vms_exec.h.
 */
#ifndef VMS_CLI_STDIO_H
#define VMS_CLI_STDIO_H

#ifdef __VMS

struct VmsCliStdio;
typedef struct VmsCliStdio VmsCliStdio;

/* Assigns channels to SYS$INPUT/SYS$OUTPUT, queues the first async read,
 * and returns a loopback-socket self-pipe fd (for both channel->readfd
 * and channel->writefd) on success, or -1 on failure. */
int vms_cli_stdio_start(VmsCliStdio **stdio_out);

/* Drains the self-pipe and copies out up to len bytes from the read-side
 * ring buffer. Returns the byte count, 0 on EOF, or -1/EAGAIN if nothing
 * is available yet (not an error - mirrors vms_pty_read()/vms_exec_read()). */
int vms_cli_stdio_read(VmsCliStdio *stdio, void *buf, unsigned len);

/* Queues an async write if one isn't already in flight. Returns the byte
 * count queued (may be less than len), or -1/EAGAIN if a write is still
 * busy - the caller is expected to retry once write_ready() is true. */
int vms_cli_stdio_write(VmsCliStdio *stdio, const void *buf, unsigned len);

int vms_cli_stdio_write_ready(VmsCliStdio *stdio);

void vms_cli_stdio_close(VmsCliStdio *stdio);

/* vms_cli_tty.c - hands it the SYS$INPUT channel so its real $QIO
 * SETMODE/SENSEMODE-based tcgetattr()/tcsetattr() (section 74) has
 * something to act on. */
void vms_cli_tty_set_chan(unsigned short chan);

#endif /* __VMS */

#endif /* VMS_CLI_STDIO_H */
