/* vms_pty.h - VMS pseudo-terminal/process backend for Dropbear's session
 * channel code, replacing the Unix fork()+pty_allocate()+exec() model that
 * svr-chansession.c otherwise uses.
 *
 * Mechanism (proven standalone in probes_pty/pty_probe.c, pty_probe2.c and
 * pty_probe3.c, written up in PORTING.md sections 13-16): PTD$CREATE makes a
 * pty; SYS$CREPRC spawns a real LOGINOUT on its slave side, redirecting
 * LOGINOUT's SYS$INPUT/SYS$OUTPUT there - no fork() needed, since LOGINOUT
 * runs as a genuinely separate VMS process, not a child of a forked dropbear.
 * Async PTD$READ/PTD$WRITE with AST completion handlers move bytes in and
 * out; a loopback TCP socket pair stands in for a Unix self-pipe so the
 * existing select()-based channel I/O in common-channel.c notices pty
 * activity without any change to its own select()/FD_SET machinery - only
 * the actual byte-transfer calls (read()/write()/writev() on the channel's
 * fd) need a VMS-specific path, via vms_pty_read()/vms_pty_write() below.
 *
 * The real SSH user's own VMS password is never touched by this code or
 * seen by it: LOGINOUT's Username:/Password: prompts are just bytes flowing
 * through the pty like any other terminal output/input, typed by the actual
 * remote user over the SSH channel. (Contrast the standalone probes, which
 * had to stop at "Password:" themselves - there was no real user on the
 * other end for them.)
 */
#ifndef VMS_PTY_H_
#define VMS_PTY_H_

#ifdef __VMS

typedef struct VmsPty VmsPty;

/* Loopback TCP socket pair standing in for a Unix self-pipe - UCX's
 * select() rejects a non-socket fd (pipe()) mixed into the same fd_set as
 * a real socket ("socket operation on non-socket", confirmed directly:
 * common-session.c's ses.signal_pipe, a real pipe(), broke session_loop()'s
 * select() the moment a real connection's socket joined it in the same
 * fd_set - PORTING.md section 20). Used both for the pty channel's own
 * self-pipe (vms_pty_start(), above) and for ses.signal_pipe
 * (common-session.c), wherever a Unix self-pipe would otherwise need to be
 * select()'d alongside a real socket. Returns 0 on success. */
int vms_make_selfpipe(int *read_fd_out, int *write_fd_out);

/* Creates a pty (PTD$CREATE) and discovers its slave device name via
 * SYS$GETDVIW. devname must be a caller-owned buffer of at least 65 bytes;
 * on success it holds the NUL-terminated slave device spec (e.g. "_FTA5:").
 * Returns a handle, or NULL on failure (logged via dropbear_log). */
VmsPty *vms_pty_create(char *devname, unsigned devname_len);

/* Spawns LOGINOUT on the pty's slave device (SYS$CREPRC, SYS$INPUT/OUTPUT
 * redirected to it) and starts the async PTD$READ/self-pipe machinery.
 * Returns the self-pipe fd (to use as the channel's readfd AND writefd,
 * bidir_fd = 1 - see svr-chansession.c), or -1 on failure. */
int vms_pty_start(VmsPty *pty);

/* Mimics read(2) on a nonblocking fd: copies up to len bytes of pty output
 * into buf and drains the self-pipe. Returns >0 bytes copied, 0 on EOF
 * (pty/LOGINOUT gone - treat exactly like a Unix pty master read() EOF),
 * or -1 with errno set to EAGAIN if called when nothing is actually ready
 * (shouldn't normally happen - the self-pipe only signals after data is in
 * the ring buffer - but handled safely in case of a spurious wakeup). */
int vms_pty_read(VmsPty *pty, void *buf, unsigned len);

/* Mimics write(2) on a nonblocking fd: queues up to len bytes to the pty's
 * input via PTD$WRITE. Only one PTD$WRITE is kept in flight at a time
 * (simple, matches probes_pty/pty_probe2.c's proven usage); returns 0 (not
 * -1/EAGAIN) if a previous write hasn't completed yet - the caller's data
 * stays queued in its own buffer and writechannel() will retry on the next
 * event-loop pass, since the self-pipe fd used for writefd is always
 * select()-writable. Returns -1 on a real error. */
int vms_pty_write(VmsPty *pty, const void *buf, unsigned len);

/* True if vms_pty_write() would actually accept data right now (no
 * PTD$WRITE currently in flight). PORTING.md section 35: without this,
 * common-channel.c's setchannelfds() has no way to know a write would just
 * return 0 again, so it kept marking the self-pipe writefd select()-able
 * purely because it's a loopback socket (always kernel-writable) with
 * queued data - producing a genuine, continuous CPU busy-loop for the
 * entire time a slow/trickled sender keeps write_busy true, which on this
 * single-core VAX starved the newly-spawned LOGINOUT process of the CPU
 * time it needed to notice new input in real time. One of two real,
 * confirmed bugs behind the sections 27-33 real-login hang - see also
 * send_msg_channel_data()'s EAGAIN handling in common-channel.c, which
 * turned out to matter more. Not anything in VMS/PTD$ itself. */
int vms_pty_write_ready(VmsPty *pty);

/* Tears down the pty (PTD$DELETE - also cleanly terminates the spawned
 * LOGINOUT, confirmed in sections 14-16) and closes the self-pipe sockets.
 * Safe to call once eof/error has already been observed. */
void vms_pty_close(VmsPty *pty);

/* True once the read AST has seen the pty/LOGINOUT go away. There's no
 * SIGCHLD/waitpid() on VMS to notice a detached process exiting, so
 * svr-chansession.c's sesscheckclose() uses this (not a real exit status -
 * see PORTING.md section 17) to know when the session is over. */
int vms_pty_is_eof(VmsPty *pty);

/* The VMS pid SYS$CREPRC gave LOGINOUT, for logging/accounting - not a
 * Unix pid_t and nothing waits on it (see vms_pty_is_eof() above). */
unsigned long vms_pty_pid(VmsPty *pty);

#endif /* __VMS */
#endif /* VMS_PTY_H_ */
