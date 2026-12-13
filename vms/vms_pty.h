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

/* PORTING.md section 60: for a session already authenticated via SSH
 * pubkey (no VMS password involved anywhere) - skips vms_pty_start()'s own
 * prelogin Username:/Password: collection entirely and spawns LOGINOUT
 * directly under the given, already-authenticated username, with no VMS
 * password dialog at all. Mechanism (verified end to end against TESTSSH,
 * probes_pty/pty_probe24.c and pty_probe26.c): SYS$PERSONA_CREATE/_ASSUME
 * switches this process's own identity to `username` first, so the
 * following SYS$CREPRC(LOGINOUT.EXE, PRC$M_DETACH|PRC$M_NOUAF) - no
 * PRC$M_INTER, which is what forces the interactive login dialog
 * regardless of persona/NOUAF - inherits that identity directly; the
 * persona is reverted/deleted again right after SYS$CREPRC returns (the
 * child process's identity is fixed at creation time, so this process
 * doesn't need to stay impersonated any longer than the call itself).
 * Returns the self-pipe fd like vms_pty_start(), or -1 on failure
 * (SYS$PERSONA_CREATE/_ASSUME or SYS$CREPRC itself failing - logged via
 * dropbear_log either way). */
int vms_pty_start_pubkey(VmsPty *pty, const char *username);

/* PORTING.md section 65: for a session already authenticated via SSH
 * password auth (vms_verify_password() already confirmed the credentials
 * for real, against a disposable LOGINOUT) - skips vms_pty_start()'s own
 * synthetic Username:/Password: prelogin collector entirely (the user
 * already proved the password once; asking again over the pty would be
 * the old, redundant "double login") and spawns the real session's
 * LOGINOUT directly, pre-staged with the same credentials, exactly like
 * vms_pty_spawn_loginout() does. Returns the self-pipe fd like
 * vms_pty_start()/vms_pty_start_pubkey(), or -1 on failure. */
int vms_pty_start_password(VmsPty *pty, const char *username, const char *password);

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

/* Real terminal resize (PORTING.md section 67/Phase 2): IO$_SETMODE with
 * updated width/height on the pty's own channel. width is terminal columns,
 * height is terminal rows (note the order - matches sessionwinchange()'s
 * own termc/termr naming, not pty_change_window_size()'s row-then-col Unix
 * convention). Returns 0 on success, -1 on failure (logged via TRACE only -
 * a failed resize isn't worth disconnecting over). */
int vms_pty_set_winsize(VmsPty *pty, int width, int height);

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

/* PORTING.md section 65: verifies a single SSH password attempt by
 * spawning a disposable LOGINOUT.EXE (the same proven mechanism as
 * vms_pty_start(), including the Bug A credential pre-staging workaround)
 * against username/password, watching for a genuine "$" prompt (success)
 * vs LOGINOUT's own rejection or a timeout (failure), then tearing the
 * process down either way - it never becomes a real session. Called from
 * svr_auth_password() during the SSH auth phase, before any channel/pty
 * exists for the connection; blocks the caller (acceptable - this port
 * serves one connection at a time, NON_INETD_MODE). Returns 1 if VMS
 * accepted the credentials, 0 otherwise (wrong password, locked account,
 * spawn failure, or timeout - all just "no" to the SSH client, which
 * retries normally like any other SSH server). */
int vms_verify_password(const char *username, const char *password);

#endif /* __VMS */
#endif /* VMS_PTY_H_ */
