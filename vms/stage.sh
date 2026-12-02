#!/bin/sh
# stage.sh - lay out the files the VAX crypto build needs, flat, under build-vms/stage/
# (mirrors DUA1:[DB...] on the VAX; upload with upload.sh).
set -eu
top=$(cd "$(dirname "$0")/.." && pwd)
st="$top/build-vms/stage"
rm -rf "$st"
mkdir -p "$st/vms/include" "$st/vms/test" "$st/build" "$st/src" "$st/ltc/headers" "$st/ltm"
cp "$top/vms/vms_gcc.h" "$top/vms/vms_rtlshim.c" "$top/vms/build_crypto.com" "$st/vms/"
cp "$top/vms/include/stdint.h" "$st/vms/include/"
cp "$top/vms/test/"*.c "$st/vms/test/"
cp "$top/vms/config.h" "$top/vms/localoptions.h" "$st/build/"
# default_options_guard.h is generated from default_options.h (platform independent)
sh "$top/src/ifndef_wrapper.sh" < "$top/src/default_options.h" > "$st/build/default_options_guard.h"
cp "$top/src/options.h" "$top/src/sysoptions.h" "$top/src/dbmalloc.h" "$top/src/dbhelpers.h" "$st/src/"
cp "$top/libtomcrypt/src/headers/"*.h "$st/ltc/headers/"
while read -r f; do cp "$top/$f" "$st/ltc/"; done < "$top/vms/lists/libtomcrypt.txt"
# aes.c #includes its tables
cp "$top/libtomcrypt/src/ciphers/aes/aes_tab.c" "$st/ltc/"
cp "$top/libtommath/"*.h "$st/ltm/"
while read -r f; do cp "$top/$f" "$st/ltm/"; done < "$top/vms/lists/libtommath.txt"
# GCC's preprocessor can't use VMS search-list logicals for include dirs, so
# every header both compilers need also goes into one directory, [DB.INC].
mkdir -p "$st/inc"
cp "$st/vms/include/"*.h "$st/build/"*.h "$st/src/"*.h "$st/ltc/headers/"*.h "$st/ltm/"*.h "$st/inc/"
find "$st" -type f | wc -l
