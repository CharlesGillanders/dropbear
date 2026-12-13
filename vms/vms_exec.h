/* vms_exec.h - VMS backend for non-pty SSH "exec"/"subsystem" channels
 * (PORTING.md sections 68/70): running a single caller-supplied DCL command
 * (no interactive pty) for an already-authenticated SSH session.
 *
 * Mechanism (proven first as a standalone probe, PORTING.md section 70,
 * before being wired in here): SYS$PERSONA_CREATE/_ASSUME switches this
 * process's own identity to the authenticated username (same proven
 * mechanism as vms_pty_start_pubkey() - sections 60-61), two plain
 * SYS$CREMBX mailboxes stand in for SYS$INPUT/SYS$OUTPUT (the standard VMS
 * "batch style" process I/O redirection - no PTD$/terminal emulation at
 * all, so none of the pty-specific echo/timing bugs in sections 27-38
 * apply here), and SYS$CREPRC spawns a real LOGINOUT.EXE under that
 * identity with PRC$M_NOUAF (no password dialog - the SSH session already
 * authenticated, whichever method it used). The caller's command text is
 * written as the first record into the input mailbox; any further bytes
 * the SSH channel carries (the client's own piped stdin, if any) are
 * forwarded verbatim as later records - DCL's SYS$INPUT reads them in
 * the same order a command that itself reads stdin would need, with no
 * special separation required (this was the whole question section 70's
 * probe answered: VMS's SYS$INPUT model already handles this, same as a
 * classic inline-data batch procedure).
 */
#ifndef VMS_EXEC_H_
#define VMS_EXEC_H_

#ifdef __VMS

typedef struct VmsExec VmsExec;

/* Starts a non-pty command execution for `username` (already authenticated
 * by SSH, whichever method - no password needed here, matching
 * vms_pty_start_pubkey()'s own reasoning). `command` is the exact command
 * string from the SSH "exec" request (or the mapped subsystem command, e.g.
 * sftp - PORTING.md section 68 on what a real sftp-server would still
 * need); it's written as the first input record, with a trailing newline
 * added if the caller's string doesn't already end in one. Returns the
 * self-pipe fd to use as the channel's bidir fd (like
 * vms_pty_start_pubkey()), or -1 on failure. On success, *exec_out holds
 * the handle for the other calls below. */
int vms_exec_start(const char *username, const char *command, VmsExec **exec_out);

/* Mimics read(2) on a nonblocking fd, exactly like vms_pty_read(): copies
 * up to len bytes of the spawned command's output, returns 0 on EOF (the
 * process exited - no real exit status, same caveat as vms_pty/PORTING.md
 * section 68's exit-status research), or -1/EAGAIN on a spurious wakeup. */
int vms_exec_read(VmsExec *exec, void *buf, unsigned len);

/* Mimics write(2): queues up to len bytes of the SSH channel's own stdin
 * data (if any) as the command's next SYS$INPUT record(s). Returns 0 (not
 * -1/EAGAIN) if a previous write hasn't completed yet - same convention as
 * vms_pty_write(). */
int vms_exec_write(VmsExec *exec, const void *buf, unsigned len);

/* True if vms_exec_write() would actually accept data right now - same
 * busy-loop-avoidance purpose as vms_pty_write_ready() (PORTING.md section
 * 35), needed for the identical reason: the self-pipe writefd is always
 * select()-writable regardless of whether a write is actually in flight. */
int vms_exec_write_ready(VmsExec *exec);

/* Call once the SSH channel's own stdin direction reaches EOF (the client
 * has no more data to send) - queues a trailing synthetic command so the
 * spawned LOGINOUT/DCL session actually terminates instead of sitting at a
 * "$" prompt forever waiting for input that will never come. Known
 * limitation (PORTING.md section 70): a client that never closes its
 * stdin (e.g. an interactive, non-piped invocation) won't trigger this,
 * so such a session only ends when the client itself disconnects - the
 * common scripted/automated `ssh host command` case (the actual motivating
 * use case) sends stdin EOF quickly, so this covers it. */
void vms_exec_send_eof(VmsExec *exec);

/* True once the spawned process has gone away (mailbox read EOF) - same
 * meaning and same caveat as vms_pty_is_eof(). */
int vms_exec_is_eof(VmsExec *exec);

/* The VMS pid SYS$CREPRC gave LOGINOUT, informational only (see
 * vms_pty_pid()'s own comment - nothing waits on it). */
unsigned long vms_exec_pid(VmsExec *exec);

/* Tears down both mailbox channels and the self-pipe. Safe to call once
 * eof/error has already been observed. */
void vms_exec_close(VmsExec *exec);

#endif /* __VMS */
#endif /* VMS_EXEC_H_ */
