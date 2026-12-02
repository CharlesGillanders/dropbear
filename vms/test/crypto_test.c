/* crypto_test.c - Phase 2 known-answer tests and timings for the VAX crypto build.
 *
 * Compiled with DEC C and linked against CRYPTO.OLB (libtommath and SHA-256 built
 * with GNU C 2.7.1, the rest with DEC C), GCCLIB and the DEC C RTL. It exercises the
 * cross-compiler boundary for real: DEC C allocates and owns every state structure,
 * GCC code fills them in. Expected values come from Python on the PC (vectors.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "tomcrypt.h"
#include "tommath.h"
#include "vectors.h"

/* Dropbear's dbmalloc.c comes with the Phase 3 build; libtomcrypt's XMALLOC
   etc. point at these names, so the test supplies minimal versions. */
void *m_malloc(size_t size)                  { void *p = calloc(1, size ? size : 1); if (!p) { puts("out of memory"); exit(44); } return p; }
void *m_calloc(size_t nmemb, size_t size)    { return m_malloc(nmemb * size); }
void *m_realloc(void *ptr, size_t size)      { void *p = realloc(ptr, size); if (!p) { puts("out of memory"); exit(44); } return p; }
void *m_realloc_ltm(void *ptr, size_t oldsize, size_t newsize) { (void)oldsize; return m_realloc(ptr, newsize); }
void  m_free_ltm(void *mem, size_t size)     { (void)size; free(mem); }
void  m_burn(void *data, unsigned int len)   { volatile unsigned char *p = data; while (len--) *p++ = 0; }

static int passed = 0, failed = 0;

static void check(const char *name, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", name);
    if (ok) passed++; else failed++;
}

static void tohex(const unsigned char *b, unsigned long n, char *out)
{
    static const char hx[] = "0123456789abcdef";
    unsigned long i;
    for (i = 0; i < n; i++) { out[2*i] = hx[b[i] >> 4]; out[2*i+1] = hx[b[i] & 15]; }
    out[2*n] = 0;
}

static void unhex(const char *s, unsigned char *out)
{
    while (s[0] && s[1]) {
        unsigned int v;
        sscanf(s, "%2x", &v);
        *out++ = (unsigned char)v;
        s += 2;
    }
}

static double now(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return tv.tv_sec + tv.tv_usec / 1e6;
}

static void sha_test(int h, const char *name, const unsigned char *msg, unsigned long len, const char *want)
{
    unsigned char out[32];
    char hex[65];
    unsigned long outlen = sizeof(out);
    int err = hash_memory(h, msg, len, out, &outlen);
    tohex(out, outlen, hex);
    if (err != CRYPT_OK || strcmp(hex, want) != 0)
        printf("  got %s (err %d)\n  want %s\n", hex, err, want);
    check(name, err == CRYPT_OK && strcmp(hex, want) == 0);
}

static void mp_check(const char *name, mp_int *got, const char *wanthex)
{
    mp_int w;
    int ok;
    if (mp_init(&w) != MP_OKAY || mp_read_radix(&w, wanthex, 16) != MP_OKAY) {
        check(name, 0);
        return;
    }
    ok = mp_cmp(got, &w) == MP_EQ;
    if (!ok)   /* mp_to_radix isn't in Dropbear's libtommath subset */
        printf("  got %d bits, want %.60s...\n", mp_count_bits(got), wanthex);
    check(name, ok);
    mp_clear(&w);
}

int main(void)
{
    int h, c;
    unsigned char buf[1000], out[64], key[16], iv[16], pt[64], ct[64], want[64];
    char hex[129];
    unsigned long outlen;
    double t0, t;

    printf("crypto_test: libtommath MP_DIGIT_BIT=%d, sizeof(mp_digit)=%d\n",
           (int)MP_DIGIT_BIT, (int)sizeof(mp_digit));

    /* ---- SHA-256 (GNU C) ---------------------------------------------- */
    h = register_hash(&sha256_desc);
    check("register sha256", h >= 0 && find_hash("sha256") == h);
    sha_test(h, "sha256 abc", (const unsigned char *)"abc", 3, V_SHA_ABC);
    sha_test(h, "sha256 448-bit",
             (const unsigned char *)"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56, V_SHA_448);
    memset(buf, 'a', sizeof(buf));
    sha_test(h, "sha256 1000 x a (multi-block, 64-bit length)", buf, 1000, V_SHA_1000A);

    /* ---- HMAC-SHA256, RFC 4231 test case 2 ----------------------------- */
    {
        hmac_state hs;
        outlen = 32;
        if (hmac_init(&hs, h, (const unsigned char *)"Jefe", 4) == CRYPT_OK &&
            hmac_process(&hs, (const unsigned char *)"what do ya want for nothing?", 28) == CRYPT_OK &&
            hmac_done(&hs, out, &outlen) == CRYPT_OK) {
            tohex(out, outlen, hex);
            check("hmac-sha256 RFC 4231 TC2", strcmp(hex, V_HMAC_TC2) == 0);
        } else {
            check("hmac-sha256 RFC 4231 TC2", 0);
        }
    }

    /* ---- AES-128 ECB, FIPS-197 appendix C.1 (DEC C) -------------------- */
    c = register_cipher(&aes_desc);
    check("register aes", c >= 0 && find_cipher("aes") == c);
    {
        symmetric_key sk;
        unhex("000102030405060708090a0b0c0d0e0f", key);
        unhex("00112233445566778899aabbccddeeff", pt);
        unhex("69c4e0d86a7b0430d8cdb78070b4c55a", want);
        check("aes-128 FIPS-197 C.1",
              aes_desc.setup(key, 16, 0, &sk) == CRYPT_OK &&
              aes_desc.ecb_encrypt(pt, ct, &sk) == CRYPT_OK &&
              memcmp(ct, want, 16) == 0);
    }

    /* ---- AES-128-CTR, NIST SP 800-38A F.5.1 ---------------------------- */
    {
        symmetric_CTR ctr;
        unhex("2b7e151628aed2a6abf7158809cf4f3c", key);
        unhex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff", iv);
        unhex("6bc1bee22e409f96e93d7e117393172a" "ae2d8a571e03ac9c9eb76fac45af8e51"
              "30c81c46a35ce411e5fbc1191a0a52ef" "f69f2445df4f9b17ad2b417be66c3710", pt);
        unhex("874d6191b620e3261bef6864990db6ce" "9806f66b7970fdff8617187bb9fffdff"
              "5ae4df3edbd5d35e5b4f09020db03eab" "1e031dda2fbe03d1792170a0f3009cee", want);
        check("aes-128-ctr SP 800-38A F.5.1",
              ctr_start(c, iv, key, 16, 0, CTR_COUNTER_BIG_ENDIAN, &ctr) == CRYPT_OK &&
              ctr_encrypt(pt, ct, 64, &ctr) == CRYPT_OK &&
              memcmp(ct, want, 64) == 0);
    }

    /* ---- base64 ----------------------------------------------------------- */
    outlen = sizeof(out);
    check("base64 foobar",
          base64_encode((const unsigned char *)"foobar", 6, out, &outlen) == CRYPT_OK &&
          outlen == 8 && memcmp(out, V_B64_FOOBAR, 8) == 0);

    /* ---- libtommath (GNU C, MP_32BIT) ------------------------------------- */
    {
        mp_int p, g, x, y, m, d, z, e, big, q, r;
        if (mp_init_multi(&p, &g, &x, &y, &m, &d, &z, &e, &big, &q, &r, NULL) != MP_OKAY) {
            check("mp_init_multi", 0);
            return 0x10000002;
        }
        mp_read_radix(&p, v_p14, 16);
        mp_read_radix(&x, v_x_dh, 16);
        mp_read_radix(&m, v_m_rsa, 16);
        mp_read_radix(&d, v_d_rsa, 16);
        mp_read_radix(&big, v_big, 16);
        mp_set(&g, 2);
        mp_set(&e, 65537);
        check("p is 2048 bits", mp_count_bits(&p) == 2048);

        check("mp_div status", mp_div(&big, &p, &q, &r) == MP_OKAY);
        mp_check("mp_div quotient (4090/2048 bit)", &q, v_big_q);
        mp_check("mp_div remainder", &r, v_big_r);

        mp_exptmod(&m, &e, &p, &z);
        mp_check("exptmod m^65537 mod p (public-key op)", &z, v_e_pub);

        t0 = now();
        check("exptmod status", mp_exptmod(&g, &x, &p, &y) == MP_OKAY);
        t = now() - t0;
        mp_check("exptmod 2^x mod p14 (DH, 2046-bit exponent)", &y, v_y_dh);
        printf("TIME dh_exptmod_2046bit %.2f s\n", t);

        t0 = now();
        mp_exptmod(&m, &d, &p, &z);
        t = now() - t0;
        mp_check("exptmod m^d mod p14 (RSA-sized, 2112-bit exponent)", &z, v_z_rsa);
        printf("TIME rsa_sized_exptmod_2112bit_mod_p14 %.2f s\n", t);

        /* A real RSA modulus has no special form (p14 is a "2k" modulus that
           libtommath reduces differently), so time a random odd 2048-bit n. */
        mp_read_radix(&p, v_n_rsa, 16);
        t0 = now();
        mp_exptmod(&m, &d, &p, &z);
        t = now() - t0;
        mp_check("exptmod m^d mod n (random odd 2048-bit n, Montgomery)", &z, v_z_rsa_n);
        printf("TIME rsa_exptmod_2112bit_mod_random_n %.2f s\n", t);

        mp_clear_multi(&p, &g, &x, &y, &m, &d, &z, &e, &big, &q, &r, NULL);
    }

    /* ---- symmetric throughput -------------------------------------------- */
    {
        symmetric_CTR ctr;
        static unsigned char blk[16384];
        int i;
        unsigned long len;
        ctr_start(c, iv, key, 16, 0, CTR_COUNTER_BIG_ENDIAN, &ctr);
        t0 = now();
        for (i = 0; i < 16; i++) ctr_encrypt(blk, blk, sizeof(blk), &ctr);
        t = now() - t0;
        printf("TIME aes128ctr_256KiB %.2f s (%.1f KiB/s)\n", t, t > 0 ? 256.0 / t : 0.0);
        t0 = now();
        len = 32;
        for (i = 0; i < 16; i++) hash_memory(h, blk, sizeof(blk), out, &len);
        t = now() - t0;
        printf("TIME sha256_256KiB %.2f s (%.1f KiB/s)\n", t, t > 0 ? 256.0 / t : 0.0);
    }

    printf("RESULT %d passed, %d failed\n", passed, failed);
    return failed ? 0x10000002 : 1;
}
