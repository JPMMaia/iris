# Iris — Language & Compiler Design Recommendations

Status: proposal / backlog. Nothing here is implemented.
Date: 2026-08-30.

## How this was produced

This is a review of Iris from the perspective of a large consumer of the language:
the `rts-game` project (191 `.iris` files, ~87,000 lines — engine, editor and game).
Every claim below is backed either by a documented language rule (`Documentation/`),
by the grammar, or by a count taken over that codebase. Where a count is quoted it
was measured, not estimated.

The items are ordered by *pain removed per unit of compiler work*, not by
theoretical importance. Section 1 is the one real language-design flaw; sections
2–5 are where a working day actually goes.

---

## 1. There is no way to express "this might fail"

### Problem

Iris has no error-handling construct, and no type-system facility with which a
library could supply one. In `rts-game`, failure is reported four incompatible ways:

| Convention | Occurrences |
|---|---|
| `-> (success: Bool)` | 27 |
| return / compare `null` | 155 `== null` sites |
| return a zeroed struct and hope | uncounted |
| `fprintf(stderr, ...)` and continue | 98 |

None of these are enforced. A caller that ignores the result gets no diagnostic,
and nothing composes: there is no way to write "do these five fallible things and
bail on the first failure" without five nested `if`s.

This cannot be fixed in a standard library today, because:

- `union` is untagged. `Documentation/language/structs-enums-unions.md` explicitly
  instructs the user to hand-roll a companion enum and check it by hand.
- `switch` cannot destructure a payload, and does not check exhaustiveness over an
  enum. (`default:` exists in `Source/Parser/tree-sitter-iris/grammar.js:267` but is
  undocumented.)
- There is no propagation operator, so manual checking costs ~4 lines per call.

Corroborating signal: **the whole 87k-line codebase contains 2 `switch`
statements.** The construct is not earning its place, because it does nothing that
`if` / `else if` does not.

### Recommendation

Do *not* special-case a single `Optional` type. `Plans/optional_type.md` proposes
adding `Optional::<T>` as another synthetic struct in the `Array_slice` style; that
solves one case and leaves the mechanism missing. Build the general mechanism
instead, and `Optional` / `Expected` fall out as ordinary library types:

1. **Tagged unions** — a `union` variant carrying a compiler-generated discriminant,
   with the tag inaccessible except through matching.
2. **Destructuring, exhaustive `switch` / `match`** — binds the payload in the arm,
   and is a hard error when the arms do not cover every enum value or union tag and
   no `default:` is present.
3. **A propagation operator** (`try expr`, `expr?`, spelling TBD) that returns early
   from the enclosing function when the operand is the error case, with a compile
   error if the enclosing return type cannot absorb it.
4. **`Optional::<T>` and `Expected::<T, E>` in core**, written *in* the language on
   top of (1)–(3), with the `Optional::<*T>` → bare pointer representation
   optimisation left as a codegen detail.

Optionally, later: an "unused result" attribute, so `-> (success: Bool)`-style
functions can be made impossible to ignore silently.

### Affected components

Grammar; `Source/Parser/Convertor.cpp`; `Source/Core/Types.cpp`,
`Source/Core/Struct_layout.cppm`; `Source/Compiler/Validation.cpp` (exhaustiveness);
`Source/Compiler/Instructions.cpp`, `Source/Compiler/Expressions.cpp` (tag layout,
early-return lowering); C export/import; language server; documentation.

This is the largest item in the document by an order of magnitude. It is also the
only one that changes what programs can be *written*, rather than how pleasant they
are to write.

---

## 2. Comments are handled per-production instead of as lexer trivia

### Problem

Four distinct, separately-discovered defects in this project are one bug:

- a `//` comment **between `import` lines** is a parse error;
- a trailing `//` on a field line **inside an `explicit { ... }` literal** is a parse
  error (and an apostrophe inside such a comment makes it worse — `'` is lexed as a
  char-literal delimiter);
- a `//` line **between two arguments of a multi-line call** is a parse error;
- a `//` **between a closing `}` and its `else`** is a parse error.

That distribution is the signature of comments being threaded through individual
grammar rules rather than skipped uniformly as `extras`.

The import-block case is the most damaging failure mode in the language, because it
fails **silently and non-locally**: the file stops parsing, so every symbol it
exports disappears, and the user sees `Type 'x.Foo' does not exist` in a *different*
file — or, when the broken file is `main.iris`, a clean compile followed by a linker
`undefined symbol: main`. Nothing points at the comment.

### Recommendation

Make line and block comments lexer trivia, permitted anywhere whitespace is
permitted, via the tree-sitter `extras` rule; remove any per-production handling.
Add corpus tests placing a comment in each of the four positions above, plus inside
generic argument lists and between contract clauses.

### Affected components

`Source/Parser/tree-sitter-iris/grammar.js` and its corpus tests;
`Source/Parser/Convertor.cpp` where it depends on comment placement;
`Source/Core/Formatter.cpp` (comment reattachment when printing).

Cheapest high-value fix in the document.

---

## 3. Diagnostics that do not point at anything

### Problem

Several failure classes produce output that actively misdirects:

| Trigger | Observed output |
|---|---|
| Method sugar `x->f()` where `f`'s module is imported only transitively | `Undefined variable 'f' (location unknown)` followed by the `iris --help` usage text |
| `export using X = other_module.X;` on an **enum** | `invalid unordered_map<K, T> key` + usage text, attributed to whichever module happened to compile next |
| `export using X = X;` (self-referential alias) | Stack overflow, exit `0xC00000FD`; on a warm incremental build, **no output whatsoever** |
| `//` comment in an import block | An error in an unrelated file, or a linker error |
| A reflection call given a runtime index, e.g. `@member_offset::<T>(index)` with a function parameter | `internal compiler error: member_offset() argument must be a compile-time integer constant!` with no location — every misuse check in `Compile_time_pass.cpp` throws `std::runtime_error` instead of `Compile_error` |

Two of these print the CLI usage text, which makes a compiler bug read as a
command-line mistake. One prints nothing at all, which makes a crash read as a
successful build unless the exit code is checked.

### Recommendation

1. **No internal exception may reach the CLI layer.** The top-level handler catches
   and falls through to usage output. Replace it with an "internal compiler error"
   report naming the throw site, the module being compiled and the declaration being
   processed. Never print usage text for anything but an argument error.
2. **Every diagnostic carries a source range, including code-generation ones.**
   `(location unknown)` means the range was dropped somewhere between
   `Validation.cpp` and `Instructions.cpp`. Carry it in the IR-building context so it
   is available by construction, rather than adding it case by case.
3. **Parser error recovery.** Recover at statement and declaration boundaries, so a
   single bad token yields one located error instead of erasing a module's export
   list and producing a cascade of misattributed errors elsewhere.
4. **Flush stdout/stderr before every abort path,** and make crash paths print
   something. "No error text" currently does not mean "no error".
5. **Guard alias cycles explicitly** — detect `using X = X;` and mutually recursive
   aliases during resolution and report them, instead of recursing until the stack
   dies.

### Affected components

`Source/Compiler/Diagnostic.cpp`, the compiler CLI entry point,
`Source/Compiler/Validation.cpp`, `Source/Compiler/Instructions.cpp`,
`Source/Parser/Parser.cpp`, `Source/Core/Declarations.cpp` (alias resolution).

---

## 4. Struct initializers and struct layout

### 4a. Initializer field order is enforced for no benefit

`rts-game` contains **1,106 `explicit { ... }` literals**. Both `explicit { }` and
the partial `{ }` form require members to be listed in *declaration* order.
Consequently, inserting a field into the middle of a struct is a mechanical edit at
every literal naming a later field, and the error —
`Instantiate members are not sorted. They must appear in the order they were
declarated in the struct declaration.` — reads like a formatting nit while being a
hard error. (It also contains a typo: *declarated*.)

Named initialisation is precisely the case where written order does not matter:
every member is named, and evaluation order can simply be *defined* as declaration
order regardless of the order written.

**Recommendation:** remove the rule. Keep it, if at all, as an opt-in lint. Fix the
message's typo either way.

### 4b. Incremental builds bake stale struct layouts — fixed

Adding or reordering a field could leave dependent modules compiled against the *old*
layout. Observed in this project as memory corruption: after inserting a field into
`shader_data.Mesh` (a struct of GPU device addresses), dependents read the following
pointers at their old offsets and the terrain rendered as garbage.

Struct layouts are never serialised — they are recomputed by
`llvm::DataLayout::getStructLayout` from the in-memory declarations of every module being
compiled. A stale *declaration* is therefore the only path to a stale layout, and the
whole bug class reduces to: what does the build system consider an input?

**iris → iris, fixed in `f6bf5a8c`** ("Rebuild modules when dependencies change",
2026-07-21). `Module_input_times` / `get_newest_input_time` in `Source/Compiler/Builder.cpp`
walk the transitive `.irisb` timestamps of a module's imports, so editing a struct now
recompiles everything downstream of it. Regression-tested at `Builder.tests.cpp:618`
and `:738`.

**Three further holes, fixed in this branch.** All three were the same shape: the
up-to-date decision was a set of `last_write_time` comparisons over an *incomplete* set of
inputs. Each was reproduced, then fixed and re-verified.

1. *A C header module's cache key was the `mtime` of the top-level `.h` only.* Editing a
   transitively `#include`d header changed a struct from 8 to 16 bytes and **nothing
   rebuilt at all** — `iris print-struct-layout` still reported size 8 while every C
   translation unit saw 16. Fixed by collecting the parse's real `#include` set with
   `clang_getInclusions` (no second parse; resolved paths; no Make-depfile escaping) and
   recording it in `<build>/artifacts/<module>.irisb.deps.json`.

2. *The C header importer's `iris::c::Options` were not in the cache key* — they were
   constructed *after* the up-to-date check. Toggling `wrap_pointers_as_optional`,
   `public_prefixes`, `remove_prefixes`, `allow_errors` or the header search paths
   rebuilt nothing. Fixed by hashing them into a `cache_key` stored in the same sidecar.

3. *Nothing identified the compiler binary, target triple, or `Compilation_options`.*
   Upgrading `iris.exe`, or switching `--debug`/`--optimized`/`--no-bounds-checks` into
   the same build directory, left every `.irisb` and `.obj` in place and silently mixed
   configurations. Fixed with two keys in `<build>/artifacts/build_state.json`:
   `parse_identity` (compiler identity — invalidates `.irisb`) and `codegen_identity`
   (`parse_identity` plus every codegen-affecting option — invalidates `.bc`/`.obj`).
   Enforced through the mtimes of `parse.stamp` / `codegen.stamp`, which act as floors
   rather than by deleting files in the user's build directory. The split means a
   `--debug`/`--optimized` toggle re-runs codegen without re-parsing every `.iris` file.

Documented in `Documentation/tooling/build-system.md`. Nine regression tests were added to
`Source/Compiler/Builder.tests.cpp`, and the existing test at `:618` was strengthened to
assert the rebuilt program's *exit code* rather than only its timestamp — it previously
passed even if the recompile produced wrong code.

**Not done, deliberately:** the original recommendation here was to hash exported type
layouts and invalidate dependents on that hash. It would not have fixed any of the three
holes above, all of which are about inputs the build never looked at rather than about
over-invalidation. Interface hashing remains worthwhile as a build-*speed* improvement
— `hash_module_declarations` and `Module::content_hash` are fully implemented with zero
call sites (`Hash.cpp:601-687`, `Core.cppm:991`) — but it carries an under-invalidation
risk and belongs in its own plan.

**Still open, and worth filing separately:** `Types.cpp:1585-1596` silently degrades an
unresolvable `Custom_type_reference` to a zero-field `__hl_opaque_type` instead of raising
a diagnostic. That is the mechanism that turns a cache bug into silent memory corruption
rather than a hard error; making it a `Compile_error` would give every *future* staleness
bug a loud failure.

---

## 5. Silent numeric wrongness

### 5a. Float `!=` is an ordered comparison

`!=` on floating-point values compiles to LLVM `fcmp one` (ordered and not equal).
Consequences: the standard NaN test `x != x` is **always false**, and `a != b`
disagrees with `!(a == b)` whenever an operand is NaN. Verified with a probe: for
`nan = zero / zero`, `nan != nan` is false, while `nan < x`, `nan > x`, `nan >= x`
and `nan == 0` are all false as expected.

**Recommendation:** compile `!=` as `fcmp une`. If an ordered `!=` is wanted, give it
a distinct spelling. This is a miscompile rather than a design choice; it cost two
failing tests in this project before the cause was found.

### 5b. Decimal types wrap silently

`Decimal1`–`Decimal6` are `Int32`-backed, so `Decimal6` saturates/wraps just past
±2147.48. In the animation editor, `far_plane = distance * 100.0` wrapped negative
past ~21 units of camera zoom, producing a projection matrix that drew nothing.

**Recommendations:**

- document the usable *range* in `Documentation/language/variables-and-types.md`,
  which currently lists only the backing integer width;
- add a debug-build overflow trap on decimal arithmetic — the contracts machinery is
  the natural place to hang it;
- consider whether `Decimal1`–`Decimal6` should be `Int64`-backed by default, with
  the 32-bit forms opt-in for storage.

---

## 6. There is no concept of a materialised temporary

Two symptoms, one cause — a call result has no address, and there is no rule for
giving it one:

- **`&f()` is rejected**: `Cannot apply unary operation '&' to expression.` A helper
  returning a struct by value cannot be passed to a function taking a pointer. This
  bites hardest in tests, where `make_*` helpers returning values are the natural
  style and most predicates take pointers.
- **`f()->field` miscompiled silently — fixed 2026-09-13.** Indexing a pointer-valued
  call or `reinterpret_as` result (`f()[i]`) had the same fault, and so did
  dereferencing one (`*f()`, read or assigned). All three paths in `Expressions.cpp`
  loaded their operand unconditionally; they now go through `load_if_needed`. Covered by the "Compile Access Through Pointer Results" test. The
  original report: it emitted an extra dereference:
  `imgui.GetIO_Nil()->Fonts` disassembled to `call igGetIO_Nil` / `mov rax,[rax]` /
  `mov rax,[rax+38h]` — the middle load is bogus. The first 8 bytes of the struct are
  dereferenced as a pointer, which is usually a mapped address belonging to some
  other allocation, so the program runs for seconds and then faults somewhere
  unrelated. Binding the result to a local first produces correct code.
- **Indexing an array returned by value (`f()[i]`) emitted invalid IR — fixed
  2026-10-02.** The GEP was built on the SSA aggregate; the array is now spilled to a
  temporary first ("Compile Index Array Returned By Value"). Fixed the same day: a small
  array the C ABI coerces to an integer (`Constant_array::<Bool, 4>` returned as `i32`)
  threw `read_from_different_type not implemented`, and `&(*p)[i]` / `&*p` were
  rejected as not addressable ("Compile Address Of Dereferenced Place").
- **Still open: on SysV targets (`x86_64-pc-linux-gnu`) a large array return is
  dropped.** `Constant_array::<Bool, 64>` returned by value compiles to `ret void` with
  no `sret` parameter, and the caller reads an uninitialised temporary. Windows returns
  the array directly and is correct.

**Recommendation:** define temporary materialisation — a call result used in a
position requiring an address is materialised into a compiler temporary whose
lifetime is the enclosing scope. That fixes `&f()` and closes
the corresponding hole in the pointer-receiver method sugar.

---

## 7. Method sugar resolves against direct imports only

`x->f()` / `x.f()` resolves `f` only in modules the *calling file* imports directly.
If `f`'s module is reachable only transitively (the receiver's type arrived through
another module), validation accepts the call and code generation dies with
`Undefined variable 'f' (location unknown)` plus the usage dump (see §3).

The workaround is an `import` whose alias is never spelled anywhere in the file —
which looks exactly like dead code to the next person tidying imports, at which point
the build breaks again with an unlocated error.

**Recommendation:** resolve the sugar in the module that declares the receiver's
type, unconditionally. A three-module repro is filed at
`iris_bug_transitive_method_sugar_repro/BUG_REPORT.md`.

Related, smaller hole in the same feature: the implicit address-of does not reach a
field of a field — `a.b.f(x)` reports `Function expects 2 arguments, but 1 were
provided`, and the free function must be called with an explicit `&`.

---

## 8. Smaller items, still worth doing

- **`import x;` requires `as x`.** Pure ceremony; every import in this repo has an
  alias and many just repeat the module name (`import imgui as imgui;`). Default the
  alias to the last path segment. The error today is a bare
  `Unexpected token at line N, column 1`.
- **`defer` accepts one statement, not a block.** `defer { ... }` is a parse error,
  forcing conditional cleanup out into a named function. No reason for the
  restriction; a block is what everyone writes first.
- **Debug-build bounds checking on `Array_slice`.** 240 slice uses and 636 indexed
  loops in this project, with no checking and no memory-safety story of any kind.
  This is the cheapest safety-per-line available and fits the existing contracts
  model.
- **A `String_view` in core.** Everything currently converts to `*C_char` by hand —
  hence a hand-rolled `string_storage` module and 98 `fprintf` calls used as the
  logging layer. A slice-based string type plus a type-safe formatter would remove
  most of that, and with it a class of format-string bugs.
- **The language server must share the compiler frontend and re-parse the live
  buffer.** It currently serves a stale index: `Cannot find module` for modules that
  exist and build, `Declaration 'foo' does not exist` anchored to line numbers that no
  longer contain the code, and cascading parse errors pointing at comment lines in
  untouched functions, shifting line-for-line with each edit. The practical result is
  that the user learns to ignore *all* diagnostics, real ones included. An
  untrustworthy language server is worse than none.
- **`check()` outside a `@test` function is an internal compiler error.** The builtin
  is lowered to a call to `iris_test_check`, which is only declared in test mode, so a
  test *helper* that checks something crashes the LLVM verifier instead of being
  diagnosed — in `iris build` and `iris build-tests` alike, naming no source line. See
  `Plans/bug_check_outside_a_test_function.md` for the reproduction and the fix.
- **`iris_presets.json` carries an absolute `build_directory`.** A `git worktree` that
  copies the presets file — which it must, since the file is untracked and holds every
  `*_root_path` — then builds into the *main* repository's `build/`, poisoning its
  cache with worktree source paths. Resolve relative paths against the presets file's
  own location, and prefer a relative default.

---

## What is working and should not be disturbed

Immutable-by-default bindings; named return values; function contracts;
Structure-of-Arrays as a first-class layout; compile-time `if` / `for` with
reflection; `function_constructor` generics (the `hash_map` in `rts-game` reads
well); and above all the C import path — `iris import-c-header` against cimgui, SDL3
and Vulkan is the strongest part of the language, and the reason a project this size
is viable at all.

---

## Suggested order of work

| # | Item | Section | Rough size |
|---|---|---|---|
| 1 | Comments as lexer trivia | §2 | small |
| 2 | Float `!=` → `une`; make `f()->field` an error | §5a, §6 | small |
| 3 | Diagnostics: no usage dump on ICE, locations in codegen, flush on abort, alias-cycle guard | §3 | medium |
| 4 | Drop initializer ordering (§4b is done; interface hashing is now a speed item) | §4 | medium |
| 5 | Method sugar resolves via the receiver's declaring module | §7 | medium |
| 6 | Temporary materialisation (`&f()`, `f()->field`) | §6 | medium |
| 7 | Tagged unions + exhaustive destructuring `switch` + propagation → `Optional` / `Expected` | §1 | large |
| 8 | Debug bounds checks, `String_view`, `defer` blocks, import alias default, LSP frontend sharing | §8 | assorted |

Items 1–6 are bounded and independent, and each removes a recurring, documented cost.
Item 7 is the language flaw, and deserves its own multi-phase plan in the style of
`Plans/optional_type.md` — but generalised, so that `Optional` is a consequence of
the mechanism rather than a special case in the compiler.
