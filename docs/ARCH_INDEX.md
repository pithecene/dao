# Architecture Index — Dao

Navigation-only lookup table for agents.
Normative behavior lives in `CLAUDE.md` and `docs/contracts/`.

## Root files

| File | Purpose |
|------|---------|
| `CLAUDE.md` | Repo constitution and structural invariants |
| `AGENTS.md` | Contributor and agent guardrails |
| `README.md` | Project overview |
| `LICENSE` | `Apache-2.0 WITH LLVM-exception` license text |
| `THIRD_PARTY_NOTICES.md` | Separate attribution notices for third-party dependencies |
| `CHANGELOG.md` | Observable behaviour changes, newest first |
| `.bonsai.yaml` | Repo-local Bonsai routing hints |
| `.grove.yaml` | Grove project metadata and consolidation hints |
| `mise.toml` | mise tool/runtime pins, env-based build parallelism cap |
| `Taskfile.yml` | Task runner commands (build, test, playground, etc.) |
| `CMakeLists.txt` / `CMakePresets.json` | CMake build entry and debug/release presets |
| `conanfile.py` | Conan 2 dependency manifest (llvm-core, boost-ext/ut, cpp-httplib, nlohmann_json) |
| `.clang-format` / `.clang-tidy` | C++ formatting and static-analysis configuration |

## `profiles/`

Conan profiles and their lockfiles (`clang-21-debug` for Linux x86-64,
`clang-21-debug-macos` for macOS arm64, each with its `.lock`). See
`docs/building.md`.

## `docs/`

Contracts and explanatory material.

- `ARCH_INDEX.md` — this file
- `hygiene_audit.md` — `DAO-H01` corpus repetition measurements, native vs. self-hosted parity matrix, and `DAO-H01`–`DAO-H06` sequencing
- `ergonomics_design_tests.md` — four-program side-by-side design evaluation (proposed Dao, Rust, Python) across parsing, fallible file IO, lazy collection aggregation, and single-source forecast plans
- `contracts/` — normative contracts for structure, syntax, the module system, execution contexts, compiler architecture, bootstrap/interop posture, tooling boundaries, runtime ABI, numeric semantics, and C ABI interop, with ADRs for `enum class` and the raw pointer surface
- `bootstrap_closure_split.md` — measurement separating compiler-implementation closure from bootstrap test-harness closure
- `ROADMAP.md` — staged implementation plan from frontend skeleton to self-hosting, tooling maturity, and GPU expansion
- `IMPLEMENTATION_PLAN.md` — concrete task sequence, toolchain decisions, and delivery order (Tasks 0–5 in full; Tasks 6+ summarized with status)
- `task_specs/` — detailed per-task design specs for Tasks 6+
- `compiler_bootstrap_and_architecture.md` — explanatory notes on preferred compiler internals and staged bootstrap posture
- `PLAYGROUND_ARCHITECTURE.md` — explanatory architecture for the playground as a first-class development surface and future web IDE
- `IDE_AND_TOOLING.md` — explanatory posture for semantic tooling, LSP, and why some tooling decisions are contract-level while others stay freestanding
- `COMPILER_SERVICE_API.md` — explanatory shared analysis payloads for CLI, playground, and LSP
- `building.md` — build prerequisites, parallelism cap (`DAO_BUILD_JOBS`), and override instructions
- `tooling_capabilities.md` — generated capability matrix (compiler entry points × playground route × `daoc` command × LSP method) from `tools/playground/compiler_service/service_surface.h`; verified by `playground_service_test`
- `bootstrap_closure.md` — generated closure audit (Task 34): construct inventory, forced prelude instantiations, per-stage self-compile matrix
- `language_vision.md` — explanatory design doctrine, stdlib posture, module/namespace design, and GPU strategy

## `spec/`

Reference language material.

- `grammar/` — parser-facing reference grammar, lexical surface, and indentation rules
- `semantics/` — semantic notes and pre-contract language proposals (`aggregate_initialization.md`, `contextual_and_collection_literals.md`, `control_flow_expressions.md`, `match_and_arrow_taxonomy.md`) below contract level and above examples
- `syntax_probes/` — small snippets used to test readability and parser direction
- `examples/` — reference examples housed under `spec/examples/`

## `compiler/`

Compiler implementation roots only.

### `compiler/support/`

Shared low-level utilities used across compiler subsystems.

- `arena.h` — bump allocator with destructor tracking for compiler-owned object graphs
- `sha256.h` — dependency-free FIPS 180-4 SHA-256 hex digest helper (`sha256_test`)

### `compiler/frontend/`

Source-facing compiler pipeline.

- `lexer/` — indentation-aware tokenization and lexical rules
- `module/` — program assembly: `SourceFile`/`SourceMap` (program-wide offset space with per-file base offsets and reserved EOF positions), `Program` construction from inputs, prelude-group loading (`CONTRACT_MODULE_SYSTEM.md`; Task 31)
- `parser/` — parsing and surface grammar ingestion
- `ast/` — syntax tree / declaration and expression representation
- `diagnostics/` — spans, reporting, and source diagnostics plumbing
- `resolve/` — name resolution: scope chain, symbol binding, and identifier resolution
- `types/` — canonical semantic type universe: type kinds, interning, context, printing, heap-ownership classification
- `typecheck/` — first type-checking pass: side-table typing, assignability, expression/statement validation, diagnostics
- surface-to-HIR lowering lives in `compiler/ir/hir/` (the HIR builder); there is no separate `lower/` root

### `compiler/ir/`

Compiler-internal target-agnostic representations.

- `hir/` — typed, symbol-linked HIR: arena-owned node hierarchy, AST-to-HIR builder, and debug printer
- `mir/` — basic-block MIR with typed instructions, place/value distinction, HIR-to-MIR builder, monomorphization pass (also expands `copy_out` per concrete type), and debug printer

### `compiler/backend/`

Target-specific lowering.

- `llvm/` — initial backend target: MIR→LLVM IR lowering, type lowering, runtime hook declarations, function/block/instruction emission, x86-64 C ABI struct coercion, textual IR output, native object emission
- `msl/` — narrow verified MIR→Metal Shading Language (`metal-msl-2.4`) emitter (`MslBackend`, `dao_msl_emit`, `msl_backend_test`) lowering pure scalar elementwise `i32` Dao functions with checked arithmetic traps and structured provenance manifests

### `compiler/driver/`

Compiler orchestration, sessions, target selection, and top-level build
coordination.

### `compiler/analysis/`

Shared analysis APIs that expose semantic tokens, diagnostics, hover,
completion, definitions, references, and document symbol payloads to the
CLI, playground, and LSP.

- `semantic_tokens.h` / `semantic_tokens.cpp` — token classification per
  the frozen taxonomy in `CONTRACT_LANGUAGE_TOOLING.md`
- `hover.h` / `hover.cpp` — hover info: symbol kind, name, type at offset
- `goto_definition.h` / `goto_definition.cpp` — jump-to-declaration from use site
- `completion.h` / `completion.cpp` — scope-aware symbol completion at cursor offset
- `document_symbols.h` / `document_symbols.cpp` — hierarchical symbol tree from AST
- `references.h` / `references.cpp` — find all use-sites of a symbol
- `formatter.h` / `formatter.cpp` — source-preserving canonical Dao
  formatter (`format_source`, `verify_format_invariants`) shared by
  `daoc fmt`, `/api/format`, and future `dao_lsp`; tested in
  `formatter_test.cpp`
- `tooling_surface.h` / `tooling_surface.cpp` — the compiler's tooling
  surface: token kinds and groups, lexical categories, diagnostic
  severities, and analysis payload shapes; `tooling_surface_test.cpp`
  checks it against the contract and the emitter

## `runtime/`

Execution support for lowered programs.

- `core/` — minimal native runtime linked into every executable: ABI declarations (`dao_abi.h`) and hooks for IO (`io.c`), equality (`equality.c`), scalar-to-string conversion (`convert.c`), strings (`string.c`), checked overflow (`overflow.c`), panics (`panic.c`), resource domains (`resource.c`), and generators (`generator.c`)
- `memory/` — allocation hooks and the domain arenas behind `resource memory` (`alloc.c`, `domain.h`)
- `modes/` — runtime integration for `mode` semantics
- `gpu/` — GPU/runtime bindings and execution support

## `stdlib/`

Dao standard library surface and future implementation roots.

- `core/` — foundational types and utilities auto-imported as prelude (`Vector<T>`, `HashMap<V>`, `Option<T>`, `Result<T, E>`, `Builder`, string/range/overflow helpers)
- `concepts/` — deferred concept definitions not yet auto-imported
- `numerics/` — compute- and math-oriented surface
- `io/` — explicit IO-facing surface

## `bootstrap/`

Self-hosting compiler subsystems written in Dao.

- `README.md` — scope, parity notes, and subsystem inventory
- `shared/` — shared type universe and cross-pass program lookup tables
  (`base.dao`, `module bootstrap::base`, compiled directly as a real module)
- `ascii.dao` — `bootstrap::ascii`, character-classification module
  imported by `bootstrap::lexer`
- `validate_ir.sh` — compiles, links, and runs the IR the LLVM suite
  emits under `llvm/out/` or a per-run directory, comparing exit codes
  and expected fixture counts
- `bounded.sh` — runs one command under a wall-clock bound
  (`BOOTSTRAP_SECONDS`, 600 by default) and exits 124 when the command
  outlasts it; `task bootstrap-test` runs each `daoc build` under it
- `bounds_test.sh` — runs `bounded.sh` over commands that end in time,
  one that outlasts its bound, and bounds that it must refuse, and runs
  `audit_closure.sh` under bounds that it must refuse; CTest runs it as
  `bootstrap_bounds_test`
- `programs/` — one source manifest per bootstrap program
  (`<program>.manifest`, `source <path>` lines with the entry source
  first), read by `task bootstrap-test`, `stage2.sh`,
  `audit_closure.sh`, and the closure probe in `llvm/tests.dao`
- `program_sources.sh` — prints one program's sources from its manifest,
  and refuses a manifest that is missing, empty, or holds any other
  line; the shell consumers of `programs/` read through it
- `program_sources_test.sh` — runs that reader over manifests that it must
  accept and ones that it must refuse; CTest runs it as
  `bootstrap_program_sources_test`
- `audit_closure.sh` — measures the constructs and prelude functions the
  bootstrap corpus needs and where the bootstrap pipeline stops on its own
  programs, writing `docs/bootstrap_closure.md`
- `stage2.sh` — the bootstrap crossing: the host builds the driver
  (stage 1), which compiles itself (stage 2) and again (stage 3), verifies
  the stage-2 / stage-3 fixed point, links and smoke-tests stage 3, runs
  every suite compiled by stage 2 in an isolated run directory under
  `driver/out/`, and records structured provenance in `result.json`
- `lexer/` — `bootstrap::lexer` (`impl.dao`, importing `bootstrap::ascii`)
  and `bootstrap::lexer::tests` (`tests.dao`), compiled directly as real
  modules
- `parser/` — `bootstrap::parser` (`impl.dao`, importing
  `bootstrap::lexer`) and `bootstrap::parser::tests` (`tests.dao`),
  compiled directly as real modules
- `graph/` — `bootstrap::graph` (`impl.dao`, importing `bootstrap::lexer`
  and `bootstrap::parser`) and `bootstrap::graph::tests` (`tests.dao`),
  compiled directly as real modules
- `resolver/` — `bootstrap::resolver` (`impl.dao`, importing
  `bootstrap::lexer`, `bootstrap::parser`, `bootstrap::graph`, and
  `bootstrap::base`) and `bootstrap::resolver::tests` (`tests.dao`),
  compiled directly as real modules
- `typecheck/` — `bootstrap::typecheck` (`impl.dao`, importing
  `bootstrap::lexer`, `bootstrap::parser`, `bootstrap::graph`,
  `bootstrap::base`, and `bootstrap::resolver`) and
  `bootstrap::typecheck::tests` (`tests.dao`), compiled directly as real
  modules
- `hir/` — `bootstrap::hir` (`impl.dao`), the HIR lowering pass producing
  compiler-owned typed IR from the type-checked AST, and
  `bootstrap::hir::tests` (`tests.dao`), compiled directly as real
  modules
- `mir/` — `bootstrap::mir` (`impl.dao`) and `bootstrap::mir::tests`
  (`tests.dao`), compiled directly as real modules: the Tier A MIR lowering pass producing basic-block MIR
  from HIR: functions, locals, blocks, constants, binary/unary, let/assign,
  calls, returns, field-access reads, and if/else + while control
  flow
- `llvm/` — `bootstrap::llvm` (`impl.dao`) and `bootstrap::llvm::tests`
  (`tests.dao`), compiled directly as real modules: the LLVM backend, which lowers a whole concrete MIR program, the
  prelude included, to deterministic textual LLVM IR with the host
  backend's meaning (types and layouts, `module::name` names, checked
  arithmetic, strings, places, enums, pointers, regions, generators) via
  a backend-private Dao-side LLVM mini-IR and text serializer
- `driver/` — the bootstrap compiler as a program: `bootstrap::driver`
  (`impl.dao`) validates and loads manifest requests without trapping
  and runs the program pipeline from sources to an LLVM module,
  `bootstrap::driver_main` (`main.dao`) is the entry point over an
  explicit manifest path, and `bootstrap::driver::tests` (`tests.dao`)
  exercises CLI argument and manifest validation and diagnostic
  locations

## `examples/`

Small Dao programs and human-readable examples. Non-authoritative.
`forecast_plans.dao` and `forecast_device/` hold the heterogeneous
computation experiment; see `docs/heterogeneous_experiment.md`.
Also serves as a playground corpus and early regression corpus.

## `testdata/`

Fixtures and golden inputs/outputs for parser/compiler tests.

- `ast/` — golden AST printer output for examples, stdlib, and syntax probes
- `module/` — on-disk fixtures for host root-file discovery
  (`smoke/`: transitive imports and a prelude import; `mismatch/`: a
  located file declaring a different module; `roots/`: a second module
  root; `duplicate/`: two files declaring one module; `prelude_imports/`:
  a prelude file importing outside the group; `shadowed_prelude/`: an
  earlier root mapping an identity the prelude also supplies;
  `prelude_root/`: a stdlib file compiled as the root)
- `examples/` — golden stdout of every runnable example (`<name>.out`)
  and `known_failures.txt` naming the examples the compiler cannot build
  yet, checked by `playground_service_test`
- `bootstrap/multifile/` — on-disk multi-file test fixtures for the
  bootstrap program pipeline (Task 27 D9/D10)
  - `smoke/` — three-module import graph (core::fmt, app::math, app::main)
  - `cross_module_enum/` — imported enum variant access
  - `extend_isolation/` — cross-module import with class export

## `tools/`

Developer-surface tooling built on compiler analysis.

- `playground/` — first-class web playground and future web-IDE surface
  - `compiler_service/` — the service as JSON route functions behind
    `dispatch` (`service.h/.cpp`; `analyze`, `format`, `navigation`,
    `completions`, `run`, `examples`), its transport surface (`service_surface.h/.cpp`:
    routes, request envelopes, response shapes; `service_surface_dump`
    renders the frontend's TypeScript from it and the analysis surface),
    program assembly in `pipeline.h/.cpp`, the HTTP adapter in `main.cpp`
    (cpp-httplib + nlohmann/json), and `service_test.cpp` driving every
    route over every example
  - `frontend/` — Vite + TypeScript with CodeMirror 6; `src/generated/`
    holds the TypeScript rendered from the tooling surface; dev mode uses
    HMR with API proxy, prod builds to `dist/` served by the compiler service
  - `dev.sh` — development loop: service restarted on rebuild, Vite with HMR
- `lsp/` — reserved LSP root (not yet implemented; the analysis APIs it will wrap live in `compiler/analysis/`)
- `formatter/` — architectural note on the shared `compiler/analysis/formatter` engine and prerequisites for a future Dao-hosted formatter CLI
- `diagnostics/` — presentation and diagnostics tooling experiments
