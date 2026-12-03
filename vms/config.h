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
 * VMS, probes/rtl/) - never actually called here (NON_INETD_MODE 0 compiles
 * out svr-main.c's one call site), but would still need those symbols to
 * link. Defining HAVE_DAEMON skips compat.c's fallback body entirely. */
#define HAVE_DAEMON 1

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

/* DEC C's RTL <string.h> already declares basename() (with a different,
 * non-const first parameter) - compat.h's own extern for it conflicts
 * (DEC C: "NOTCOMPAT"). Use the RTL's. */
#define HAVE_BASENAME 1

#endif
