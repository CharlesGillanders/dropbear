/* config.h for OpenVMS VAX 7.3 (hand-written; there is no autoconf on VMS).
 * Phase 2 (crypto build) needs almost nothing from here; the DEC C platform
 * layer in Phase 3 will add HAVE_* entries as each function is checked
 * against the RTL probe (probes/rtl/: 88 present, 36 missing).
 */
#ifndef VMS_CONFIG_H
#define VMS_CONFIG_H

#define BUNDLED_LIBTOM 1
#define DISABLE_ZLIB 1
#define DISABLE_SYSLOG 1 /* no <syslog.h> on VMS, probes/rtl/ - skips startsyslog() */

/* compat.c's own daemon() fallback calls fork()/setsid() (neither exists on
 * VMS, probes/rtl/) and would need those symbols to link. NON_INETD_MODE
 * (section 20) does call daemon() once at startup unless given -F, so it
 * needs a real symbol - compat.c itself now has a VMS-specific no-op
 * version (#ifdef __VMS, ahead of the HAVE_DAEMON-guarded fallback), so
 * HAVE_DAEMON is deliberately NOT defined here (it would skip that too). */

/* Phase 3 (section 18): HAVE_* entries added as the DEC C server build
 * surfaces each one for real - see vms/PORTING.md. Discovered empirically,
 * not assumed from the RTL probe table (which only checked function
 * presence, not these struct/header questions).
 */

/* This VAX's TCP/IP stack's own <netdb.h>/<sys/socket.h> already declare
 * struct in6_addr/sockaddr_in6/sockaddr_storage - fake-rfc2553.h must not
 * redefine them (DEC C: "struct ... is redefined"). */
#define HAVE_NETDB_H 1
#define HAVE_STRUCT_IN6_ADDR 1
#define HAVE_STRUCT_SOCKADDR_IN6 1
#define HAVE_STRUCT_ADDRINFO 1
/* HAVE_STRUCT_SOCKADDR_STORAGE deliberately NOT defined: this VAX's own
 * <sys/socket.h> only forward-declares struct sockaddr_storage (DEC C:
 * "incomplete type" wherever a member of it is actually used, e.g.
 * loginrec.h's union login_netinfo) - fake-rfc2553.h's own complete
 * definition (processed later, from includes.h) is needed instead. */

/* UCX's accept()/getnameinfo() etc reject an *addrlen input bigger than
 * what they expect for the real address family - confirmed directly on
 * accept() ("invalid buffer length" - probes_pty/probe_accept.c, PORTING.md
 * section 20) - sizeof(struct sockaddr_storage) (fake-rfc2553.h's 128-byte
 * placeholder) is much bigger than struct sockaddr_in (16 bytes), the only
 * family this IPv4-only port ever actually uses. netio.c's getaddrstring()
 * already has a built-in accommodation for exactly this - cap the length
 * passed to getnameinfo() down to sizeof(sockaddr_in)/sockaddr_in6 once
 * ss_family is known - it just needs this define to switch it on. */
#define HAVE_STRUCT_SOCKADDR_STORAGE_SS_FAMILY 1

/* DEC C's RTL <string.h> already declares basename() (with a different,
 * non-const first parameter) - compat.h's own extern for it conflicts
 * (DEC C: "NOTCOMPAT"). Use the RTL's. */
#define HAVE_BASENAME 1

#endif
