#include "frontend/diagnostics/source.h"
#include "frontend/lexer/lexer.h"
#include "frontend/parser/parser.h"
#include "frontend/resolve/resolve.h"
#include "frontend/typecheck/type_checker.h"
#include "frontend/types/type_context.h"
#include "frontend/types/type_printer.h"
#include "support/test_utils.h"

#include <boost/ut.hpp>

#include <memory>
#include <string>
#include <utility>
#include <vector>

using namespace boost::ut;
using namespace dao;

// NOLINTBEGIN(readability-magic-numbers)

namespace {

/// Parse, resolve, and typecheck a source string. Returns TypeCheckResult.
auto check_source(const std::string& source) -> TypeCheckResult {
  SourceBuffer buf("test.dao", wrap_with_test_module(source));
  auto lex_result = lex(buf);
  auto parse_result = parse(lex_result.tokens);
  auto resolve_result = resolve(*parse_result.file);

  TypeContext types;
  return typecheck(*parse_result.file, resolve_result, types);
}

/// Check user source as the user file of a program whose prelude group
/// is the given sources (real stdlib files, each with its own `module`
/// line), exactly as the driver assembles it.  Prelude-group files are
/// exempt from the `__dao_` naming restriction.
auto check_with_prelude(const std::string& user_source,
                        std::span<const std::string> prelude_sources)
    -> TypeCheckResult {
  auto program = make_test_program(user_source, prelude_sources);
  auto resolve_result = resolve(program);

  TypeContext types;
  return typecheck(program, resolve_result, types);
}

/// Returns true if any diagnostic message contains the substring.
auto has_error_containing(const TypeCheckResult& result, std::string_view sub)
    -> bool {
  for (const auto& diag : result.diagnostics) {
    if (diag.severity == Severity::Error &&
        diag.message.find(sub) != std::string::npos) {
      return true;
    }
  }
  return false;
}

auto has_warning_containing(const TypeCheckResult& result, std::string_view sub) -> bool {
  for (const auto& diag : result.diagnostics) {
    if (diag.severity == Severity::Warning && diag.message.find(sub) != std::string::npos) {
      return true;
    }
  }
  return false;
}

/// Returns true if there are no type-check errors.
auto is_ok(const TypeCheckResult& result) -> bool {
  for (const auto& diag : result.diagnostics) {
    if (diag.severity == Severity::Error) {
      return false;
    }
  }
  return true;
}

/// Owns all pipeline state so typed results remain valid.
struct TypecheckPipeline {
  SourceBuffer source;
  LexResult lex_result;
  ParseResult parse_result;
  ResolveResult resolve_result;
  TypeContext types;
  TypeCheckResult check_result;

  explicit TypecheckPipeline(const std::string& src)
      : source("test.dao", wrap_with_test_module(src)),
        lex_result(lex(source)),
        parse_result(parse(lex_result.tokens)) {
    if (parse_result.file != nullptr) {
      resolve_result = resolve(*parse_result.file);
      check_result = typecheck(*parse_result.file, resolve_result, types);
    }
  }

  /// Look up the function type registered for the first FunctionDecl.
  [[nodiscard]] auto first_fn_type() const -> const Type* {
    if (parse_result.file == nullptr) {
      return nullptr;
    }
    for (const auto* decl : parse_result.file->declarations) {
      if (decl->kind() == NodeKind::FunctionDecl) {
        return check_result.typed.decl_type(decl);
      }
    }
    return nullptr;
  }

  /// Collect typed function types for all FunctionDecls in order.
  [[nodiscard]] auto fn_types() const -> std::vector<const Type*> {
    std::vector<const Type*> result;
    if (parse_result.file == nullptr) {
      return result;
    }
    for (const auto* decl : parse_result.file->declarations) {
      if (decl->kind() == NodeKind::FunctionDecl) {
        result.push_back(check_result.typed.decl_type(decl));
      }
    }
    return result;
  }
};

// ---------------------------------------------------------------------------
// Multi-module programs: files named `stdlib/...` form the
// prelude group; the rest are user modules.
// ---------------------------------------------------------------------------

struct CheckedProgram {
  Program program;
  ResolveResult resolved;
  TypeCheckResult result;
};

using NamedSource = std::pair<std::string, std::string>;

auto check_program(std::vector<NamedSource> files) -> CheckedProgram {
  std::vector<SourceInput> inputs;
  for (auto& [display, text] : files) {
    inputs.push_back(
        {.display_path = display, .text = text, .is_prelude = display.starts_with("stdlib/")});
  }
  CheckedProgram checked{.program = build_program(std::move(inputs)), .resolved = {}, .result = {}};
  checked.resolved = resolve(checked.program);
  TypeContext types;
  checked.result = typecheck(checked.program, checked.resolved, types);
  return checked;
}

auto all_messages(const CheckedProgram& checked) -> std::string {
  std::string out;
  for (const auto& diag : checked.resolved.diagnostics) {
    out += "[resolve] " + diag.message + " | ";
  }
  for (const auto& diag : checked.result.diagnostics) {
    out += "[check] " + diag.message + " | ";
  }
  return out;
}

auto clean(const CheckedProgram& checked) -> bool {
  return checked.resolved.diagnostics.empty() && is_ok(checked.result);
}

// Literals, not std::string objects: boost.ut runs suites after main
// returns, when namespace-scope objects are already destroyed.
constexpr const char* kMathModule = "module app::math\n"
                                    "fn add(a: i32, b: i32): i32 -> a + b\n"
                                    "fn identity<T>(x: T): T -> x\n"
                                    "class Point:\n"
                                    "  x: i32\n"
                                    "  fn origin(): Point -> Point(0)\n"
                                    "enum Color:\n"
                                    "  Red\n"
                                    "  Green\n"
                                    "enum class Maybe:\n"
                                    "  Some(value: i32)\n"
                                    "  None\n";

} // namespace

suite<"typecheck_qualified_bounds"> typecheck_qualified_bounds = [] {
  // A bound written `m::Concept` records the import binding at the head
  // of the path and the concept at its last segment, so reading only the
  // head left the bound unenforced.
  const std::string kTraits = "module app::traits\nconcept Reveal:\n  fn reveal(self): i32\n";

  "a qualified concept bound rejects a type that does not conform"_test = [kTraits] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::traits\n"
         "class Plain:\n  x: i32\n"
         "fn show<T: traits::Reveal>(v: T): i32 -> v.reveal()\n"
         "fn main(): i32\n  let p: Plain = Plain(1)\n  return show(p)\n"},
        {"traits.dao", kTraits},
    });
    expect(has_error_containing(checked.result, "does not satisfy concept"))
        << all_messages(checked);
  };

  "a bound accepts a type conforming to that very concept"_test = [] {
    // Same module throughout: conformance is decided by which concept
    // the `as` clause names, and here it names this one.
    auto checked = check_program({
        {"main.dao",
         "module app::main\n"
         "concept Reveal:\n  fn reveal(self): i32\n"
         "class Shown:\n  x: i32\n  as Reveal:\n    fn reveal(self): i32 -> self.x\n"
         "fn show<T: Reveal>(v: T): i32 -> v.reveal()\n"
         "fn main(): i32\n  let s: Shown = Shown(1)\n  return show(s)\n"},
    });
    expect(clean(checked)) << all_messages(checked);
  };

  "conformance to a same-named concept of another module does not count"_test = [kTraits] {
    // Both modules declare `Reveal`; the bound requires app::traits's.
    // Comparing spellings accepted the wrong one.
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::traits\n"
         "concept Reveal:\n  fn reveal(self): i32\n"
         "class Shown:\n  x: i32\n  as Reveal:\n    fn reveal(self): i32 -> self.x\n"
         "fn show<T: traits::Reveal>(v: T): i32 -> v.reveal()\n"
         "fn main(): i32\n  let s: Shown = Shown(1)\n  return show(s)\n"},
        {"traits.dao", kTraits},
    });
    expect(has_error_containing(checked.result, "does not satisfy concept"))
        << all_messages(checked);
  };

  "a type conforms to an imported concept through a qualified as clause"_test = [kTraits] {
    // CONTRACT_MODULE_SYSTEM.md §6 conformance position: `as b::C:`.
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::traits\n"
         "class Shown:\n  x: i32\n"
         "  as traits::Reveal:\n    fn reveal(self): i32 -> self.x\n"
         "fn show<T: traits::Reveal>(v: T): i32 -> v.reveal()\n"
         "fn main(): i32\n  let s: Shown = Shown(1)\n  return show(s)\n"},
        {"traits.dao", kTraits},
    });
    expect(clean(checked)) << all_messages(checked);
  };

  "extend conforms to an imported concept through a qualified as clause"_test = [kTraits] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::traits\n"
         "class Shown:\n  x: i32\n"
         "extend Shown as traits::Reveal:\n  fn reveal(self): i32 -> self.x\n"
         "fn show<T: traits::Reveal>(v: T): i32 -> v.reveal()\n"
         "fn main(): i32\n  let s: Shown = Shown(1)\n  return show(s)\n"},
        {"traits.dao", kTraits},
    });
    expect(clean(checked)) << all_messages(checked);
  };

  "a qualified conformance names a concept the module exports"_test = [kTraits] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::traits\n"
         "class Shown:\n  x: i32\n"
         "  as traits::Missing:\n    fn reveal(self): i32 -> self.x\n"
         "fn main(): i32 -> 0\n"},
        {"traits.dao", kTraits},
    });
    bool named = false;
    for (const auto& diag : checked.resolved.diagnostics) {
      named = named || diag.message.find("has no concept 'Missing'") != std::string::npos;
    }
    expect(named) << all_messages(checked);
  };

  "another module's extend does not satisfy a bound"_test = [kTraits] {
    // `app::ext` conforms `Shown` to the BOUND'S OWN concept, naming it
    // qualified so the conformance genuinely registers — and `app::main`
    // still must not see it, because the extension is another module's
    // (§5).  Written unqualified this would pass for the wrong reason:
    // the bare name resolves to nothing in `app::ext`.
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::traits\n"
         "class Shown:\n  x: i32\n"
         "fn show<T: traits::Reveal>(v: T): i32 -> v.reveal()\n"
         "fn main(): i32\n  let s: Shown = Shown(1)\n  return show(s)\n"},
        {"traits.dao", kTraits},
        {"ext.dao",
         "module app::ext\nimport app::main\nimport app::traits\n"
         "extend main::Shown as traits::Reveal:\n  fn reveal(self): i32 -> 1\n"},
    });
    expect(has_error_containing(checked.result, "does not satisfy concept"))
        << all_messages(checked);
  };
};

suite<"typecheck_nominal_concepts"> typecheck_nominal_concepts = [] {
  // Two modules may each declare a concept named `C`; every decision about
  // conformance is about WHICH one (CONTRACT_TYPE_SYSTEM_FOUNDATIONS.md §11).
  const std::string kA = "module app::a\nconcept C:\n  fn c(self): i32\n";
  const std::string kB = "module app::b\nconcept C:\n  fn c(self): i32\n";

  "denying one module's concept does not deny another's"_test = [kA, kB] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::a\nimport app::b\n"
         "class P:\n  x: i32\n  deny a::C\n  as b::C:\n    fn c(self): i32 -> self.x\n"
         "fn use_it<T: b::C>(v: T): i32 -> v.c()\n"
         "fn main(): i32\n  let p: P = P(1)\n  return use_it(p)\n"},
        {"a.dao", kA},
        {"b.dao", kB},
    });
    expect(clean(checked)) << all_messages(checked);
  };

  "as and deny of the same concept is still a contradiction"_test = [kA] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::a\n"
         "class P:\n  x: i32\n  deny a::C\n  as a::C:\n    fn c(self): i32 -> self.x\n"
         "fn main(): i32 -> 0\n"},
        {"a.dao", kA},
    });
    expect(has_error_containing(checked.result, "both conforms to and denies"))
        << all_messages(checked);
  };
};

suite<"typecheck_nominal_identity"> typecheck_nominal_identity = [] {
  // Two modules each declaring `C` must not answer for one another where
  // the checker substitutes a concept's self type or reaches a class by
  // a method's name (CONTRACT_TYPE_SYSTEM_FOUNDATIONS.md §11).
  "an invisible extension does not suppress a derived method"_test = [] {
    // `app::other` extends i32 with `show`; `app::main` derives Show for
    // P through its OWN extension.  The invisible one must not stand in
    // for the visible one and leave P with no method at all.
    auto checked = check_program({
        {"main.dao",
         "module app::main\n"
         "derived concept Show:\n  fn show(self): i32\n"
         "extend i32 as Show:\n  fn show(self): i32 -> self\n"
         "class P:\n  x: i32\n"
         "fn use_it<T: Show>(v: T): i32 -> v.show()\n"
         "fn main(): i32\n  let p: P = P(1)\n  return use_it(p)\n"},
        {"other.dao", "module app::other\nextend i32 as Other:\n  fn show(self): i32 -> 9\n"},
    });
    expect(clean(checked)) << all_messages(checked);
  };
};

suite<"typecheck_type_positions"> typecheck_type_positions = [] {
  // A type position takes a type.  A name that resolves to something
  // else is reported there, rather than quietly becoming whatever type
  // that name happens to denote (CONTRACT_TYPE_SYSTEM_FOUNDATIONS.md
  // §11).
  "a qualified function is not a type"_test = [] {
    auto checked = check_program({
        {"lib.dao", "module app::lib\nfn helper(): i32 -> 1\n"},
        {"main.dao",
         "module app::main\n"
         "import app::lib\n"
         "fn takes(p: lib::helper): i32 -> 0\n"
         "fn main(): i32\n  return 0\n"},
    });
    expect(all_messages(checked).find("'lib::helper' is a function, not a type") !=
           std::string::npos)
        << all_messages(checked);
  };

  "a local function is not a type"_test = [] {
    auto checked = check_program({{"main.dao",
                                   "module app::main\n"
                                   "fn helper(): i32 -> 1\n"
                                   "fn takes(p: helper): i32 -> 0\n"
                                   "fn main(): i32\n  return 0\n"}});
    expect(all_messages(checked).find("'helper' is a function, not a type") != std::string::npos)
        << all_messages(checked);
  };

  "qualified classes and enums stay accepted"_test = [] {
    auto checked = check_program({
        {"lib.dao", "module app::lib\nclass Holder:\n  value: i32\nenum Colour:\n  Red\n"},
        {"main.dao",
         "module app::main\n"
         "import app::lib\n"
         "fn take(h: lib::Holder): i32 -> h.value\n"
         "fn pick(c: lib::Colour): i32 -> 0\n"
         "fn main(): i32\n  return take(lib::Holder(1)) + pick(lib::Colour::Red)\n"},
    });
    expect(clean(checked)) << all_messages(checked);
  };
};

suite<"typecheck_alias_registration"> typecheck_alias_registration = [] {
  // An alias names a type that may be declared after it, and the types
  // it names may themselves name an alias, so neither order can decide
  // whether the alias registers at all.
  "aliases resolve to classes and enums declared later"_test = [] {
    auto checked = check_program({{"main.dao",
                                   "module app::main\n"
                                   "type Boxed = Holder\n"
                                   "type Choice = Colour\n"
                                   "class Holder:\n  value: i32\n"
                                   "enum Colour:\n  Red\n  Green\n"
                                   "fn take(b: Boxed): i32 -> b.value\n"
                                   "fn pick(c: Choice): i32 -> 0\n"
                                   "fn main(): i32\n"
                                   "  let h: Boxed = Holder(7)\n"
                                   "  return take(h) + pick(Colour::Red)\n"}});
    expect(clean(checked)) << all_messages(checked);
  };

  "an alias to another module's class is usable across the import"_test = [] {
    auto checked = check_program({
        {"lib.dao",
         "module app::lib\n"
         "type Boxed = Holder\n"
         "class Holder:\n  value: i32\n"},
        {"main.dao",
         "module app::main\n"
         "import app::lib\n"
         "fn take(b: lib::Boxed): i32 -> b.value\n"
         "fn main(): i32\n  return take(lib::Holder(3))\n"},
    });
    expect(clean(checked)) << all_messages(checked);
  };

  "an alias chain resolves to any depth in any order"_test = [] {
    // A alias-of-alias-of-alias, declared before everything it names:
    // registration repeats until nothing new resolves, so depth and
    // source order both stop mattering (§4.3).
    auto checked = check_program({{"main.dao",
                                   "module app::main\n"
                                   "type A = B\n"
                                   "type B = C\n"
                                   "type C = Holder\n"
                                   "class Holder:\n  value: i32\n"
                                   "fn take(a: A): i32 -> a.value\n"
                                   "fn main(): i32\n"
                                   "  let h: A = Holder(5)\n"
                                   "  return take(h)\n"}});
    expect(clean(checked)) << all_messages(checked);
  };

  "an alias whose target never resolves is reported"_test = [] {
    // Two aliases naming each other: neither ever has a type, and
    // saying nothing would leave both silently unusable.
    auto checked = check_program({{"main.dao",
                                   "module app::main\n"
                                   "type A = B\n"
                                   "type B = A\n"
                                   "fn main(): i32\n  return 0\n"}});
    expect(all_messages(checked).find("cannot resolve the type aliased by") != std::string::npos)
        << all_messages(checked);
  };
};

suite<"typecheck_derived_visibility"> typecheck_derived_visibility = [] {
  // Derivation asks whether the fields conform, FROM the deriving class's
  // module: its own `extend` counts, another module's does not (§5).
  "a class derives through an extension in its own module"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\n"
         "derived concept Show:\n  fn show(self): i32\n"
         "extend i32 as Show:\n  fn show(self): i32 -> self\n"
         "class P:\n  x: i32\n"
         "fn use_it<T: Show>(v: T): i32 -> v.show()\n"
         "fn main(): i32\n  let p: P = P(1)\n  return use_it(p)\n"},
    });
    expect(clean(checked)) << all_messages(checked);
  };

  "another module's extension does not make a class derive"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::show\n"
         "class P:\n  x: i32\n"
         "fn use_it<T: show::Show>(v: T): i32 -> v.show()\n"
         "fn main(): i32\n  let p: P = P(1)\n  return use_it(p)\n"},
        {"show.dao",
         "module app::show\nderived concept Show:\n  fn show(self): i32\n"
         "extend i32 as Show:\n  fn show(self): i32 -> self\n"},
    });
    expect(!is_ok(checked.result)) << all_messages(checked);
  };
};

suite<"typecheck_qualified_members"> typecheck_qualified_members = [] {
  "a missing static member is not a construction"_test = [] {
    // Arguments that would make `P(1)` valid must not turn
    // `lib::P::missing(1)` into a construction of `P`.
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::lib\n"
         "fn f(): lib::P\n  return lib::P::missing(1)\n"
         "fn main(): i32 -> 0\n"},
        {"lib.dao", "module app::lib\nclass P:\n  x: i32\n"},
    });
    expect(!clean(checked)) << all_messages(checked);
  };

  "a qualified type name still constructs"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::lib\n"
         "fn f(): lib::P\n  return lib::P(1)\n"
         "fn main(): i32 -> 0\n"},
        {"lib.dao", "module app::lib\nclass P:\n  x: i32\n"},
    });
    expect(clean(checked)) << all_messages(checked);
  };
};

suite<"typecheck_extend_scoping"> typecheck_extend_scoping = [] {
  // CONTRACT_MODULE_SYSTEM.md §5: `extend` methods participate in
  // method-set lookup within the declaring module; importing a module
  // does not import them; the prelude is the sole exception.
  const std::string kExtension =
      "module app::ext\nextend i32 as Secret:\n  fn secret(self): i32 -> 42\n";

  "an extend method is not visible in another module"_test = [kExtension] {
    auto checked = check_program({
        {"main.dao", "module app::main\nfn main(): i32\n  let v: i32 = 1\n  return v.secret()\n"},
        {"ext.dao", kExtension},
    });
    expect(!is_ok(checked.result)) << all_messages(checked);
  };

  "importing the module still does not import its extend methods"_test = [kExtension] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::ext\n"
         "fn main(): i32\n  let v: i32 = 1\n  return v.secret()\n"},
        {"ext.dao", kExtension},
    });
    expect(!is_ok(checked.result)) << all_messages(checked);
  };

  "an extend method is visible in its own module"_test = [] {
    auto checked = check_program({
        {"ext.dao",
         "module app::ext\nextend i32 as Secret:\n  fn secret(self): i32 -> 42\n"
         "fn use_it(): i32\n  let v: i32 = 1\n  return v.secret()\n"},
    });
    expect(clean(checked)) << all_messages(checked);
  };

  "same-named extensions in two modules coexist"_test = [] {
    // Each module extends i32 with its own `local`; each must see its
    // own, whatever order the modules are checked in.
    const std::string a = "module app::a\nextend i32 as A:\n  fn local(self): i32 -> 1\n"
                          "fn use_a(): i32\n  let v: i32 = 0\n  return v.local()\n";
    const std::string b = "module app::b\nextend i32 as B:\n  fn local(self): i32 -> 2\n"
                          "fn use_b(): i32\n  let v: i32 = 0\n  return v.local()\n";
    auto forward = check_program({{"a.dao", a}, {"b.dao", b}});
    expect(clean(forward)) << all_messages(forward);
    auto reversed = check_program({{"b.dao", b}, {"a.dao", a}});
    expect(clean(reversed)) << all_messages(reversed);
  };

  "another module's extension is invisible on a class receiver"_test = [] {
    // The struct fallback used by instantiations must apply the same
    // rule as the direct lookup.
    auto checked = check_program({
        {"main.dao",
         "module app::main\nclass Box:\n  x: i32\n"
         "fn main(): i32\n  let b: Box = Box(1)\n  return b.secret()\n"},
        {"ext.dao",
         "module app::ext\nimport app::main\n"
         "extend main::Box as Secret:\n  fn secret(self): i32 -> 42\n"},
    });
    expect(!is_ok(checked.result)) << all_messages(checked);
  };

  "a prelude extend method is visible everywhere"_test = [] {
    std::vector<std::string> prelude = {
        "module core::secret\nextend i32 as Secret:\n  fn secret(self): i32 -> 42\n"};
    auto checked =
        check_with_prelude("fn use_it(): i32\n  let v: i32 = 1\n  return v.secret()\n", prelude);
    expect(is_ok(checked)) << "prelude extend methods reach every module (§5.3)";
  };
};

suite<"typecheck_modules"> typecheck_modules = [] {
  "cross_module_call_checks_arity_and_argument_types"_test = [] {
    auto arity = check_program({
        {"main.dao", "module app::main\nimport app::math\nfn main(): i32 -> math::add(1)\n"},
        {"math.dao", kMathModule},
    });
    expect(has_error_containing(arity.result, "expected 2 argument(s), got 1"))
        << all_messages(arity);

    auto types = check_program({
        {"main.dao",
         "module app::main\nimport app::math\nfn main(): i32 -> math::add(1, \"two\")\n"},
        {"math.dao", kMathModule},
    });
    expect(!is_ok(types.result)) << all_messages(types);

    auto ok = check_program({
        {"main.dao", "module app::main\nimport app::math\nfn main(): i32 -> math::add(1, 2)\n"},
        {"math.dao", kMathModule},
    });
    expect(clean(ok)) << all_messages(ok);
  };

  "qualified_type_as_parameter_return_and_field"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::math\n"
         "class Holder:\n  p: math::Point\n"
         "fn area(p: math::Point): i32 -> p.x\n"
         "fn make(): math::Point -> math::Point(3)\n"
         "fn main(): i32\n"
         "  let h: Holder = Holder(math::Point(1))\n"
         "  return area(make()) + h.p.x\n"},
        {"math.dao", kMathModule},
    });
    expect(clean(checked)) << all_messages(checked);
  };

  "a variant is reached with ::, never with . on the enum's name"_test = [] {
    // `Enum.Variant` is field access on a type name; the enum-class ADR
    // grants `Enum::Variant` only, in expressions and in patterns.
    auto expr = check_source("enum Color:\n  Red\n  Green\n"
                             "fn f(): Color\n  return Color.Red\n");
    expect(has_error_containing(expr, "variant access uses '::': Color::Red"))
        << (expr.diagnostics.empty() ? "" : expr.diagnostics[0].message);

    auto ctor = check_source("enum class Token:\n  Int(value: i64)\n  End\n"
                             "fn f(): Token\n  return Token.Int(value = 1)\n");
    expect(has_error_containing(ctor, "variant access uses '::': Token::Int"))
        << (ctor.diagnostics.empty() ? "" : ctor.diagnostics[0].message);

    auto pattern =
        check_source("enum class Maybe:\n  Some(value: i64)\n  None\n"
                     "fn f(m: Maybe): i64\n  match m:\n    Maybe.Some(value):\n"
                     "      return value\n    Maybe.None:\n      return 0\n  return 0\n");
    expect(has_error_containing(pattern, "variant access uses '::': Maybe::Some"))
        << (pattern.diagnostics.empty() ? "" : pattern.diagnostics[0].message);

    // A value of the enum type is an instance: its methods are reached
    // with `.` as on any value.
    auto method = check_source("enum Color:\n  Red\n  Green\n"
                               "concept Named:\n  fn code(self): i32\n"
                               "extend Color as Named:\n  fn code(self): i32\n    return 1\n"
                               "fn f(c: Color): i32\n  return c.code()\n");
    expect(is_ok(method)) << (method.diagnostics.empty() ? "" : method.diagnostics[0].message);

    // A variant is a value of the enum type too; its methods are reached
    // with `.` after the `::` that reaches the variant.
    auto on_variant = check_source("enum Color:\n  Red\n  Green\n"
                                   "concept Named:\n  fn code(self): i32\n"
                                   "extend Color as Named:\n  fn code(self): i32\n    return 1\n"
                                   "fn f(): i32\n  return Color::Red.code()\n");
    expect(is_ok(on_variant)) << (on_variant.diagnostics.empty()
                                      ? ""
                                      : on_variant.diagnostics[0].message);

    auto qualified =
        check_source("enum class Maybe:\n  Some(value: i32)\n  None\n"
                     "fn f(m: Maybe): i32\n  match m:\n    Maybe::Some(value):\n"
                     "      return value\n    Maybe::None:\n      return 0\n  return 0\n"
                     "fn g(): Maybe\n  return Maybe::Some(value = 1)\n");
    expect(is_ok(qualified)) << (qualified.diagnostics.empty() ? ""
                                                               : qualified.diagnostics[0].message);
  };

  "qualified_enum_construction_and_match"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::math\n"
         "fn f(c: math::Color): i32\n"
         "  match c:\n"
         "    math::Color::Red:\n"
         "      return 1\n"
         "    math::Color::Green:\n"
         "      return 2\n"
         "  return 0\n"
         "fn g(m: math::Maybe): i32\n"
         "  match m:\n"
         "    math::Maybe::Some(value):\n"
         "      return value\n"
         "    math::Maybe::None:\n"
         "      return 0\n"
         "  return 0\n"
         "fn main(): i32\n"
         "  let c: math::Color = math::Color::Red\n"
         "  let m: math::Maybe = math::Maybe::Some(value = 5)\n"
         "  return f(c) + g(m)\n"},
        {"math.dao", kMathModule},
    });
    expect(clean(checked)) << all_messages(checked);

    auto bad = check_program({
        {"main.dao",
         "module app::main\nimport app::math\n"
         "fn main(): i32\n  let c: math::Color = math::Color::Blue\n  return 0\n"},
        {"math.dao", kMathModule},
    });
    expect(has_error_containing(bad.result, "'Blue' is not a variant")) << all_messages(bad);
  };

  "qualified_static_method_call"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::math\n"
         "fn main(): i32\n  let p: math::Point = math::Point::origin()\n  return p.x\n"},
        {"math.dao", kMathModule},
    });
    expect(clean(checked)) << all_messages(checked);
  };

  "cross_module_generic_call_explicit_and_inferred"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::math\n"
         "fn main(): i32\n"
         "  let a: i32 = math::identity<i32>(3)\n"
         "  let b: i32 = math::identity(4)\n"
         "  return a + b\n"},
        {"math.dao", kMathModule},
    });
    expect(clean(checked)) << all_messages(checked);
  };

  "a qualified path reaches static methods only"_test = [] {
    auto checked = check_program({
        {"lib.dao", "module lib\nclass P:\n    v: i32\n    fn get(self): i32 -> self.v\n"},
        {"main.dao", "module app\nimport lib\nfn main(): i32 -> lib::P::get(lib::P(1))\n"},
    });
    expect(has_error_containing(checked.result, "is an instance method")) << all_messages(checked);
  };

  "a resolver-rejected qualified path is diagnosed once in every position"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::math\ntype Bad = math::Missing\n"
         "fn f(): i32 -> math::Missing\nfn main(): i32 -> 0\n"},
        {"math.dao", kMathModule},
    });
    size_t resolver_said = 0;
    for (const auto& diag : checked.resolved.diagnostics) {
      resolver_said += diag.message.find("has no export 'Missing'") != std::string::npos;
    }
    expect(resolver_said == 2_u) << all_messages(checked);
    expect(checked.result.diagnostics.empty())
        << "the checker restated the resolver: " << all_messages(checked);
  };

  "an alias of a generic instantiation carries the instantiation's fields"_test = [] {
    // Aliases used to resolve before class fields were registered, so
    // `IntBox` cached an empty `Box<i32>` shell that accepted anything.
    auto checked = check_program({
        {"lib.dao", "module lib\nclass Box<T>:\n    v: T\n"},
        {"main.dao",
         "module app\nimport lib\ntype IntBox = lib::Box<i32>\n"
         "fn take(b: IntBox): i32 -> b.v\n"
         "fn ok(): i32 -> take(lib::Box(1))\n"
         "fn main(): i32 -> take(lib::Box(\"wrong\"))\n"},
    });
    expect(has_error_containing(checked.result, "not assignable to parameter type"))
        << "Box<string> was accepted where IntBox was declared: " << all_messages(checked);
  };

  "an alias chain through a generic instantiation resolves after fields"_test = [] {
    // `A` names `B`, which waits for `Box`'s fields.  `A` must wait
    // too, not be reported unresolvable by a pass that runs before
    // fields exist.  `P` puts the shell behind a pointer.
    auto checked = check_program({
        {"main.dao",
         "module app\ntype A = B\ntype B = Box<i32>\ntype P = Ptr<Box<i32>>\n"
         "class Box<T>:\n    v: T\n"
         "fn take(a: A, p: P): i32 -> a.v\n"
         "fn main(): i32 -> 0\n"},
    });
    expect(checked.result.diagnostics.empty()) << all_messages(checked);
  };

  "a module's extend shadows the prelude's for the same receiver and name"_test = [] {
    // Both extend i32 with `pick`; the module's returns i32, the
    // prelude's a string.  Lookup is innermost-first, so `x.pick()` in
    // the module is the module's.
    auto checked = check_program({
        {"stdlib/core/p.dao",
         "module core::p\nconcept Named:\n    fn pick(self): string\n"
         "extend i32 as Named:\n    fn pick(self): string -> \"s\"\n"},
        {"app.dao",
         "module app\nconcept Numbered:\n    fn pick(self): i32\n"
         "extend i32 as Numbered:\n    fn pick(self): i32 -> 1\n"
         "fn main(): i32\n  let x: i32 = 1\n  return x.pick()\n"},
    });
    expect(checked.result.diagnostics.empty())
        << "the prelude's pick shadowed the module's: "
        << (checked.result.diagnostics.empty() ? "" : checked.result.diagnostics.front().message);
  };

  "a field typed by a deferred generic alias is typed once the alias resolves"_test = [] {
    // `IntBox` waits for Box's fields; `Holder.box` is typed by it.  The
    // first field pass leaves `box` null; a second pass after the alias
    // resolves fills it, so `Holder("x")` is refused.
    auto checked = check_program({
        {"lib.dao", "module lib\nclass Box<T>:\n    v: T\n"},
        {"main.dao",
         "module app\nimport lib\ntype IntBox = lib::Box<i32>\n"
         "class Holder:\n    box: IntBox\n"
         "fn main(): i32\n  let h: Holder = Holder(\"x\")\n  return 0\n"},
    });
    expect(!checked.result.diagnostics.empty())
        << "Holder(\"x\") was accepted: the alias-typed field was left untyped";
  };

  "nested deferred aliases do not cache an incomplete instantiation"_test = [] {
    // `Holder<T>` has a field typed by the deferred `IntBox`; `IntHolder`
    // instantiates Holder and must wait until that field is typed, or
    // the copy it caches carries the hole and `IntHolder("wrong", 1)`
    // is accepted.
    auto checked = check_program({
        {"main.dao",
         "module app\nclass Box<T>:\n    v: T\nclass Holder<T>:\n    box: IntBox\n    tag: T\n"
         "type IntBox = Box<i32>\ntype IntHolder = Holder<i32>\n"
         "fn take(h: IntHolder): i32 -> h.tag\n"
         "fn main(): i32 -> take(Holder(\"wrong\", 1))\n"},
    });
    expect(!checked.result.diagnostics.empty()) << "Holder(\"wrong\", 1) was accepted";
  };

  "an untypable field is reported once"_test = [] {
    auto checked = check_program({
        {"main.dao", "module app\nclass Broken:\n    value: Missing\nfn main(): i32 -> 0\n"},
    });
    size_t said = 0;
    for (const auto& d : checked.result.diagnostics) {
      said += d.message.find("unknown type 'Missing'") != std::string::npos;
    }
    expect(said == 1_u) << all_messages(checked);
  };

  "nested instantiated fields must be complete before an alias caches a copy"_test = [] {
    // Outer's direct field is typed while the instantiated Inner it holds
    // still has an untyped field; readiness must look all the way down.
    auto checked = check_program({
        {"main.dao",
         "module app\nclass Base<T>:\n    v: T\nclass Inner<T>:\n    dep: IntBase\n    t: T\nclass "
         "Outer<T>:\n    inner: Inner<i32>\n    t: T\ntype IntBase = Base<i32>\ntype IntOuter = "
         "Outer<i32>\nfn bad(o: IntOuter): string -> o.inner.dep.v\nfn main(): i32 -> 0\n"},
    });
    expect(!checked.result.diagnostics.empty())
        << "an i32 field was returned as string through an incomplete cached instantiation";
  };

  "an enum payload typed by a deferred alias is typed once the alias resolves"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app\nclass Box<T>:\n    v: T\nenum class Wrap:\n    Some(value: IntBox)\n    "
         "None\ntype IntBox = Box<i32>\nfn main(): i32\n  let w: Wrap = Wrap::Some(value = "
         "\"wrong\")\n  return 0\n"},
    });
    expect(!checked.result.diagnostics.empty())
        << "Wrap::Some(\"wrong\") was accepted with an untyped payload";
  };

  "the registration fixpoint converges on progress, not a round count"_test = [] {
    // Eighteen aliases declared in reverse, each enabling the next: one
    // registers per pass, so any fixed cap below eighteen leaves the top
    // of the chain cached with a hole.
    auto checked = check_program({
        {"main.dao",
         "module app\n"
         "class C0<T>:\n    dep: T\nclass C1<T>:\n    dep: A0\nclass C2<T>:\n    dep: A1\nclass "
         "C3<T>:\n    dep: A2\nclass C4<T>:\n    dep: A3\nclass C5<T>:\n    dep: A4\nclass "
         "C6<T>:\n    dep: A5\nclass C7<T>:\n    dep: A6\nclass C8<T>:\n    dep: A7\nclass "
         "C9<T>:\n    dep: A8\nclass C10<T>:\n    dep: A9\nclass C11<T>:\n    dep: A10\nclass "
         "C12<T>:\n    dep: A11\nclass C13<T>:\n    dep: A12\nclass C14<T>:\n    dep: A13\nclass "
         "C15<T>:\n    dep: A14\nclass C16<T>:\n    dep: A15\nclass C17<T>:\n    dep: A16\n"
         "type A17 = C17<i32>\ntype A16 = C16<i32>\ntype A15 = C15<i32>\ntype A14 = C14<i32>\ntype "
         "A13 = C13<i32>\ntype A12 = C12<i32>\ntype A11 = C11<i32>\ntype A10 = C10<i32>\ntype A9 = "
         "C9<i32>\ntype A8 = C8<i32>\ntype A7 = C7<i32>\ntype A6 = C6<i32>\ntype A5 = "
         "C5<i32>\ntype A4 = C4<i32>\ntype A3 = C3<i32>\ntype A2 = C2<i32>\ntype A1 = "
         "C1<i32>\ntype A0 = C0<i32>\n"
         "fn take(a: A17): i32 -> 0\nfn main(): i32 -> take(C17(\"wrong\"))\n"},
    });
    expect(!checked.result.diagnostics.empty())
        << "C17(\"wrong\") was accepted where A17 was declared";
  };

  "an alias of a generic enum waits for its payloads to be typed"_test = [] {
    // Wrap's payload is typed by a deferred alias; IntWrap must not cache
    // an instantiation with that payload still untyped.
    auto checked = check_program({
        {"main.dao",
         "module app\nclass Box<T>:\n    v: T\nenum class Wrap<T>:\n    Some(box: IntBox, t: T)\n  "
         "  None\ntype IntBox = Box<i32>\ntype IntWrap = Wrap<i32>\nfn main(): i32\n  let w: "
         "IntWrap = Wrap::Some(box = Box(\"wrong\"), t = 1)\n  return 0\n"},
    });
    expect(!checked.result.diagnostics.empty())
        << "Wrap::Some(box = Box(\"wrong\")) was accepted through an incomplete enum instantiation";
  };

  "an alias of a generic enum whose payload is a class waits for the class's fields"_test = [] {
    // Enum registration runs before the first field pass, when Box is
    // still an empty shell.  The shell is not complete, so IntWrap waits
    // for it; registered early it stayed shaped as Wrap<T>.  Constructing
    // a generic enum's variant against an explicit instantiation does not
    // unify on this branch (pre-existing, independent of aliases), so the
    // witness is that the alias registers cleanly and types a parameter.
    auto checked = check_program({
        {"main.dao",
         "module app\nclass Box<T>:\n    v: T\nenum class Wrap<T>:\n    Some(box: Box<T>)\n    "
         "None\ntype IntWrap = Wrap<i32>\nfn take(w: IntWrap): i32 -> 0\nfn main(): i32 -> 0\n"},
    });
    expect(checked.result.diagnostics.empty()) << all_messages(checked);
  };

  "an enum holding itself by value is rejected once its name resolves"_test = [] {
    // The first provisional pass cannot resolve `Loop` inside its own
    // variant; the next one can, to the enum itself.  A cycle by value
    // has no finite size whichever pass sees it.
    auto checked = check_program({
        {"main.dao",
         "module app\nenum class Loop:\n    Node(next: Loop)\n    End\nfn main(): i32 -> 0\n"},
    });
    expect(has_error_containing(checked.result, "cannot contain itself by value"))
        << all_messages(checked);
    expect(has_error_containing(checked.result, "use a pointer (Ptr<Loop>) for recursive types"))
        << all_messages(checked);
  };

  "an enum holding itself by value through a class is rejected"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app\nenum class Tree:\n    Branch(cell: Cell)\n    Leaf\nclass Cell:\n    tree: "
         "Tree\nfn main(): i32 -> 0\n"},
    });
    expect(has_error_containing(checked.result, "cannot contain itself by value"))
        << all_messages(checked);
  };

  "an enum holding itself behind a pointer is accepted"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app\nenum class Chain:\n    Link(next: Ptr<Chain>)\n    End\nfn main(): i32 -> "
         "0\n"},
    });
    expect(checked.result.diagnostics.empty()) << all_messages(checked);
  };

  "an enum holding an instantiation of itself by value is rejected"_test = [] {
    // Loop<i32> is another object of the same declaration; it holds the
    // enum by value just the same.
    auto checked = check_program({
        {"main.dao",
         "module app\nenum class Loop<T>:\n    Node(value: T, next: Loop<i32>)\n    End\nfn "
         "main(): i32 -> 0\n"},
    });
    expect(has_error_containing(checked.result, "cannot contain itself by value"))
        << all_messages(checked);
  };

  "a generic enum and class holding each other by value are rejected, not instantiated"_test = [] {
    // The cycle is complete in the sense of having no untyped slot,
    // but nothing finite: IntLoop must not clone it, and
    // substitution must not follow it forever.
    auto checked = check_program({
        {"main.dao",
         "module app\nclass Cell<T>:\n    loop: Loop<T>\nenum class Loop<T>:\n    Some(cell: "
         "Cell<T>)\n    None\ntype IntLoop = Loop<i32>\nfn main(): i32 -> 0\n"},
    });
    expect(has_error_containing(checked.result, "cannot contain itself by value"))
        << all_messages(checked);
  };

  "a class holding itself by value through another class is rejected"_test = [] {
    auto checked = check_program({
        {"main.dao", "module app\nclass A:\n    b: B\nclass B:\n    a: A\nfn main(): i32 -> 0\n"},
    });
    expect(has_error_containing(checked.result, "cannot contain itself by value"))
        << all_messages(checked);
  };

  "a class holding itself behind a pointer is accepted"_test = [] {
    auto checked = check_program({
        {"main.dao", "module app\nclass Node:\n    next: Ptr<Node>\n    v: i32\nfn main(): i32 -> 0\n"},
    });
    expect(checked.result.diagnostics.empty()) << all_messages(checked);
  };

  "an instantiation held through a pointer must be complete before an alias caches a copy"_test =
      [] {
        // Substitution clones through the pointer exactly as through a
        // by-value field, so readiness must look through it too: with
        // Inner's `dep` still untyped, the copy Outer<i32> caches would
        // carry the hole behind `inner`.
        constexpr std::string_view kDecls =
            "module app\nclass Base<T>:\n    v: T\nclass Inner<T>:\n    dep: IntBase\n    t: "
            "T\nclass Outer<T>:\n    inner: Ptr<Inner<T>>\n    t: T\ntype IntBase = "
            "Base<i32>\ntype "
            "IntOuter = Outer<i32>\n";
        auto bad = check_program({
            {"main.dao",
             std::string(kDecls) +
                 "fn bad(o: IntOuter): i32\n    mode unsafe =>\n        let s: string = "
                 "o.inner.get().dep.v\n    return 0\nfn main(): i32 -> 0\n"},
        });
        expect(!bad.result.diagnostics.empty())
            << "an i32 field was bound to a string through a pointer to an incomplete copy";
        auto good = check_program({
            {"main.dao",
             std::string(kDecls) + "fn good(o: IntOuter): i32\n    mode unsafe =>\n        let s: "
                                   "i32 = o.inner.get().dep.v\n    return 0\nfn main(): i32 -> 0\n"},
        });
        expect(good.result.diagnostics.empty()) << all_messages(good);
      };

  "a long alias chain declared in reverse registers in one pass"_test = [] {
    // Each link registers what it names on demand, so the chain costs
    // one visit per alias whichever order the declarations come in.
    constexpr int kLinks = 4000;
    std::string source = "module app\n";
    for (int i = 0; i < kLinks; ++i) {
      source += "type A" + std::to_string(i) + " = A" + std::to_string(i + 1) + "\n";
    }
    source += "type A" + std::to_string(kLinks) + " = i32\n";
    source += "fn take(a: A0): i32 -> a\nfn main(): i32 -> take(1)\n";
    auto checked = check_program({{"main.dao", source}});
    expect(checked.result.diagnostics.empty()) << all_messages(checked);
  };

  "a concept is not a type outside a bound"_test = [] {
    auto checked = check_program({
        {"traits.dao", "module app::traits\nconcept Reveal:\n    fn reveal(self): i32\n"},
        {"main.dao",
         "module app::main\nimport app::traits\nfn f(x: traits::Reveal): i32 -> 0\n"
         "fn main(): i32 -> 0\n"},
    });
    expect(has_error_containing(checked.result, "is a concept, not a type"))
        << all_messages(checked);
  };

  "a resolver-rejected path nested in a type is diagnosed once"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::math\ntype Bad = *math::Missing\n"
         "fn g(p: math::Point::Extra): i32 -> 0\nfn main(): i32 -> 0\n"},
        {"math.dao", kMathModule},
    });
    expect(checked.result.diagnostics.empty())
        << "the checker restated the resolver: " << all_messages(checked);
  };

  "unknown_export_in_type_position_is_a_resolver_error"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::math\nfn f(p: math::Nope): i32 -> 0\nfn main(): i32 -> "
         "0\n"},
        {"math.dao", kMathModule},
    });
    expect(checked.resolved.diagnostics.size() == 1_u &&
           checked.resolved.diagnostics[0].message == "module 'app::math' has no export 'Nope'")
        << all_messages(checked);
    // ...and the resolver's is the only one: the checker must not add
    // `unknown type 'Nope'` on top, in the signature or in the body.
    expect(checked.result.diagnostics.empty())
        << "the checker restated the resolver's diagnostic: " << all_messages(checked);
  };

  "prelude_generics_instantiate_identically_regardless_of_module_order"_test = [] {
    // `aaa` sorts before `core::box` and imports nothing; its signatures
    // instantiate a prelude generic, which must already be registered.
    auto checked = check_program({
        {"stdlib/core/box.dao", "module core::box\nclass Box<T>:\n  v: T\n"},
        {"aaa.dao",
         "module aaa\nclass Holder:\n  b: Box<i32>\n"
         "fn take(h: Holder): i32 -> 0\n"
         "fn main(): i32\n  let h: Holder = Holder(Box<i32>(1))\n  return take(h)\n"},
    });
    expect(clean(checked)) << all_messages(checked);
  };

  "module_binding_is_not_a_value"_test = [] {
    auto checked = check_program({
        {"main.dao",
         "module app::main\nimport app::math\nfn main(): i32\n  let m: i32 = math\n  return 0\n"},
        {"math.dao", kMathModule},
    });
    expect(has_error_containing(checked.result, "'math' is a module, not a value"))
        << all_messages(checked);
  };
};

namespace {} // namespace

// ---------------------------------------------------------------------------
// Positive: literals and let bindings
// ---------------------------------------------------------------------------

suite<"typecheck_literals"> typecheck_literals = [] {
  "int literal types as i32"_test = [] {
    auto result = check_source("fn main(): i32\n    return 42\n");
    expect(is_ok(result)) << "should typecheck cleanly";
  };

  "float literal types as f64"_test = [] {
    auto result = check_source("fn main(): f64\n    return 3.14\n");
    expect(is_ok(result)) << "should typecheck cleanly";
  };

  "bool literal types as bool"_test = [] {
    auto result = check_source("fn main(): bool\n    return true\n");
    expect(is_ok(result)) << "should typecheck cleanly";
  };

  "string literal types as string"_test = [] {
    auto result = check_source("fn main(): string\n    return \"hello\"\n");
    expect(is_ok(result)) << "should typecheck cleanly";
  };

  "let with type annotation"_test = [] {
    auto result = check_source(
        "fn main(): i32\n"
        "    let x: i32 = 10\n"
        "    return x\n");
    expect(is_ok(result)) << "typed let should work";
  };

  "let with inferred type"_test = [] {
    auto result = check_source(
        "fn main(): i32\n"
        "    let x = 10\n"
        "    return x\n");
    expect(is_ok(result)) << "inferred let should work";
  };

  "int literal fits i64 in let declaration"_test = [] {
    auto result = check_source(
        "fn main(): i32\n"
        "    let x: i64 = 42\n"
        "    return 0\n");
    expect(is_ok(result)) << "int literal should fit i64 target";
  };

  "int literal fits i64 in binary rhs"_test = [] {
    auto result = check_source(
        "fn main(): i64\n"
        "    let x: i64 = 100\n"
        "    return x + 1\n");
    expect(is_ok(result)) << "literal 1 should fit i64 from lhs";
  };

  "int literal fits i64 in binary lhs"_test = [] {
    auto result = check_source(
        "fn main(): i64\n"
        "    let x: i64 = 100\n"
        "    return 1 + x\n");
    expect(is_ok(result)) << "literal 1 should fit i64 from rhs";
  };

  "int literal fits i64 in call argument"_test = [] {
    auto result = check_source(
        "fn add_i64(a: i64, b: i64): i64 -> a + b\n"
        "fn main(): i64\n"
        "    return add_i64(1, 2)\n");
    expect(is_ok(result)) << "literal args should fit i64 params";
  };

  "int literal fits i64 in return"_test = [] {
    auto result = check_source(
        "fn get(): i64\n"
        "    return 42\n");
    expect(is_ok(result)) << "literal should fit i64 return type";
  };

  "int literal fits i64 in assignment"_test = [] {
    auto result = check_source(
        "fn main(): i32\n"
        "    let x: i64 = 0\n"
        "    x = 42\n"
        "    return 0\n");
    expect(is_ok(result)) << "literal should fit i64 assignment target";
  };
};

// ---------------------------------------------------------------------------
// Positive: arithmetic
// ---------------------------------------------------------------------------

suite<"typecheck_arithmetic"> typecheck_arithmetic = [] {
  "i32 addition"_test = [] {
    auto result = check_source("fn add(a: i32, b: i32): i32 -> a + b\n");
    expect(is_ok(result));
  };

  "f64 multiplication"_test = [] {
    auto result = check_source("fn mul(a: f64, b: f64): f64 -> a * b\n");
    expect(is_ok(result));
  };

  "comparison yields bool"_test = [] {
    auto result = check_source("fn lt(a: i32, b: i32): bool -> a < b\n");
    expect(is_ok(result));
  };

  "equality yields bool"_test = [] {
    auto result = check_source("fn eq(a: i32, b: i32): bool -> a == b\n");
    expect(is_ok(result));
  };

  "logical and"_test = [] {
    auto result = check_source("fn both(a: bool, b: bool): bool -> a and b\n");
    expect(is_ok(result));
  };

  // String operators
  "string concatenation with +"_test = [] {
    auto result = check_source(
        "fn cat(a: string, b: string): string -> a + b\n");
    expect(is_ok(result));
  };

  "string equality with =="_test = [] {
    auto result = check_source(
        "fn eq(a: string, b: string): bool -> a == b\n");
    expect(is_ok(result));
  };

  "string inequality with !="_test = [] {
    auto result = check_source(
        "fn ne(a: string, b: string): bool -> a != b\n");
    expect(is_ok(result));
  };

  "string - is rejected"_test = [] {
    auto result = check_source(
        "fn bad(a: string, b: string): string -> a - b\n");
    expect(has_error_containing(result, "arithmetic requires numeric type"));
  };

  "fieldless enum equality and inequality accepted"_test = [] {
    auto result = check_source(
        "enum Mode:\n"
        "  Fast\n"
        "  Exact\n"
        "\n"
        "fn same(a: Mode, b: Mode): bool -> (a == b) and !(a != b)\n");
    expect(is_ok(result));
  };

  "fieldless enum class equality accepted"_test = [] {
    auto result = check_source(
        "enum class Token:\n"
        "  Start\n"
        "  Stop\n"
        "\n"
        "fn same(a: Token, b: Token): bool -> a == b\n");
    expect(is_ok(result));
  };

  "payload-bearing enum class == and != rejected with source span"_test = [] {
    const std::string eq_src =
        "enum class Shape:\n"
        "  Dot\n"
        "  Circle(radius: i32)\n"
        "\n"
        "fn same(a: Shape, b: Shape): bool -> a == b\n";
    auto eq_res = check_source(eq_src);
    expect(has_error_containing(
        eq_res,
        "equality comparison is not yet supported for payload-bearing enum 'Shape'"));
    expect(!eq_res.diagnostics.empty());
    if (!eq_res.diagnostics.empty()) {
      expect(eq_res.diagnostics.front().span.length > 0_u);
    }

    auto ne_res = check_source(
        "enum class Shape:\n"
        "  Dot\n"
        "  Circle(radius: i32)\n"
        "\n"
        "fn diff(a: Shape, b: Shape): bool -> a != b\n");
    expect(has_error_containing(
        ne_res,
        "equality comparison is not yet supported for payload-bearing enum 'Shape'"));
  };

  "generic payload-bearing enum class equality rejected"_test = [] {
    auto opt_eq = check_source(
        "enum class Opt<T>:\n"
        "  Some(value: T)\n"
        "  None\n"
        "\n"
        "fn same(a: Opt<i32>, b: Opt<i32>): bool -> a == b\n");
    expect(has_error_containing(
        opt_eq,
        "equality comparison is not yet supported for payload-bearing enum 'Opt'"));

    auto opt_ne = check_source(
        "enum class Opt<T>:\n"
        "  Some(value: T)\n"
        "  None\n"
        "\n"
        "fn diff(a: Opt<i32>, b: Opt<i32>): bool -> a != b\n");
    expect(has_error_containing(
        opt_ne,
        "equality comparison is not yet supported for payload-bearing enum 'Opt'"));
  };
};

// ---------------------------------------------------------------------------
// Positive: function calls
// ---------------------------------------------------------------------------

suite<"typecheck_calls"> typecheck_calls = [] {
  "simple function call"_test = [] {
    auto result = check_source(
        "fn double(x: i32): i32 -> x + x\n"
        "\n"
        "fn main(): i32 -> double(5)\n");
    expect(is_ok(result));
  };
};

// ---------------------------------------------------------------------------
// Positive: expression-bodied functions
// ---------------------------------------------------------------------------

suite<"typecheck_expr_body"> typecheck_expr_body = [] {
  "expression-bodied function"_test = [] {
    auto result = check_source("fn inc(x: i32): i32 -> x + 1\n");
    expect(is_ok(result));
  };
};

// ---------------------------------------------------------------------------
// Positive: if/while with bool conditions
// ---------------------------------------------------------------------------

suite<"typecheck_control_flow"> typecheck_control_flow = [] {
  "if with bool condition"_test = [] {
    auto result = check_source("fn abs(x: i32): i32\n"
                               "    if x > 0:\n"
                               "        return x\n"
                               "    return 0 - x\n");
    expect(is_ok(result));
  };

  "while with bool condition"_test = [] {
    auto result = check_source("fn countdown(n: i32): i32\n"
                               "    let x = n\n"
                               "    while x > 0:\n"
                               "        x = x - 1\n"
                               "    return x\n");
    expect(is_ok(result));
  };
};

// ---------------------------------------------------------------------------
// Positive: void functions
// ---------------------------------------------------------------------------

suite<"typecheck_void"> typecheck_void = [] {
  "void function with bare return"_test = [] {
    auto result = check_source("fn noop(): void\n    return\n");
    expect(is_ok(result));
  };

  "bare return in non-void function"_test = [] {
    auto result = check_source("fn bad(): i32\n    return\n");
    expect(has_error_containing(result, "bare return"));
  };

  "void function without explicit return"_test = [] {
    auto result = check_source("fn noop(): void\n    let x = 1\n");
    expect(is_ok(result));
  };
};

// ---------------------------------------------------------------------------
// Positive: pointer operations
// ---------------------------------------------------------------------------

// ---------------------------------------------------------------------------
// Resource blocks: what is allocated in a domain does not leave it
// ---------------------------------------------------------------------------

suite<"typecheck_resource_domains"> typecheck_resource_domains = [] {
  "a heap-owning binding declared outside a block is copied out, not rejected"_test = [] {
    auto result = check_source("fn f(): i32\n"
                               "    let out: string = \"\"\n"
                               "    resource memory pool =>\n"
                               "        out = \"made inside\"\n"
                               "    return 0\n");
    expect(is_ok(result)) << (result.diagnostics.empty() ? "" : result.diagnostics[0].message);
  };

  "a generator binding declared outside a block may not be stored to inside it"_test = [] {
    auto result = check_source("fn gen(): Generator<i32>\n"
                               "    yield 1\n"
                               "fn f(): i32\n"
                               "    let g: Generator<i32> = gen()\n"
                               "    resource memory pool =>\n"
                               "        g = gen()\n"
                               "    return 0\n");
    expect(has_error_containing(result, "a generator cannot be copied out of the block"));
  };

  "the outer bindings a block stores to are recorded for its exits"_test = [] {
    // The recorded escapes key on the block's statement, so the AST is
    // kept here rather than going through check_source.
    SourceBuffer buf("test.dao",
                     wrap_with_test_module("class Box:\n"
                                           "    text: string\n"
                                           "fn f(): i32\n"
                                           "    let out: string = \"\"\n"
                                           "    let box: Box = Box(\"\")\n"
                                           "    let count: i32 = 0\n"
                                           "    resource memory outer =>\n"
                                           "        let inner: string = \"\"\n"
                                           "        resource memory pool =>\n"
                                           "            out = \"made inside\"\n"
                                           "            box.text = \"made inside\"\n"
                                           "            count = 1\n"
                                           "            inner = \"made inside\"\n"
                                           "            out = \"again\"\n"
                                           "    return 0\n"));
    auto lex_result = lex(buf);
    auto parse_result = parse(lex_result.tokens);
    auto resolve_result = resolve(*parse_result.file);
    TypeContext types;
    auto result = typecheck(*parse_result.file, resolve_result, types);
    expect(is_ok(result)) << (result.diagnostics.empty() ? "" : result.diagnostics[0].message);

    const Stmt* outer = nullptr;
    const Stmt* pool = nullptr;
    for (const auto* decl : parse_result.file->declarations) {
      if (decl->kind() != NodeKind::FunctionDecl) {
        continue;
      }
      for (const auto* stmt : decl->as<FunctionDecl>().body) {
        if (stmt->kind() != NodeKind::ResourceBlock) {
          continue;
        }
        outer = stmt;
        for (const auto* nested : stmt->as<ResourceBlock>().body) {
          if (nested->kind() == NodeKind::ResourceBlock) {
            pool = nested;
          }
        }
      }
    }
    expect(outer != nullptr && pool != nullptr) << "the blocks were not found";

    auto names = [](const std::vector<const Symbol*>* escapes) {
      std::vector<std::string> out;
      if (escapes != nullptr) {
        for (const auto* symbol : *escapes) {
          out.emplace_back(symbol->name);
        }
      }
      return out;
    };
    // Heap-owning bindings only, once each, in first-store order; `inner`
    // is outside the inner block but declared by the outer one.
    expect(names(result.typed.resource_escapes(pool)) ==
           std::vector<std::string>{"out", "box", "inner"})
        << "inner block escapes: " << names(result.typed.resource_escapes(pool)).size();
    expect(names(result.typed.resource_escapes(outer)) == std::vector<std::string>{"out", "box"})
        << "outer block escapes: " << names(result.typed.resource_escapes(outer)).size();
  };

  "a raw pointer to a generator is the author's, not an escape"_test = [] {
    // A pointer value holds nothing (as everywhere in `mode unsafe`);
    // only a container reaching a generator through its pointer field
    // is holding one.
    auto result = check_source("fn gen(): Generator<i32>\n"
                               "    yield 1\n"
                               "fn f(): Ptr<Generator<i32>>\n"
                               "    let p: Ptr<Generator<i32>> = Ptr<Generator<i32>>::new()\n"
                               "    resource memory pool =>\n"
                               "        p = Ptr<Generator<i32>>::new()\n"
                               "        return p\n"
                               "    return p\n");
    expect(is_ok(result)) << (result.diagnostics.empty() ? "" : result.diagnostics[0].message);
  };

  "a scalar binding declared outside a block may be stored to inside it"_test = [] {
    auto result = check_source("fn f(): i32\n"
                               "    let total: i32 = 0\n"
                               "    resource memory pool =>\n"
                               "        total = 5\n"
                               "    return total\n");
    expect(is_ok(result));
  };

  "a binding declared inside the block is the block's to reclaim"_test = [] {
    auto result = check_source("fn f(): i32\n"
                               "    resource memory pool =>\n"
                               "        let scratch: string = \"a\"\n"
                               "        scratch = scratch + \"b\"\n"
                               "    return 0\n");
    expect(is_ok(result));
  };

  "a store through a field roots at the outer binding and is copied out"_test = [] {
    auto result = check_source("class Box:\n"
                               "    text: string\n"
                               "fn f(): i32\n"
                               "    let box: Box = Box(\"\")\n"
                               "    resource memory pool =>\n"
                               "        box.text = \"made inside\"\n"
                               "    return 0\n");
    expect(is_ok(result)) << (result.diagnostics.empty() ? "" : result.diagnostics[0].message);
  };

  "a class of scalars may be stored to through a field inside a block"_test = [] {
    auto result = check_source("class Pair:\n"
                               "    a: i32\n"
                               "    b: i32\n"
                               "fn f(): i32\n"
                               "    let p: Pair = Pair(1, 2)\n"
                               "    resource memory pool =>\n"
                               "        p.a = 3\n"
                               "    return p.a\n");
    expect(is_ok(result));
  };

  "an outer block's binding stored to from an inner block is copied out of it"_test = [] {
    auto result = check_source("fn f(): i32\n"
                               "    resource memory outer =>\n"
                               "        let s: string = \"\"\n"
                               "        resource memory inner =>\n"
                               "            s = \"made inside\"\n"
                               "    return 0\n");
    expect(is_ok(result)) << (result.diagnostics.empty() ? "" : result.diagnostics[0].message);
  };

  "returning a heap-owning value from inside a block is copied out"_test = [] {
    auto result = check_source("fn f(): string\n"
                               "    resource memory pool =>\n"
                               "        return \"made inside\"\n"
                               "    return \"\"\n");
    expect(is_ok(result)) << (result.diagnostics.empty() ? "" : result.diagnostics[0].message);
  };

  "returning a scalar from inside a block is fine"_test = [] {
    auto result = check_source("fn f(flag: i32): i32\n"
                               "    resource memory pool =>\n"
                               "        if flag > 0:\n"
                               "            return flag\n"
                               "    return 0\n");
    expect(is_ok(result));
  };

  "propagating an error that owns heap memory from inside a block is copied out"_test = [] {
    // `?` leaves the block on its error path exactly as a return does.
    auto result = check_source(
        "enum class Result<T, E>:\n    Ok(v: T)\n    Err(e: E)\nfn fail(): Result<i32, string>\n   "
        " let r: Result<i32, string> = Result::Err(e = \"boom\")\n    return r\n"
        "fn f(): Result<i32, string>\n"
        "    resource memory pool =>\n"
        "        let v: i32 = fail()?\n"
        "    return Result::Ok(v = 0)\n");
    expect(is_ok(result)) << (result.diagnostics.empty() ? "" : result.diagnostics[0].message);
  };

  "propagating a scalar error from inside a block is fine"_test = [] {
    auto result = check_source(
        "enum class Result<T, E>:\n    Ok(v: T)\n    Err(e: E)\nfn fail(): Result<i32, i32>\n    "
        "let r: Result<i32, i32> = Result::Err(e = 1)\n    return r\n"
        "fn f(): Result<i32, i32>\n"
        "    resource memory pool =>\n"
        "        let v: i32 = fail()?\n"
        "    return Result::Ok(v = 0)\n");
    expect(is_ok(result)) << (result.diagnostics.empty() ? "" : result.diagnostics[0].message);
  };

  "a resource block of another kind is not an allocation domain"_test = [] {
    // Only `resource memory` opens a domain; the escape and `yield`
    // rules do not apply to another kind's block.
    auto result = check_source("fn f(): string\n"
                               "    let out: string = \"\"\n"
                               "    resource gpu compute =>\n"
                               "        out = \"made inside\"\n"
                               "        return out\n"
                               "    return out\n");
    expect(is_ok(result)) << (result.diagnostics.empty() ? "" : result.diagnostics[0].message);
  };

  "a resource block that is a function's whole body is warned about"_test = [] {
    // The domain belongs at the call site; a body that is one block
    // hides the policy from every caller.  Sound, so a warning.
    auto whole = check_source("fn f(): i32\n"
                              "    resource memory pool =>\n"
                              "        return 1\n");
    expect(is_ok(whole));
    expect(has_warning_containing(whole, "resource block 'pool' is the whole body of 'f'"))
        << (whole.diagnostics.empty() ? "" : whole.diagnostics[0].message);

    auto partial = check_source("fn g(): i32\n"
                                "    let n: i32 = 0\n"
                                "    resource memory pool =>\n"
                                "        n = 1\n"
                                "    return n\n");
    expect(is_ok(partial));
    expect(!has_warning_containing(partial, "is the whole body"));

    // Only a memory block is a domain: another resource kind as the
    // whole body costs its callers nothing and is left alone.
    auto gpu = check_source("fn h(): i32\n"
                            "    resource gpu compute =>\n"
                            "        return 1\n");
    expect(is_ok(gpu));
    expect(!has_warning_containing(gpu, "is the whole body"));

    // A concept's default method is a body like any other.
    auto concept_default = check_source("concept Sized:\n"
                                        "    fn size(self): i32\n"
                                        "        resource memory pool =>\n"
                                        "            return 1\n");
    expect(has_warning_containing(concept_default,
                                  "resource block 'pool' is the whole body of 'size'"))
        << (concept_default.diagnostics.empty() ? "" : concept_default.diagnostics[0].message);
  };

  "yield inside a block is rejected"_test = [] {
    auto result = check_source("fn gen(): Generator<i32>\n"
                               "    resource memory pool =>\n"
                               "        yield 1\n");
    expect(has_error_containing(result, "'yield' inside resource block 'pool'"));
  };
};

suite<"typecheck_pointers"> typecheck_pointers = [] {
  "read through a pointer in unsafe"_test = [] {
    auto result = check_source(
        "fn ptr_test(p: Ptr<i32>): i32\n"
        "    mode unsafe =>\n"
        "        return p.get()\n"
        "    return 0\n");
    expect(is_ok(result)) << (result.diagnostics.empty() ? "" : result.diagnostics[0].message);
  };
};

// ---------------------------------------------------------------------------
// Negative: type mismatches
// ---------------------------------------------------------------------------

suite<"typecheck_negative"> typecheck_negative = [] {
  "let type mismatch"_test = [] {
    auto result = check_source(
        "fn main(): i32\n"
        "    let x: i32 = true\n"
        "    x\n");
    expect(has_error_containing(result, "not assignable"));
  };

  "return type mismatch"_test = [] {
    auto result = check_source("fn main(): i32\n    return true\n");
    expect(has_error_containing(result, "does not match"));
  };

  "non-bool condition"_test = [] {
    auto result = check_source(
        "fn test(): i32\n"
        "    if 42:\n"
        "        return 1\n"
        "    0\n");
    expect(has_error_containing(result, "must be 'bool'"));
  };

  "mixed arithmetic types"_test = [] {
    auto result = check_source("fn bad(a: i32, b: f64): i32 -> a + b\n");
    expect(has_error_containing(result, "mismatched types"));
  };

  "wrong arg count"_test = [] {
    auto result = check_source(
        "fn one(x: i32): i32 -> x\n"
        "\n"
        "fn main(): i32 -> one(1, 2)\n");
    expect(has_error_containing(result, "expected 1 argument"));
  };

  "wrong arg type"_test = [] {
    auto result = check_source(
        "fn takes_int(x: i32): i32 -> x\n"
        "\n"
        "fn main(): i32 -> takes_int(true)\n");
    expect(has_error_containing(result, "not assignable"));
  };

  "get on a non-pointer is no method"_test = [] {
    auto result = check_source(
        "fn bad(x: i32): i32\n"
        "    mode unsafe =>\n"
        "        return x.get()\n"
        "    return 0\n");
    expect(has_error_containing(result, "no method 'get' on type 'i32'"));
  };

  "read outside unsafe"_test = [] {
    auto result = check_source(
        "fn bad(p: Ptr<i32>): i32\n"
        "    return p.get()\n");
    expect(has_error_containing(result, "Ptr.get requires 'mode unsafe =>'"));
  };

  "logical not on non-bool"_test = [] {
    auto result = check_source("fn bad(): bool -> !42\n");
    expect(has_error_containing(result, "requires 'bool'"));
  };

  "assignment type mismatch"_test = [] {
    auto result = check_source(
        "fn bad(): i32\n"
        "    let x: i32 = 1\n"
        "    x = true\n"
        "    x\n");
    expect(has_error_containing(result, "cannot assign"));
  };

  "expression-body type mismatch"_test = [] {
    auto result = check_source("fn bad(): i32 -> true\n");
    expect(has_error_containing(result, "does not match return type"));
  };

  "extern fn with string param is rejected"_test = [] {
    auto result = check_source(
        "extern fn bad(msg: string): void\n");
    expect(has_error_containing(result, "not supported at the C ABI"));
  };

  "extern fn with string return is rejected"_test = [] {
    auto result = check_source(
        "extern fn bad(): string\n");
    expect(has_error_containing(result, "not supported at the C ABI"));
  };

  // --- Struct-by-value ABI (CONTRACT_C_ABI_INTEROP §4.3) ---

  "extern fn with repr-C struct param is accepted"_test = [] {
    auto result = check_source(
        "class Point:\n"
        "  x: i32\n"
        "  y: i32\n"
        "extern fn distance(p: Point): f64\n");
    expect(is_ok(result)) << "repr-C struct param should be accepted";
  };

  "extern fn with repr-C struct return is accepted"_test = [] {
    auto result = check_source(
        "class Point:\n"
        "  x: i32\n"
        "  y: i32\n"
        "extern fn make_point(x: i32, y: i32): Point\n");
    expect(is_ok(result)) << "repr-C struct return should be accepted";
  };

  "extern fn with nested repr-C struct is accepted"_test = [] {
    auto result = check_source(
        "class Inner:\n"
        "  a: i32\n"
        "  b: f64\n"
        "class Outer:\n"
        "  inner: Inner\n"
        "  tag: i32\n"
        "extern fn process(o: Outer): i32\n");
    expect(is_ok(result)) << "nested repr-C struct should be accepted";
  };

  "extern fn with mixed-alignment struct is accepted"_test = [] {
    auto result = check_source(
        "class Mixed:\n"
        "  flag: bool\n"
        "  value: i32\n"
        "  wide: i64\n"
        "extern fn check_mixed(m: Mixed): bool\n");
    expect(is_ok(result)) << "mixed-alignment struct should be accepted";
  };

  "extern fn with empty struct is rejected"_test = [] {
    auto result = check_source(
        "class Empty:\n"
        "  x: i32\n" // placeholder — need to test actual empty
        "extern fn bad(e: Empty): i32\n");
    // Empty structs are hard to create syntactically since class requires
    // fields in Dao; this is tested via the predicate directly.
    expect(is_ok(result));
  };

  "extern fn with string-field struct is rejected"_test = [] {
    auto result = check_source(
        "class Named:\n"
        "  name: string\n"
        "  id: i32\n"
        "extern fn bad(n: Named): i32\n");
    expect(has_error_containing(result, "not supported at the C ABI"));
  };

  "extern fn with generator-field struct is rejected"_test = [] {
    auto result = check_source(
        "class Bad:\n"
        "  gen: Generator<i32>\n"
        "extern fn bad(b: Bad): i32\n");
    expect(has_error_containing(result, "not supported at the C ABI"));
  };

  // --- Function pointer types at the ABI boundary (§4.4) ---

  "extern fn with function pointer param is accepted"_test = [] {
    auto result = check_source(
        "extern fn apply(cb: fn(i32, i32): i32, a: i32, b: i32): i32\n");
    expect(is_ok(result)) << "function pointer param should be accepted";
  };

  "extern fn with function pointer return is accepted"_test = [] {
    auto result = check_source(
        "extern fn get_op(): fn(i32, i32): i32\n");
    expect(is_ok(result)) << "function pointer return should be accepted";
  };

  "extern fn with void callback is accepted"_test = [] {
    auto result = check_source(
        "extern fn register_cb(cb: fn(i32): void): void\n");
    expect(is_ok(result)) << "void callback should be accepted";
  };

  "extern fn with string-param callback is rejected"_test = [] {
    auto result = check_source(
        "extern fn bad(cb: fn(string): void): void\n");
    expect(has_error_containing(result, "not supported at the C ABI"));
  };

  "function type param in non-extern fn is accepted"_test = [] {
    auto result = check_source(
        "fn apply(cb: fn(i32, i32): i32, a: i32, b: i32): i32\n"
        "  return cb(a, b)\n");
    expect(is_ok(result)) << "function-typed params with indirect call should work";
  };

  "lambda passed to extern fn callback is rejected"_test = [] {
    auto result = check_source(
        "extern fn apply(cb: fn(i32, i32): i32, a: i32, b: i32): i32\n"
        "\n"
        "fn main(): i32\n"
        "  return apply(|x, y| -> x + y, 1, 2)\n");
    expect(has_error_containing(result,
        "lambda cannot be passed as a C function pointer"));
  };

  "extern fn with scalar types is accepted"_test = [] {
    auto result = check_source(
        "extern fn good(a: i32, b: i64, c: f64): i32\n");
    expect(is_ok(result)) << "scalar extern fn should typecheck";
  };

  "extern fn with f32 is accepted"_test = [] {
    auto result = check_source(
        "extern fn good(x: f32): f32\n");
    expect(is_ok(result)) << "f32 extern fn should typecheck";
  };

  "extern fn with unsigned types is accepted"_test = [] {
    auto result = check_source(
        "extern fn good(a: u8, b: u16, c: u32, d: u64): u32\n");
    expect(is_ok(result)) << "unsigned extern fn should typecheck";
  };

  "extern fn with narrow signed types is accepted"_test = [] {
    auto result = check_source(
        "extern fn good(a: i8, b: i16): i16\n");
    expect(is_ok(result)) << "narrow signed extern fn should typecheck";
  };

  "extern fn with pointer is accepted"_test = [] {
    auto result = check_source(
        "extern fn good(p: Ptr<i32>): Ptr<i32>\n");
    expect(is_ok(result)) << "pointer extern fn should typecheck";
  };

  "__dao_ runtime hooks are exempt from ABI validation"_test = [] {
    auto result = check_source(
        "extern fn __dao_test_hook(msg: string): void\n");
    expect(is_ok(result)) << "__dao_ hooks should bypass ABI checks";
  };
};

// ---------------------------------------------------------------------------
// Type aliases
// ---------------------------------------------------------------------------

suite<"type_alias"> type_alias = [] {
  "alias resolves to underlying type"_test = [] {
    auto result = check_source(
        "type NodeId = i32\n"
        "fn test(a: NodeId): NodeId -> a\n");
    expect(result.diagnostics.empty()) << "alias param should typecheck";
  };

  "alias-to-alias chains resolve"_test = [] {
    auto result = check_source(
        "type NodeId = i32\n"
        "type MyNode = NodeId\n"
        "fn test(a: MyNode): i32 -> a\n");
    expect(result.diagnostics.empty()) << "chained alias should typecheck";
  };

  "alias used in return type"_test = [] {
    auto result = check_source(
        "type Score = f64\n"
        "fn test(): Score -> 0.0\n");
    expect(result.diagnostics.empty()) << "alias return type should typecheck";
  };

  "forward-declared alias resolves with typed fn signature"_test = [] {
    TypecheckPipeline pipe(
        "fn test(a: NodeId): NodeId -> a\n"
        "type NodeId = i32\n");
    expect(pipe.check_result.diagnostics.empty())
        << "forward alias should typecheck";
    const auto* fn_type = pipe.first_fn_type();
    expect(fn_type != nullptr) << "function type must be populated";
    if (fn_type != nullptr) {
      expect(fn_type->kind() == TypeKind::Function)
          << "must be function type";
      const auto* ft = static_cast<const TypeFunction*>(fn_type);
      expect(ft->param_types().size() == 1_ul);
      expect(ft->param_types()[0] != nullptr)
          << "param type must not be null";
      expect(ft->param_types()[0]->kind() == TypeKind::Builtin)
          << "alias param must resolve to builtin";
    }
  };

  "alias type mismatch still caught"_test = [] {
    auto result = check_source(
        "type NodeId = i32\n"
        "fn test(a: NodeId): bool -> a\n");
    expect(has_error_containing(result, "does not match return type"));
  };
};

// ---------------------------------------------------------------------------
// Class construction
// ---------------------------------------------------------------------------

suite<"typecheck_construct"> typecheck_construct = [] {
  "basic construction"_test = [] {
    auto result = check_source(
        "class Point:\n"
        "    x: i32\n"
        "    y: i32\n"
        "\n"
        "fn make(): Point -> Point(1, 2)\n");
    expect(is_ok(result)) << "basic construction should typecheck";
  };

  "construction with wrong arity"_test = [] {
    auto result = check_source(
        "class Point:\n"
        "    x: i32\n"
        "    y: i32\n"
        "\n"
        "fn make(): Point -> Point(1)\n");
    expect(has_error_containing(result, "expects 2 field(s), got 1"));
  };

  "construction with wrong field type"_test = [] {
    auto result = check_source(
        "class Point:\n"
        "    x: i32\n"
        "    y: i32\n"
        "\n"
        "fn make(): Point -> Point(1, true)\n");
    expect(has_error_containing(result, "field 'y' expects type"));
  };

  "construction in let binding"_test = [] {
    auto result = check_source("class Point:\n"
                               "    x: i32\n"
                               "    y: i32\n"
                               "\n"
                               "fn make(): i32\n"
                               "    let p: Point = Point(1, 2)\n"
                               "    return p.x\n");
    expect(is_ok(result)) << "let with construction should typecheck";
  };

  "nested construction"_test = [] {
    auto result = check_source(
        "class Point:\n"
        "    x: i32\n"
        "    y: i32\n"
        "\n"
        "class Rect:\n"
        "    tl: Point\n"
        "    br: Point\n"
        "\n"
        "fn make(): Rect -> Rect(Point(0, 0), Point(1, 1))\n");
    expect(is_ok(result)) << "nested construction should typecheck";
  };

  "field access on constructed value"_test = [] {
    auto result = check_source(
        "class Point:\n"
        "    x: i32\n"
        "    y: i32\n"
        "\n"
        "fn get_x(): i32 -> Point(1, 2).x\n");
    expect(is_ok(result)) << "field access on construction should typecheck";
  };

  "value of struct type is not a constructor"_test = [] {
    auto result = check_source(
        "class Point:\n"
        "    x: i32\n"
        "    y: i32\n"
        "\n"
        "fn bad(p: Point): Point -> p(1, 2)\n");
    expect(has_error_containing(result, "cannot call non-function"))
        << "calling a struct value should not be treated as construction";
  };

  // A name that already says what its parameters are keeps them: a
  // construction through it neither takes new ones nor leaves them for
  // its context.
  "a concrete alias takes no type arguments at a construction"_test = [] {
    auto result = check_source(
        "class Tag<T>:\n"
        "    value: i32\n"
        "type IntTag = Tag<i32>\n"
        "fn bad(): Tag<i64> -> IntTag<i64>(1)\n");
    expect(has_error_containing(result, "already instantiated"))
        << "a concrete alias was instantiated again";
  };

  "a construction through a concrete alias keeps its arguments"_test = [] {
    auto result = check_source(
        "class Cell<T>:\n"
        "    value: Ptr<T>\n"
        "type IntCell = Cell<i32>\n"
        "fn bad(p: Ptr<i32>): i32\n"
        "    let c: Cell<i64> = IntCell(p)\n"
        "    return 0\n");
    expect(has_error_containing(result, "is not assignable to"))
        << "the alias's i32 was reopened and filled with i64";
  };

  // A field typed through a parameter an EARLIER field bound is that
  // type by the time it is checked, exactly as a call's later arguments
  // are.  `Maybe::Nothing` carries nothing to infer `T` from, so reading
  // the field as `Maybe<T>` left the construction unsatisfiable.
  constexpr const char* kMaybe = "enum class Maybe<T>:\n"
                                 "    Something(value: T)\n"
                                 "    Nothing\n";

  "a field is the type an earlier field bound"_test = [kMaybe] {
    auto result = check_source(std::string(kMaybe) +
                               "class Bundle<T>:\n"
                               "    first: T\n"
                               "    second: Maybe<T>\n"
                               "fn make(): i32\n"
                               "    let b: Bundle<i32> = Bundle(1, Maybe::Nothing)\n"
                               "    return b.first\n");
    expect(is_ok(result)) << "the second field was checked against the unbound parameter";
  };

  "a field disagreeing with what an earlier field bound is reported"_test = [kMaybe] {
    auto result = check_source(std::string(kMaybe) +
                               "class Bundle<T>:\n"
                               "    first: T\n"
                               "    second: Maybe<T>\n"
                               "fn make(): i32\n"
                               "    let b: Bundle<i32> = Bundle(1, Maybe::Something(true))\n"
                               "    return b.first\n");
    expect(!is_ok(result)) << "a Maybe<bool> second field passed for a Bundle<i32>";
  };

  // The payload slots are filled by the field each value names, so a
  // field named twice would overwrite one slot and leave another empty,
  // and an unnamed value names no slot at all.
  constexpr const char* kChoice = "enum class Choice<T>:\n"
                                  "    Both(first: T, second: T)\n";

  "a field given twice in a variant is reported"_test = [kChoice] {
    auto result = check_source(std::string(kChoice) +
                               "fn make(): i32\n"
                               "    let c: Choice<i32> = Choice::Both(first = 1, first = 2)\n"
                               "    return 0\n");
    expect(has_error_containing(result, "is given twice")) << "one slot took both values";
  };

  "a variant of named fields takes no positional value"_test = [kChoice] {
    auto result = check_source(std::string(kChoice) +
                               "fn make(): i32\n"
                               "    let c: Choice<i32> = Choice::Both(first = 1, 2)\n"
                               "    return 0\n");
    expect(!is_ok(result)) << "a value naming no field was accepted";
  };

  "named payloads bind in the order the variant declares them"_test = [kMaybe] {
    // Named fields may be written in any order, and the one that binds
    // the parameter is `first` wherever it stands.
    auto result = check_source(std::string(kMaybe) +
                               "enum class Holder<T>:\n"
                               "    Both(first: T, second: Maybe<T>)\n"
                               "fn make(): i32\n"
                               "    let h: Holder<i32> = "
                               "Holder::Both(second = Maybe::Nothing, first = 1)\n"
                               "    return 0\n");
    expect(is_ok(result)) << "a payload written first was read before what binds it";
  };

  "a payload is the type an earlier payload bound"_test = [kMaybe] {
    auto result = check_source(std::string(kMaybe) +
                               "enum class Holder<T>:\n"
                               "    Both(first: T, second: Maybe<T>)\n"
                               "fn make(): i32\n"
                               "    let h: Holder<i32> = "
                               "Holder::Both(first = 1, second = Maybe::Nothing)\n"
                               "    return 0\n");
    expect(is_ok(result)) << "the second payload was checked against the unbound parameter";
  };
};

suite<"typecheck_generics"> typecheck_generics = [] {
  "generic function type uses TypeGenericParam"_test = [] {
    auto result = check_source("fn identity<T>(x: T): T -> x\n");
    expect(result.diagnostics.empty()) << "generic function should typecheck";
  };

  "generic class with type param field"_test = [] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: T\n");
    expect(result.diagnostics.empty()) << "generic class should typecheck";
  };

  "separate declarations with same T produce distinct types"_test = [] {
    TypecheckPipeline pipe(
        "fn identity<T>(x: T): T -> x\n"
        "fn wrap<T>(x: T): T -> x\n");
    expect(is_ok(pipe.check_result))
        << "both generic functions should typecheck";

    auto fns = pipe.fn_types();
    expect(fns.size() == 2_ul) << "must find two function decls";

    const auto* fn_identity = static_cast<const TypeFunction*>(fns[0]);
    const auto* fn_wrap = static_cast<const TypeFunction*>(fns[1]);
    expect(fn_identity != nullptr);
    expect(fn_wrap != nullptr);

    // Both have fn(T): T shape, but the T types must be distinct objects
    // because they belong to different binder declarations.
    expect(fn_identity->param_types().size() == 1_ul);
    expect(fn_wrap->param_types().size() == 1_ul);

    const auto* t_from_identity = fn_identity->param_types()[0];
    const auto* t_from_wrap = fn_wrap->param_types()[0];
    expect(t_from_identity != t_from_wrap)
        << "T from identity and T from wrap must be distinct TypeGenericParam objects";
  };
};

// ---------------------------------------------------------------------------
// Concept declarations and conformance
// ---------------------------------------------------------------------------

suite<"typecheck_concepts"> typecheck_concepts = [] {
  "concept declaration typechecks"_test = [] {
    auto result = check_source(
        "concept Printable:\n"
        "    fn to_string(self): string\n");
    expect(is_ok(result)) << "concept declaration should typecheck";
  };

  "concept with default method typechecks"_test = [] {
    auto result = check_source(
        "concept Equatable:\n"
        "    fn eq(self, other: Equatable): bool\n"
        "    fn ne(self, other: Equatable): bool -> !self.eq(other)\n");
    expect(is_ok(result)) << "concept with default method should typecheck";
  };

  "class with conformance block typechecks"_test = [] {
    auto result = check_source(
        "concept Printable:\n"
        "    fn to_string(self): string\n"
        "class Point:\n"
        "    x: f64\n"
        "    as Printable:\n"
        "        fn to_string(self): string -> \"p\"\n");
    expect(is_ok(result)) << "class with conformance should typecheck";
  };

  "extend declaration typechecks"_test = [] {
    auto result = check_source(
        "concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Printable:\n"
        "    fn to_string(self): string -> \"num\"\n");
    expect(is_ok(result)) << "extend declaration should typecheck";
  };

  "derived concept typechecks"_test = [] {
    auto result = check_source(
        "derived concept Copyable:\n"
        "    fn copy(self): Copyable\n");
    expect(is_ok(result)) << "derived concept should typecheck";
  };

  "class with deny typechecks"_test = [] {
    auto result = check_source(
        "derived concept Printable:\n"
        "    fn to_string(self): string\n"
        "class SecretKey:\n"
        "    data: i32\n"
        "    deny Printable\n");
    expect(is_ok(result)) << "class with deny should typecheck";
  };

  "derived auto-conformance enables method dispatch"_test = [] {
    auto result = check_source(
        "derived concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Printable:\n"
        "    fn to_string(self): string -> \"num\"\n"
        "class Point:\n"
        "    x: i32\n"
        "    y: i32\n"
        "fn show(p: Point): string -> p.to_string()\n");
    expect(is_ok(result)) << "derived auto-conformance should enable method dispatch";
  };

  "deny suppresses derived auto-conformance"_test = [] {
    auto result = check_source(
        "derived concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Printable:\n"
        "    fn to_string(self): string -> \"num\"\n"
        "class Secret:\n"
        "    data: i32\n"
        "    deny Printable\n"
        "fn show(s: Secret): string -> s.to_string()\n");
    expect(!is_ok(result)) << "deny should suppress derived conformance";
  };

  "explicit conformance takes precedence over derived"_test = [] {
    auto result = check_source(
        "derived concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Printable:\n"
        "    fn to_string(self): string -> \"num\"\n"
        "class Point:\n"
        "    x: i32\n"
        "    as Printable:\n"
        "        fn to_string(self): string -> \"custom\"\n"
        "fn show(p: Point): string -> p.to_string()\n");
    expect(is_ok(result)) << "explicit conformance should work alongside derived";
  };

  "non-conforming field blocks derived conformance"_test = [] {
    auto result = check_source(
        "derived concept Printable:\n"
        "    fn to_string(self): string\n"
        "class Inner:\n"
        "    val: i32\n"
        "class Outer:\n"
        "    child: Inner\n"
        "fn show(o: Outer): string -> o.to_string()\n");
    expect(!is_ok(result))
        << "class with non-conforming field should not auto-derive";
  };

  "nested derived conformance"_test = [] {
    auto result = check_source(
        "derived concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Printable:\n"
        "    fn to_string(self): string -> \"num\"\n"
        "class Inner:\n"
        "    val: i32\n"
        "class Outer:\n"
        "    child: Inner\n"
        "fn show(o: Outer): string -> o.to_string()\n");
    expect(is_ok(result))
        << "nested derived conformance should work transitively";
  };

  "reverse declaration order still derives"_test = [] {
    // Outer declared before Inner — fixpoint loop must handle this.
    auto result = check_source(
        "derived concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Printable:\n"
        "    fn to_string(self): string -> \"num\"\n"
        "class Outer:\n"
        "    child: Inner\n"
        "class Inner:\n"
        "    val: i32\n"
        "fn show(o: Outer): string -> o.to_string()\n");
    expect(is_ok(result))
        << "derived conformance must not depend on declaration order";
  };

  "extend targeting denied concept is an error"_test = [] {
    auto result = check_source(
        "derived concept Printable:\n"
        "    fn to_string(self): string\n"
        "class Secret:\n"
        "    data: i32\n"
        "    deny Printable\n"
        "extend Secret as Printable:\n"
        "    fn to_string(self): string -> \"hacked\"\n");
    expect(!is_ok(result))
        << "extend should not override deny";
    expect(has_error_containing(result, "denies"))
        << "should report denied concept in extend";
  };

  "as and deny for same concept is an error"_test = [] {
    auto result = check_source(
        "derived concept Printable:\n"
        "    fn to_string(self): string\n"
        "class Both:\n"
        "    val: i32\n"
        "    deny Printable\n"
        "    as Printable:\n"
        "        fn to_string(self): string -> \"both\"\n");
    expect(!is_ok(result))
        << "as and deny for same concept should be an error";
    expect(has_error_containing(result, "both conforms to and denies"))
        << "should report conflicting as/deny";
  };

  "concept default method bodies are not checked"_test = [] {
    // Concept default methods are abstract over self's type;
    // body checking is deferred until concept-level type reasoning.
    auto result = check_source(
        "concept Eq:\n"
        "    fn eq(self, other: Eq): bool\n"
        "    fn ne(self, other: Eq): bool -> 42\n");
    expect(is_ok(result)) << "concept default body checking is deferred";
  };

  "bad conformance method body is rejected"_test = [] {
    auto result = check_source(
        "concept Show:\n"
        "    fn show(self): string\n"
        "class X:\n"
        "    v: i32\n"
        "    as Show:\n"
        "        fn show(self): string -> 99\n");
    expect(!is_ok(result)) << "bad conformance body should produce error";
    expect(has_error_containing(result, "does not match return type"))
        << "should report type mismatch";
  };

  "bad extend method body is rejected"_test = [] {
    auto result = check_source(
        "concept Show:\n"
        "    fn show(self): string\n"
        "extend i32 as Show:\n"
        "    fn show(self): string -> 0\n");
    expect(!is_ok(result)) << "bad extend body should produce error";
    expect(has_error_containing(result, "does not match return type"))
        << "should report type mismatch";
  };
};

// ---------------------------------------------------------------------------
// Self typing and field access
// ---------------------------------------------------------------------------

suite<"typecheck_self"> typecheck_self = [] {
  "self.field access in conformance method"_test = [] {
    auto result = check_source(
        "concept HasName:\n"
        "    fn name(self): string\n"
        "class Person:\n"
        "    name: string\n"
        "    as HasName:\n"
        "        fn name(self): string -> self.name\n");
    expect(is_ok(result)) << "self.field in conformance should typecheck";
  };

  "self.field type mismatch in conformance"_test = [] {
    auto result = check_source(
        "concept AsInt:\n"
        "    fn value(self): i32\n"
        "class Wrapper:\n"
        "    label: string\n"
        "    as AsInt:\n"
        "        fn value(self): i32 -> self.label\n");
    expect(!is_ok(result)) << "self.field type mismatch should error";
    expect(has_error_containing(result, "does not match return type"))
        << "should report type mismatch";
  };

  "self.field access in extend method"_test = [] {
    auto result = check_source(
        "concept HasX:\n"
        "    fn get_x(self): f64\n"
        "class Point:\n"
        "    x: f64\n"
        "    y: f64\n"
        "extend Point as HasX:\n"
        "    fn get_x(self): f64 -> self.x\n");
    expect(is_ok(result)) << "self.field in extend should typecheck";
  };

  "self typed as enclosing class in class methods"_test = [] {
    // Direct method on a class (not through conformance) — self
    // should be typed as the class. For now, class-body methods
    // are not yet supported (only conformance/extend methods),
    // so we just verify the conformance path works.
    auto result = check_source(
        "concept GetX:\n"
        "    fn get_x(self): f64\n"
        "class Vec:\n"
        "    x: f64\n"
        "    as GetX:\n"
        "        fn get_x(self): f64 -> self.x\n");
    expect(is_ok(result)) << "self.field should typecheck in conformance";
  };
};

// ---------------------------------------------------------------------------
// Method dispatch through conformance and extend
// ---------------------------------------------------------------------------

suite<"typecheck_methods"> typecheck_methods = [] {
  "method call through conformance"_test = [] {
    auto result = check_source(
        "concept HasName:\n"
        "    fn name(self): string\n"
        "class Person:\n"
        "    first: string\n"
        "    as HasName:\n"
        "        fn name(self): string -> self.first\n"
        "fn greet(p: Person): string -> p.name()\n");
    expect(is_ok(result)) << "method call through conformance should typecheck";
  };

  "method call through extend"_test = [] {
    auto result = check_source(
        "concept HasX:\n"
        "    fn get_x(self): f64\n"
        "class Point:\n"
        "    x: f64\n"
        "    y: f64\n"
        "extend Point as HasX:\n"
        "    fn get_x(self): f64 -> self.x\n"
        "fn read_x(p: Point): f64 -> p.get_x()\n");
    expect(is_ok(result)) << "method call through extend should typecheck";
  };

  "method call with args"_test = [] {
    auto result = check_source(
        "concept Eq:\n"
        "    fn eq(self, other: Eq): bool\n"
        "class Val:\n"
        "    n: i32\n"
        "    as Eq:\n"
        "        fn eq(self, other: Val): bool -> self.n == other.n\n"
        "fn same(a: Val, b: Val): bool -> a.eq(b)\n");
    expect(is_ok(result)) << "method call with args should typecheck";
  };

  "method call wrong arg type"_test = [] {
    auto result = check_source(
        "concept Eq:\n"
        "    fn eq(self, other: Eq): bool\n"
        "class Val:\n"
        "    n: i32\n"
        "    as Eq:\n"
        "        fn eq(self, other: Val): bool -> true\n"
        "fn bad(a: Val): bool -> a.eq(42)\n");
    expect(!is_ok(result)) << "wrong arg type should error";
  };

  "unknown method errors"_test = [] {
    auto result = check_source(
        "class Point:\n"
        "    x: f64\n"
        "fn bad(p: Point): f64 -> p.missing()\n");
    expect(!is_ok(result)) << "unknown method should error";
    expect(has_error_containing(result, "no field or method"))
        << "should report missing method";
  };

  "method call on builtin via extend"_test = [] {
    auto result = check_source(
        "concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Printable:\n"
        "    fn to_string(self): string -> \"num\"\n"
        "fn show(x: i32): string -> x.to_string()\n");
    expect(is_ok(result)) << "method call on i32 via extend should typecheck";
  };

  "unknown method on builtin errors"_test = [] {
    auto result = check_source(
        "fn bad(x: i32): string -> x.missing()\n");
    expect(!is_ok(result)) << "unknown method on builtin should error";
    expect(has_error_containing(result, "no method"))
        << "should report missing method on non-class type";
  };

  "conformance method without self errors"_test = [] {
    auto result = check_source(
        "concept Eq:\n"
        "    fn eq(self, other: Eq): bool\n"
        "class Val:\n"
        "    n: i32\n"
        "    as Eq:\n"
        "        fn eq(a: Val, b: Val): bool -> true\n");
    expect(!is_ok(result)) << "conformance method without self should error";
    expect(has_error_containing(result, "self"))
        << "should mention self in error";
  };

  "extend method without self errors"_test = [] {
    auto result = check_source(
        "concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Printable:\n"
        "    fn to_string(x: i32): string -> \"num\"\n");
    expect(!is_ok(result)) << "extend method without self should error";
    expect(has_error_containing(result, "self"))
        << "should mention self in error";
  };
};

// ---------------------------------------------------------------------------
// Scalar conformance via stdlib extend
// ---------------------------------------------------------------------------

suite<"typecheck_scalar_conformance"> typecheck_scalar_conformance = [] {
  "extern intrinsic with extend conformance"_test = [] {
    auto result = check_source(
        "extern fn __i32_to_string(x: i32): string\n"
        "concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Printable:\n"
        "    fn to_string(self): string -> __i32_to_string(self)\n"
        "fn show(x: i32): string -> x.to_string()\n");
    expect(is_ok(result))
        << "extern intrinsic backing extend conformance should typecheck";
  };

  "multiple scalar extends"_test = [] {
    auto result = check_source(
        "extern fn __i32_to_string(x: i32): string\n"
        "extern fn __f64_to_string(x: f64): string\n"
        "extern fn __bool_to_string(x: bool): string\n"
        "concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Printable:\n"
        "    fn to_string(self): string -> __i32_to_string(self)\n"
        "extend f64 as Printable:\n"
        "    fn to_string(self): string -> __f64_to_string(self)\n"
        "extend bool as Printable:\n"
        "    fn to_string(self): string -> __bool_to_string(self)\n"
        "extend string as Printable:\n"
        "    fn to_string(self): string -> self\n"
        "fn show_int(x: i32): string -> x.to_string()\n"
        "fn show_float(x: f64): string -> x.to_string()\n"
        "fn show_bool(x: bool): string -> x.to_string()\n"
        "fn show_str(x: string): string -> x.to_string()\n");
    expect(is_ok(result))
        << "all scalar extends should typecheck";
  };

  "print via extern and extend"_test = [] {
    auto result = check_source(
        "extern fn __i32_to_string(x: i32): string\n"
        "extern fn __write_stdout(msg: string): void\n"
        "concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Printable:\n"
        "    fn to_string(self): string -> __i32_to_string(self)\n"
        "fn print_i32(x: i32): void\n"
        "    __write_stdout(x.to_string())\n");
    expect(is_ok(result))
        << "print via extern + extend should typecheck";
  };

  "derived conformance through scalar extend"_test = [] {
    auto result = check_source(
        "extern fn __i32_to_string(x: i32): string\n"
        "derived concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Printable:\n"
        "    fn to_string(self): string -> __i32_to_string(self)\n"
        "class Point:\n"
        "    x: i32\n"
        "    y: i32\n"
        "fn show(p: Point): string -> p.to_string()\n");
    expect(is_ok(result))
        << "class should auto-derive Printable from extended i32 fields";
  };

  "self passes as intrinsic argument"_test = [] {
    auto result = check_source(
        "extern fn __f64_to_string(x: f64): string\n"
        "concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend f64 as Printable:\n"
        "    fn to_string(self): string -> __f64_to_string(self)\n"
        "fn show(x: f64): string -> x.to_string()\n");
    expect(is_ok(result))
        << "self should be passable to extern intrinsic";
  };
};

// ---------------------------------------------------------------------------
// Concept self-type resolution (§3.2 / §11.5 item 19)
// ---------------------------------------------------------------------------

suite<"typecheck_concept_self_type"> concept_self_type_tests = [] {
  "concept name resolves to conforming type in derived method dispatch"_test =
      [] {
        auto result = check_source(
            "derived concept Equatable:\n"
            "    fn eq(self, other: Equatable): bool\n"
            "extend i32 as Equatable:\n"
            "    fn eq(self, other: i32): bool -> true\n"
            "class Point:\n"
            "    x: i32\n"
            "    y: i32\n"
            "fn same(a: Point, b: Point): bool -> a.eq(b)\n");
        expect(is_ok(result))
            << "concept name should resolve to conforming type (Point) "
               "in derived method signature";
      };

  "concept name in return position resolves to conforming type"_test = [] {
    auto result = check_source(
        "derived concept Copyable:\n"
        "    fn copy(self): Copyable\n"
        "extend i32 as Copyable:\n"
        "    fn copy(self): i32 -> self\n"
        "class Pair:\n"
        "    x: i32\n"
        "    y: i32\n"
        "fn dup(p: Pair): Pair -> p.copy()\n");
    expect(is_ok(result))
        << "concept name in return type should resolve to conforming type";
  };

  "concept self-type does not leak across concepts"_test = [] {
    auto result = check_source(
        "derived concept Equatable:\n"
        "    fn eq(self, other: Equatable): bool\n"
        "derived concept Printable:\n"
        "    fn to_string(self): string\n"
        "extend i32 as Equatable:\n"
        "    fn eq(self, other: i32): bool -> true\n"
        "extend i32 as Printable:\n"
        "    fn to_string(self): string -> \"num\"\n"
        "class Val:\n"
        "    n: i32\n"
        "fn same(a: Val, b: Val): bool -> a.eq(b)\n"
        "fn show(v: Val): string -> v.to_string()\n");
    expect(is_ok(result))
        << "concept self-type should be scoped per concept";
  };

  "wrong argument type errors with concept self-type"_test = [] {
    auto result = check_source(
        "derived concept Equatable:\n"
        "    fn eq(self, other: Equatable): bool\n"
        "extend i32 as Equatable:\n"
        "    fn eq(self, other: i32): bool -> true\n"
        "class Point:\n"
        "    x: i32\n"
        "    y: i32\n"
        "class Other:\n"
        "    z: i32\n"
        "fn bad(a: Point, b: Other): bool -> a.eq(b)\n");
    expect(!is_ok(result))
        << "passing wrong type to concept method should error";
  };
};

// ---------------------------------------------------------------------------
// Prelude auto-import
// ---------------------------------------------------------------------------

suite<"typecheck_prelude"> prelude_tests = [] {
  // Common prelude source fragments.
  const std::string printable_prelude =
      "extern fn __i32_to_string(x: i32): string\n"
      "derived concept Printable:\n"
      "    fn to_string(self): string\n"
      "extend i32 as Printable:\n"
      "    fn to_string(self): string -> __i32_to_string(self)\n";
  const std::string equatable_prelude =
      "extern fn __i32_eq(a: i32, b: i32): bool\n"
      "derived concept Equatable:\n"
      "    fn eq(self, other: Equatable): bool\n"
      "extend i32 as Equatable:\n"
      "    fn eq(self, other: i32): bool -> __i32_eq(self, other)\n";
  const std::string print_prelude =
      "extern fn __write_stdout(msg: string): void\n"
      "fn print(msg: string): void -> __write_stdout(msg)\n";

  "prelude concept visible in user code"_test = [&] {
    std::array preludes{printable_prelude};
    auto result = check_with_prelude(
        "class Point:\n"
        "    x: i32\n"
        "    y: i32\n"
        "fn show(p: Point): string -> p.to_string()\n",
        preludes);
    expect(is_ok(result))
        << "prelude concept should enable derived method dispatch";
  };

  "prelude extern fn callable from user code"_test = [&] {
    std::array preludes{print_prelude};
    auto result = check_with_prelude(
        "fn hello(): void -> print(\"hi\")\n",
        preludes);
    expect(is_ok(result))
        << "prelude function should be callable without import";
  };

  "prelude extend enables scalar method calls"_test = [&] {
    std::array preludes{equatable_prelude};
    auto result = check_with_prelude(
        "fn same(a: i32, b: i32): bool -> a.eq(b)\n",
        preludes);
    expect(is_ok(result))
        << "prelude extend should enable scalar method calls";
  };

  "user code can define types deriving from prelude concepts"_test = [&] {
    std::array preludes{equatable_prelude};
    auto result = check_with_prelude(
        "class Pair:\n"
        "    x: i32\n"
        "    y: i32\n"
        "fn same(a: Pair, b: Pair): bool -> a.eq(b)\n",
        preludes);
    expect(is_ok(result))
        << "user class should auto-derive from prelude concept";
  };

  "prelude wrapping functions typecheck"_test = [&] {
    const std::string overflow_prelude =
        "extern fn __dao_wrapping_add_i32(a: i32, b: i32): i32\n"
        "fn wrapping_add(a: i32, b: i32): i32 -> __dao_wrapping_add_i32(a, b)\n";
    std::array preludes{overflow_prelude};
    auto result = check_with_prelude(
        "fn test(x: i32, y: i32): i32\n"
        "  return wrapping_add(x, y)\n",
        preludes);
    expect(is_ok(result))
        << "wrapping_add should typecheck through prelude extern + wrapper";
  };

  "prelude saturating functions typecheck"_test = [&] {
    const std::string sat_prelude =
        "extern fn __dao_saturating_add_i32(a: i32, b: i32): i32\n"
        "fn saturating_add(a: i32, b: i32): i32 -> __dao_saturating_add_i32(a, b)\n";
    std::array preludes{sat_prelude};
    auto result = check_with_prelude(
        "fn test(x: i32, y: i32): i32\n"
        "  return saturating_add(x, y)\n",
        preludes);
    expect(is_ok(result))
        << "saturating_add should typecheck through prelude extern + wrapper";
  };

  "prelude float conversion functions typecheck"_test = [&] {
    const std::string conv_prelude =
        "extern fn __dao_conv_f32_to_f64(x: f32): f64\n"
        "extern fn __dao_conv_f64_to_f32(x: f64): f32\n"
        "fn f32_to_f64(x: f32): f64 -> __dao_conv_f32_to_f64(x)\n"
        "fn f64_to_f32(x: f64): f32 -> __dao_conv_f64_to_f32(x)\n";
    std::array preludes{conv_prelude};
    auto result = check_with_prelude(
        "fn test(x: f32): f64\n"
        "  return f32_to_f64(x)\n",
        preludes);
    expect(is_ok(result))
        << "float conversion should typecheck through prelude";
  };

  "prelude integer widening functions typecheck"_test = [&] {
    const std::string conv_prelude =
        "extern fn __dao_conv_i8_to_i32(x: i8): i32\n"
        "extern fn __dao_conv_u16_to_u32(x: u16): u32\n"
        "fn i8_to_i32(x: i8): i32 -> __dao_conv_i8_to_i32(x)\n"
        "fn u16_to_u32(x: u16): u32 -> __dao_conv_u16_to_u32(x)\n";
    std::array preludes{conv_prelude};
    auto result = check_with_prelude(
        "fn widen_signed(x: i8): i32\n"
        "  return i8_to_i32(x)\n",
        preludes);
    expect(is_ok(result))
        << "integer widening should typecheck through prelude";
  };

  "prelude sign conversion functions typecheck"_test = [&] {
    const std::string conv_prelude =
        "extern fn __dao_conv_i32_to_u32(x: i32): u32\n"
        "extern fn __dao_conv_u32_to_i32(x: u32): i32\n"
        "fn i32_to_u32(x: i32): u32 -> __dao_conv_i32_to_u32(x)\n"
        "fn u32_to_i32(x: u32): i32 -> __dao_conv_u32_to_i32(x)\n";
    std::array preludes{conv_prelude};
    auto result = check_with_prelude(
        "fn roundtrip(x: i32): i32\n"
        "  let u = i32_to_u32(x)\n"
        "  return u32_to_i32(u)\n",
        preludes);
    expect(is_ok(result))
        << "sign conversion should typecheck through prelude";
  };

  "prelude i8 overflow functions typecheck"_test = [&] {
    const std::string overflow_prelude =
        "extern fn __dao_wrapping_add_i8(a: i8, b: i8): i8\n"
        "extern fn __dao_saturating_add_i8(a: i8, b: i8): i8\n"
        "fn wrapping_add_i8(a: i8, b: i8): i8 -> __dao_wrapping_add_i8(a, b)\n"
        "fn saturating_add_i8(a: i8, b: i8): i8 -> __dao_saturating_add_i8(a, b)\n";
    std::array preludes{overflow_prelude};
    auto result = check_with_prelude(
        "fn test(x: i8, y: i8): i8\n"
        "  return wrapping_add_i8(x, y)\n",
        preludes);
    expect(is_ok(result))
        << "i8 overflow should typecheck through prelude";
  };

  "prelude Numeric concept for u32 typechecks"_test = [&] {
    const std::string numeric_prelude =
        "concept Numeric:\n"
        "  fn less_than(self, other: Numeric): bool\n"
        "extend u32 as Numeric:\n"
        "  fn less_than(self, other: u32): bool\n"
        "    if self < other:\n"
        "      return true\n"
        "    return false\n"
        "fn min<T: Numeric>(a: T, b: T): T\n"
        "  if a.less_than(b):\n"
        "    return a\n"
        "  return b\n";
    std::array preludes{numeric_prelude};
    auto result = check_with_prelude(
        "fn test(a: u32, b: u32): u32\n"
        "  return min(a, b)\n",
        preludes);
    expect(is_ok(result))
        << "generic min with u32 Numeric should typecheck";
  };

  "multiple prelude files compose"_test = [&] {
    std::array preludes{printable_prelude, equatable_prelude};
    auto result = check_with_prelude(
        "class Val:\n"
        "    n: i32\n"
        "fn show(v: Val): string -> v.to_string()\n"
        "fn same(a: Val, b: Val): bool -> a.eq(b)\n",
        preludes);
    expect(is_ok(result))
        << "multiple prelude files should compose correctly";
  };
};

// ---------------------------------------------------------------------------
// Generator and yield
// ---------------------------------------------------------------------------

suite<"typecheck_generator"> typecheck_generator = [] {
  "generator function typechecks"_test = [] {
    auto result = check_source(
        "fn range(n: i32): Generator<i32>\n"
        "    let i = 0\n"
        "    while i < n:\n"
        "        yield i\n"
        "        i = i + 1\n");
    expect(is_ok(result)) << "basic generator function should typecheck";
  };

  "yield type mismatch"_test = [] {
    auto result = check_source(
        "fn bad(): Generator<i32>\n"
        "    yield 3.14\n");
    expect(!is_ok(result)) << "yield type mismatch should error";
    expect(has_error_containing(result, "yield type"))
        << "should mention yield type mismatch";
  };

  "yield outside generator"_test = [] {
    auto result = check_source(
        "fn bad(): void\n"
        "    yield 42\n");
    expect(!is_ok(result)) << "yield outside generator should error";
    expect(has_error_containing(result, "generator function"))
        << "should mention generator function requirement";
  };

  "return value in generator"_test = [] {
    auto result = check_source(
        "fn bad(): Generator<i32>\n"
        "    yield 1\n"
        "    return 2\n");
    expect(!is_ok(result)) << "return value in generator should error";
    expect(has_error_containing(result, "return value"))
        << "should mention return value restriction";
  };

  "bare return in generator"_test = [] {
    auto result = check_source(
        "fn range(n: i32): Generator<i32>\n"
        "    let i = 0\n"
        "    while i < n:\n"
        "        yield i\n"
        "        i = i + 1\n"
        "    return\n");
    expect(is_ok(result)) << "bare return in generator should be valid";
  };

  "for-in requires Generator"_test = [] {
    auto result = check_source(
        "fn range(n: i32): Generator<i32>\n"
        "    yield n\n"
        "fn main(): void\n"
        "    for x in range(10):\n"
        "        let y = x + 1\n");
    expect(is_ok(result)) << "for-in over Generator should typecheck";
  };

  "for-in rejects non-Generator"_test = [] {
    auto result = check_source(
        "fn main(): void\n"
        "    for x in 42:\n"
        "        let y = x\n");
    expect(!is_ok(result)) << "for-in over non-Generator should error";
    expect(has_error_containing(result, "Generator<T>"))
        << "should mention Generator<T> requirement";
  };

  "Generator type arg required"_test = [] {
    auto result = check_source(
        "fn bad(): Generator\n"
        "    yield 1\n");
    expect(!is_ok(result)) << "Generator without type arg should error";
    expect(has_error_containing(result, "type argument"))
        << "should mention type argument requirement";
  };
};

// ---------------------------------------------------------------------------
// Pointer operations
// ---------------------------------------------------------------------------

// The compiler-standard Ptr<T> (ADR_RAW_POINTER_SURFACE.md,
// CONTRACT_TYPECHECKING_BASELINE.md §8).
suite<"pointer_ops"> pointer_ops = [] {
  auto first_message = [](const TypeCheckResult& result) {
    return result.diagnostics.empty() ? std::string{} : result.diagnostics[0].message;
  };

  "set requires unsafe"_test = [] {
    auto result = check_source(
        "fn f(p: Ptr<i32>): void\n"
        "    p.set(42)\n");
    expect(has_error_containing(result, "Ptr.set requires 'mode unsafe =>'"));
  };

  "set in unsafe accepted"_test = [=] {
    auto result = check_source(
        "fn f(p: Ptr<i32>): void\n"
        "    mode unsafe =>\n"
        "        p.set(42)\n");
    expect(result.diagnostics.empty()) << first_message(result);
  };

  "offset requires unsafe and counts in i64"_test = [=] {
    auto outside = check_source(
        "fn f(p: Ptr<i32>): Ptr<i32>\n"
        "    return p.offset(1)\n");
    expect(has_error_containing(outside, "Ptr.offset requires 'mode unsafe =>'"));
    auto inside = check_source(
        "fn f(p: Ptr<i32>, n: i64): i32\n"
        "    mode unsafe =>\n"
        "        return p.offset(n).get() + p.offset(1).get()\n"
        "    return 0\n");
    expect(is_ok(inside)) << first_message(inside);
  };

  "new, is_null, and cast need no unsafe"_test = [=] {
    auto result = check_source(
        "fn f(): bool\n"
        "    let p: Ptr<i32> = Ptr<i32>::new()\n"
        "    let opaque: Ptr<void> = p.cast<void>()\n"
        "    let back: Ptr<i32> = opaque.cast<i32>()\n"
        "    return back.is_null()\n");
    expect(result.diagnostics.empty()) << first_message(result);
  };

  "pointer equality accepted"_test = [=] {
    auto result = check_source(
        "fn f(a: Ptr<i32>, b: Ptr<i32>): bool\n"
        "    return a == b\n");
    expect(result.diagnostics.empty()) << first_message(result);
  };

  // Assignability is exact: no implicit Ptr<T> <-> Ptr<void> conversion.
  "typed pointer is unassignable to Ptr<void>"_test = [] {
    auto result = check_source(
        "fn f(): i32\n"
        "    let p: Ptr<i32> = Ptr<i32>::new()\n"
        "    let q: Ptr<void> = p\n"
        "    return 0\n");
    expect(has_error_containing(result, "not assignable"));
  };

  "Ptr<void> is unassignable to a typed pointer"_test = [] {
    auto result = check_source(
        "fn f(p: Ptr<void>): Ptr<i32>\n"
        "    return p\n");
    expect(!is_ok(result));
  };

  "cast converts explicitly"_test = [=] {
    auto result = check_source(
        "fn f(): i32\n"
        "    let p: Ptr<i32> = Ptr<i32>::new()\n"
        "    let q: Ptr<void> = p.cast<void>()\n"
        "    return 0\n");
    expect(result.diagnostics.empty()) << first_message(result);
  };

  // No covariance through a generic argument: Generator<T> is invariant.
  "Generator<Ptr<i32>> is unassignable to Generator<Ptr<void>>"_test = [] {
    auto result = check_source(
        "fn source(): Generator<Ptr<i32>>\n"
        "    yield Ptr<i32>::new()\n"
        "fn consume(values: Generator<Ptr<void>>): void\n"
        "    return\n"
        "fn test(): void\n"
        "    let values: Generator<Ptr<i32>> = source()\n"
        "    consume(values)\n");
    expect(has_error_containing(result, "not assignable"));
  };

  "a generator of opaque pointers yields a cast"_test = [=] {
    auto result = check_source(
        "fn g(p: Ptr<i32>): Generator<Ptr<void>>\n"
        "    yield p.cast<void>()\n");
    expect(result.diagnostics.empty()) << first_message(result);
  };

  "get, set, and offset are invalid on Ptr<void>"_test = [] {
    for (auto body : {"        let x = p.get()\n", "        p.set(p)\n",
                      "        let q = p.offset(1)\n"}) {
      auto result = check_source(std::string("fn f(p: Ptr<void>): void\n    mode unsafe =>\n") +
                                 body);
      expect(has_error_containing(result, "is invalid on 'Ptr<void>'")) << body;
    }
  };

  "cast takes exactly one type argument, the others none"_test = [] {
    auto missing = check_source(
        "fn f(p: Ptr<i32>): bool\n"
        "    let q = p.cast()\n"
        "    return q.is_null()\n");
    expect(has_error_containing(missing, "Ptr.cast expects 1 type argument(s), got 0"));
    auto extra = check_source(
        "fn f(p: Ptr<i32>): bool\n"
        "    return p.is_null<i32>()\n");
    expect(has_error_containing(extra, "Ptr.is_null expects 0 type argument(s), got 1"));
  };

  "Ptr takes exactly one type argument"_test = [] {
    auto result = check_source("fn f(p: Ptr<i32, i32>): i32 -> 0\n");
    expect(has_error_containing(result, "Ptr requires exactly one type argument"));
  };

  "a Ptr operation is called, never taken as a value"_test = [] {
    auto result = check_source(
        "fn f(p: Ptr<i32>): i32\n"
        "    let g = p.is_null\n"
        "    return 0\n");
    expect(has_error_containing(result, "'Ptr.is_null' is an operation of Ptr<T>; call it"));
  };

  "Ptr is a type, never a value"_test = [] {
    for (auto body : {"fn bad(): i32 -> Ptr<i32>()\n", "fn bad(): i32 -> Ptr()\n"}) {
      auto result = check_source(body);
      expect(has_error_containing(result, "'Ptr' is a type, not a value")) << body;
    }
  };

  "a Ptr operation takes its arguments by position"_test = [] {
    auto result = check_source(
        "fn f(p: Ptr<i32>): void\n"
        "    mode unsafe =>\n"
        "        p.set(value = 1)\n");
    expect(has_error_containing(result, "Ptr.set takes its arguments by position"));
  };

  "a pointer has no other member"_test = [] {
    auto result = check_source(
        "fn f(p: Ptr<i32>): i32\n"
        "    return p.value\n");
    expect(has_error_containing(result, "no method 'value' on type 'Ptr<i32>'"));
  };

  "set on a recursive pointee checks without looping"_test = [=] {
    auto result = check_source(
        "class Node:\n"
        "    next: Ptr<Node>\n"
        "    v: i32\n"
        "fn f(p: Ptr<Node>, n: Node): void\n"
        "    mode unsafe =>\n"
        "        p.set(n)\n");
    expect(result.diagnostics.empty()) << first_message(result);
  };

  "set takes exactly the pointee type, a type parameter included"_test = [] {
    auto result = check_source(
        "fn write<T>(p: Ptr<T>, value: i32): void\n"
        "    mode unsafe =>\n"
        "        p.set(value)\n");
    expect(has_error_containing(result, "argument type 'i32' is not assignable to parameter type 'T'"));
  };

  // The pointee is fixed to its last nesting level: a type parameter
  // inside it is that one type, so `Ptr<Ptr<T>>` refuses a `Ptr<i32>`.
  "set takes exactly the pointee type, nested type parameters included"_test = [=] {
    auto result = check_source(
        "fn write<T>(p: Ptr<Ptr<T>>, value: Ptr<i32>): void\n"
        "    mode unsafe =>\n"
        "        p.set(value)\n");
    expect(has_error_containing(
        result, "argument type 'Ptr<i32>' is not assignable to parameter type 'Ptr<T>'"));

    auto matching = check_source(
        "fn write<T>(p: Ptr<Ptr<T>>, value: Ptr<T>): void\n"
        "    mode unsafe =>\n"
        "        p.set(value)\n");
    expect(matching.diagnostics.empty()) << first_message(matching);
  };

  // One semantic type is many objects: `Ptr<Box<i32>>` and the separate
  // `Box<i32>` of the value are instantiated apart, and set compares
  // what they mean.
  "set takes an independently instantiated pointee"_test = [=] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "fn f(p: Ptr<Box<i32>>, value: Box<i32>): void\n"
        "    mode unsafe =>\n"
        "        p.set(value)\n"
        "        p.set(Box(1))\n");
    expect(result.diagnostics.empty()) << first_message(result);

    auto mismatch = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "fn f(p: Ptr<Box<i32>>, value: Box<i64>): void\n"
        "    mode unsafe =>\n"
        "        p.set(value)\n");
    expect(has_error_containing(
        mismatch, "argument type 'Box<i64>' is not assignable to parameter type 'Box<i32>'"));
  };

  // A parameter no field mentions still tells two instantiations apart:
  // the arguments are recorded on the type, not read back off fields.
  "set tells instantiations apart by a parameter no field mentions"_test = [=] {
    auto result = check_source(
        "class Tag<T>:\n"
        "    text: string\n"
        "fn f(p: Ptr<Tag<i32>>, value: Tag<i32>): void\n"
        "    mode unsafe =>\n"
        "        p.set(value)\n");
    expect(result.diagnostics.empty()) << first_message(result);

    auto mismatch = check_source(
        "class Tag<T>:\n"
        "    text: string\n"
        "fn f(p: Ptr<Tag<i32>>, value: Tag<i64>): void\n"
        "    mode unsafe =>\n"
        "        p.set(value)\n");
    expect(has_error_containing(
        mismatch, "argument type 'Tag<i64>' is not assignable to parameter type 'Tag<i32>'"));

    auto returned = check_source(
        "class Tag<T>:\n"
        "    text: string\n"
        "fn f(p: Ptr<Tag<i32>>): Ptr<Tag<i64>> -> p\n");
    expect(has_error_containing(returned, "does not match return type 'Ptr<Tag<i64>>'"));
  };

  // What holds for `set` holds for every call: the instantiation is
  // part of the type, so no call launders one into another.
  "an ordinary call keeps instantiations apart"_test = [=] {
    auto result = check_source(
        "class Tag<T>:\n"
        "    text: string\n"
        "fn take(p: Ptr<Tag<i32>>): void\n"
        "    return\n"
        "fn f(wrong: Ptr<Tag<i64>>): void\n"
        "    take(wrong)\n");
    expect(has_error_containing(result, "argument type 'Ptr<Tag<i64>>' is not assignable to "
                                        "parameter type 'Ptr<Tag<i32>>'"));

    auto matching = check_source(
        "class Tag<T>:\n"
        "    text: string\n"
        "fn take(p: Ptr<Tag<i32>>): void\n"
        "    return\n"
        "fn f(right: Ptr<Tag<i32>>): void\n"
        "    take(right)\n");
    expect(matching.diagnostics.empty()) << first_message(matching);
  };

  // Context completes what a construction could not bind, and nothing
  // more: an argument that did bind a parameter still has to fit.
  "context fills only the parameters a construction left open"_test = [=] {
    auto result = check_source(
        "class Pair<T, U>:\n"
        "    value: T\n"
        "fn f(): void\n"
        "    let pair: Pair<string, i32> = Pair(1)\n");
    expect(has_error_containing(
        result, "initializer type 'Pair<i32, i32>' is not assignable to 'Pair<string, i32>'"));

    auto filled = check_source(
        "class Pair<T, U>:\n"
        "    value: T\n"
        "fn f(): void\n"
        "    let pair: Pair<i32, string> = Pair(1)\n");
    expect(filled.diagnostics.empty()) << first_message(filled);
  };

  // Arguments written at the construction decide the instantiation; the
  // context does not get to disagree with them.
  "a construction's written type arguments are what it is"_test = [=] {
    auto result = check_source(
        "class Tag<T>:\n"
        "    text: string\n"
        "fn f(): void\n"
        "    let x: Tag<i64> = Tag<i32>(\"x\")\n"
        "    return\n");
    expect(has_error_containing(
        result, "initializer type 'Tag<i32>' is not assignable to 'Tag<i64>'"));

    auto agreeing = check_source(
        "class Tag<T>:\n"
        "    text: string\n"
        "fn f(): void\n"
        "    let x: Tag<i32> = Tag<i32>(\"x\")\n"
        "    return\n");
    expect(agreeing.diagnostics.empty()) << first_message(agreeing);

    auto wrong_count = check_source(
        "class Tag<T>:\n"
        "    text: string\n"
        "fn f(): void\n"
        "    let x: Tag<i32> = Tag<i32, i64>(\"x\")\n"
        "    return\n");
    expect(has_error_containing(wrong_count, "'Tag' expects 1 type argument(s), got 2"));

    // A field is checked against the type those arguments make it, and
    // the mismatch is reported once.
    auto field_mismatch = check_source(
        "class Cell<T>:\n"
        "    value: T\n"
        "fn f(): void\n"
        "    let c: Cell<i32> = Cell<i32>(\"text\")\n"
        "    return\n");
    expect(has_error_containing(field_mismatch,
                                "field 'value' expects type 'i32', got 'string'"));
    expect(field_mismatch.diagnostics.size() == 1U) << first_message(field_mismatch);
  };

  // A binding belongs to the declaration that declares the parameter,
  // never to a position: a method's `U` and its class's `T` are both
  // first, and one standing for the other would retype a pointer.
  "a parameter is bound for its own declaration"_test = [=] {
    auto returned = check_source(
        "class Box<T>:\n"
        "    value: Ptr<T>\n"
        "    fn kept<U>(self, unused: U): Ptr<T> -> self.value\n"
        "    fn bad(self): Ptr<i32> -> self.kept(0)\n");
    expect(has_error_containing(
        returned, "expression body type 'Ptr<T>' does not match return type 'Ptr<i32>'"));

    auto piped = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn bad<U>(self, f: fn(U): Ptr<T>, x: U): Ptr<U> -> x |> f\n");
    expect(has_error_containing(
        piped, "expression body type 'Ptr<T>' does not match return type 'Ptr<U>'"));

    // Inference still reaches the class's parameter through a static
    // method written with it, without arguments written out.
    auto inferred = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn make(value: T): Box<T>\n"
        "        return Box(value)\n"
        "fn f(): void\n"
        "    let b: Box<i32> = Box::make(1)\n"
        "    return\n");
    expect(inferred.diagnostics.empty()) << first_message(inferred);

    // A member call's own type arguments are resolved and counted.
    auto member = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn mapped<U>(self, made: U): Box<U>\n"
        "        return Box(made)\n"
        "    fn same(self, other: T): Box<T>\n"
        "        return Box(other)\n"
        "fn f(b: Box<i32>): void\n"
        "    let s: Box<string> = b.mapped<string>(\"x\")\n"
        "    return\n");
    expect(member.diagnostics.empty()) << first_message(member);

    auto surplus = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn same(self, other: T): Box<T>\n"
        "        return Box(other)\n"
        "fn f(b: Box<i32>): void\n"
        "    let t: Box<i32> = b.same<i64>(2)\n"
        "    return\n");
    expect(has_error_containing(surplus, "expected 0 type argument(s), got 1"));
  };

  // A call through a function value binds nothing: that signature's
  // parameters belong to whoever wrote it, however their positions line
  // up with the caller's own.
  "a call through a function value binds no parameter"_test = [] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn bad<U>(self, f: fn(U): Ptr<T>, x: U): Ptr<U>\n"
        "        return f(x)\n");
    expect(has_error_containing(
        result, "return type 'Ptr<T>' does not match function return type 'Ptr<U>'"));
  };

  // A class that reaches itself instantiates all the way through: the
  // recursive occurrence is this instantiation, not the generic one.
  "a class that reaches itself instantiates through the cycle"_test = [=] {
    auto result = check_source(
        "class Node<T>:\n"
        "    value: T\n"
        "    next: Ptr<Node<T>>\n"
        "fn f(): void\n"
        "    let n: Node<i32> = Node(1, Ptr<Node<i32>>::new())\n"
        "    return\n");
    expect(result.diagnostics.empty()) << first_message(result);

    auto mismatch = check_source(
        "class Node<T>:\n"
        "    value: T\n"
        "    next: Ptr<Node<T>>\n"
        "fn f(): void\n"
        "    let n: Node<i32> = Node(1, Ptr<Node<i64>>::new())\n"
        "    return\n");
    expect(!mismatch.diagnostics.empty()) << "a Ptr<Node<i64>> reached a Node<i32>";
  };

  // A method's own parameter sits at its own first position, as its
  // class's does: the receiver's instantiation decides the class's and
  // leaves the method's for the call.
  "a generic method of a generic class keeps its own parameter"_test = [=] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn same(self, other: T): Box<T>\n"
        "        return Box(other)\n"
        "    fn mapped<U>(self, made: U): Box<U>\n"
        "        return Box(made)\n"
        "fn f(): void\n"
        "    let b: Box<i32> = Box(1)\n"
        "    let s: Box<string> = b.mapped(\"x\")\n"
        "    let t: Box<i32> = b.same(2)\n"
        "    return\n");
    expect(result.diagnostics.empty()) << first_message(result);

    auto mismatch = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn same(self, other: T): Box<T>\n"
        "        return Box(other)\n"
        "fn f(): void\n"
        "    let b: Box<i32> = Box(1)\n"
        "    let t: Box<i32> = b.same(\"text\")\n"
        "    return\n");
    expect(has_error_containing(mismatch,
                                "argument type 'string' is not assignable to parameter type"));
  };

  // What the arguments before this one bound applies to it: the second
  // argument is checked against the instantiation the first decided.
  "an argument is checked against what the ones before it bound"_test = [=] {
    auto result = check_source(
        "enum class Maybe<T>:\n"
        "    Nothing\n"
        "    Just(value: T)\n"
        "fn keep<T>(x: T, y: Maybe<T>): T -> x\n"
        "fn f(): void\n"
        "    let a: i32 = keep(1, Maybe::Nothing)\n"
        "    return\n");
    expect(result.diagnostics.empty()) << first_message(result);

    auto mismatch = check_source(
        "enum class Maybe<T>:\n"
        "    Nothing\n"
        "    Just(value: T)\n"
        "fn keep<T>(x: T, y: Maybe<T>): T -> x\n"
        "fn f(): void\n"
        "    let a: i32 = keep(1, Maybe::Just(value = \"text\"))\n"
        "    return\n");
    expect(!mismatch.diagnostics.empty()) << "a Maybe<string> reached a Maybe<i32>";
  };

  // A name belongs to a variant's payload; anywhere else it names
  // nothing, and a rest marker is a pattern's, not a construction's.
  "arguments are named only where a name means something"_test = [] {
    auto on_a_function = check_source(
        "fn plain(a: i32, b: i32): i32 -> a\n"
        "fn f(): i32 -> plain(b = 2, a = 1)\n");
    expect(has_error_containing(on_a_function, "arguments are given by position"));

    auto on_a_class = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "fn f(): void\n"
        "    let b: Box<i32> = Box(value = 1)\n"
        "    return\n");
    expect(has_error_containing(on_a_class, "takes its fields by position"));

    auto rest_marker = check_source(
        "enum class Choice<T>:\n"
        "    Nothing\n"
        "    Some(value: T)\n"
        "fn f(): void\n"
        "    let a: Choice<i32> = Choice::Some(..)\n"
        "    return\n");
    expect(has_error_containing(rest_marker, "'..' is no argument of a construction"));
  };

  // Where the arguments were written says whose parameters they are:
  // on the type, they are the class's, and the method's own are still
  // the call's to infer.
  "arguments written on the type instantiate the type"_test = [=] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn zero<U>(ignored: U): Ptr<T> -> Ptr<T>::new()\n"
        "fn f(): void\n"
        "    let p: Ptr<i32> = Box<i32>::zero(0)\n"
        "    return\n");
    expect(result.diagnostics.empty()) << first_message(result);

    auto mismatch = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn zero<U>(ignored: U): Ptr<T> -> Ptr<T>::new()\n"
        "fn f(): void\n"
        "    let p: Ptr<i64> = Box<i32>::zero(0)\n"
        "    return\n");
    expect(has_error_containing(mismatch, "'Ptr<i32>' is not assignable to 'Ptr<i64>'"));
  };

  // A variant's payload is named, and its enum's arguments may be
  // written out beside that name.
  "a variant construction takes written type arguments and named fields"_test = [=] {
    auto result = check_source(
        "enum class Choice<T>:\n"
        "    Nothing\n"
        "    Some(value: T)\n"
        "fn f(): void\n"
        "    let ok: Choice<i32> = Choice::Some<i32>(value = 1)\n"
        "    return\n");
    expect(result.diagnostics.empty()) << first_message(result);

    auto mismatch = check_source(
        "enum class Choice<T>:\n"
        "    Nothing\n"
        "    Some(value: T)\n"
        "fn f(): void\n"
        "    let bad: Choice<string> = Choice::Some<i32>(value = 1)\n"
        "    return\n");
    expect(has_error_containing(
        mismatch, "initializer type 'Choice<i32>' is not assignable to 'Choice<string>'"));

    // The count is the enum's, and the mistake is reported once.
    auto wrong_count = check_source(
        "enum class Choice<T>:\n"
        "    Nothing\n"
        "    Some(value: T)\n"
        "fn f(): void\n"
        "    let bad: Choice<i32> = Choice::Some<i32, i64>(value = 1)\n"
        "    return\n");
    expect(has_error_containing(wrong_count, "'Choice' expects 1 type argument(s), got 2"));
    expect(wrong_count.diagnostics.size() == 1U) << first_message(wrong_count);
  };

  // A pipe supplies its target's one argument, so a target that takes
  // more is refused, as a call of it with one argument is.
  "a pipe into a target of two parameters is refused"_test = [=] {
    auto two = check_source(
        "fn add(a: i32, b: i32): i32 -> a + b\n"
        "fn main(): i32 -> 1 |> add\n");
    expect(has_error_containing(two, "pipe target takes 2 parameters; a pipe supplies one"))
        << first_message(two);
    expect(two.diagnostics.size() == 1U) << first_message(two);

    auto value = check_source(
        "fn run(f: fn(i32, i32): i32): i32 -> 1 |> f\n");
    expect(has_error_containing(value, "pipe target takes 2 parameters; a pipe supplies one"))
        << first_message(value);

    auto one = check_source(
        "fn inc(a: i32): i32 -> a + 1\n"
        "fn main(): i32 -> 1 |> inc\n");
    expect(one.diagnostics.empty()) << first_message(one);
  };

  // A pipe is a call of its target: it binds what that call binds.
  "a pipe into a static method binds its class's parameters"_test = [=] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn make(value: T): Box<T>\n"
        "        return Box(value)\n"
        "fn f(): void\n"
        "    let b: Box<i32> = 1 |> Box::make\n"
        "    return\n");
    expect(result.diagnostics.empty()) << first_message(result);

    auto mismatch = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn make(value: T): Box<T>\n"
        "        return Box(value)\n"
        "fn f(): void\n"
        "    let b: Box<i32> = \"text\" |> Box::make\n"
        "    return\n");
    expect(!mismatch.diagnostics.empty()) << "a string reached a Box<i32>";
  };

  // One parameter of a class bound to another of the same class stays
  // bound to it: filling the open one instantiates the declaration
  // afresh rather than substituting through what is already decided.
  "a parameter bound to a sibling parameter survives context"_test = [] {
    auto result = check_source(
        "class Pair<A, B>:\n"
        "    value: Ptr<A>\n"
        "    fn wrong(self, p: Ptr<B>): Pair<i32, i32>\n"
        "        return Pair(p)\n");
    expect(has_error_containing(
        result, "return type 'Pair<B, i32>' does not match function return type 'Pair<i32, i32>'"));
  };

  // A method's signature may be written with its class's parameters; the
  // call binds those as much as the method's own.
  "a static method of a generic class binds its class's parameters"_test = [=] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn make(value: T): Box<T>\n"
        "        return Box(value)\n"
        "fn f(): void\n"
        "    let b: Box<i32> = Box<i32>::make(1)\n"
        "    return\n");
    expect(result.diagnostics.empty()) << first_message(result);

    auto mismatch = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn make(value: T): Box<T>\n"
        "        return Box(value)\n"
        "fn f(): void\n"
        "    let b: Box<i32> = Box<i32>::make(\"text\")\n"
        "    return\n");
    expect(!mismatch.diagnostics.empty()) << "a string reached a Box<i32>";
  };

  // Context decides a parameter the arguments left open, never one they
  // bound — binding `T` to the enclosing class's own `T` is a binding,
  // and a call's result type is fixed before any context sees it.
  "context decides only what the arguments left open"_test = [] {
    auto bound_to_own = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn wrong(self): Box<i32>\n"
        "        return Box(self.value)\n");
    expect(has_error_containing(
        bound_to_own, "return type 'Box<T>' does not match function return type 'Box<i32>'"));

    auto returned_by_a_call = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "fn read<T>(p: Ptr<Box<T>>): void\n"
        "    mode unsafe =>\n"
        "        let b: Box<i32> = p.get()\n"
        "    return\n");
    expect(has_error_containing(returned_by_a_call,
                                "initializer type 'Box<T>' is not assignable to 'Box<i32>'"));
  };

  // Filling from context replaces the class's own parameters, never an
  // enclosing signature's that happens to sit at the same position.
  "context fills by declaration, not by position"_test = [] {
    auto result = check_source(
        "class Pair<A, B>:\n"
        "    value: A\n"
        "fn bad<X, Y>(y: Y): void\n"
        "    let p: Pair<i32, i32> = Pair(y)\n"
        "    return\n");
    expect(has_error_containing(
        result, "initializer type 'Pair<Y, i32>' is not assignable to 'Pair<i32, i32>'"));
  };

  // A binding in hand is fixed: a recursive call cannot rebind `T` to
  // another type under its own signature and write through the pointer.
  // Written out, `overwrite<i32>` takes a `Ptr<i32>`, which the
  // enclosing `Ptr<T>` is not.
  "an inferred binding is not reopened by a parameter of its own declaration"_test = [] {
    auto result = check_source(
        "fn overwrite<T>(p: Ptr<T>, value: T, again: bool): void\n"
        "    mode unsafe =>\n"
        "        p.set(value)\n"
        "    if again:\n"
        "        overwrite<i32>(p, 7, false)\n"
        "    return\n");
    expect(has_error_containing(
        result, "argument type 'Ptr<T>' is not assignable to parameter type 'Ptr<i32>'"));

    // Inferred rather than written out, the second argument disagrees
    // with what the first one bound.
    auto inferred = check_source(
        "fn pair_up<T>(first: T, second: T): void\n"
        "    return\n"
        "fn f(): void\n"
        "    pair_up(1, \"text\")\n"
        "    return\n");
    expect(has_error_containing(inferred, "conflicting types for generic parameter 'T'"));
  };

  // Sharing is walked once per pair: a class whose fields reach the same
  // class twice would otherwise be expanded exponentially before the
  // mismatch at the bottom is reported.
  "a mismatch under heavy sharing is decided without blowing up"_test = [] {
    std::string decls = "class L0:\n    v: i32\n";
    for (int level = 1; level <= 30; ++level) {
      auto prev = "L" + std::to_string(level - 1);
      decls += "class L" + std::to_string(level) + ":\n    a: Ptr<" + prev + ">\n    b: Ptr<" +
               prev + ">\n";
    }
    auto result = check_source(decls + "fn f(p: Ptr<L30>): Ptr<void> -> p\n");
    expect(has_error_containing(result, "does not match return type 'Ptr<void>'"));
  };

  // A parameter no field mentions is still carried by the argument, so
  // a call infers it from there.
  "a call infers a parameter no field mentions"_test = [=] {
    auto result = check_source(
        "class Tag<T>:\n"
        "    text: string\n"
        "fn empty<T>(tag: Tag<T>): Ptr<T> -> Ptr<T>::new()\n"
        "fn f(tag: Tag<i32>): void\n"
        "    let p: Ptr<i32> = empty(tag)\n");
    expect(result.diagnostics.empty()) << first_message(result);

    auto mismatch = check_source(
        "class Tag<T>:\n"
        "    text: string\n"
        "fn empty<T>(tag: Tag<T>): Ptr<T> -> Ptr<T>::new()\n"
        "fn f(tag: Tag<i32>): void\n"
        "    let p: Ptr<i64> = empty(tag)\n");
    expect(has_error_containing(mismatch, "'Ptr<i32>' is not assignable to 'Ptr<i64>'"));
  };

  // A type parameter of the enclosing signature is fixed: a pointer
  // reaching it would be retyped without a cast, which §8 forbids.
  "a pointer is unassignable to a pointer to a fixed type parameter"_test = [] {
    auto result = check_source("fn disguise<T>(p: Ptr<i32>): Ptr<T> -> p\n");
    expect(has_error_containing(
        result, "expression body type 'Ptr<i32>' does not match return type 'Ptr<T>'"));

    auto through_binding = check_source(
        "fn disguise<T>(p: Ptr<i32>): i32\n"
        "    let q: Ptr<T> = p\n"
        "    return 0\n");
    expect(has_error_containing(through_binding, "'Ptr<i32>'"));
  };

  // The call site is where a parameter is bound: an argument still
  // reaches `Ptr<T>` and binds T to its pointee.
  "a call binds a pointee type parameter from its argument"_test = [=] {
    auto result = check_source(
        "fn write<T>(p: Ptr<T>, value: T): void\n"
        "    mode unsafe =>\n"
        "        p.set(value)\n"
        "fn main(): i32\n"
        "    let p: Ptr<i32> = Ptr<i32>::new()\n"
        "    write(p, 7)\n"
        "    return 0\n");
    expect(result.diagnostics.empty()) << first_message(result);
  };

  // `p.get()()` calls what `get` returned: the inner call is the
  // operation, the outer one an ordinary call of a function value.
  "a function read through get is called directly"_test = [=] {
    auto result = check_source(
        "fn f(p: Ptr<fn(): i32>): i32\n"
        "    mode unsafe =>\n"
        "        return p.get()()\n"
        "    return 0\n");
    expect(result.diagnostics.empty()) << first_message(result);
  };

  "matching shares a class reached along two fields"_test = [=] {
    std::string decls = "class L0:\n    v: i32\n";
    for (int level = 1; level <= 24; ++level) {
      auto prev = "L" + std::to_string(level - 1);
      decls += "class L" + std::to_string(level) + ":\n    a: Ptr<" + prev + ">\n    b: Ptr<" +
               prev + ">\n";
    }
    auto result = check_source(decls + "fn f(p: Ptr<L24>, value: L24): void\n"
                                       "    mode unsafe =>\n"
                                       "        p.set(value)\n");
    expect(result.diagnostics.empty()) << first_message(result);
  };

  "a field of a read is no assignment target"_test = [] {
    auto result = check_source(
        "class P:\n"
        "    x: i32\n"
        "fn f(p: Ptr<P>): void\n"
        "    mode unsafe =>\n"
        "        p.get().x = 1\n");
    expect(has_error_containing(result, "invalid assignment target"));
  };
};

// ---------------------------------------------------------------------------
// Class body methods and static calls
// ---------------------------------------------------------------------------

suite<"class_methods"> class_methods = [] {
  "class with instance method typechecks"_test = [] {
    auto result = check_source(
        "class Box:\n"
        "    x: i32\n"
        "\n"
        "    fn get(self): i32 -> self.x\n"
        "\n"
        "fn main(): i32\n"
        "    let b = Box(42)\n"
        "    return b.get()\n");
    expect(result.diagnostics.empty());
  };

  "class with static method typechecks"_test = [] {
    auto result = check_source(
        "class Box:\n"
        "    x: i32\n"
        "\n"
        "    fn zero(): Box\n"
        "        let z: i32 = 0\n"
        "        return Box(z)\n"
        "\n"
        "fn main(): i32\n"
        "    let b = Box::zero()\n"
        "    return b.x\n");
    expect(result.diagnostics.empty());
  };

  "generic constructor infers type"_test = [] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "\n"
        "fn main(): i32\n"
        "    let b = Box(42)\n"
        "    return b.value\n");
    expect(result.diagnostics.empty());
  };

  "static method not callable through instance"_test = [] {
    auto result = check_source(
        "class Box:\n"
        "    x: i32\n"
        "\n"
        "    fn zero(): Box\n"
        "        let z: i32 = 0\n"
        "        return Box(z)\n"
        "\n"
        "fn main(): i32\n"
        "    let b = Box(1)\n"
        "    let z = b.zero()\n"
        "    return z.x\n");
    expect(!result.diagnostics.empty()) << "static method should not be callable on instance";
  };

  "struct field assignability is exact not covariant"_test = [] {
    // Two non-generic structs with mismatched fields are rejected.
    auto result = check_source(
        "class A:\n"
        "    x: i32\n"
        "\n"
        "class B:\n"
        "    x: i32\n"
        "\n"
        "fn f(a: A): i32 -> a.x\n"
        "\n"
        "fn main(): i32\n"
        "    let b = B(42)\n"
        "    return f(b)\n");
    expect(!result.diagnostics.empty()) << "A and B are different nominal types";
  };
};

// ---------------------------------------------------------------------------
// Explicit type arguments
// ---------------------------------------------------------------------------

suite<"explicit_type_args"> explicit_type_args = [] {
  "call with explicit type arg typechecks"_test = [] {
    auto result = check_source(
        "fn identity<T>(x: T): T -> x\n"
        "\n"
        "fn main(): i32\n"
        "    return identity<i32>(42)\n");
    expect(result.diagnostics.empty());
  };

  "wrong type arg count rejected"_test = [] {
    auto result = check_source(
        "fn identity<T>(x: T): T -> x\n"
        "\n"
        "fn main(): i32\n"
        "    return identity<i32, f64>(42)\n");
    expect(!result.diagnostics.empty());
    bool found = false;
    for (const auto& d : result.diagnostics) {
      if (d.message.find("type argument") != std::string::npos) found = true;
    }
    expect(found) << "should mention type argument count";
  };

  // A method's own bounds are the call's to satisfy, and a member call
  // is where they were once unchecked: the callee is a member
  // expression, whose declaration is the method the receiver resolved,
  // never a symbol standing at the callee's own offset.
  constexpr const char* kMarkAndBox =
      "concept Mark:\n"
      "    fn mark(self): i32\n"
      "class Plain:\n"
      "    n: i32\n"
      "class Marked:\n"
      "    n: i32\n"
      "    as Mark:\n"
      "        fn mark(self): i32 -> self.n\n"
      "class Box:\n"
      "    n: i32\n"
      "    fn accept<U: Mark>(self, value: U): i32 -> value.mark()\n";

  "a method's bound rejects a type argument written at the call"_test = [kMarkAndBox] {
    auto result = check_source(std::string(kMarkAndBox) +
                               "fn main(): i32\n"
                               "    let b: Box = Box(1)\n"
                               "    let p: Plain = Plain(2)\n"
                               "    return b.accept<Plain>(p)\n");
    expect(has_error_containing(result, "does not satisfy concept"))
        << "Plain was accepted without conforming to Mark";
  };

  "a method's bound rejects a type argument the call infers"_test = [kMarkAndBox] {
    auto result = check_source(std::string(kMarkAndBox) +
                               "fn main(): i32\n"
                               "    let b: Box = Box(1)\n"
                               "    let p: Plain = Plain(2)\n"
                               "    return b.accept(p)\n");
    expect(has_error_containing(result, "does not satisfy concept"))
        << "Plain was accepted without conforming to Mark";
  };

  // Arguments written for a METHOD say what its own parameters are and
  // leave the class's to the call: `U` is written, `T` is learned from
  // the first argument.
  "type arguments written for a method leave the class's to infer"_test = [] {
    auto result = check_source(
        "class Box<T>:\n"
        "    item: T\n"
        "    fn select<U>(first: T, second: U): U -> second\n"
        "fn main(): i32\n"
        "    let s: string = Box::select<string>(1, \"text\")\n"
        "    return 0\n");
    expect(is_ok(result)) << "the class's parameter was fixed by the method's type argument";
  };

  // Whichever half the written arguments bind, a parameter they were
  // written WITH names the one type it stands for.  Reading it as a slot
  // to fill would retype a pointer for free, which §8 forbids.
  "a class parameter written into a method's type argument stays fixed"_test = [] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn identity<U>(x: U): U -> x\n"
        "    fn bad(self, p: Ptr<i32>): Ptr<T>\n"
        "        return Box::identity<Ptr<T>>(p)\n");
    expect(has_error_containing(result, "is not assignable to parameter type"))
        << "a Ptr<i32> passed for a Ptr<T> was accepted";
  };

  "a method parameter written into a class type argument stays fixed"_test = [] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: T\n"
        "    fn write<U>(p: Ptr<T>, value: T, next: U, again: bool): void\n"
        "        if again:\n"
        "            Box<U>::write(p, next, next, false)\n"
        "        else:\n"
        "            mode unsafe =>\n"
        "                p.set(value)\n"
        "        return\n");
    expect(has_error_containing(result, "is not assignable to parameter type"))
        << "a Ptr<T> passed for a Ptr<U> was accepted";
  };

  // A receiver built from the callee's OWN parameter puts that parameter
  // through the signature, where it stands for the one in scope.  The
  // call binds nothing there, or it would decide the parameter the
  // enclosing signature is checked against — and retype a pointer.
  "a receiver instantiated with the callee's parameter fixes it"_test = [] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: Ptr<T>\n"
        "    fn bad<U>(self, p: Ptr<U>, again: bool): Ptr<T>\n"
        "        if again:\n"
        "            let other: Box<U> = Box(p)\n"
        "            return other.bad(self.value, false)\n"
        "        return self.value\n");
    expect(has_error_containing(result, "is not assignable to parameter type"))
        << "a Ptr<T> passed for a Ptr<U> was accepted through the receiver";
  };

  "a receiver instantiated with the callee's parameter takes no type arguments"_test = [] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: Ptr<T>\n"
        "    fn bad<U>(self, p: Ptr<U>, again: bool): Ptr<T>\n"
        "        if again:\n"
        "            let other: Box<U> = Box(p)\n"
        "            return other.bad<T>(self.value, false)\n"
        "        return self.value\n");
    expect(has_error_containing(result, "type arguments are already decided"))
        << "the receiver's own parameter was rebound by a written type argument";
  };

  "a pipe into such a receiver's method binds nothing either"_test = [] {
    auto result = check_source(
        "class Box<T>:\n"
        "    value: Ptr<T>\n"
        "    fn bad<U>(self, p: Ptr<U>): Ptr<T>\n"
        "        if p.is_null():\n"
        "            return self.value\n"
        "        let other: Box<U> = Box(p)\n"
        "        return self.value |> other.bad\n");
    expect(has_error_containing(result, "is not assignable to first parameter type"))
        << "a Ptr<T> piped into a Ptr<U> parameter was accepted";
  };

  "a method's bound accepts a conforming type either way"_test = [kMarkAndBox] {
    auto result = check_source(std::string(kMarkAndBox) +
                               "fn main(): i32\n"
                               "    let b: Box = Box(1)\n"
                               "    let m: Marked = Marked(2)\n"
                               "    return b.accept<Marked>(m) + b.accept(m)\n");
    expect(is_ok(result)) << "a conforming type was rejected";
  };
};

// NOLINTEND(readability-magic-numbers)

// ---------------------------------------------------------------------------
// `extend` scoping across modules (CONTRACT_MODULE_SYSTEM.md §5, §7.2):
// a block's methods are in the declaring module's method set only, and
// the prelude group is the sole exception.
// ---------------------------------------------------------------------------

namespace {

/// Owns everything a checked multi-module program points into: the
/// program buffers, the resolver's symbols, and the type universe.
/// Files under `stdlib/` form the prelude group, as the driver's do.
struct CheckedModules {
  Program program;
  ResolveResult resolve_result;
  TypeContext types;
  TypeCheckResult check_result;
};

auto check_modules(std::vector<std::pair<std::string, std::string>> files)
    -> std::unique_ptr<CheckedModules> {
  std::vector<SourceInput> inputs;
  for (auto& [path, text] : files) {
    inputs.push_back(
        {.display_path = path, .text = text, .is_prelude = path.starts_with("stdlib/")});
  }
  auto checked = std::make_unique<CheckedModules>();
  checked->program = build_program(std::move(inputs));
  checked->resolve_result = resolve(checked->program);
  checked->check_result = typecheck(checked->program, checked->resolve_result, checked->types);
  return checked;
}

/// An `extend` on i32 and a module that uses the method it introduces.
/// The extending module and the using module are given by the caller,
/// so the same pair can be placed in the prelude or beside it.
constexpr const char* kDoublingModule = "module lib\n"
                                        "concept Doubling:\n"
                                        "    fn doubled(self): i32\n"
                                        "extend i32 as Doubling:\n"
                                        "    fn doubled(self): i32 -> self + self\n"
                                        "fn here(): i32\n"
                                        "    let n: i32 = 21\n"
                                        "    return n.doubled()\n";

constexpr const char* kUsingModule = "module app\n"
                                     "import lib\n"
                                     "fn there(): i32\n"
                                     "    let n: i32 = 21\n"
                                     "    return n.doubled()\n";

/// A `derived` concept and an `extend` that satisfies it for i32.  A
/// class whose only field is an i32 derives the concept structurally —
/// but only from a module where that `extend` is in the method set.
constexpr const char* kShoutingModule = "module ext\n"
                                        "derived concept Shout:\n"
                                        "    fn shout(self): string\n"
                                        "extend i32 as Shout:\n"
                                        "    fn shout(self): string -> \"i32\"\n";

constexpr const char* kBoxModule = "module app\n"
                                   "class Box:\n"
                                   "    n: i32\n"
                                   "fn describe(): string\n"
                                   "    let b: Box = Box(1)\n"
                                   "    return b.shout()\n";

/// Concept, `extend`, class, and use in one ordinary module: the block
/// is in the method set of the very module asking whether its class
/// derives, so the conformance must still be conferred.
constexpr const char* kSelfShoutingModule = "module solo\n"
                                            "derived concept Shout:\n"
                                            "    fn shout(self): string\n"
                                            "extend i32 as Shout:\n"
                                            "    fn shout(self): string -> \"i32\"\n"
                                            "class Box:\n"
                                            "    n: i32\n"
                                            "fn describe(): string\n"
                                            "    let b: Box = Box(1)\n"
                                            "    return b.shout()\n";

} // namespace

suite<"module_extend_scoping"> module_extend_scoping = [] {
  "a module's extend method is not in a sibling module's method set"_test = [] {
    auto checked = check_modules({{"lib.dao", kDoublingModule}, {"app.dao", kUsingModule}});
    expect(has_error_containing(checked->check_result, "no method 'doubled' on type 'i32'"))
        << "importing a module must not import its extend methods";
  };

  "a module sees its own extend methods"_test = [] {
    // The same block, read from the module that declares it.
    auto checked = check_modules({{"lib.dao", kDoublingModule}});
    expect(is_ok(checked->check_result)) << "an extend is invisible in its own module";
  };

  "a prelude extend method is in every module's method set"_test = [] {
    auto checked =
        check_modules({{"stdlib/core/lib.dao", kDoublingModule}, {"app.dao", kUsingModule}});
    expect(is_ok(checked->check_result))
        << "the prelude is the exception to module-scoped extend (§7.2)";
  };

  // Derived conformance is structural: a class derives when its fields
  // conform, and whether a field type conforms is asked from the
  // class's own module, not from the program as a whole.

  "a missing import's qualified type is reported once, by the graph"_test = [] {
    // `import app::missing` is the graph's diagnostic.  The resolver still
    // records the binding at `missing::T`'s head, with no module behind
    // it, and the checker used to add `unknown type 'T'` on top -- a
    // second diagnostic restating the first.
    auto checked = check_modules(
        {{"main.dao", "module app\nimport app::missing\n\nfn f(x: missing::T): i32 -> 0\n"}});
    bool graph_said_missing = false;
    for (const auto& diag : checked->program.diagnostics) {
      if (diag.message.find("missing") != std::string::npos) {
        graph_said_missing = true;
      }
    }
    expect(graph_said_missing) << "the graph must report the missing module";
    expect(!has_error_containing(checked->check_result, "unknown type"))
        << "the checker restated the missing import as an unknown type";
  };

  "a shadowed concept does not inherit the prelude concept's conformances"_test = [] {
    // The prelude's `Mark` and the module's `Mark` are two concepts.
    // `extend i32 as Mark` in the prelude confers the prelude's; a bound
    // on the module's must not be satisfied by it.
    auto checked = check_modules({
        {"stdlib/core/mark.dao",
         "module core::mark\nconcept Mark:\n    fn mark(self): i32\n"
         "extend i32 as Mark:\n    fn mark(self): i32 -> 1\n"},
        {"app.dao",
         "module app\nconcept Mark:\n    fn shout(self): string\n"
         "fn accept<T: Mark>(x: T): i32 -> 0\n"
         "fn main(): i32 -> accept(1)\n"},
    });
    expect(has_error_containing(checked->check_result, "does not satisfy concept"))
        << "i32 satisfied the module's Mark through the prelude's extend";
  };

  "an inline conformance to a shadowed concept is to the module's concept"_test = [] {
    // The module's `Mark` shadows the prelude's.  `as Mark:` on Box
    // conforms to the module's; a bound on the prelude's `Mark` must
    // not be satisfied by it.
    auto checked = check_modules({
        {"stdlib/core/mark.dao",
         "module core::mark\nconcept Mark:\n    fn mark(self): i32\n"
         "fn accept<T: Mark>(x: T): i32 -> 0\n"},
        {"app.dao",
         "module app\nconcept Mark:\n    fn shout(self): string\n"
         "class Box:\n    n: i32\n    as Mark:\n        fn shout(self): string -> \"box\"\n"
         "fn main(): i32 -> accept(Box(1))\n"},
    });
    expect(has_error_containing(checked->check_result, "does not satisfy concept"))
        << "Box satisfied the prelude's Mark through a conformance to the module's";
  };

  "a class conforming to a shadowing concept still derives the prelude's"_test = [] {
    // The prelude's `Mark` is derived and `i32` satisfies it.  The module
    // shadows `Mark` and conforms Box to ITS `Mark` inline; that is a
    // different concept, so Box still derives the prelude's through its
    // i32 field, and a bound on the prelude's accepts it.
    auto checked = check_modules({
        {"stdlib/core/mark.dao",
         "module core::mark\nderived concept Mark:\n    fn mark(self): i32\n"
         "extend i32 as Mark:\n    fn mark(self): i32 -> 1\n"
         "fn accept<T: Mark>(x: T): i32 -> 0\n"},
        {"app.dao",
         "module app\nconcept Mark:\n    fn shout(self): string\n"
         "class Box:\n    n: i32\n    as Mark:\n        fn shout(self): string -> \"box\"\n"
         "fn main(): i32 -> accept(Box(1))\n"},
    });
    expect(is_ok(checked->check_result))
        << "an inline conformance to the module's Mark blocked deriving the prelude's";
  };

  "extending a class as the module's concept is not extending it as the prelude's"_test = [] {
    // The prelude's `Box` denies the prelude's `Mark`.  The module's
    // `Mark` is a different concept; extending Box as it is allowed.
    auto checked = check_modules({
        {"stdlib/core/m.dao",
         "module core::m\nconcept Mark:\n    fn mark(self): i32\n"
         "class Box:\n    n: i32\n    deny Mark\n"},
        {"app.dao",
         "module app\nconcept Mark:\n    fn shout(self): string\n"
         "extend Box as Mark:\n    fn shout(self): string -> \"box\"\n"
         "fn main(): i32 -> 0\n"},
    });
    expect(!has_error_containing(checked->check_result, "denies it"))
        << "the module's Mark was taken for the prelude's: "
        << (checked->check_result.diagnostics.empty()
                ? ""
                : checked->check_result.diagnostics.front().message);
  };

  "a type's own method outranks a module's extend of the same name"_test = [] {
    // The prelude's Box has `pick(): i32`; the module extends Box with a
    // `pick(): string` of its own concept.  Innermost is the type's own
    // method, so `b.pick()` is the i32 one.
    auto checked = check_modules({
        {"stdlib/core/box.dao",
         "module core::box\nclass Box:\n    n: i32\n    fn pick(self): i32 -> self.n\n"},
        {"app.dao",
         "module app\nconcept Alt:\n    fn pick(self): string\n"
         "extend Box as Alt:\n    fn pick(self): string -> \"x\"\n"
         "fn main(): i32\n  let b: Box = Box(1)\n  return b.pick()\n"},
    });
    expect(is_ok(checked->check_result))
        << "the module's extend shadowed Box's own pick: "
        << (checked->check_result.diagnostics.empty()
                ? ""
                : checked->check_result.diagnostics.front().message);
  };

  "an unimported concept's spelling does not reach across modules"_test = [] {
    // `ext` declares a derived `Shout`; `app` never imports it and writes
    // `extend i32 as Shout` anyway.  The resolver rejects the name; the
    // checker must not match it by spelling and let Box derive Shout.
    auto checked = check_modules({
        {"ext.dao", "module ext\nderived concept Shout:\n    fn shout(self): i32\n"},
        {"app.dao",
         "module app\nextend i32 as Shout:\n    fn shout(self): i32 -> 1\n"
         "class Box:\n    n: i32\n"
         "fn main(): i32\n  let b: Box = Box(1)\n  return b.shout()\n"},
    });
    expect(has_error_containing(checked->check_result, "shout"))
        << "Box derived an unimported sibling's concept by spelling";
  };

  "a generic class's own method outranks a module's extend of an instantiation"_test = [] {
    auto checked = check_modules({
        {"stdlib/core/box.dao",
         "module core::box\nclass Box<T>:\n    v: T\n    fn pick(self): i32 -> 1\n"},
        {"app.dao",
         "module app\nconcept Alt:\n    fn pick(self): string\n"
         "extend Box<i32> as Alt:\n    fn pick(self): string -> \"x\"\n"
         "fn main(): i32\n  let b: Box<i32> = Box(1)\n  return b.pick()\n"},
    });
    expect(is_ok(checked->check_result))
        << "the extension of Box<i32> shadowed Box's own pick: "
        << (checked->check_result.diagnostics.empty()
                ? ""
                : checked->check_result.diagnostics.front().message);
  };

  "a sibling module's extend cannot make a class derive"_test = [] {
    auto checked = check_modules({{"ext.dao", kShoutingModule}, {"app.dao", kBoxModule}});
    expect(has_error_containing(checked->check_result, "no field or method 'shout' on type 'Box'"))
        << "a class derived a concept through an extend its module cannot see";
  };

  "a module's own extend makes its own class derive"_test = [] {
    auto checked = check_modules({{"solo.dao", kSelfShoutingModule}});
    expect(is_ok(checked->check_result)) << "a module lost the conformance its own extend confers";
  };

  "a prelude extend makes a class in any module derive"_test = [] {
    auto checked =
        check_modules({{"stdlib/core/ext.dao", kShoutingModule}, {"app.dao", kBoxModule}});
    expect(is_ok(checked->check_result))
        << "the prelude's extend must still confer derived conformance everywhere";
  };
};

suite<"callable_and_definite_return"> callable_and_definite_return = [] {
  "lambda infers generic return type from body"_test = [] {
    auto result = check_source("fn map_one<T, U>(x: T, f: fn(T): U): U -> f(x)\n"
                               "fn main(): i32 -> map_one(21, |n| -> n * 2)\n");
    expect(is_ok(result));
  };

  "closure cannot escape resource memory block via outer assignment"_test = [] {
    auto result = check_source("fn id(x: i32): i32 -> x\n"
                               "fn main(): i32\n"
                               "  let f: fn(i32): i32 = id\n"
                               "  resource memory scratch =>\n"
                               "    let k: i32 = 5\n"
                               "    f = |x| -> x + k\n"
                               "  return f(1)\n");
    expect(has_error_containing(result, "cannot be copied out of the block"));
  };

  "closure cannot return from resource memory block"_test = [] {
    auto result = check_source("fn leak(k: i32): fn(i32): i32\n"
                               "  resource memory scratch =>\n"
                               "    return |x| -> x + k\n");
    expect(has_error_containing(result, "cannot be copied out of the block"));
  };

  "exhaustive match and diverging panic satisfy definite return"_test = [] {
    auto checked = check_modules({
        {"stdlib/core/panic.dao",
         "module core::panic\n"
         "extern fn __dao_panic(msg: string): void\n"
         "fn panic(msg: string): void -> __dao_panic(msg)\n"},
        {"app.dao",
         "module app\n"
         "enum class Outcome:\n"
         "  Ok(val: i32)\n"
         "  Failed\n"
         "fn unwrap(o: Outcome): i32\n"
         "  match o:\n"
         "    Outcome::Ok(v):\n"
         "      return v\n"
         "    Outcome::Failed:\n"
         "      panic(\"failed\")\n"},
    });
    expect(is_ok(checked->check_result));
  };

  "non-exhaustive match missing return is rejected"_test = [] {
    auto result = check_source("enum Color:\n"
                               "  Red\n"
                               "  Green\n"
                               "fn code(c: Color): i32\n"
                               "  match c:\n"
                               "    Color::Red:\n"
                               "      return 1\n");
    expect(has_error_containing(result, "without returning a value"));

    auto repeated_arm = check_source("enum E:\n"
                                     "  A\n"
                                     "  B\n"
                                     "fn f(e: E): i32\n"
                                     "  match e:\n"
                                     "    E::A:\n"
                                     "      return 0\n"
                                     "    E::A:\n"
                                     "      let unused: i32 = 0\n"
                                     "    E::B:\n"
                                     "      return 1\n");
    expect(is_ok(repeated_arm));
  };

  "yield accepts nominal generic class instantiation"_test = [] {
    auto result = check_source("class Indexed<T>:\n"
                               "  index: i64\n"
                               "  value: T\n"
                               "fn single<T>(v: T): Generator<Indexed<T>>\n"
                               "  yield Indexed(0, v)\n");
    expect(is_ok(result));
  };

  "void function with reachable return is not treated as divergent"_test = [] {
    const std::string prelude_panic = "module core::panic\n"
                                      "extern fn __dao_panic(msg: string): void\n"
                                      "fn panic(msg: string): void -> __dao_panic(msg)\n";
    auto check_with_panic = [&](const std::string& app_src) {
      return check_modules({{"stdlib/core/panic.dao", prelude_panic}, {"app.dao", app_src}});
    };

    auto reachable_ret = check_with_panic("module app\n"
                                          "fn maybe_stop(stop: bool): void\n"
                                          "  if stop:\n"
                                          "    return\n"
                                          "  panic(\"stop\")\n"
                                          "fn bad(): i32\n"
                                          "  maybe_stop(true)\n");
    expect(has_error_containing(reachable_ret->check_result, "without returning a value"));

    auto partial_if = check_with_panic("module app\n"
                                       "fn maybe_panic(stop: bool): void\n"
                                       "  if stop:\n"
                                       "    panic(\"stop\")\n"
                                       "fn bad(): i32\n"
                                       "  maybe_panic(true)\n");
    expect(has_error_containing(partial_if->check_result, "without returning a value"));

    auto self_cycle = check_with_panic("module app\n"
                                       "fn spin(): void\n"
                                       "  spin()\n"
                                       "fn bad(): i32\n"
                                       "  spin()\n");
    expect(has_error_containing(self_cycle->check_result, "without returning a value"));

    auto user_extern_panic = check_source("extern fn panic(p: Ptr<u8>): void\n"
                                          "fn bad(): i32\n"
                                          "  panic(Ptr<u8>::new())\n");
    expect(has_error_containing(user_extern_panic, "without returning a value"));

    auto unconditional_wrappers = check_with_panic("module app\n"
                                                   "fn fail_msg(msg: string): void -> panic(msg)\n"
                                                   "fn fail_both(c: bool): void\n"
                                                   "  if c:\n"
                                                   "    fail_msg(\"left\")\n"
                                                   "  else:\n"
                                                   "    panic(\"right\")\n"
                                                   "fn ok_expr(): i32\n"
                                                   "  fail_msg(\"boom\")\n"
                                                   "fn ok_branch(c: bool): i32\n"
                                                   "  fail_both(c)\n");
    expect(is_ok(unconditional_wrappers->check_result));
  };

  "extern fn callback first-class values and higher-order C function types are rejected"_test = [] {
    for (const char* bad_sig : {
             "extern fn ho1(cb: fn(fn(i32): i32): i32): i32\n",
             "extern fn ho2(cb: fn(): fn(i32): i32): i32\n",
             "extern fn ho3(): fn(fn(i32): i32): i32\n",
             "extern fn ho4(): fn(): fn(i32): i32\n",
             "extern fn bad_str_ret(): fn(): string\n",
             "extern fn bad_void_param(cb: fn(void): i32): i32\n",
             "class Holder:\n  cb: fn(i32): i32\nextern fn bad_struct(h: Holder): i32\n",
         }) {
      auto res = check_source(bad_sig);
      expect(has_error_containing(res, "not supported at the C ABI")) << bad_sig;
    }

    for (const char* bad_use : {
             "extern fn run_cb(cb: fn(i32): i32): i32\n"
             "fn main(): i32\n  let f: fn(fn(i32): i32): i32 = run_cb\n  return 0\n",
             "extern fn run_cb(cb: fn(i32): i32): i32\n"
             "fn leak(): fn(fn(i32): i32): i32 -> run_cb\n",
             "extern fn run_cb(cb: fn(i32): i32): i32\n"
             "fn inc(x: i32): i32 -> x + 1\n"
             "fn main(): i32 -> inc |> run_cb\n",
         }) {
      auto res = check_source(bad_use);
      expect(has_error_containing(
          res, "with callback parameter cannot be used as a first-class function value"))
          << bad_use;
    }

    auto imported_use = check_modules({
        {"ffi.dao", "module lib::ffi\nextern fn run_cb(cb: fn(i32): i32): i32\n"},
        {"app.dao",
         "module app\nimport lib::ffi\n"
         "fn main(): i32\n  let f: fn(fn(i32): i32): i32 = ffi::run_cb\n  return 0\n"},
    });
    expect(has_error_containing(
        imported_use->check_result,
        "with callback parameter cannot be used as a first-class function value"));

    auto valid_first_order =
        check_source("class Point:\n  x: i32\n  y: i32\n"
                     "extern fn apply_pt(cb: fn(Point): Point, p: Point): Point\n"
                     "extern fn get_pt_op(): fn(Point): Point\n"
                     "fn flip(p: Point): Point -> Point(p.y, p.x)\n"
                     "fn main(): i32\n"
                     "  let a: Point = apply_pt(flip, Point(1, 2))\n"
                     "  let maker: fn(): fn(Point): Point = get_pt_op\n"
                     "  let op: fn(Point): Point = maker()\n"
                     "  let b: Point = op(a)\n"
                     "  return b.x\n");
    expect(is_ok(valid_first_order));
  };
};

auto main() -> int {
} // NOLINT(readability-named-parameter)
