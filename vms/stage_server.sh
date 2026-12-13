#!/bin/sh
# stage_server.sh - extend build-vms/stage/ (after stage.sh) with the full
# Dropbear server source tree for Phase 3's on-VAX server build.
# Run stage.sh first; this adds to the same stage/ tree, same conventions
# (upload with upload.sh, DEC C /INCLUDE=DUA1:[DB.INC]).
set -eu
top=$(cd "$(dirname "$0")/.." && pwd)
st="$top/build-vms/stage"
mkdir -p "$st/src" "$st/vms"
# every src/*.h header, flat (DEC C /INCLUDE needs one directory, like Phase 2)
cp "$top/src/"*.h "$st/src/"
# the trimmed server .c file set (vms/lists/dropbear_server.txt), keeping each
# file's own src/ or vms/ subdirectory so "../vms/vms_pty.h"-style relative
# #includes between the two still resolve the same way they do in git.
while read -r f; do
	case "$f" in
		src/*) cp "$top/$f" "$st/src/" ;;
		vms/*) cp "$top/$f" "$st/vms/" ;;
	esac
done < "$top/vms/lists/dropbear_server.txt"
cp "$top/vms/vms_pty.h" "$top/vms/vms_relay.h" "$top/vms/vms_exec.h" "$top/vms/vms_compat.h" "$top/vms/vms_snprintf.c" "$top/vms/build_server.com" "$top/vms/vms_setjib.mar" "$st/vms/"
# BUILD_SERVER LINK reads this to know exactly which .OBJ files are the
# server's own (DUA1:[DB.OBJ] also holds every Phase 2 crypto .OBJ, flat,
# so a bare *.OBJ at link time would double up with CRYPTO.OPT's own list).
cp "$top/vms/lists/dropbear_server.txt" "$st/vms/"
# flat include dir again: DEC C's preprocessor needs every header reachable
# from one /INCLUDE path (Phase 2's note about search-list logicals/relative
# includes - verify "../vms/..." includes still work once we actually compile).
mkdir -p "$st/inc"
cp "$st/src/"*.h "$st/vms/"*.h "$st/build/"*.h "$st/inc/" 2>/dev/null || true
find "$st/src" "$st/vms" -maxdepth 1 -name '*.c' | wc -l
