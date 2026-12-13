/* Stand-in for VMS's real <jpidef.h>, for host (CI) builds of vms_random.c
 * only - never used in the real VAX build, which gets the genuine header
 * from SYS$LIBRARY:SYS$STARLET_C.TLB(JPIDEF). Item code values confirmed
 * against the real header and tested working on the VAX: see
 * ../../PORTING.md section 12 and ../random_test.c. Add this directory to
 * the include path (-I) only for host test builds.
 */
#define JPI$_CPUTIM    1031
#define JPI$_PAGEFLTS  1034
#define JPI$_PID        793
