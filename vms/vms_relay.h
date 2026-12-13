/* vms_relay.h - multi-session support (PORTING.md section 67). See
 * vms_relay.c for the design. */
#ifndef VMS_RELAY_H
#define VMS_RELAY_H

/* Call once near the very top of main(), before svr_getopts(). Returns the
 * loopback port this process should connect() to if it is a relay worker
 * (its own process name was set by vms_relay_launch_worker() below), or -1
 * if this is a normal listener invocation. */
int vms_relay_worker_port(void);

/* Listener side: detach-launch another copy of this same DROPBEAR.EXE image
 * as a relay worker that will connect() back to 127.0.0.1:port. Returns 0
 * on success, -1 on failure (logged via dropbear_log by the caller). */
int vms_relay_launch_worker(int port);

#endif
