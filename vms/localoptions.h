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
/* v1: SSH public-key auth, then the normal VMS Username:/Password: on the
   pseudo-terminal (the memo's "double login"). No SSH password auth. */
#define DROPBEAR_SVR_PASSWORD_AUTH   0
#define DROPBEAR_SVR_PAM_AUTH        0
#define DROPBEAR_SVR_PUBKEY_AUTH     1
#define DROPBEAR_SVR_PUBKEY_OPTIONS  0

/* ---- misc ------------------------------------------------------------- */
#define DROPBEAR_SFTPSERVER          0
#define DO_MOTD                      0
#define DROPBEAR_USER_ALGO_LIST      0

/* ---- OpenVMS VAX only -------------------------------------------------- */
#if defined(__VAX) || defined(__vax__) || defined(vax)
/* libtomcrypt can't detect VAX: little-endian, 32-bit words, no LTC_FAST */
#define ENDIAN_LITTLE
#define ENDIAN_32BITWORD
/* No setresgid() etc. on VMS. Privilege handling is redesigned in Phase 3
   (LOGINOUT on a pseudo-terminal), so Unix privilege dropping is off. */
#define DROPBEAR_SVR_DROP_PRIVS 0
#endif

#endif
