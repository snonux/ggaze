#!/bin/sh
# Fail when a C file returns a value without the parentheses the project's
# style asks for (`return (x);`, AGENTS.md "Conventions"). clang-format
# cannot check this, so the rule survived every formatting sweep by hand
# only: twenty sites were found by the 2026-11 audit, after a style sweep
# that was meant to have fixed them. Run by `meson test` (suite unit) and
# so by every CI lane.
#
# It looks at the first token after `return` on a line of its own, which
# is how every return in the tree is written; a value that merely STARTS
# with a parenthesis (`return (a) + b;`) passes.
#
# Usage: check-return-parens.sh <source-root>
set -eu

root=${1:?usage: check-return-parens.sh <source-root>}
cd "$root"
if grep -rnE '^[[:space:]]*return[[:space:]]+[^(;[:space:]]' src tests \
   --include='*.c' --include='*.h'; then
   echo "check-return-parens: write these as 'return (x);'" >&2
   exit 1
fi
exit 0
