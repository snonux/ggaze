#!/bin/sh
# The coverage gate: fail when a plain-C module's line coverage is below the
# gate. Run by the `coverage` CI lane (.woodpecker/ci.yml) and by hand; both
# take the module list from the same place, so they cannot disagree.
#
# WHICH MODULES: the "Plain-C modules (...)" list in AGENTS.md, section
# "Architecture invariants" -- the one list of the modules that own no
# GtkWidget. Every name `foo` there is the source file src/foo.c or
# src/loader/foo.c. A name that matches no file, or a module the build did
# not compile, fails the gate: nothing is left out silently. That is why the
# build has to be a full-feature one (`enhancer` and `intact` exist only
# with gegl=enabled).
#
# WHAT IS MEASURED: the gcov counters the build directory holds, i.e. the
# lines reached by every test run since `meson setup -Db_coverage=true`.
# CI runs both test tracks before the gate (`clipboard` is a plain-C module
# whose tests need a display, so the unit track alone cannot cover it).
#
# Usage: coverage-gate.sh <build-dir> [<percent>]
#   <percent>  the gate, a whole number; default GGAZE_COVERAGE_GATE or 80.
# Needs gcovr (fedora:40 ships 7.2) and the compiler's gcov.
set -eu

build=${1:?usage: coverage-gate.sh <build-dir> [<percent>]}
gate=${2:-${GGAZE_COVERAGE_GATE:-80}}
root=$(cd "$(dirname "$0")/.." && pwd)
build=$(cd "$build" && pwd)

case $gate in
   '' | *[!0-9]*)
      echo "coverage-gate: the gate must be a whole number, got '$gate'" >&2
      exit 2
      ;;
esac

# The module names: every `name` between "Plain-C modules (" and the ")"
# that closes the list.
# shellcheck disable=SC2016  # the backticks are AGENTS.md's, literal
modules=$(sed -n '/^- Plain-C modules (/,/) own no/p' "$root/AGENTS.md" |
   sed 's/) own no.*//' | grep -o '`[^`]*`' | tr -d '`')
if [ -z "$modules" ]; then
   echo "coverage-gate: no 'Plain-C modules (...)' list in AGENTS.md" >&2
   exit 2
fi

# Name -> source file, and one gcovr --filter per file ("$@" collects them).
# A filter is a regex over the path relative to the source root.
status=0
files=
set --
for name in $modules; do
   path=
   for cand in "src/$name.c" "src/loader/$name.c"; do
      if [ -f "$root/$cand" ]; then
         path=$cand
      fi
   done
   if [ -z "$path" ]; then
      echo "coverage-gate: module '$name' (AGENTS.md) has no source file" >&2
      status=2
      continue
   fi
   files="$files $path"
   set -- "$@" --filter "$(printf '%s' "$path" | sed 's/[.]/\\./g')\$"
done
if [ $status -ne 0 ]; then
   exit $status
fi

csv=$(mktemp)
trap 'rm -f "$csv"' EXIT
(cd "$root" && gcovr --root . "$@" --csv "$csv" "$build")

# gcovr's CSV has one row per measured file. The columns are found by name
# (gcovr 7 calls the lines-run column line_covered, other releases
# line_exec). A module without a row was not compiled into this build.
# The comparison is done on the line counts and the percentage shown is cut,
# not rounded, to one decimal: 79.96 % never reads "80.0" and never passes
# an 80 gate.
for path in $files; do
   printf '%s\n' "$path"
done | awk -F, -v gate="$gate" -v csv="$csv" '
   BEGIN {
      while ((getline line < csv) > 0) {
         n = split(line, f, ",")
         if (!c_name) {
            for (i = 1; i <= n; i++) {
               col[f[i]] = i
            }
            c_name  = col["filename"]
            c_total = col["line_total"]
            c_hit   = col["line_covered"]
            if (!c_hit) {
               c_hit = col["line_exec"]
            }
            if (!c_name || !c_total || !c_hit) {
               print "coverage-gate: unexpected gcovr CSV header: " line \
                  > "/dev/stderr"
               bad = 1
               exit 2
            }
            continue
         }
         total[f[c_name]] = f[c_total]
         hit[f[c_name]]   = f[c_hit]
      }
      printf "%-26s %6s %6s %7s\n", "module", "lines", "run", "cover"
   }
   !($1 in total) || total[$1] == 0 {
      printf "%-26s %6s %6s %7s  NOT IN THIS BUILD\n", $1, "-", "-", "-"
      missing++
      next
   }
   {
      t = total[$1]
      h = hit[$1]
      sum_t += t
      sum_h += h
      mark = ""
      if (h * 100 < gate * t) {
         mark = "  BELOW THE GATE"
         below++
      }
      printf "%-26s %6d %6d %6.1f%%%s\n", $1, t, h, int(h * 1000 / t) / 10, mark
   }
   END {
      if (bad) {
         exit 2
      }
      if (sum_t > 0) {
         printf "%-26s %6d %6d %6.1f%%\n", "all of them", sum_t, sum_h,
            int(sum_h * 1000 / sum_t) / 10
      }
      if (missing) {
         print "coverage-gate: " missing " module(s) not compiled: the gate" \
            " needs a full-feature build (gegl=enabled)" > "/dev/stderr"
      }
      if (below) {
         print "coverage-gate: " below " module(s) below " gate \
            " % line coverage" > "/dev/stderr"
      }
      if (missing || below) {
         exit 1
      }
      print "coverage-gate: every module is at or above " gate " %"
   }
'
