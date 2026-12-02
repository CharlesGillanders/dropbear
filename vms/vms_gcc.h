/* vms_gcc.h - forced first include for every module compiled with GNU C 2.7.1.
 *
 * Rule: GCC-built modules make NO C RTL calls. gcc-vms would bind them to
 * VAXCRTL, while the rest of Dropbear uses the DEC C RTL (DECC$SHR). So every
 * libc call the crypto code can make is renamed to a vms_* shim that is
 * compiled with DEC C (vms_rtlshim.c). Check each VAX link map: no VAXCRTL,
 * and from GCCLIB only the arithmetic helpers.
 */
#ifndef VMS_GCC_H
#define VMS_GCC_H

/* libtommath: 28-bit digits, 64-bit mp_word (long long); no stdio.
   Its heap calls already go to Dropbear's m_malloc/m_calloc/m_realloc_ltm/
   m_free_ltm (tommath_class.h), and libtomcrypt's to m_malloc etc. and m_burn
   (tomcrypt_custom.h, zeromem.c): all compiled with DEC C, so no RTL call. */
#define MP_32BIT    1
#define MP_NO_FILE  1

/* libtomcrypt / libtommath string and memory calls */
#define memcpy   vms_memcpy
#define memmove  vms_memmove
#define memset   vms_memset
#define memcmp   vms_memcmp
#define strcmp   vms_strcmp
#define strlen   vms_strlen

#endif
