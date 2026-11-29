#!/usr/bin/env bash
# bounded.sh passes on the status of a command that ends in time, ends
# one that does not together with the programs that it started, and
# refuses a bound that it cannot hold before the command starts.
# audit_closure.sh refuses such a bound before it writes anything.
#   bounds_test.sh <repo root>

# The test reads each status and each output itself, so a shell option
# that the environment carries can neither end it at a status that it
# expects nor add a trace to an output.
set +exv
set -u
# The scripts run from other directories, so the root is absolute.  With
# CDPATH set, `cd` would print the directory as well.
ROOT="$(CDPATH= cd "$1" && pwd)" || { echo "FAIL: no repository root at '$1'"; exit 1; }
BOUNDED="$ROOT/bootstrap/bounded.sh"
# The scratch directory is absolute too: a relative TMPDIR gives a
# relative one, which the cases that change directory would lose.  The
# scripts under test take their own temporary directories inside it.
WORK="$(mktemp -d)" && WORK="$(CDPATH= cd "$WORK" && pwd)" || { echo "FAIL: no scratch directory"; exit 1; }
export TMPDIR="$WORK"
trap 'rm -rf "$WORK"' EXIT
failures=0

fail() { echo "FAIL: $*"; failures=$((failures + 1)); }

# ends <case> <status> <seconds> <command ...>: the status of bounded.sh
# for the command under a bound of <seconds>.
ends() {
  local name="$1" status="$2" seconds="$3" got
  shift 3
  BOOTSTRAP_SECONDS="$seconds" bash "$BOUNDED" "$@" > /dev/null 2>&1; got=$?
  [ "$got" -eq "$status" ] || fail "$name: expected status $status, got $got"
}

ends in_time 0 60 true
ends own_status 7 60 bash -c 'exit 7'
ends no_command 2 60

# The arguments reach the command as they were given.
got="$(BOOTSTRAP_SECONDS=60 bash "$BOUNDED" printf '%s|' 'a b' '' c 2> /dev/null)"
[ "$got" = 'a b||c|' ] || fail "arguments: expected 'a b||c|', got '$got'"

# With no BOOTSTRAP_SECONDS, the bound is the default, and the command runs.
( unset BOOTSTRAP_SECONDS; bash "$BOUNDED" true > /dev/null 2>&1 ) || fail "default_bound: the command did not run"

# refuses <case> <seconds>: bounded.sh refuses the bound with status 2 and
# never starts the command, which would leave a file.
refuses() {
  local name="$1" seconds="$2" got
  rm -f "$WORK/started"
  BOOTSTRAP_SECONDS="$seconds" bash "$BOUNDED" touch "$WORK/started" > /dev/null 2>&1; got=$?
  [ "$got" -eq 2 ] || fail "$name: expected status 2, got $got"
  [ ! -e "$WORK/started" ] || fail "$name: the command started under a refused bound"
}

refuses zero 0
refuses leading_zero 05
refuses negative -5
refuses fraction 1.5
refuses word unlimited
refuses blank ' '
refuses over_a_day 86401
refuses six_digits 100000

# A host whose `sleep` cannot run has no timer, so bounded.sh starts no
# command there.  The failing `sleep` is an exported function, which the
# script's shell takes in place of the program.
rm -f "$WORK/started"
(
  sleep() { return 1; }
  export -f sleep
  BOOTSTRAP_SECONDS=60 bash "$BOUNDED" touch "$WORK/started" > /dev/null 2>&1
)
[ "$?" -eq 2 ] || fail "no_timer: expected status 2"
[ ! -e "$WORK/started" ] || fail "no_timer: the command started without a timer"

# A command that outlasts the bound ends with status 124, and the program
# that it started ends with it.  That program adds a line to a file five
# times a second, so the file stops growing once it has ended.  A process
# number would not say so: an ended program keeps its number until it is
# reaped.  The program ends by itself after 30 seconds, so a bound that
# does not hold fails the case and leaves nothing running.
cat > "$WORK/outlasts.sh" <<'EOF'
bash -c 'for _ in $(seq 150); do echo beat >> "$1"; sleep 0.2; done' beats "$1" &
wait
EOF
# outlasts <case> [<variable=value>]: the case under a bound of two
# seconds, with that variable in the environment of bounded.sh.
outlasts() {
  local name="$1" got beats_at_end
  shift
  rm -f "$WORK/beats"
  env "$@" BOOTSTRAP_SECONDS=2 bash "$BOUNDED" bash "$WORK/outlasts.sh" "$WORK/beats" > /dev/null 2>&1; got=$?
  [ "$got" -eq 124 ] || fail "$name: expected status 124, got $got"
  if [ -s "$WORK/beats" ]; then
    beats_at_end="$(wc -l < "$WORK/beats")"
    sleep 1
    [ "$(wc -l < "$WORK/beats")" -eq "$beats_at_end" ] || fail "$name: the program that the command started is still running"
    [ "$beats_at_end" -lt 150 ] || fail "$name: the program that the command started ran to its own end"
  else
    fail "$name: the program that the command started never ran"
  fi
}

outlasts outlasts
# With SHELLOPTS exported, the job control of bounded.sh does not reach
# the command, whether or not the caller's own options held it, and
# another option of the caller does.
outlasts outlasts_with_exported_options SHELLOPTS=noclobber
outlasts outlasts_with_exported_job_control SHELLOPTS=monitor
env SHELLOPTS=noclobber BOOTSTRAP_SECONDS=60 bash "$BOUNDED" bash -c 'shopt -oq noclobber' > /dev/null 2>&1 \
  || fail "exported_options: the command did not receive the caller's noclobber"
env SHELLOPTS=noclobber BOOTSTRAP_SECONDS=60 bash "$BOUNDED" bash -c '! shopt -oq monitor' > /dev/null 2>&1 \
  || fail "exported_options: the command received job control"

# The audit runs in a tree of its own that holds its scripts and the
# manifests alone, so no case can write into the repository.  The tree
# holds no source, so an audit that accepts its bounds stops at the
# first source that a manifest lists.
TREE="$WORK/tree"
mkdir -p "$TREE/bootstrap" || { echo "FAIL: no scratch tree for the audit"; exit 1; }
cp "$ROOT/bootstrap/audit_closure.sh" "$ROOT/bootstrap/bounded.sh" "$ROOT/bootstrap/program_sources.sh" "$TREE/bootstrap/" \
  && cp -R "$ROOT/bootstrap/programs" "$TREE/bootstrap/programs" \
  || { echo "FAIL: could not copy the audit into its scratch tree"; exit 1; }
# An earlier run's records and report, which a refused run must keep.
mkdir -p "$TREE/build/bootstrap_audit" "$TREE/docs" \
  && echo "an earlier run's matrix" > "$TREE/build/bootstrap_audit/closure.txt" \
  && echo "an earlier run's host" > "$TREE/build/bootstrap_audit/host.txt" \
  && echo "an earlier run's report" > "$TREE/docs/bootstrap_closure.md" \
  || { echo "FAIL: could not write an earlier run's records"; exit 1; }
# The ceiling that the cases about other bounds run under.  A host other
# than Darwin whose own limit is under the audit's default cannot set the
# default, so those cases take the host's limit.
default_kb=6291456
ceiling_kb="$default_kb"
if [ "$(uname -s)" != "Darwin" ] && ! ( ulimit -v "$default_kb" ) > /dev/null 2>&1; then
  ceiling_kb="$(ulimit -Hv)"
fi
ceiling="AUDIT_MEMORY_KB=$ceiling_kb"

# The tree's directories, and each file with its checksum.
tree_state() {
  ( cd "$TREE" && find . -type d | LC_ALL=C sort && find . -type f -exec cksum {} + | LC_ALL=C sort )
}
tree_at_start="$(tree_state)"

# audit_output <variable=value ...>: the audit's output and status in the
# scratch tree under those bounds alone, whatever the environment holds.
# AUDIT_MODE holds --report-only for a report of an earlier run.
# AUDIT_MKTEMP replaces the `mktemp` of the audit's shells, for the cases
# where bounded.sh cannot set a bound: `fails`, or `works_once`, which
# lets the host compiler's bound pass and stops the probes' bound.  The
# replacement is an exported function, so no case runs a program out of
# the scratch directory.  AUDIT_SLEEP=fails replaces `sleep` likewise, for
# the case of a host with no timer.
AUDIT_MODE=""
AUDIT_MKTEMP=""
AUDIT_SLEEP=""
MKTEMP_USED="$WORK/mktemp_used"
audit_output() {
  (
    cd "$TREE" || exit 1
    case "$AUDIT_MKTEMP" in
      fails)
        mktemp() { return 1; }
        export -f mktemp
        ;;
      works_once)
        mktemp() {
          [ -e "$MKTEMP_USED" ] && return 1
          : > "$MKTEMP_USED"
          command mktemp "$@"
        }
        export MKTEMP_USED
        export -f mktemp
        ;;
    esac
    if [ "$AUDIT_SLEEP" = "fails" ]; then
      sleep() { return 1; }
      export -f sleep
    fi
    # shellcheck disable=SC2086
    env -u AUDIT_MEMORY_KB -u AUDIT_SECONDS -u BOOTSTRAP_SECONDS "$@" bash bootstrap/audit_closure.sh $AUDIT_MODE build 2>&1
  )
}

# audit_refuses <case> <reason> <variable=value ...>: the audit ends with
# status 1 and a line that holds <reason>, a pattern, and changes nothing
# in its tree.
audit_refuses() {
  local name="$1" reason="$2" got got_status
  shift 2
  got="$(audit_output "$@")"; got_status=$?
  [ "$got_status" -eq 1 ] || fail "$name: expected status 1, got $got_status"
  case "$got" in
    "audit: "*$reason*) ;;
    *) fail "$name: expected a refusal with '$reason', got '$got'" ;;
  esac
  [ "$(tree_state)" = "$tree_at_start" ] || fail "$name: the audit changed its tree"
}

memory_refused="AUDIT_MEMORY_KB must be a positive whole number of KiB"
seconds_refused="BOOTSTRAP_SECONDS must be a whole number of seconds from 1 to 86400"
audit_refuses memory_word "$memory_refused" AUDIT_MEMORY_KB=unlimited
audit_refuses memory_zero "$memory_refused" AUDIT_MEMORY_KB=000
audit_refuses memory_fraction "$memory_refused" AUDIT_MEMORY_KB=1.5
audit_refuses memory_sixteen_digits "$memory_refused" AUDIT_MEMORY_KB=1000000000000000
audit_refuses seconds_zero "$seconds_refused" "$ceiling" AUDIT_SECONDS=0
audit_refuses seconds_word "$seconds_refused" "$ceiling" AUDIT_SECONDS=soon
audit_refuses seconds_over_a_day "$seconds_refused" "$ceiling" AUDIT_SECONDS=86401
# The host compiler's bound is the caller's BOOTSTRAP_SECONDS, which the
# audit judges before its inventory, in a report of an earlier run too.
audit_refuses host_seconds_zero "$seconds_refused" BOOTSTRAP_SECONDS=0
AUDIT_MODE="--report-only"
audit_refuses host_seconds_zero_report "$seconds_refused" BOOTSTRAP_SECONDS=0
AUDIT_MODE=""
# A bound that bounded.sh accepts and cannot set is reported with its
# cause, not as a refused value.
no_state="bounded: no temporary directory for the bound's state"
AUDIT_MKTEMP=fails
audit_refuses no_host_bound_set "BOOTSTRAP_SECONDS sets no bound on a host compiler run: $no_state"
AUDIT_MKTEMP=works_once
audit_refuses no_probe_bound_set "no probe can start under AUDIT_SECONDS='600'*: $no_state" "$ceiling" AUDIT_SECONDS=600
[ -e "$MKTEMP_USED" ] || fail "no_probe_bound_set: the host compiler's bound did not take its turn first"
AUDIT_MKTEMP=""
# On a host with no timer the audit stops before its first write as well.
AUDIT_SLEEP=fails
audit_refuses no_timer "BOOTSTRAP_SECONDS sets no bound on a host compiler run: bounded: the timer cannot run" "$ceiling"
AUDIT_SLEEP=""
# A ceiling that the host sets and under which nothing starts stops the
# audit as well.  Darwin sets no ceiling, so it has no such case.
if ( ulimit -v 1 ) > /dev/null 2>&1; then
  audit_refuses ceiling_too_small "no probe can start under AUDIT_SECONDS='600' and AUDIT_MEMORY_KB='1'" AUDIT_MEMORY_KB=1 AUDIT_SECONDS=600
fi
# The audit refuses its default ceiling on a host that cannot set it.
if [ "$ceiling_kb" != "$default_kb" ]; then
  audit_refuses default_ceiling_not_settable "ulimit -v $default_kb failed on " AUDIT_SECONDS=600
fi

# audit_accepts <case> <variable=value ...>: the audit goes past its
# bounds to its inventory, where the tree's missing sources stop it.
audit_accepts() {
  local name="$1" got
  shift
  got="$(audit_output "$@")"
  case "$got" in
    *"audit: a manifest lists "*", which is no file") ;;
    *) fail "$name: expected the audit to reach its inventory, got '$got'" ;;
  esac
  rm -rf "$TREE/bootstrap/llvm"
}

[ "$ceiling_kb" != "$default_kb" ] || audit_accepts default_bounds
audit_accepts least_seconds "$ceiling" AUDIT_SECONDS=1
audit_accepts most_seconds "$ceiling" AUDIT_SECONDS=86400
audit_accepts memory_leading_zeroes "AUDIT_MEMORY_KB=0$ceiling_kb"

if [ "$failures" -ne 0 ]; then
  echo "$failures failure(s)"
  exit 1
fi
echo "bounds_test: all passed"
