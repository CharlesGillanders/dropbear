#include <sys/time.h>
/* speed_test.c - time the two handshake speed-ups on the VAX, with checks.
 *
 *  1. DH with a 512-bit private exponent (DROPBEAR_DH_PRIV_BITS 512).
 *  2. RSA-2048 signing exactly as src/rsa.c rsa_crt_sign() does it: base
 *     blinding, per-prime exponent blinding (b < 2^64), two half-size
 *     exponentiations, Garner, unblinding, verification s^e == m.
 *     Blinding values are fixed here (no RNG in this test), and the final
 *     signature is compared with Python's pow(m, d, n).
 * Built like crypto_test.c (DEC C, /EXTERN=COMMON, CRYPTO.OPT).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "tomcrypt.h"
#include "tommath.h"
#include "speed_vectors.h"

void *m_malloc(size_t size)                  { void *p = calloc(1, size ? size : 1); if (!p) exit(44); return p; }
void *m_calloc(size_t nmemb, size_t size)    { return m_malloc(nmemb * size); }
void *m_realloc(void *ptr, size_t size)      { void *p = realloc(ptr, size); if (!p) exit(44); return p; }
void *m_realloc_ltm(void *ptr, size_t oldsize, size_t newsize) { (void)oldsize; return m_realloc(ptr, newsize); }
void  m_free_ltm(void *mem, size_t size)     { (void)size; free(mem); }
void  m_burn(void *data, unsigned int len)   { volatile unsigned char *p = data; while (len--) *p++ = 0; }

static int failed = 0;
static double now(void) { struct timeval tv; gettimeofday(&tv, NULL); return tv.tv_sec + tv.tv_usec / 1e6; }
static void rd(mp_int *a, const char *h) { if (mp_read_radix(a, h, 16) != MP_OKAY) { puts("read error"); exit(44); } }
static void ok(const char *what, int good) { printf("%s %s\n", good ? "PASS" : "FAIL", what); if (!good) failed++; }

int main(void)
{
    mp_int n, e, d, p, q, m, s, want, r, rinv, emb, pm1, qm1, dp, dq, b, t, s1, s2, qinv, h, g, x, y;
    double t0, tdh, tblind, tsetup, ts1, ts2, tgarner, tverify, ttotal;

    mp_init_multi(&n, &e, &d, &p, &q, &m, &s, &want, &r, &rinv, &emb, &pm1, &qm1, &dp, &dq,
                  &b, &t, &s1, &s2, &qinv, &h, &g, &x, &y, NULL);
    rd(&n, sv_n); rd(&e, sv_e); rd(&d, sv_d); rd(&p, sv_p); rd(&q, sv_q);
    rd(&m, sv_m); rd(&want, sv_s);

    /* ---- 1. DH, 512-bit exponent ------------------------------------- */
    rd(&p, sv_p14); rd(&x, sv_x512); mp_set(&g, 2);
    t0 = now(); mp_exptmod(&g, &x, &p, &y); tdh = now() - t0;
    rd(&t, sv_y512);
    ok("DH 2^x mod p14, 512-bit x", mp_cmp(&y, &t) == MP_EQ);
    printf("TIME dh_exptmod_512bit_exponent %.2f s\n", tdh);
    rd(&p, sv_p);

    /* ---- 2. RSA-2048 CRT signing, as rsa_crt_sign() ------------------- */
    ttotal = now();
    t0 = now();                                   /* base blinding */
    mp_set_u32(&r, 0x12345679u); mp_mul_2d(&r, 1900, &r); mp_add_d(&r, 77, &r);
    mp_exptmod(&r, &e, &n, &t);
    mp_invmod(&r, &n, &rinv);
    mp_mulmod(&m, &t, &n, &emb);
    tblind = now() - t0;

    t0 = now();                                   /* blinded half exponents */
    mp_sub_d(&p, 1, &pm1); mp_sub_d(&q, 1, &qm1);
    mp_mod(&d, &pm1, &dp); mp_mod(&d, &qm1, &dq);
    mp_set_u32(&b, 0x9E3779B9u); mp_mul_2d(&b, 32, &b); mp_add_d(&b, 0x7F4A7C15u, &b);
    mp_mul(&b, &pm1, &t); mp_add(&dp, &t, &dp);
    mp_set_u32(&b, 0xC2B2AE35u); mp_mul_2d(&b, 32, &b); mp_add_d(&b, 0x27D4EB2Fu, &b);
    mp_mul(&b, &qm1, &t); mp_add(&dq, &t, &dq);
    tsetup = now() - t0;

    t0 = now(); mp_exptmod(&emb, &dp, &p, &s1); ts1 = now() - t0;
    t0 = now(); mp_exptmod(&emb, &dq, &q, &s2); ts2 = now() - t0;

    t0 = now();                                   /* Garner + unblind */
    mp_invmod(&q, &p, &qinv);
    mp_submod(&s1, &s2, &p, &t);
    mp_mulmod(&t, &qinv, &p, &h);
    mp_mul(&h, &q, &t);
    mp_add(&s2, &t, &h);
    mp_mulmod(&h, &rinv, &n, &s);
    tgarner = now() - t0;

    t0 = now(); mp_exptmod(&s, &e, &n, &t); tverify = now() - t0;
    ttotal = now() - ttotal;

    ok("RSA-2048 CRT signature == pow(m, d, n)", mp_cmp(&s, &want) == MP_EQ);
    ok("RSA fault check s^e mod n == m", mp_cmp(&t, &m) == MP_EQ);
    printf("TIME rsa_crt_blinding(r^e, r^-1) %.2f s\n", tblind);
    printf("TIME rsa_crt_exponent_setup %.2f s\n", tsetup);
    printf("TIME rsa_crt_exptmod_p (1024-bit mod, ~1088-bit exp) %.2f s\n", ts1);
    printf("TIME rsa_crt_exptmod_q %.2f s\n", ts2);
    printf("TIME rsa_crt_garner_unblind %.2f s\n", tgarner);
    printf("TIME rsa_crt_verify(s^e) %.2f s\n", tverify);
    printf("TIME rsa_crt_sign_total %.2f s\n", ttotal);
    printf("ESTIMATE server handshake public-key work = 2 x DH + RSA sign = %.1f s\n", 2 * tdh + ttotal);
    printf("RESULT %s\n", failed ? "FAIL" : "PASS");
    return failed ? 0x10000002 : 1;
}
