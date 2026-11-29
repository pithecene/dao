#!/usr/bin/env bash
# program_sources.sh — Print the sources of one bootstrap program, entry
# first and one path to a line, as bootstrap/programs/<program>.manifest
# lists them.
#
# A manifest holds `source <path>` lines, and blank lines, and nothing
# else.  A path holds no blank, no glob character, and no carriage
# return, because the callers pass each line to a compiler as one
# argument.  A line may end with a carriage return.  A manifest that is
# missing, lists no source, or holds any other line prints no source and
# exits 1, so a misspelt directive fails the caller instead of shrinking
# the program.  The test task, the crossing, and the closure audit read
# every program through this script.  The closure probe in
# llvm/tests.dao reads the same manifests, and refuses one that lists no
# source or holds any other line.
#
#   bash bootstrap/program_sources.sh <program>
set -u

if [ "$#" -ne 1 ]; then
  echo "usage: bash bootstrap/program_sources.sh <program>" >&2
  exit 2
fi
case "$1" in
  ''|*/*)
    echo "program_sources: a program name is one path component, got '$1'" >&2
    exit 2
    ;;
esac

manifest="bootstrap/programs/$1.manifest"
if [ ! -f "$manifest" ]; then
  echo "program_sources: no source manifest for program '$1': $manifest" >&2
  exit 1
fi

# The status is awk's: 1 for a line that is no source, or for no source.
sources="$(awk '
  { sub(/\r$/, "") }
  /^source [^ \t\r*?[]+$/ { print substr($0, 8); listed = 1; next }
  /^$/ { next }
  { printf "program_sources: line %d is not `source <path>`: %s\n", NR, $0 > "/dev/stderr"; refused = 1 }
  END { if (refused || !listed) exit 1 }' "$manifest")" || {
  echo "program_sources: $manifest must hold \`source <path>\` lines and no other" >&2
  exit 1
}
printf '%s\n' "$sources"
