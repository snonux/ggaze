#!/bin/sh
# Fail when a source file under src/ is missing from the module map in
# AGENTS.md. The map is the one module list of the project (the entry point
# for a fresh reader; docs/architecture.md links to it), and it used to be
# kept by hand: src/fileops.c was missing from it for two months. Run by
# `meson test` (suite unit) and so by every CI lane.
#
# Usage: check-module-map.sh <source-root>
set -eu

root=${1:?usage: check-module-map.sh <source-root>}
map=$(sed -n '/^## Module map/,/^## /p' "$root/AGENTS.md")
if [ -z "$map" ]; then
   echo "check-module-map: no '## Module map' section in AGENTS.md" >&2
   exit 1
fi

status=0
for path in $(cd "$root" && find src -name '*.c' | sort); do
   stem=$(basename "$path" .c)
   # A module is listed as `src/foo.{c,h}`, `src/foo.c` or, for the decode
   # backends, as a bare `foo.c` on the backends line.
   if ! printf '%s\n' "$map" | grep -q -e "[/ ]$stem\.{c,h}" -e "[/ ]$stem\.c"; then
      echo "check-module-map: $path is not in the AGENTS.md module map" >&2
      status=1
   fi
done
exit $status
