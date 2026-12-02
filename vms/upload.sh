#!/bin/sh
# upload.sh [subdir] - copy build-vms/stage/<subdir> to DUA1:[DB...] with vaxctl put (ASCII).
set -eu
top=$(cd "$(dirname "$0")/.." && pwd)
vaxctl="$top/../vaxctl/vaxctl"
st="$top/build-vms/stage"
cd "$st"
find "${1:-.}" -type d | sort | while read -r d; do
  rel=${d#./}; rel=${rel#.}
  if [ -n "$rel" ]; then vd="DUA1:[DB.$(echo "$rel" | tr '/' '.' | tr a-z A-Z)]"; else vd="DUA1:[DB]"; fi
  "$vaxctl" run "CREATE/DIRECTORY $vd" >/dev/null 2>&1 || true
  for f in "$d"/*; do
    [ -f "$f" ] || continue
    "$vaxctl" put "$f" "$vd" --ascii >/dev/null || { echo "FAILED $f"; exit 1; }
  done
done
echo "uploaded $(find "${1:-.}" -type f | wc -l) files"
