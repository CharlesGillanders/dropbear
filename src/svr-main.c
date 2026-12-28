/*
 * Dropbear - a SSH2 server
 * 
 * Copyright (c) 2002-2006 Matt Johnston
 * All rights reserved.
 * 
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 * 
 * The above copyright notice and this permission notice shall be included in
 * all copies or substantial portions of the Software.
 * 
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE. */

#include "includes.h"
#include "dbutil.h"
#include "session.h"
#include "buffer.h"
#include "signkey.h"
#include "runopts.h"
#include "dbrandom.h"
#include "crypto_desc.h"

#ifdef __VMS
#include "vms_pty.h"
#include "vms_relay.h"
#endif

static size_t listensockets(int *sock, size_t sockcount, int *maxfd);
static void sigchld_handler(int dummy);
static void sigsegv_handler(int);
static void sigintterm_handler(int fish);
static void main_inetd(void);
static void main_noinetd(int argc, char ** argv, const char* multipath);
static void commonsetup(void);
#ifdef __VMS
static void vms_relay_run_worker(int port) ATTRIB_NORETURN;
#endif

#if defined(DBMULTI_dropbear) || !DROPBEAR_MULTI
#if defined(DBMULTI_dropbear) && DROPBEAR_MULTI
int dropbear_main(int argc, char ** argv, const char* multipath)
#else
int main(int argc, char ** argv)
#endif
{
#if !DROPBEAR_MULTI
	const char* multipath = NULL;
#endif

	_dropbear_exit = svr_dropbear_exit;
	_dropbear_log = svr_dropbear_log;

	disallow_core();

	if (argc < 1) {
		dropbear_exit("Bad argc");
	}

#ifdef __VMS
	/* Multi-session support (PORTING.md section 67): SYS$CREPRC gives this
	 * process no real argv, so a relay worker launched by
	 * vms_relay_launch_worker() can't be told "run normally" via a flag -
	 * it's identified by its own process name instead (set by the
	 * launcher), checked here before svr_getopts() ever looks at argv. */
	{
		int relay_port = vms_relay_worker_port();
		if (relay_port >= 0) {
			vms_relay_run_worker(relay_port);
			/* notreached */
		}
	}
#endif

	/* get commandline options */
	svr_getopts(argc, argv);

#if INETD_MODE
	/* service program mode */
	if (svr_opts.inetdmode) {
		main_inetd();
		/* notreached */
	}
#endif

#if DROPBEAR_DO_REEXEC
	if (svr_opts.reexec_childpipe >= 0) {
#ifdef PR_SET_NAME
		/* Fix the "Name:" in /proc/pid/status, otherwise it's
		a FD number from fexecve.
		Failure doesn't really matter, it's mostly aesthetic */
		prctl(PR_SET_NAME, basename(argv[0]), 0, 0);
#endif
		main_inetd();
		/* notreached */
	}
#endif

#if NON_INETD_MODE
	main_noinetd(argc, argv, multipath);
	/* notreached */
#endif

	dropbear_exit("Compiled without normal mode, can't run without -i\n");
	return -1;
}
#endif

#if INETD_MODE || DROPBEAR_DO_REEXEC
static void main_inetd() {
	char *host, *port = NULL;

	/* Set up handlers, syslog */
	commonsetup();

	seedrandom();

	if (svr_opts.reexec_childpipe < 0) {
#ifdef __VMS
		/* UCX's auxiliary server hands the connection to this process as
		 * SYS$INPUT/SYS$OUTPUT (fd 0/1) - plain read()/write() on them
		 * work fine (that's all svr_session() below needs), but UCX's
		 * getsockname() doesn't recognise that inherited channel as a
		 * socket ("invalid i/o channel") - confirmed on a real inbound
		 * connection, PORTING.md section 19. Just skip the source-address
		 * log line; nothing else in this function needs it. */
#else
		/* In case our inetd was lax in logging source addresses */
		get_socket_address(0, NULL, NULL, &host, &port, 0);
			if (strchr(host, ':') != NULL) {
				dropbear_log(LOG_INFO, "Child connection from [%s]:%s", host, port);
			} else {
				dropbear_log(LOG_INFO, "Child connection from %s:%s", host, port);
			}

		m_free(host);
		m_free(port);
#endif

		/* Don't check the return value - it may just fail since inetd has
		 * already done setsid() after forking (xinetd on Darwin appears to do
		 * this */
#ifndef __VMS
		setsid();
#endif
		/* No setsid()/process groups on VMS (probes/rtl/) - SYS$CREPRC's
		 * own process is independent of ours regardless (PORTING.md
		 * section 17), so there's nothing to detach from here either. */
	}

	/* -1 for childpipe in the inetd case is discarded */
	svr_session(0, svr_opts.reexec_childpipe);

	/* notreached */
}
#endif /* INETD_MODE */

#ifdef __VMS
/* Multi-session support (PORTING.md section 67). Runs in a freshly
 * SYS$CREPRC'd detached worker process: connect()s back to the listener's
 * throwaway loopback socket (a socket THIS process creates itself, so
 * select() etc. behave completely normally on it - see vms_relay.c for why
 * that distinction matters) and then runs the exact same svr_session() the
 * non-VMS inetd path already uses. No command-line options are available
 * (svr_getopts() is skipped entirely for a worker - see main() above), so
 * this relies only on svr_opts' built-in defaults (host key paths etc.),
 * same as every other VMS invocation that passes "-F -R" for little other
 * reason. childpipe is passed as -1: the MAX_UNAUTH_CLIENTS/per-IP
 * preauth-count throttle that childpipe otherwise supports is a listener
 * mechanism that doesn't apply once the session has already moved to its
 * own worker process - m_close(-1) in svr-auth.c is a safe no-op. */
static void vms_relay_run_worker(int port) {
	int sock;
	struct sockaddr_in addr;

	/* svr_getopts() never runs for a worker (see the comment above this
	 * function), so the channel flow-control/housekeeping defaults it
	 * would normally set into opts are otherwise left at their
	 * zero-initialised default - in particular opts.recv_window=0, which
	 * the server then advertises as the client's send window in every
	 * channel open confirmation, permanently blocking all client-to-
	 * server channel data (local keystrokes in an interactive session)
	 * with no way to ever open back up. Server-to-client data is
	 * unaffected (that direction's window comes from the client's own
	 * open request instead), which is why this was never caught by
	 * exec-mode or banner-only testing - only interactive typing
	 * exercises it. */
	opts.recv_window = DEFAULT_RECV_WINDOW;
	opts.keepalive_secs = DEFAULT_KEEPALIVE;
	opts.idle_timeout_secs = DEFAULT_IDLE_TIMEOUT;
	opts.max_duration_secs = DEFAULT_MAX_DURATION;

	commonsetup();
	seedrandom();

	sock = socket(AF_INET, SOCK_STREAM, 0);
	if (sock < 0) {
		dropbear_exit("vms relay worker: socket() failed");
	}
	memset(&addr, 0, sizeof(addr));
	addr.sin_family = AF_INET;
	addr.sin_addr.s_addr = htonl(0x7F000001); /* 127.0.0.1 */
	addr.sin_port = htons((unsigned short)port);

	if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
		dropbear_exit("vms relay worker: connect() to loopback port %d failed", port);
	}

	svr_session(sock, -1);
	/* notreached */
}
#endif /* __VMS */

#if NON_INETD_MODE
static void main_noinetd(int argc, char ** argv, const char* multipath) {
	fd_set fds;
	unsigned int i, j;
	int val;
	int maxsock = -1;
	int listensocks[MAX_LISTEN_ADDR];
	size_t listensockcount = 0;
	FILE *pidfile = NULL;
	int execfd = -1;

	int childpipes[MAX_UNAUTH_CLIENTS];
	char * preauth_addrs[MAX_UNAUTH_CLIENTS];

	int childsock;
	int childpipe[2];

#ifdef __VMS
	/* Multi-session support (PORTING.md section 67): each slot is one live
	 * session being relayed between the real client socket and the
	 * loopback socket its detached worker connected with. Both fds are
	 * ones THIS process (the listener) created itself (accept()/accept()),
	 * so select() on them is exactly as well-behaved as on listensocks[]
	 * below - the worker is the one using the "process creates its own
	 * socket" trick, not the listener, but the listener benefits from the
	 * same rule for its half of each pair. */
#define VMS_MAX_RELAYS MAX_UNAUTH_CLIENTS
	struct {
		int client_sock;
		int relay_sock;
	} vms_relays[VMS_MAX_RELAYS];
	unsigned int vms_relay_count = 0;
#endif

	(void)argc;
	(void)argv;
	(void)multipath;

	/* Note: commonsetup() must happen before we daemon()ise. Otherwise
	   daemon() will chdir("/"), and we won't be able to find local-dir
	   hostkeys. */
	commonsetup();

	/* sockets to identify pre-authenticated clients */
	for (i = 0; i < MAX_UNAUTH_CLIENTS; i++) {
		childpipes[i] = -1;
	}
	memset(preauth_addrs, 0x0, sizeof(preauth_addrs));

#ifdef __VMS
	for (i = 0; i < VMS_MAX_RELAYS; i++) {
		vms_relays[i].client_sock = -1;
		vms_relays[i].relay_sock = -1;
	}
#endif

	/* Set up the listening sockets */
	listensockcount = listensockets(listensocks, MAX_LISTEN_ADDR, &maxsock);
	if (listensockcount == 0)
	{
		dropbear_exit("No listening ports available.");
	}

	for (i = 0; i < listensockcount; i++) {
		dropbear_fd_set(listensocks[i], &fds);
	}

#if DROPBEAR_DO_REEXEC
	if (multipath) {
		execfd = open(multipath, O_CLOEXEC|O_RDONLY);
	} else {
		execfd = open(argv[0], O_CLOEXEC|O_RDONLY);
	}
	if (execfd < 0) {
		/* Just fallback to straight fork */
		TRACE(("Couldn't open own binary %s, disabling re-exec: %s", argv[0], strerror(errno)))
	}
#endif

	/* fork */
	if (svr_opts.forkbg) {
		int closefds = 0;
#if !DEBUG_TRACE
		if (!opts.usingsyslog) {
			closefds = 1;
		}
#endif
		if (daemon(0, closefds) < 0) {
			dropbear_exit("Failed to daemonize: %s", strerror(errno));
		}
	}

	/* should be done after syslog is working */
	if (svr_opts.forkbg) {
		dropbear_log(LOG_INFO, "Running in background");
	} else {
		dropbear_log(LOG_INFO, "Not backgrounding");
	}

	/* create a PID file so that we can be killed easily */
	pidfile = fopen(svr_opts.pidfile, "w");
	if (pidfile) {
		fprintf(pidfile, "%d\n", getpid());
		fclose(pidfile);
	}

	/* incoming connection select loop */
	for(;;) {

		DROPBEAR_FD_ZERO(&fds);

		/* listening sockets */
		for (i = 0; i < listensockcount; i++) {
			dropbear_fd_set(listensocks[i], &fds);
		}

		/* pre-authentication clients */
		for (i = 0; i < MAX_UNAUTH_CLIENTS; i++) {
			if (childpipes[i] >= 0) {
				dropbear_fd_set(childpipes[i], &fds);
				maxsock = MAX(maxsock, childpipes[i]);
			}
		}

#ifdef __VMS
		/* active relayed sessions (PORTING.md section 67) */
		for (i = 0; i < VMS_MAX_RELAYS; i++) {
			if (vms_relays[i].client_sock >= 0) {
				dropbear_fd_set(vms_relays[i].client_sock, &fds);
				dropbear_fd_set(vms_relays[i].relay_sock, &fds);
				maxsock = MAX(maxsock, vms_relays[i].client_sock);
				maxsock = MAX(maxsock, vms_relays[i].relay_sock);
			}
		}
#endif

		val = select(maxsock+1, &fds, NULL, NULL, NULL);

		if (ses.exitflag) {
			unlink(svr_opts.pidfile);
			dropbear_close("Terminated by signal");
		}

		if (val == 0) {
			/* timeout reached - shouldn't happen. eh */
			continue;
		}

		if (val < 0) {
			if (errno == EINTR) {
				continue;
			}
			dropbear_exit("Listening socket error");
		}

		/* close fds which have been authed or closed - svr-auth.c handles
		 * closing the auth sockets on success */
		for (i = 0; i < MAX_UNAUTH_CLIENTS; i++) {
			if (childpipes[i] >= 0 && FD_ISSET(childpipes[i], &fds)) {
				m_close(childpipes[i]);
				childpipes[i] = -1;
				m_free(preauth_addrs[i]);
			}
		}

#ifdef __VMS
		/* Shuffle bytes for every active relayed session (section 67). A
		 * read returning 0 or -1 on either side of a pair means that side
		 * is gone - close both fds and free the slot; a clean client
		 * disconnect and a worker crash look the same here, which is
		 * fine, both mean "end this relay". */
		for (i = 0; i < VMS_MAX_RELAYS; i++) {
			char relaybuf[4096];
			ssize_t n;

			if (vms_relays[i].client_sock < 0) {
				continue;
			}

			if (FD_ISSET(vms_relays[i].client_sock, &fds)) {
				n = read(vms_relays[i].client_sock, relaybuf, sizeof(relaybuf));
				/* UCX's select() can report a socket readable when a
				 * subsequent read() still returns EAGAIN (the same spurious-
				 * readable quirk already worked around for channel fds in
				 * common-channel.c's send_msg_channel_data()) - a real
				 * client is still there, so don't tear down the relay for
				 * it, just leave the byte(s) for the next select() pass. */
				if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
					/* fall through, nothing to relay this pass */
				} else if (n <= 0 || write(vms_relays[i].relay_sock, relaybuf, n) != n) {
					m_close(vms_relays[i].client_sock);
					m_close(vms_relays[i].relay_sock);
					vms_relays[i].client_sock = -1;
					vms_relays[i].relay_sock = -1;
					vms_relay_count--;
					continue;
				}
			}

			if (FD_ISSET(vms_relays[i].relay_sock, &fds)) {
				n = read(vms_relays[i].relay_sock, relaybuf, sizeof(relaybuf));
				if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
					/* see matching comment above */
				} else if (n <= 0 || write(vms_relays[i].client_sock, relaybuf, n) != n) {
					m_close(vms_relays[i].client_sock);
					m_close(vms_relays[i].relay_sock);
					vms_relays[i].client_sock = -1;
					vms_relays[i].relay_sock = -1;
					vms_relay_count--;
					continue;
				}
			}
		}
#endif

		/* handle each socket which has something to say */
		for (i = 0; i < listensockcount; i++) {
			size_t num_unauthed_for_addr = 0;
			size_t num_unauthed_total = 0;
			char *remote_host = NULL, *remote_port = NULL;
			pid_t fork_ret = 0;
			size_t conn_idx = 0;
			struct sockaddr_storage remoteaddr;
			socklen_t remoteaddrlen;

			if (!FD_ISSET(listensocks[i], &fds))
				continue;

#ifdef __VMS
			/* UCX's accept() rejects an *addrlen input bigger than it
			 * expects for the address family ("invalid buffer length",
			 * confirmed directly - probes_pty/probe_accept.c, PORTING.md
			 * section 20) - sizeof(remoteaddr) is sizeof(struct
			 * sockaddr_storage), fake-rfc2553.h's 128-byte placeholder,
			 * much bigger than the real struct sockaddr_in (16 bytes)
			 * this port actually uses (IPv4 only throughout). */
			remoteaddrlen = sizeof(struct sockaddr_in);
#else
			remoteaddrlen = sizeof(remoteaddr);
#endif
			childsock = accept(listensocks[i],
					(struct sockaddr*)&remoteaddr, &remoteaddrlen);

			if (childsock < 0) {
				/* accept failed */
				continue;
			}

			/* Limit the number of unauthenticated connections per IP */
			getaddrstring(&remoteaddr, &remote_host, NULL, 0);

#ifdef __VMS
			/* Multi-session support (PORTING.md section 67): each
			 * connection gets its own detached worker process instead of
			 * running inline, so there's no per-connection pipe/fork here
			 * at all - just a cap on total concurrent sessions. (The
			 * original per-source-IP granularity isn't replicated yet;
			 * flagged as a known simplification, not a correctness gap -
			 * it's strictly more concurrency than the single-connection
			 * status quo this phase replaces.) */
			if (vms_relay_count >= VMS_MAX_RELAYS) {
				dropbear_log(LOG_WARNING, "Too many concurrent sessions, rejecting %s", remote_host);
				goto out;
			}

			seedrandom();

			{
				int relay_listen, relay_sock, relay_port;
				struct sockaddr_in relay_addr;
				int relay_addrlen = sizeof(relay_addr);
				fd_set relay_fds;
				struct timeval relay_tv;

				relay_listen = socket(AF_INET, SOCK_STREAM, 0);
				if (relay_listen < 0) {
					dropbear_log(LOG_WARNING, "vms relay: socket() failed");
					goto out;
				}
				memset(&relay_addr, 0, sizeof(relay_addr));
				relay_addr.sin_family = AF_INET;
				relay_addr.sin_addr.s_addr = htonl(0x7F000001); /* 127.0.0.1 */
				relay_addr.sin_port = 0;
				if (bind(relay_listen, (struct sockaddr*)&relay_addr, sizeof(relay_addr)) < 0
						|| listen(relay_listen, 1) < 0
						|| getsockname(relay_listen, (struct sockaddr*)&relay_addr, &relay_addrlen) < 0) {
					dropbear_log(LOG_WARNING, "vms relay: loopback setup failed");
					m_close(relay_listen);
					goto out;
				}
				relay_port = ntohs(relay_addr.sin_port);

				if (vms_relay_launch_worker(relay_port) < 0) {
					dropbear_log(LOG_WARNING, "vms relay: failed to launch worker");
					m_close(relay_listen);
					goto out;
				}

				/* Bound the wait for the just-launched worker's own
				 * connect() - process creation/image activation is the
				 * only thing this blocks on, not the session itself. */
				DROPBEAR_FD_ZERO(&relay_fds);
				dropbear_fd_set(relay_listen, &relay_fds);
				relay_tv.tv_sec = 15;
				relay_tv.tv_usec = 0;
				if (select(relay_listen + 1, &relay_fds, NULL, NULL, &relay_tv) <= 0) {
					dropbear_log(LOG_WARNING, "vms relay: worker never connected back");
					m_close(relay_listen);
					goto out;
				}
				relay_sock = accept(relay_listen, (struct sockaddr*)&relay_addr, &relay_addrlen);
				m_close(relay_listen);
				if (relay_sock < 0) {
					dropbear_log(LOG_WARNING, "vms relay: accept() of worker failed");
					goto out;
				}

				for (j = 0; j < VMS_MAX_RELAYS; j++) {
					if (vms_relays[j].client_sock < 0) {
						break;
					}
				}
				vms_relays[j].client_sock = childsock;
				vms_relays[j].relay_sock = relay_sock;
				vms_relay_count++;
				maxsock = MAX(maxsock, MAX(childsock, relay_sock));

				if (strchr(remote_host, ':') != NULL) {
					dropbear_log(LOG_INFO, "Connection from [%s] handed to worker", remote_host);
				} else {
					dropbear_log(LOG_INFO, "Connection from %s handed to worker", remote_host);
				}
				m_free(remote_host);
				remote_host = NULL;
			}
			continue;
#else
			num_unauthed_for_addr = 0;
			num_unauthed_total = 0;
			for (j = 0; j < MAX_UNAUTH_CLIENTS; j++) {
				if (childpipes[j] >= 0) {
					num_unauthed_total++;
					if (strcmp(remote_host, preauth_addrs[j]) == 0) {
						num_unauthed_for_addr++;
					}
				} else {
					/* a free slot */
					conn_idx = j;
				}
			}

			if (num_unauthed_total >= MAX_UNAUTH_CLIENTS
					|| num_unauthed_for_addr >= MAX_UNAUTH_PER_IP) {
				goto out;
			}

			seedrandom();

			if (pipe(childpipe) < 0) {
				TRACE(("error creating child pipe"))
				goto out;
			}

#if DEBUG_NOFORK
			fork_ret = 0;
#else
			fork_ret = fork();
#endif
			if (fork_ret < 0) {
				dropbear_log(LOG_WARNING, "Error forking: %s", strerror(errno));
				goto out;
			}

			addrandom((void*)&fork_ret, sizeof(fork_ret));

			if (fork_ret > 0) {

				/* parent */
				childpipes[conn_idx] = childpipe[0];
				m_close(childpipe[1]);
				preauth_addrs[conn_idx] = remote_host;
				remote_host = NULL;

			} else {

				/* child */
				getaddrstring(&remoteaddr, NULL, &remote_port, 0);
				if (strchr(remote_host, ':') != NULL) {
					dropbear_log(LOG_INFO, "Child connection from [%s]:%s", remote_host, remote_port);
				} else {
					dropbear_log(LOG_INFO, "Child connection from %s:%s", remote_host, remote_port);
				}

				m_free(remote_host);
				m_free(remote_port);

#if !DEBUG_NOFORK
				if (setsid() < 0) {
					dropbear_exit("setsid: %s", strerror(errno));
				}
#endif

				/* make sure we close sockets */
				for (j = 0; j < listensockcount; j++) {
					m_close(listensocks[j]);
				}

				m_close(childpipe[0]);

				if (execfd >= 0) {
#if DROPBEAR_DO_REEXEC
					/* Add "-2 childpipe[1]" to the args and re-execute ourself. */
					char **new_argv = m_malloc(sizeof(char*) * (argc+4));
					char buf[10];
					int pos0 = 0, new_argc = argc+2;

					/* We need to specially handle "dropbearmulti dropbear". */
					if (multipath) {
						new_argv[0] = (char*)multipath;
						pos0 = 1;
						new_argc++;
					}

					memcpy(&new_argv[pos0], argv, sizeof(char*) * argc);
					new_argv[new_argc-2] = "-2";
					snprintf(buf, sizeof(buf), "%d", childpipe[1]);
					new_argv[new_argc-1] = buf;
					new_argv[new_argc] = NULL;

					if ((dup2(childsock, STDIN_FILENO) < 0)) {
						dropbear_exit("dup2 failed: %s", strerror(errno));
					}
					if (fcntl(childsock, F_SETFD, FD_CLOEXEC) < 0) {
						TRACE(("cloexec for childsock %d failed: %s", childsock, strerror(errno)))
					}
					/* Re-execute ourself */
					fexecve(execfd, new_argv, environ);
					/* Not reached on success */

					/* Fall back on plain fork otherwise.
					 * To be removed in future once re-exec has been well tested */
					dropbear_log(LOG_WARNING, "fexecve failed, disabling re-exec: %s", strerror(errno));
					m_close(STDIN_FILENO);
					m_free(new_argv);
#endif /* DROPBEAR_DO_REEXEC */
				}

				/* start the session */
				svr_session(childsock, childpipe[1]);
				/* don't return */
				dropbear_assert(0);
			}
#endif /* __VMS */

out:
			/* This section is important for the parent too */
			m_close(childsock);
			if (remote_host) {
				m_free(remote_host);
			}
		}
	} /* for(;;) loop */

	/* don't reach here */
}
#endif /* NON_INETD_MODE */


/* catch + reap zombie children */
static void sigchld_handler(int UNUSED(unused)) {
	struct sigaction sa_chld;

	const int saved_errno = errno;

	while(waitpid(-1, NULL, WNOHANG) > 0) {}

	sa_chld.sa_handler = sigchld_handler;
	sa_chld.sa_flags = SA_NOCLDSTOP;
	sigemptyset(&sa_chld.sa_mask);
	if (sigaction(SIGCHLD, &sa_chld, NULL) < 0) {
		dropbear_exit("signal() error");
	}
	errno = saved_errno;
}

/* catch any segvs */
static void sigsegv_handler(int UNUSED(unused)) {
	int i;
	const char *msg = "Aiee, segfault! You should probably report "
			"this as a bug to the developer\n";
	i = write(STDERR_FILENO, msg, strlen(msg));
	/* ignore short writes */
	(void)i;
	_exit(EXIT_FAILURE);
}

/* catch ctrl-c or sigterm */
static void sigintterm_handler(int UNUSED(unused)) {

	ses.exitflag = 1;
}

/* Things used by inetd and non-inetd modes */
static void commonsetup() {

	struct sigaction sa_chld;
#ifndef DISABLE_SYSLOG
	if (opts.usingsyslog) {
		startsyslog(PROGNAME);
	}
#endif

	/* set up cleanup handler */
	if (signal(SIGINT, sigintterm_handler) == SIG_ERR || 
#ifndef DEBUG_VALGRIND
		signal(SIGTERM, sigintterm_handler) == SIG_ERR ||
#endif
		signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
		dropbear_exit("signal() error");
	}

	/* catch and reap zombie children */
	sa_chld.sa_handler = sigchld_handler;
	sa_chld.sa_flags = SA_NOCLDSTOP;
	sigemptyset(&sa_chld.sa_mask);
	if (sigaction(SIGCHLD, &sa_chld, NULL) < 0) {
		dropbear_exit("signal() error");
	}
	if (signal(SIGSEGV, sigsegv_handler) == SIG_ERR) {
		dropbear_exit("signal() error");
	}

	crypto_init();

	/* Now we can setup the hostkeys - needs to be after logging is on,
	 * otherwise we might end up blatting error messages to the socket */
	load_all_hostkeys();
}

/* Set up listening sockets for all the requested ports */
static size_t listensockets(int *socks, size_t sockcount, int *maxfd) {

	unsigned int i, n;
	char* errstring = NULL;
	size_t sockpos = 0;
	int nsock;

	TRACE(("listensockets: %d to try", svr_opts.portcount))

	for (i = 0; i < svr_opts.portcount; i++) {

		TRACE(("listening on '%s:%s'", svr_opts.addresses[i], svr_opts.ports[i]))

		nsock = dropbear_listen(svr_opts.addresses[i], svr_opts.ports[i], &socks[sockpos], 
				sockcount - sockpos,
				&errstring, maxfd, svr_opts.interface);

		if (nsock < 0) {
			dropbear_log(LOG_WARNING, "Failed listening on '%s': %s", 
							svr_opts.ports[i], errstring);
			m_free(errstring);
			continue;
		}

		for (n = 0; n < (unsigned int)nsock; n++) {
			int sock = socks[sockpos + n];
			set_sock_priority(sock, DROPBEAR_PRIO_LOWDELAY);
#if DROPBEAR_SERVER_TCP_FAST_OPEN
			set_listen_fast_open(sock);
#endif
		}

		sockpos += nsock;

	}
	return sockpos;
}
