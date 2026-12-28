/* localoptions.h - OpenVMS VAX profile for the vaxsim Dropbear port.
 *
 * Server only, restricted to algorithms that a VAX can run and that a current
 * OpenSSH client still accepts:
 *   kex      diffie-hellman-group14-sha256
 *   hostkey  rsa-sha2-256
 *   cipher   aes128-ctr
 *   mac      hmac-sha2-256
 * Everything else (curve25519, ECDSA/ECDH, Ed25519, ChaCha20-Poly1305, SHA-512,
 * post-quantum kex, all forwarding) is disabled. Copy into the build directory;
 * the Makefile then defines LOCALOPTIONS_H_EXISTS.
 */
#ifndef VMS_LOCALOPTIONS_H
#define VMS_LOCALOPTIONS_H

/* ---- ciphers ---------------------------------------------------------- */
#define DROPBEAR_AES128              1
#define DROPBEAR_AES256              0
#define DROPBEAR_3DES                0
#define DROPBEAR_CHACHA20POLY1305    0
#define DROPBEAR_ENABLE_CTR_MODE     1
#define DROPBEAR_ENABLE_CBC_MODE     0
#define DROPBEAR_ENABLE_GCM_MODE     0

/* ---- MACs ------------------------------------------------------------- */
#define DROPBEAR_SHA1_HMAC           0
#define DROPBEAR_SHA2_256_HMAC       1
#define DROPBEAR_SHA2_512_HMAC       0
#define DROPBEAR_SHA1_96_HMAC        0

/* ---- host keys -------------------------------------------------------- */
#define DROPBEAR_RSA                 1
#define DROPBEAR_RSA_SHA1            0
#define DROPBEAR_DSS                 0
#define DROPBEAR_ECDSA               0
#define DROPBEAR_ED25519             0
#define DROPBEAR_SK_KEYS             0
#define DROPBEAR_DEFAULT_RSA_SIZE    2048

/* ---- key exchange ----------------------------------------------------- */
#define DROPBEAR_DH_GROUP14_SHA1     0
#define DROPBEAR_DH_GROUP14_SHA256   1
#define DROPBEAR_DH_GROUP16          0
#define DROPBEAR_CURVE25519          0
#define DROPBEAR_SNTRUP761           0
#define DROPBEAR_MLKEM768            0
#define DROPBEAR_ECDH                0
#define DROPBEAR_DH_GROUP1           0
#define DROPBEAR_DH_GROUP1_CLIENTONLY 0

/* ---- speed on slow machines (see vms/PORTING.md section 8) ------------- */
/* 512-bit DH exponents: >= 3x the 2x-strength rule of RFC 3526 for group14 */
#define DROPBEAR_DH_PRIV_BITS        512
#define DROPBEAR_RSA_CRT             1

/* ---- forwarding: none (v1) -------------------------------------------- */
#define DROPBEAR_X11FWD              0
#define DROPBEAR_SVR_LOCALTCPFWD     0
#define DROPBEAR_SVR_REMOTETCPFWD    0
#define DROPBEAR_SVR_LOCALSTREAMFWD  0
#define DROPBEAR_SVR_REMOTESTREAMFWD 0
#define DROPBEAR_SVR_AGENTFWD        0
#define DROPBEAR_CLI_LOCALTCPFWD     0
#define DROPBEAR_CLI_REMOTETCPFWD    0
#define DROPBEAR_CLI_AGENTFWD        0
#define DROPBEAR_CLI_PROXYCMD        0
#define DROPBEAR_CLI_NETCAT          0

/* ---- authentication --------------------------------------------------- */
/* PORTING.md section 65: real SSH password auth, checked via a disposable
   per-attempt LOGINOUT.EXE spawn (vms_verify_password(), vms_pty.c) - gives
   normal SSH accept/reject-and-retry semantics. Pubkey auth (section 60-62)
   remains the no-VMS-password-needed path when a key is set up. */
#define DROPBEAR_SVR_PASSWORD_AUTH   1
#define DROPBEAR_SVR_PAM_AUTH        0
#define DROPBEAR_SVR_PUBKEY_AUTH     1
#define DROPBEAR_SVR_PUBKEY_OPTIONS  0

/* ---- SSH client (PORTING.md section 73) -------------------------------- */
/* Pubkey-only for now: getpass() doesn't exist on this DEC C RTL at all (no
 * link symbol, confirmed by probe) and DROPBEAR_CLI_PASSWORD_AUTH is what
 * gates every call site (cli-auth.c/cli-authpasswd.c) - turning it off
 * removes the problem entirely rather than needing a stub, and the
 * project's existing RSA key infrastructure (signkey.c, already built)
 * covers client auth without it. A real VMS no-echo-read replacement for
 * getpass() is a separate, later piece of work if client-side password
 * auth is ever wanted. */
#define DROPBEAR_CLI_PASSWORD_AUTH   0
#define DROPBEAR_CLI_PUBKEY_AUTH     1
#define DROPBEAR_CLI_ASKPASS_HELPER  0

/* ---- misc ------------------------------------------------------------- */
#define DROPBEAR_SFTPSERVER          0
#define DO_MOTD                      0
#define DROPBEAR_USER_ALGO_LIST      0

/* ---- process model (section 20): Dropbear listens itself -------------- */
/* INETD_MODE (sections 17/18) was tried first and abandoned: the UCX
 * auxiliary server's connection handoff to a spawned process is not a real
 * BSD socket (confirmed - probes_pty/probe_inetd.c, PORTING.md section 19),
 * so select() on it always fails with ENOTSOCK. A socket this process
 * accepts ITSELF works completely normally (probes_pty/probe_accept.c) -
 * so Dropbear does its own listen()/accept() instead. No fork() on VMS
 * (probes/rtl/), so DEBUG_NOFORK handles exactly one connection per process
 * invocation and then exits (svr-main.c's existing "child" branch, taken
 * unconditionally) rather than forking a child while the parent keeps
 * accepting - something external restarts the listener for the next
 * connection (PORTING.md section 20). */
#define NON_INETD_MODE 1
#define INETD_MODE 0
#define DEBUG_NOFORK 1

/* default_options.h's host-key paths are Unix-style absolute paths
 * ("/etc/dropbear/..."); DEC C's RTL Unix-path translation doesn't make
 * "/etc/dropbear" land anywhere real on this VAX. Use a native VMS spec
 * instead - DUA1:[DB.ETC] (created once by hand, like every other DUA1:[DB...]
 * directory in this port) - open()/fopen() take a native spec exactly like
 * a Unix one. Only RSA is enabled (vms/localoptions.h above), so only its
 * path needs overriding. */
#define RSA_PRIV_FILENAME "DUA1:[DB.ETC]DROPBEAR_RSA_HOST_KEY.DAT"

/* ---- OpenVMS VAX only -------------------------------------------------- */
#if defined(__VAX) || defined(__vax__) || defined(vax)
/* libtomcrypt can't detect VAX: little-endian, 32-bit words, no LTC_FAST */
#define ENDIAN_LITTLE
#define ENDIAN_32BITWORD
/* No setresgid() etc. on VMS. Privilege handling is redesigned in Phase 3
   (LOGINOUT on a pseudo-terminal), so Unix privilege dropping is off. */
#define DROPBEAR_SVR_DROP_PRIVS 0
/* No setegid()/seteuid() either (probes/rtl/) - MULTIUSER's temporary-euid
   dance around reading ~/.ssh/authorized_keys (svr-authpubkey.c) has no VMS
   equivalent yet; one VMS identity per connection either way (section 17),
   so there is no "switch euid to read this user's own file" step to do. */
#define DROPBEAR_SVR_MULTIUSER 0
#endif

#endif
