#!/usr/bin/env bash
# bounded.sh passes on the status of a command that ends in time, ends
# one that does not together with the programs that it started, and
# refuses a bound that it cannot hold before the command starts.
# audit_closure.sh refuses such a bound before it writes anything.
#   bounds_test.sh <repo root>
set -u
# The scripts run from other directories, so the root is absolute.  With
# CDPATH set, `cd` would print the directory as well.
ROOT="$(CDPATH= cd "$1" && pwd)" || { echo "FAIL: no repository root at '$1'"; exit 1; }
BOUNDED="$ROOT/bootstrap/bounded.sh"
WORK="$(mktemp -d)" || { echo "FAIL: no scratch directory"; exit 1; }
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

# A command that outlasts the bound ends with status 124, and the program
# that it started ends with it.  The command writes that program's process
# number, so the test asks the system about that one program.
cat > "$WORK/outlasts.sh" <<'EOF'
sleep 300 &
echo "$!" > "$1"
wait
EOF
ends outlasts 124 1 bash "$WORK/outlasts.sh" "$WORK/started_pid"
if started_pid="$(cat "$WORK/started_pid" 2> /dev/null)" && [ -n "$started_pid" ]; then
  if kill -0 "$started_pid" 2> /dev/null; then
    fail "outlasts: the program that the command started is still running"
    kill -KILL "$started_pid" 2> /dev/null
  fi
else
  fail "outlasts: the command did not record the program that it started"
fi

# audit_refuses <case> <variable> <value>: the audit refuses the bound
# with status 1 and a line that names the variable, and leaves its build
# directory as it found it.  The directory holds no compiler, so an audit
# that accepted the bound would fail on another line.
audit_refuses() {
  local name="$1" variable="$2" value="$3" got got_status
  mkdir "$WORK/$name" || { fail "$name: no build directory"; return; }
  got="$(cd "$ROOT" && env "$variable=$value" bash bootstrap/audit_closure.sh "$WORK/$name" 2>&1)"; got_status=$?
  [ "$got_status" -eq 1 ] || fail "$name: expected status 1, got $got_status"
  case "$got" in
    "audit: $variable must be "*) ;;
    *) fail "$name: expected a refusal of $variable, got '$got'" ;;
  esac
  [ -z "$(ls -A "$WORK/$name")" ] || fail "$name: the audit wrote into its build directory"
}

audit_refuses memory_word AUDIT_MEMORY_KB unlimited
audit_refuses memory_zero AUDIT_MEMORY_KB 000
audit_refuses memory_fraction AUDIT_MEMORY_KB 1.5
audit_refuses memory_sixteen_digits AUDIT_MEMORY_KB 1000000000000000
audit_refuses seconds_zero AUDIT_SECONDS 0
audit_refuses seconds_word AUDIT_SECONDS soon
audit_refuses seconds_over_a_day AUDIT_SECONDS 86401

if [ "$failures" -ne 0 ]; then
  echo "$failures failure(s)"
  exit 1
fi
echo "bounds_test: all passed"
