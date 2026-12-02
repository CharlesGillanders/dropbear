/* vms_rtlshim.c - compiled with DEC C. Gives GCC-built crypto modules access
 * to the DEC C RTL without them ever referencing a C RTL symbol themselves.
 * See vms_gcc.h. External names are lowercase so gcc-vms and DEC C agree.
 */
#include <stdlib.h>
#include <string.h>

void *vms_memcpy(void *d, const void *s, size_t n)  { return memcpy(d, s, n); }
void *vms_memmove(void *d, const void *s, size_t n) { return memmove(d, s, n); }
void *vms_memset(void *d, int c, size_t n)          { return memset(d, c, n); }
int   vms_memcmp(const void *a, const void *b, size_t n) { return memcmp(a, b, n); }
int   vms_strcmp(const char *a, const char *b)      { return strcmp(a, b); }
size_t vms_strlen(const char *s)                    { return strlen(s); }
