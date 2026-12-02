/* config.h for OpenVMS VAX 7.3 (hand-written; there is no autoconf on VMS).
 * Phase 2 (crypto build) needs almost nothing from here; the DEC C platform
 * layer in Phase 3 will add HAVE_* entries as each function is checked
 * against the RTL probe (probes/rtl/: 88 present, 36 missing).
 */
#ifndef VMS_CONFIG_H
#define VMS_CONFIG_H

#define BUNDLED_LIBTOM 1
#define DISABLE_ZLIB 1

#endif
