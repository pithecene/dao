#!/usr/bin/env bash
# Bootstrap closure audit (Task 34): what the Dao compiler's own source
# corpus needs, measured rather than assumed, written to
# docs/bootstrap_closure.md.
#
# Three mechanical sources:
#   1. the host AST printer over every bootstrap program — which
#      constructs the corpus uses, and how often
#   2. the host LLVM lowering of the largest program — which prelude
#      functions the corpus instantiates (the stdlib the bootstrap must
#      be able to compile for itself)
#   3. the bootstrap pipeline over its own programs, stage by stage
#      (bootstrap/llvm/tests with the closure probe enabled) — where
#      the bootstrap stops today and on what
#
#   bootstrap/audit_closure.sh [--report-only] <build dir>
#
# --report-only rewrites the document from the last run's recorded
# outputs under <build dir>/bootstrap_audit without re-running the
# probes.  The run records its host and its bounds beside its results,
# so the document states the ones that held; the inventory and
# instantiations are recomputed.  The records live in the build
# directory, not under bootstrap/llvm/out, which `task bootstrap-test`
# clears before every run.
set -u
REPORT_ONLY=0
if [ "${1:-}" = "--report-only" ]; then
  REPORT_ONLY=1
  shift
fi
BUILD_DIR="${1:-build/debug}"
DAOC="$BUILD_DIR/compiler/driver/daoc"
# Every host compiler run goes under bootstrap/bounded.sh, so one that never
# ends fails the audit instead of holding a processor.
OUT="bootstrap/llvm/out"                 # where the llvm suite looks for its marker and writes a stage's line
AUDIT_OUT="$BUILD_DIR/bootstrap_audit"   # this run's records: per-stage logs, times, the merged matrix
DOC="docs/bootstrap_closure.md"
PROGRAMS="lexer parser graph resolver typecheck hir mir llvm"

# Each probe is bounded (virtual memory and wall time) so a runaway
# bootstrap run is recorded as such instead of exhausting the machine.
# A bound that cannot hold is refused here, before the audit writes
# anything.
LIMIT_KB="${AUDIT_MEMORY_KB:-6291456}"   # 6 GiB
LIMIT_S="${AUDIT_SECONDS:-600}"
# The host compiler runs under the caller's BOOTSTRAP_SECONDS, in a
# report of an earlier run as well.  bounded.sh owns the rule for a bound
# in seconds, so it judges this one on a command that does nothing.  Its
# own line says whether it refused the value or could not set a bound.
refusal="$(bash bootstrap/bounded.sh true 2>&1)" \
  || { echo "audit: BOOTSTRAP_SECONDS sets no bound on a host compiler run: $refusal"; exit 1; }
# One probe under both bounds.  bounded.sh ends a probe that outlasts
# LIMIT_S with status 124, and needs no `timeout` program.
bounded_probe() {
  ( ulimit -v "$LIMIT_KB" 2> /dev/null; BOOTSTRAP_SECONDS="$LIMIT_S" bash bootstrap/bounded.sh "$@" )
}
# A fresh run alone sets and records its bounds: a report of an earlier
# run reads the ones that held for it.
if [ "$REPORT_ONLY" -eq 0 ]; then
  # The ceiling is a positive count of KiB, with or without leading
  # zeroes: any other value, `unlimited` among them, would be recorded
  # as a bound that never held.  At most 15 digits, so the arithmetic
  # below keeps the value that was asked for.
  case "$LIMIT_KB" in
    ''|*[!0-9]*|????????????????*) echo "audit: AUDIT_MEMORY_KB must be a positive whole number of KiB of at most 15 digits, got '$LIMIT_KB'"; exit 1 ;;
  esac
  LIMIT_KB="$((10#$LIMIT_KB))"
  [ "$LIMIT_KB" -gt 0 ] || { echo "audit: AUDIT_MEMORY_KB must be a positive whole number of KiB, got zero"; exit 1; }
  # The ceiling as the run's record states it: the KiB that were applied,
  # and the same in GiB without rounding to a whole one.
  LIMIT_TEXT="$(awk -v kb="$LIMIT_KB" 'BEGIN { printf "%g GiB (%d KiB)", kb / 1048576, kb }')"
  # Darwin has no virtual-memory limit to set, so a probe there is bounded
  # in time alone, and the document says which bound held.
  if ( ulimit -v "$LIMIT_KB" ) > /dev/null 2>&1; then
    MEMORY_BOUND="memory bound $LIMIT_TEXT"
    BOUNDS="bounded to $LIMIT_TEXT of virtual memory and ${LIMIT_S} s"
  elif [ "$(uname -s)" = "Darwin" ]; then
    MEMORY_BOUND="no memory bound on Darwin"
    BOUNDS="bounded to ${LIMIT_S} s, with no memory bound on Darwin"
  else
    echo "audit: ulimit -v $LIMIT_KB failed on $(uname -s)"; exit 1
  fi
  # A command that does nothing goes through the probes' own bounds, so
  # a time bound that bounded.sh refuses and a ceiling under which
  # nothing starts both stop the audit here, with the cause.
  refusal="$(bounded_probe true 2>&1)" \
    || { echo "audit: no probe can start under AUDIT_SECONDS='$LIMIT_S' and AUDIT_MEMORY_KB='$LIMIT_KB': $refusal"; exit 1; }
fi

mkdir -p "$OUT" "$AUDIT_OUT"
# The prelude the program pipeline runs with: every module under
# stdlib/core/ and stdlib/io/ in path order (CONTRACT_MODULE_SYSTEM.md
# §7.1; the host's prelude_files).  The probe reads the list -- it has
# no directory listing -- so membership is this script's explicit input.
PRELUDE_LIST="$OUT/.closure_prelude"
ls stdlib/core/*.dao stdlib/io/*.dao | LC_ALL=C sort > "$PRELUDE_LIST"
# The probe marker and prelude list must not outlive this run: left
# behind, every later bootstrap/llvm/tests run would probe instead of
# testing.  Nor may a half-merged matrix: the next run would append to it.
trap 'rm -f "$OUT/.closure_probe" "$PRELUDE_LIST" "$AUDIT_OUT/closure.merged"' EXIT

# 1. Construct inventory: the labels the host AST printer prints, counted
#    over every program.  Only the printer's own vocabulary counts, so a
#    bare type-argument line (`SourceInput`) is not taken for a construct.
#    A program the host cannot print is an audit failure, not a smaller
#    inventory.
LABELS="$(grep -ohE '"[A-Z][A-Za-z]+' compiler/frontend/ast/ast_printer.cpp compiler/frontend/ast/ast.cpp | tr -d '"' | sort -u | tr '\n' ' ')"
# The sources of each named program, as bootstrap/program_sources.sh
# reads them from its manifest.  The status is the reader's, taken
# before any filter, so a manifest that it refuses stops the audit.
sources_of() {
  local program
  for program in "$@"; do
    bash bootstrap/program_sources.sh "$program" || return 1
  done
}

# Every source that some program of the matrix lists, once: programs
# share their modules.
CORPUS="$(sources_of $PROGRAMS)" || exit 1
CORPUS="$(printf '%s\n' "$CORPUS" | LC_ALL=C sort -u)"
# The same with the driver's two programs, each of which must have its
# manifest: the compiler that the crossing runs, and every test harness.
# shellcheck disable=SC2086
EVERY_SOURCE="$(sources_of $PROGRAMS driver driver_tests)" || exit 1
EVERY_SOURCE="$(printf '%s\n' "$EVERY_SOURCE" | LC_ALL=C sort -u)"
# The driver's own sources pass through no compiler here, so each must
# be a file that the call-site count can read.
for src in $EVERY_SOURCE; do
  [ -f "$src" ] || { echo "audit: a manifest lists $src, which is no file"; exit 1; }
done
: > "$AUDIT_OUT/inventory.ast"
for src in $CORPUS; do
  bash bootstrap/bounded.sh "$DAOC" ast "$src" >> "$AUDIT_OUT/inventory.ast" || { echo "audit: daoc ast failed for $src"; exit 1; }
done
INVENTORY="$(awk -v labels="$LABELS" 'BEGIN { n = split(labels, a, " "); for (i = 1; i <= n; i++) label[a[i]] = 1 }
  { name = $1; sub(/:$/, "", name); if (name in label) print name }' "$AUDIT_OUT/inventory.ast" | sort | uniq -c | sort -rn)"

# One row per module: its functions, each with its instantiations.
# `count name` lines come in, most instantiated first.
by_module() {
  awk 'NF {
    name = $2; parts = split(name, part, "::"); fn = part[parts]
    module = (parts > 1) ? substr(name, 1, length(name) - length(fn) - 2) : "intrinsic (inlined by the host)"
    if (!(module in functions)) order[++modules] = module
    functions[module]++; instantiations[module] += $1
    listed[module] = listed[module] (listed[module] == "" ? "" : ", ") "`" fn "` ×" $1
  }
  END { for (i = 1; i <= modules; i++) { m = order[i]; printf "| `%s` | %d | %d | %s |\n", m, functions[m], instantiations[m], listed[m] } }'
}
# 2. Prelude instantiations forced by the largest program.  Prelude
#    functions are told apart by their module-qualified LLVM names
#    (`core::...`), which the backend emits from Task 31 D4 on; an
#    earlier backend names everything bare, and this section cannot be
#    measured with it.  The intrinsic family (`size_of`, `align_of`,
#    `ptr_offset`; CONTRACT_MODULE_SYSTEM.md §7 rule 8) never reaches
#    LLVM as a definition -- the host lowers each specialization inline
#    -- so it is counted from the MIR, where every specialization is a
#    `fn_ref <name>$<type>`.
# The largest program: the backend's suite, which imports every pass.
# shellcheck disable=SC2046
LARGEST_SOURCES="$(sources_of llvm)" || exit 1
LARGEST_SOURCES="$(printf '%s\n' "$LARGEST_SOURCES" | sed 's/^/--source /' | tr '\n' ' ')"
# Each lowering goes to a file first: a compiler that fails or outlasts
# its bound stops the audit, and never leaves a shorter table.
for form in llvm-ir mir; do
  bash bootstrap/bounded.sh "$DAOC" "$form" $LARGEST_SOURCES > "$AUDIT_OUT/largest.$form" 2> "$AUDIT_OUT/largest.$form.err" \
    || { echo "audit: daoc $form failed for the llvm suite (see $AUDIT_OUT/largest.$form.err)"; exit 1; }
done
INSTANCES="$(grep -oE 'define [^@]*@"core::[^"]*"' "$AUDIT_OUT/largest.llvm-ir" | sed -E 's/.*@"//; s/"$//; s/\$.*//' | sort | uniq -c | sort -rn)"
INSTANCES_TABLE="$(echo "$INSTANCES" | by_module | LC_ALL=C sort)"
INTRINSICS="$(grep -oE 'fn_ref (size_of|align_of|ptr_offset)\$[^ ]+' "$AUDIT_OUT/largest.mir" | sed 's/^fn_ref //' | sort -u | sed 's/\$.*//' | uniq -c | sort -rn)"
INTRINSICS_TABLE="$(echo "$INTRINSICS" | by_module)"
if [ -z "$INSTANCES_TABLE" ]; then
  if [ "$REPORT_ONLY" -eq 1 ] && [ -f "$DOC" ]; then
    # Keep what the last run measured rather than publish an empty table.
    # Only the measured `core::` rows: the intrinsic rows are recomputed below.
    INSTANCES_TABLE="$(awk '/^## 2\./ {f=1; next} /^## 3\./ {f=0} f && /^\| `core::/' "$DOC")"
    echo "audit: this backend does not name prelude functions; keeping the last measured §2" >&2
  else
    echo "audit: no core:: functions in the IR — §2 needs the module-qualified backend (Task 31 D4)"; exit 1
  fi
fi

# 3. Self-compile probe: one process per program and stage, from source.
#    One process per stage so a stage's peak is its own -- a process
#    running the whole pipeline would hold every earlier stage's result
#    while measuring the next; and a Dao panic aborts the process, so a program that panics
#    gets a line naming the stage it died in and the panic message.
#    Stages run in pipeline order and stop at the first that dies: every
#    later one would die the same way.
# The same, with the probe's peak resident memory in KiB and its wall
# time in seconds written to $1.  `time` runs inside the bound, so it
# measures the probe alone and not the bound's watchdog.  GNU time
# reports KiB under a format, and Darwin's reports bytes.  Both run in
# the C locale, so the decimal separator is a point.  A probe that
# the bound ends leaves no record, so its peak reads as unavailable.
timed_probe() {
  local record="$1"; shift
  rm -f "$record" "$record.raw"
  if [ "$(uname -s)" = "Darwin" ]; then
    LC_ALL=C bounded_probe /usr/bin/time -l -o "$record.raw" "$@"
    local status=$?
    # Each figure is written only when `time` reported it.
    [ -f "$record.raw" ] && awk '
      / real / { seconds = $1 }
      /maximum resident set size/ { peak = int($1 / 1024) }
      END {
        if (peak != "") printf "probe: peak_rss_kb=%d\n", peak
        if (seconds != "") printf "probe: seconds=%s\n", seconds
      }' "$record.raw" > "$record"
    return "$status"
  fi
  LC_ALL=C bounded_probe /usr/bin/time -f 'probe: peak_rss_kb=%M seconds=%e' -o "$record" "$@"
}
STAGES="parse typecheck hir mir mono llvm"
if [ "$REPORT_ONLY" -eq 0 ]; then
# The host prints the path of the program that it built, on its last line.
# Its status is read before that line: a build that the bound ended, or
# that failed after it named a program, must not hand the audit a program
# from an earlier build.
bash bootstrap/bounded.sh "$DAOC" build $LARGEST_SOURCES > "$AUDIT_OUT/probe-build.out" \
  || { echo "audit: building the llvm suite failed with status $? (see $AUDIT_OUT/probe-build.out)"; exit 1; }
PROBE_BIN="$(tail -1 "$AUDIT_OUT/probe-build.out")"
[ -x "$PROBE_BIN" ] || { echo "audit: the llvm suite's build named no program that can run, but '$PROBE_BIN'"; exit 1; }
# A run replaces the last one's records as a whole: the matrix and the
# host record go first, so an interrupted run leaves nothing to report.
rm -f "$OUT/closure.txt" "$AUDIT_OUT/closure.merged" "$AUDIT_OUT/closure.txt" "$AUDIT_OUT/host.txt"
# The host and the bounds of this run, for every later report of it.
printf '%s %s\n%s\n' "$(uname -s)" "$(uname -m)" "$BOUNDS" > "$AUDIT_OUT/host.txt"
# The prelude alone, once: each file's parse and resolve counts, then
# its typecheck count, for the document's prelude section.  A probe
# that dies leaves the lines it wrote before dying, and why it died.
printf 'prelude\tprelude' > "$OUT/.closure_probe"
bounded_probe "$PROBE_BIN" > "$AUDIT_OUT/probe-prelude.log" 2>&1
prelude_status=$?
rm -f "$OUT/closure.txt" "$AUDIT_OUT/probe-prelude.died"
if [ "$prelude_status" -eq 124 ]; then
  echo "exceeded ${LIMIT_S}s" > "$AUDIT_OUT/probe-prelude.died"
elif [ "$prelude_status" -ne 0 ]; then
  echo "process died (status $prelude_status; $MEMORY_BOUND) $(grep -m 1 -oE 'dao panic: .*' "$AUDIT_OUT/probe-prelude.log")" > "$AUDIT_OUT/probe-prelude.died"
fi
for p in $PROGRAMS; do
  : > "$AUDIT_OUT/probe-$p.log"
  # Only this run's IR may be linked and run: a stage that fails writes
  # none, and an earlier run's must not stand in for it.
  rm -f "$OUT/$p.program.ll"
  record="$p"
  why=""
  for stage in $STAGES; do
    printf '%s\t%s' "$p" "$stage" > "$OUT/.closure_probe"
    rm -f "$OUT/closure.txt"
    start=$SECONDS
    timed_probe "$AUDIT_OUT/probe-$p.time" "$PROBE_BIN" > "$AUDIT_OUT/probe-$p-$stage.log" 2>&1
    status=$?
    # The probe's own wall time, or the whole interval for a probe that
    # the bound ended before `time` could record it.
    elapsed="$(grep -oE 'seconds=[0-9.]+' "$AUDIT_OUT/probe-$p.time" 2>/dev/null | tail -1 | cut -d= -f2)"
    elapsed="${elapsed:-$((SECONDS - start))}"
    cat "$AUDIT_OUT/probe-$p-$stage.log" >> "$AUDIT_OUT/probe-$p.log"
    peak_kb="$(grep -oE 'peak_rss_kb=[0-9]+' "$AUDIT_OUT/probe-$p.time" 2>/dev/null | tail -1 | cut -d= -f2)"
    # No record is no measurement, and never a peak of zero.
    peak_mb="unavailable"
    [ -n "$peak_kb" ] && peak_mb=$((peak_kb / 1024))
    # The deepest stage attempted is the cost of one self-compilation
    # attempt through that stage: its peak and time are the program's.
    deepest="$stage"; deepest_peak=$peak_mb; deepest_seconds=$elapsed
    # The probe wrote its stage's columns to $OUT/closure.txt; take them.
    if [ -f "$OUT/closure.txt" ] && grep -q "^$p	" "$OUT/closure.txt"; then
      record="$record$(grep "^$p	" "$OUT/closure.txt" | head -1 | sed "s/^$p//")"
      continue
    fi
    # A stage that exits cleanly has written its line; none means the
    # audit is not reading its probe, not a program with nothing to say.
    if [ "$status" -eq 0 ]; then
      echo "audit: stage $stage of $p exited 0 without writing its line (see $AUDIT_OUT/probe-$p-$stage.log)"; exit 1
    fi
    if [ "$status" -eq 124 ]; then
      why="exceeded ${LIMIT_S}s"
    elif grep -q 'dao panic:' "$AUDIT_OUT/probe-$p-$stage.log"; then
      why="panic: $(grep -m 1 -oE 'dao panic: .*' "$AUDIT_OUT/probe-$p-$stage.log" | sed 's/^dao panic: //')"
    else
      why="process died (status $status; $MEMORY_BOUND)"
    fi
    # Stage counts and a first diagnostic survive on stderr even when the
    # stage dies part-way.
    counts="$(grep -oE "^probe: $p (lex|parse|resolve|typecheck|hir|mir|mono|llvm)=[0-9]+" "$AUDIT_OUT/probe-$p-$stage.log" | sed "s/^probe: $p //" | tr '\n' '\t' | sed 's/\t$//')"
    [ -n "$counts" ] && record="$record	$counts"
    break
  done
  # The program as the bootstrap compiled it: its IR (written by the llvm
  # stage) linked with the runtime and run; its suite's result, or why it
  # did not run.  The probe marker goes first: the compiled llvm program
  # reads it as the host-built one does, and would probe instead of
  # running its suite.
  rm -f "$OUT/.closure_probe"
  if [ ! -f "$OUT/$p.program.ll" ]; then
    case "$record" in
      *"	llvm=0"*) record="$record	runs=no IR written (see $AUDIT_OUT/probe-$p-llvm.log)" ;;
    esac
  else
    if ! clang -c -x ir "$OUT/$p.program.ll" -o "$AUDIT_OUT/$p.program.o" 2> "$AUDIT_OUT/$p.program.err"; then
      record="$record	runs=LLVM rejected the IR: $(grep -m 1 'error' "$AUDIT_OUT/$p.program.err" | cut -c1-120)"
    elif ! clang "$AUDIT_OUT/$p.program.o" "$BUILD_DIR/runtime/core/libdao_runtime.a" -o "$AUDIT_OUT/$p.program" 2> "$AUDIT_OUT/$p.program.err"; then
      record="$record	runs=link failed: $(grep -m 1 'error\|undefined' "$AUDIT_OUT/$p.program.err" | cut -c1-120)"
    else
      bounded_probe "$AUDIT_OUT/$p.program" > "$AUDIT_OUT/$p.program.run" 2>&1
      run_status=$?
      passed="$(grep -oE '[0-9]+ / [0-9]+ (tests )?passed' "$AUDIT_OUT/$p.program.run" | tail -1)"
      # A pass line is the suite's word only when the program exited 0
      # (a suite that passes but fails to write its artifacts exits 1).
      if [ "$run_status" -eq 0 ]; then
        record="$record	runs=${passed:-exit 0}"
      else
        record="$record	runs=${passed:+$passed, }exit $run_status"
      fi
    fi
  fi
  earlier="$(grep -m 1 -oE "^probe: $p first [a-z]+: .*" "$AUDIT_OUT/probe-$p.log" | sed "s/^probe: $p first //")"
  if [ -n "$why" ]; then
    first="${earlier:+$earlier; then }in ${deepest}: $why"
  else
    first="$earlier"
  fi
  printf '%s\tpeak_mb=%s\tseconds=%s\tfirst=%s\n' "$record" "$deepest_peak" "$deepest_seconds" "$first" >> "$AUDIT_OUT/closure.merged"
done
mv "$AUDIT_OUT/closure.merged" "$AUDIT_OUT/closure.txt"
rm -f "$OUT/.closure_probe" "$OUT/closure.txt"
fi
[ -f "$AUDIT_OUT/closure.txt" ] && [ -f "$AUDIT_OUT/host.txt" ] || { echo "audit: no recorded run under $AUDIT_OUT to report on"; exit 1; }
RUN_HOST="$(sed -n 1p "$AUDIT_OUT/host.txt")"
RUN_BOUNDS="$(sed -n 2p "$AUDIT_OUT/host.txt")"

# Sites of the one construct behind every parse-stage rejection in the
# first audit: generic arguments on a qualified name in expression
# position (`Vector<i64>::new()`, `Option<T>::None`).  The bootstrap
# parser reads `Vector<i64>` as the comparison `Vector < i64 > ...` and
# stops at `::`.  Counted per program to set against the
# parse column; the parse column reaches zero when the parser closes it.
generic_qualified_sites() {
  cat $(sources_of "$1") 2>/dev/null | grep -o -E '[A-Z][A-Za-z]*<[^;()=]*>::' | wc -l | tr -d '[:space:]'
}
resource_block_sites() {
  local count
  count="$(cat $(sources_of "$1") 2>/dev/null | grep -c -E '^[[:space:]]*resource[[:space:]]+[a-z]+[[:space:]]+[A-Za-z_]+[[:space:]]*=>' || true)"
  printf '%s' "${count:-0}"
}

# The call sites of each prelude function, as `total, declaration order,
# name, compiler, harness` lines.  The count runs before the report
# opens, so a source that cannot be read stops the audit.
call_sites() {
  # Prelude functions come first on the command line, then the corpus.
  # A relative corpus path gains `./`, so awk reads none as an assignment.
  # One pass per source line: string contents and comments are dropped,
  # and each identifier that a `(` follows is one call site, unless a
  # name or a `.` precedes it.
  # shellcheck disable=SC2046,SC2086
  awk -v prelude_files="$(ls stdlib/core/*.dao stdlib/io/*.dao | wc -l | tr -d '[:space:]')" '
    FNR == 1 { file++; in_harness = (FILENAME ~ /(^|\/)tests\.dao$/) }
    file <= prelude_files {
      if (match($0, /^[ \t]*(extern[ \t]+)?fn[ \t]+[a-z_][A-Za-z0-9_]*/)) {
        name = substr($0, RSTART, RLENGTH)
        sub(/^.*[ \t]/, "", name)
        if (!(name in declared)) declared[name] = ++names
      }
      next
    }
    {
      code = ""; in_string = 0; n = length($0)
      for (i = 1; i <= n; i++) {
        c = substr($0, i, 1)
        if (in_string) {
          if (c == "\\" && i < n) i++
          else if (c == "\"") { in_string = 0; code = code c }
        } else if (c == "\"") { in_string = 1; code = code c }
        else if (c == "/" && substr($0, i + 1, 1) == "/") break
        else code = code c
      }
      at = 1
      while (match(substr(code, at), /[A-Za-z_][A-Za-z0-9_]*/)) {
        start = at + RSTART - 1
        name = substr(code, start, RLENGTH)
        at = start + RLENGTH
        before = (start > 1) ? substr(code, start - 1, 1) : ""
        if ((name in declared) && before !~ /[A-Za-z0-9_.]/ && substr(code, at) ~ /^[ \t]*\(/) {
          if (in_harness) harness[name]++; else compiler[name]++
        }
      }
    }
    END {
      for (name in declared)
        if (compiler[name] + harness[name] > 0)
          printf "%d\t%d\t%s\t%d\t%d\n", compiler[name] + harness[name], declared[name], name, compiler[name], harness[name]
    }
  ' $(ls stdlib/core/*.dao stdlib/io/*.dao | LC_ALL=C sort) $(printf '%s\n' "$EVERY_SOURCE" | sed 's|^\([^/]\)|./\1|')
}
CALL_SITES="$(call_sites)" || { echo "audit: counting the corpus's call sites failed"; exit 1; }

{
  echo "# Bootstrap Closure — Dao"
  echo
  echo "Generated by \`bootstrap/audit_closure.sh\` (Task 34); do not edit by hand."
  echo "Measured on the authored sources of each bootstrap program.  None is assembled."
  echo
  echo "## 1. Constructs the compiler corpus uses"
  echo
  echo "Labels of the host AST printer over all eight programs, with counts."
  echo "A construct absent here is not a bootstrap blocker whatever its Tier B status."
  echo
  echo "| Construct | Count |"
  echo "|---|---|"
  echo "$INVENTORY" | awk '{printf "| `%s` | %s |\n", $2, $1}'
  echo
  echo "## 2. Prelude functions the corpus instantiates"
  echo
  echo "Distinct \`core::\` functions the host lowers for the \`llvm\` suite (the largest"
  echo "program), by module, each with its number of instantiations: the stdlib"
  echo "the bootstrap must compile for itself."
  echo
  echo "| Module | Functions | Instantiations | Each function ×its instantiations |"
  echo "|---|---:|---:|---|"
  echo "$INSTANCES_TABLE"
  echo "$INTRINSICS_TABLE"
  echo
  echo "The intrinsic family is counted from the MIR (distinct specializations"
  echo "of each), since the host lowers every specialization inline and emits no"
  echo "definition for it."
  echo
  echo "## 3. The bootstrap pipeline over its own programs"
  echo
  echo "Diagnostics per stage when each program is fed through the bootstrap"
  echo "pipeline, and the earliest failing stage's first diagnostic."
  echo
  echo "Each stage ran in its own process from source on ${RUN_HOST},"
  echo "${RUN_BOUNDS} (one process per stage, so a stage's peak is its"
  echo "own: a process running the whole pipeline would hold every earlier stage's"
  echo "result while measuring the next); peak memory and time are the deepest stage's --"
  echo "one self-compilation attempt through that stage."
  echo
  echo "A stage the program never reached reads as —; the last column says where"
  echo "it died and why."
  echo
  echo "| Program | Peak MiB | Seconds | lex | parse | resolve | typecheck | hir | mir | mono | llvm | runs | First blocking diagnostic |"
  echo "|---|---|---|---|---|---|---|---|---|---|---|---|---|"
  awk -F'\t' '{
    name=$1; lex=""; parse=""; resolve=""; typecheck=""; hir=""; mir=""; mono=""; llvm=""; runs=""; first=""; peak=""; secs="";
    for (i = 2; i <= NF; i++) {
      split($i, kv, "="); key=kv[1]; val=substr($i, length(key) + 2);
      if (key == "lex") lex=val; else if (key == "parse") parse=val; else if (key == "resolve") resolve=val;
      else if (key == "typecheck") typecheck=val; else if (key == "hir") hir=val;
      else if (key == "mir") mir=val; else if (key == "mono") mono=val; else if (key == "llvm") llvm=val; else if (key == "runs") runs=val; else if (key == "first") first=val;
      else if (key == "peak_mb") peak=val; else if (key == "seconds") secs=val;
      else if (key == "missing") first="no source: " val;
    }
    gsub(/\|/, "\\|", first);
    # A stage the program never reached (it died earlier; the last column
    # says where and why) reads as a dash, not as an empty count.
    if (lex == "") lex = "—"; if (parse == "") parse = "—"; if (resolve == "") resolve = "—"; if (typecheck == "") typecheck = "—";
    if (hir == "") hir = "—"; if (mir == "") mir = "—"; if (mono == "") mono = "—"; if (llvm == "") llvm = "—"; if (runs == "") runs = "—";
    gsub(/\|/, "\\|", runs);
    printf "| %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s |\n", name, peak, secs, lex, parse, resolve, typecheck, hir, mir, mono, llvm, runs, (first == "" ? "—" : first);
  }' "$AUDIT_OUT/closure.txt"
  echo
  echo "### What each stage rejects"
  echo
  echo "The most frequent diagnostic messages per program and stage (the probe"
  echo "reports at most 50 per stage), so the construct to implement next is"
  echo "named, not inferred."
  echo
  for p in $PROGRAMS; do
    if grep -q "^probe: $p diag " "$AUDIT_OUT/probe-$p.log" 2>/dev/null; then
      echo "**$p**"
      echo
      for stage in lex parse resolve typecheck hir mir mono llvm; do
        grep "^probe: $p diag $stage: " "$AUDIT_OUT/probe-$p.log" | sed "s/^probe: $p diag $stage: //" \
          | sort | uniq -c | sort -rn | head -5 \
          | awk -v stage="$stage" '{ n=$1; $1=""; sub(/^ /, ""); gsub(/\|/, "\\|"); printf "- `%s` ×%s: %s\n", stage, n, $0 }'
      done
      echo
    fi
  done
  echo "### The prelude through the bootstrap"
  echo
  echo "The \`lex\` and \`parse\` columns read each of the compiler program's own sources alone."
  echo "Every later column is measured"
  echo "with the prelude in the program -- every module under \`stdlib/core/\` and"
  echo "\`stdlib/io/\` (CONTRACT_MODULE_SYSTEM.md §7), loaded as declarations,"
  echo "whatever the bootstrap parser keeps of each file; the \`hir\` and \`mir\`"
  echo "columns count what program-level lowering (\`program_run_hir\`,"
  echo "\`program_run_mir\`) adds for the compiler program's own sources; \`mono\`"
  echo "and \`llvm\` what monomorphization and the backend add over the whole"
  echo "program; \`runs\` is the program as the bootstrap compiled it, linked with"
  echo "the runtime and run: its suite's result."
  echo
  echo "Per prelude file, the prelude group alone through the pipeline:"
  echo "diagnostics per stage, and the first."
  echo
  echo "| File | parse | resolve | typecheck | hir | mir | First diagnostic |"
  echo "|---|---|---|---|---|---|---|"
  awk -F'\t' '
    /^probe: prelude file\t/ { path = $2; split($3, a, "="); split($4, b, "="); parse[path] = a[2]; resolve[path] = b[2]; first[path] = substr($5, 7); order[++n] = path }
    /^probe: prelude typecheck\t/ { tc[$2] = $3; if (first[$2] == "") first[$2] = $4 }
    /^probe: prelude hir\t/ { hir[$2] = $3; if (first[$2] == "") first[$2] = $4 }
    /^probe: prelude mir\t/ { mir[$2] = $3; if (first[$2] == "") first[$2] = $4 }
    END { for (i = 1; i <= n; i++) { p = order[i]; f = first[p]; gsub(/\|/, "\\|", f); printf "| `%s` | %s | %s | %s | %s | %s | %s |\n", p, parse[p], resolve[p], (p in tc ? tc[p] : "—"), (p in hir ? hir[p] : "—"), (p in mir ? mir[p] : "—"), (f == "" ? "—" : f) } }
  ' "$AUDIT_OUT/probe-prelude.log"
  if [ -f "$AUDIT_OUT/probe-prelude.died" ]; then
    echo
    echo "The prelude probe died: $(cat "$AUDIT_OUT/probe-prelude.died").  A stage it never reached reads as —."
  fi
  echo
  echo "### Parse-stage attribution"
  echo
  echo "Every parse-stage rejection in the first audit was one construct: generic"
  echo "arguments on a qualified name in expression position"
  echo "(\`Vector<i64>::new()\`, \`HashMap<i64>::new()\`), read as the comparison"
  echo "\`Vector < i64 > ...\` — one diagnostic per site at statement level, more"
  echo "inside argument lists.  Task 36 taught the parser that construct, which"
  echo "left the \`resource memory\` blocks Task 35 E3 placed in the pipeline"
  echo "drivers (one \"expected expression\" per block, then one \"expected"
  echo "declaration\" per statement skipped recovering); Task 37 taught it those."
  echo "The parse column is closed for the corpus; the resolve column is the"
  echo "next.  Sites per program against the parse column above:"
  echo
  echo "| Program | \`Type<Args>::\` sites | \`resource\` blocks | parse diagnostics |"
  echo "|---|---|---|---|"
  for p in $PROGRAMS; do
    parse="$(grep "^$p	" "$AUDIT_OUT/closure.txt" | grep -oE '	parse=[0-9]+' | sed 's/.*=//')"
    echo "| $p | $(generic_qualified_sites "$p") | $(resource_block_sites "$p") | ${parse:-—} |"
  done
  echo
  echo "### Closure surfaces: compiler implementation vs test harness"
  echo
  echo "Prelude call sites the corpus makes, split by the physical file"
  echo "boundary Task 40 established: every module (the"
  echo "compiler the Stage-2 crossing runs) against \`tests.dao\` (the"
  echo "bootstrap test harness).  Measurement only -- it selects no task and"
  echo "changes no column above.  String fixtures and comments are stripped"
  echo "before counting.  It exists so a compiler requirement is not"
  echo "confused with a reporting convenience.  A function with zero compiler"
  echo "call sites is needed only by the test harness (fixtures, validation,"
  echo "or reporting), not by the compiler the Stage-2 crossing runs."
  echo
  printf '%s\n' "$CALL_SITES" \
    | sort -t "$(printf '\t')" -k1,1nr -k2,2n \
    | awk -F'\t' 'BEGIN { print "| Prelude function | Compiler | Harness |"; print "|---|---:|---:|" }
        { printf "| `%s` | %d | %d |\n", $3, $4, $5; compiler += $4; harness += $5 }
        END { printf "| **Total** | **%d** | **%d** |\n", compiler, harness }'
  echo
  echo "## 4. Reading the matrix"
  echo
  echo "- **Tier B-Bootstrap** is the set of constructs in §1 whose lowering the"
  echo "  bootstrap rejects in §3, plus the prelude functions in §2 the bootstrap"
  echo "  cannot yet compile.  Everything else in the Tier B backlog can follow"
  echo "  the first bootstrap crossing."
  echo "- A stage with zero diagnostics on every program is closed for the corpus."
  echo "- The first blocking diagnostic names the construct to implement next for"
  echo "  that stage; rerun the audit after each slice."
  echo "- \`runs\` reaching every suite's full pass count is the Stage-2"
  echo "  precondition: the bootstrap compiles the compiler's programs correctly."
} > "$DOC"

echo "audit: wrote $DOC"
echo "--- self-compile ($AUDIT_OUT/closure.txt) ---"
cat "$AUDIT_OUT/closure.txt"
