#!/usr/bin/env bash
# The manifest reader prints what a manifest lists, in order, and
# refuses every manifest that it must: one that is missing, lists no
# source, or holds a line that is no `source <path>`.  Each refusal
# prints no source, even after a valid first line.
#   program_sources_test.sh <repo root>
set -u
# The reader runs from other directories, so the root is absolute.  With
# CDPATH set, `cd` would print the directory as well.
ROOT="$(CDPATH= cd "$1" && pwd)" || { echo "FAIL: no repository root at '$1'"; exit 1; }
READER="$ROOT/bootstrap/program_sources.sh"
WORK="$(mktemp -d)" || { echo "FAIL: no scratch directory"; exit 1; }
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/bootstrap/programs" || { echo "FAIL: no scratch directory for manifests"; exit 1; }
failures=0

fail() { echo "FAIL: $*"; failures=$((failures + 1)); }

# reads <program> <status> <output> [<manifest>]: the reader's status and
# output for a program whose manifest holds <manifest>, a printf format.
# With no <manifest>, the program has none.
reads() {
  local program="$1" status="$2" output="$3"
  # A manifest that was not written would read as a refusal, so a
  # failed write fails the case before the reader runs.
  if [ "$#" -ge 4 ]; then
    # shellcheck disable=SC2059
    printf "$4" > "$WORK/bootstrap/programs/$program.manifest" || { fail "$program: could not write its manifest"; return; }
  fi
  local got got_status
  got="$(cd "$WORK" && bash "$READER" "$program" 2> /dev/null)"; got_status=$?
  [ "$got_status" -eq "$status" ] || fail "$program: expected status $status, got $got_status"
  [ "$got" = "$output" ] || fail "$program: expected output '$output', got '$got'"
}

two="$(printf 'a.dao\nb.dao')"
# The manifest's order, not the alphabet's: the entry comes first.
reads in_order 0 "$(printf 'b.dao\na.dao')" 'source b.dao\nsource a.dao\n'
reads crlf 0 "$two" 'source a.dao\r\nsource b.dao\r\n'
reads blank_lines 0 "$two" '\nsource a.dao\n\nsource b.dao\n'
reads absent 1 ''
reads empty 1 '' ''
reads only_blank 1 '' '\n\n'
reads misspelt 1 '' 'source a.dao\nsources b.dao\n'
reads no_path 1 '' 'source a.dao\nsource \n'
reads embedded_return 1 '' 'source a.dao\nsource b\rc.dao\n'
reads blank_in_path 1 '' 'source a.dao\nsource b c.dao\n'
reads tab_in_path 1 '' 'source a.dao\nsource b\tc.dao\n'
reads star_in_path 1 '' 'source a.dao\nsource b*.dao\n'
reads question_in_path 1 '' 'source a.dao\nsource b?.dao\n'
reads bracket_in_path 1 '' 'source a.dao\nsource b[1].dao\n'
reads nested/name 2 ''

# Every manifest of the repository reads, and names files that exist.
for manifest in "$ROOT"/bootstrap/programs/*.manifest; do
  program="$(basename "$manifest" .manifest)"
  if listed="$(cd "$ROOT" && bash "$READER" "$program")"; then
    for src in $listed; do
      [ -f "$ROOT/$src" ] || fail "$program: lists $src, which is no file"
    done
  else
    fail "$program: the reader refused bootstrap/programs/$program.manifest"
  fi
done

if [ "$failures" -ne 0 ]; then
  echo "$failures failure(s)"
  exit 1
fi
echo "program_sources_test: all passed"
