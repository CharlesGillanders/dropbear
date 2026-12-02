/* stdint.h for OpenVMS VAX 7.3 - neither DEC C V6.4 nor gcc-vms 2.7.1 ship one.
 *
 * DEC C (__DECC): no 64-bit integer type exists. Use DEC C's own <inttypes.h>,
 *   which defines int8..uint32 and int64_t/uint64_t as two-longword structs.
 *   Those structs have the same size (8) and layout as GCC's long long on VAX,
 *   so structures containing them agree between the two compilers; DEC C code
 *   must never do arithmetic on them (it can't).
 * GNU C 2.7.1: real 64-bit types via long long.
 */
#ifndef VMS_STDINT_H
#define VMS_STDINT_H

#if defined(__DECC)
#  include <inttypes.h>
#  define VMS_NO_LONG_LONG 1
#else
typedef signed char        int8_t;
typedef unsigned char      uint8_t;
typedef short              int16_t;
typedef unsigned short     uint16_t;
typedef int                int32_t;
typedef unsigned int       uint32_t;
typedef long long          int64_t;
typedef unsigned long long uint64_t;
typedef int                intptr_t;
typedef unsigned int       uintptr_t;
#  define INT64_MAX  0x7FFFFFFFFFFFFFFFLL
#  define UINT64_MAX 0xFFFFFFFFFFFFFFFFULL
#  define INT64_C(c)  c ## LL
#  define UINT64_C(c) c ## ULL
#endif

#define INT8_MAX   127
#define UINT8_MAX  255
#define INT16_MAX  32767
#define UINT16_MAX 65535
#define INT32_MAX  2147483647
#define INT32_MIN  (-INT32_MAX - 1)
#define UINT32_MAX 4294967295U
#ifndef SIZE_MAX
#  define SIZE_MAX   4294967295U
#endif
#define UINT32_C(c) c ## U

#endif
