/* layout.c - struct layout of every crypto type that crosses the GCC/DEC C
 * boundary. Build once with DEC C and once with GNU C 2.7.1; output must be
 * identical. (Also builds on the PC for reference, where sizes differ.)
 */
#include <stdio.h>
#include <stddef.h>
#include "tomcrypt.h"
#include "tommath.h"

#define SZ(t)        printf("sizeof(%s) = %d\n", #t, (int)sizeof(t))
#define OFF(t, f)    printf("  offsetof(%s, %s) = %d\n", #t, #f, (int)offsetof(t, f))

int main(void)
{
#if defined(__DECC)
    printf("compiler: DEC C %d\n", __DECC_VER);
#elif defined(__GNUC__)
    printf("compiler: GNU C %d.%d\n", __GNUC__, __GNUC_MINOR__);
#endif
    SZ(ulong32); SZ(ulong64); SZ(mp_digit); SZ(mp_sign); SZ(mp_err); SZ(int); SZ(long); SZ(void *);

    SZ(struct sha256_state);
    OFF(struct sha256_state, length); OFF(struct sha256_state, state);
    OFF(struct sha256_state, curlen); OFF(struct sha256_state, buf);
    SZ(hash_state);

    SZ(symmetric_key);
    SZ(struct rijndael_key);
    OFF(struct rijndael_key, eK); OFF(struct rijndael_key, dK); OFF(struct rijndael_key, Nr);

    SZ(symmetric_CTR);
    OFF(symmetric_CTR, cipher); OFF(symmetric_CTR, blocklen); OFF(symmetric_CTR, padlen);
    OFF(symmetric_CTR, mode); OFF(symmetric_CTR, ctrlen); OFF(symmetric_CTR, ctr);
    OFF(symmetric_CTR, pad); OFF(symmetric_CTR, key);

    SZ(hmac_state);
    OFF(hmac_state, md); OFF(hmac_state, hash); OFF(hmac_state, key);

    SZ(mp_int);
    OFF(mp_int, used); OFF(mp_int, alloc); OFF(mp_int, sign); OFF(mp_int, dp);

    SZ(struct ltc_cipher_descriptor);
    OFF(struct ltc_cipher_descriptor, name); OFF(struct ltc_cipher_descriptor, ID);
    OFF(struct ltc_cipher_descriptor, block_length); OFF(struct ltc_cipher_descriptor, setup);
    OFF(struct ltc_cipher_descriptor, ecb_encrypt); OFF(struct ltc_cipher_descriptor, keysize);
    SZ(struct ltc_hash_descriptor);
    OFF(struct ltc_hash_descriptor, name); OFF(struct ltc_hash_descriptor, hashsize);
    OFF(struct ltc_hash_descriptor, blocksize); OFF(struct ltc_hash_descriptor, OID);
    OFF(struct ltc_hash_descriptor, init); OFF(struct ltc_hash_descriptor, process);
    OFF(struct ltc_hash_descriptor, done);

    SZ(prng_state);
    OFF(prng_state, ready);
    return 1;
}
