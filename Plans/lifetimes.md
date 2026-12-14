# Lifetime Dependencies Implementation Plan

## Overview

Add a compile-time check that stops pointers from outliving the memory they point to,
written as `depends_on` clauses on function declarations:

```iris
function min(a: *Int32, b: *Int32) -> (result: *Int32)
    where result depends_on a, b;
```

`result depends_on a, b` means: *what `result` points to lives at least as long as what
`a` or `b` points to*. The caller must keep `*a` and `*b` alive while it uses `result`.

This is phase 3 of `Plans/memory_safety.md`. The `unsafe` block it introduces ships first,
as phase 0 of that roadmap.

### Decisions

| Topic | Decision |
|---|---|
| Syntax | `where <output> depends_on <input>, <input>...`, one clause per output parameter |
| One pointer input | The dependency is implied: no clause needed |
| No pointer inputs | The result may only point to static or unchecked memory (globals, C allocations) |
| Two or more pointer inputs | A clause is **required**. A missing clause is a compile error |
| Result tied to no input | `where result is_independent`: the result points to globals or memory the caller manages (e.g. `malloc`) |
| Violations | **Error**. `unsafe { ... }` blocks turn the check off inside them |
| Structs holding pointers | Tracked per variable inside a function. No struct-level annotations yet |
| Unannotated C functions | **Trusted and silent**. Clang's `[[clang::lifetimebound]]` is imported when present |
| ABI | Unchanged. Annotations are erased before codegen, so C can call Iris and Iris can call C as before |

### Non-goals for version 1

- Invalidation through mutation, e.g. a pointer into a dynamic array that is later resized.
- Heap ownership, use-after-free, double free.
- Aliasing rules (`noalias`, exclusive mutable borrows).
- Lifetime annotations on function pointer and lambda types.
- Struct-level dependency parameters (`struct View depends_on ...`).
- Flow-sensitive (non-lexical) lifetimes. Version 1 is lexical and may report some
  false positives (see "Precision").

---

## Semantics

### Origins

Every value whose type contains a pointer gets an **origin set**: where it may point. An
origin is one of:

| Origin | Created by |
|---|---|
| `Local(x)` | `&x` where `x` is a local variable or a by-value parameter (its storage is in this frame) |
| `Param(p)` | Reading the pointer parameter `p`, or anything reached through it (`&p->f`, `&(*p)[i]`, `p + 1`) |
| `Static` | `&global`, string literals, null |
| `Unchecked` | Results of trusted calls (unannotated C), integer-to-pointer casts, anything inside `unsafe` |

Propagation:

- `&x.field`, `&x[i]`: same origins as `&x`.
- `&p->field`, `&(*p)[i]`, pointer arithmetic, pointer-to-pointer casts: keep the origins of `p`.
- `var v = e;` / `v = e;`: `origins(v) ∪= origins(e)`. This is flow-insensitive per
  variable in version 1.
- Struct, union and array values: the union of the origins of every pointer stored in them
  (struct literals, `s.f = e`, `a[i] = e`).
- Call to an Iris function: an output's origins are the union of the origins of the
  arguments it `depends_on` (after the elision rule).
- Call through a function pointer or lambda: every pointer output depends on **all**
  pointer arguments. This is sound because any real callee's dependencies are a subset.
- Call to a trusted (C) function: outputs are `Unchecked`.
- Capturing lambda: the lambda value has origin `Local(<environment>)`. Lambda_pass
  passes the environment by pointer to the enclosing frame, so returning a capturing lambda
  is a dangling-pointer error.

### Checks (errors)

1. **Return/output escape.** A value written to an output parameter (or `return`ed) may
   only have origins `Static`, `Unchecked`, or `Param(p)` where `p` is in that output's
   dependencies.
   - `Local(x)`: "Returning a pointer to local variable 'x', which is destroyed when the
     function returns."
   - `Param(p)` with `p` not listed: "'result' may point into 'p', but 'p' is not in its
     depends_on list."
2. **Scope escape.** Assigning a value with origin `Local(x)` to a variable declared in a
   scope that outlives `x` (an outer block).
3. **Global escape.** Assigning a value with origin `Local(_)` or `Param(_)` to a global.
4. **Escape through a pointer.** Storing a value with origin `Local(_)` through a
   dereference (`*out = &x`, `out->f = &x`), because it escapes into memory the function
   does not own. Storing `Param(_)` through a pointer is unchecked in version 1 (see
   Future work: `where *out depends_on a`).
5. **Call-site dependency.** For `r = f(&x)` where `r` depends on `x`, `r` picks up
   `Local(x)`. Checks 1–4 then apply to `r` with no extra rules.

Nothing is checked inside `unsafe { ... }`, and every value created there is `Unchecked`.

### Clause well-formedness (validation errors)

- The left-hand side must be an output parameter whose type contains a pointer.
- Every right-hand-side name must be an input parameter whose type contains a pointer.
- At most one clause per output, so `is_independent` and `depends_on` can't both be given
  for the same output. No duplicate names.
- An output that contains a pointer, in a function with two or more pointer-containing
  inputs and no clause for it: error "Ambiguous lifetime: add `where result depends_on
  ...` or `where result is_independent`". The fix-it lists the candidate inputs.

### `is_independent`

```iris
function concatenate(a: *C_char, b: *C_char) -> (result: *mutable C_char)
    where result is_independent;
```

- **Body:** returned values may only have origins `Static` or `Unchecked`. Returning `a`,
  `b` or `&local` is an error.
- **Caller:** the result has origin `Static`, so it may be stored anywhere, independently of
  the arguments' lifetimes.
- It also overrides the implied dependency of a function with exactly one pointer input,
  e.g. a lookup that takes a key pointer and returns a pointer into a global table.
- `is_independent` means "not tied to any input". It does not mean "lives forever": for
  heap memory, freeing it is still the caller's job (ownership is out of scope for
  version 1). Internally the result gets origin `Static`, the same as a global.

### Precision

Version 1 is lexical and flow-insensitive per variable, so some valid code is rejected:

```iris
var p = &outer;
{
    var inner = 1;
    p = &inner;      // error: p outlives inner. This is rejected even if p is never read after the block
}
```

The workaround is to declare `p` in the inner scope or use `unsafe`. A later version can
move to liveness-based (NLL-style) checking without changing the syntax.

---

## Step 1: Grammar (tree-sitter)

**Files:** `Source/Parser/tree-sitter-iris/grammar.js`, generated `src/*`, new
`test/corpus/lifetimes.txt`.

```javascript
Function_declaration: $ => seq("function", $.Function_name, $.Function_input_parameters, "->", $.Function_output_parameters,
    repeat($.Function_precondition), repeat($.Function_postcondition), repeat($.Function_dependency)),
Function_dependency: $ => seq("where", $.Function_dependency_output, choice(
    seq("depends_on", $.Function_dependency_input, repeat(seq(",", $.Function_dependency_input))),
    "is_independent"
)),
Function_dependency_output: $ => $.Identifier,
Function_dependency_input: $ => $.Identifier,

Expression_unsafe_block: $ => seq("unsafe", $.Expression_block),
```

- Add `Function_dependency` to `Expression_function` too.
- Add `Expression_unsafe_block` to the statement and expression choices.
- Corpus tests: a single clause, several inputs, `is_independent`, several clauses (multiple outputs), a
  clause together with pre/postconditions, a declaration ending in `;` and one with a
  body, nested `unsafe` blocks.
- Add highlights for `where`, `depends_on`, `is_independent` and `unsafe`. Repackage and reinstall the VS
  Code extension to see them.

**Validation:** `npm run test_tree_sitter_update`.

## Step 2: Core representation

**Files:** `Source/Core/Core.cppm`, `Core.cpp`, `Hash.cpp`, `Formatter.cpp`;
regenerate `Source/Binary_serializer/Generated.cppm` and
`Source/JSON_serializer/Generated.cppm`.

```cpp
export struct Function_dependency
{
    std::pmr::string output_parameter_name;
    std::pmr::vector<std::pmr::string> input_parameter_names;  // empty when is_independent
    bool is_independent;  // `where result is_independent`
    std::optional<Source_range> source_range;

    friend bool operator==(Function_dependency const&, Function_dependency const&) = default;
};

export enum class Lifetime_checking
{
    Checked,
    Trusted
};

// Function_declaration: append after the existing members
std::pmr::vector<Function_dependency> dependencies;
Lifetime_checking lifetime_checking = Lifetime_checking::Checked;

// Block_expression: append
bool is_unsafe = false;
```

- `unsafe` is a flag on `Block_expression`, **not** a new `Expression` alternative. This
  avoids touching every `std::visit` and the hashed variant index.
- `Hash.cpp`: `dependencies` is part of a function's interface, so importers must rebuild
  when it changes. Include it in the declaration hash. Include `is_unsafe` in the body hash.
- `Formatter.cpp`: print `where ... depends_on ...` after postconditions, and `unsafe {`.
- Do not put comments inside the enum body, or the generated serializers break.

## Step 3: Parser conversion

**Files:** `Source/Parser/Convertor.cpp`, `Convertor.tests.cpp`.

- `Function_dependency` nodes become `Function_declaration::dependencies` (next to the
  preconditions code around `Convertor.cpp:1419`), with source ranges for diagnostics.
- `Expression_unsafe_block` becomes a `Block_expression` with `is_unsafe = true`.
- Tests: round trip (parse, format, parse again) and a serializer round trip.

## Step 4: Clause validation

**Files:** `Source/Compiler/Validation.cpp`, `Validation.tests.cpp`.

In `validate_function`, next to `validate_function_contracts`:

- Implement the well-formedness rules above, including the required clause for two or
  more pointer inputs.
- Add a helper `type_contains_pointer(Type_reference, Declaration_database)`. It walks
  structs, unions, arrays and optionals; type parameters count as "may contain a pointer".
- Skip declarations with `lifetime_checking == Trusted`.

## Step 5: Lifetime analysis pass

**New files:** `Source/Compiler/Lifetime_analysis.cppm`, `Lifetime_analysis.cpp`,
`Lifetime_analysis.tests.cpp`. Register them in `Source/Compiler/CMakeLists.txt`.

```cpp
export std::pmr::vector<Diagnostic> check_function_lifetimes(
    iris::Module const& core_module,
    iris::Function_declaration const& declaration,
    iris::Function_definition const& definition,
    Declaration_database const& declaration_database,
    std::pmr::polymorphic_allocator<> const& temporaries_allocator
);
```

- **Where it runs:** from `process_module` when `options.validate` is true, after
  `validate_module` succeeds for the function. Run it on the source AST, before
  Lambda/Pipeline/Instantiate lowering, so diagnostics point at what the user wrote.
  Codegen never depends on it.
- **Algorithm:** one walk over the statements, keeping a scope stack. Each local
  records its declaring scope depth and its origin set (a small vector of origins). Each
  expression evaluates to an origin set. Assignments and calls apply the rules above.
  The cost is linear in function size. Loops need no fixpoint, because origins only grow
  and the analysis is flow-insensitive.
- Reuse `visit_statements_using_scope_including_lambda_bodies` and the existing scope
  machinery for variable types, rather than building new type lookup.
- **Generics:** check a generic body once, treating `T` as possibly containing a pointer.
  This is conservative and avoids re-checking every instantiation.
- Each function is checked independently, so the pass can run in parallel later and its
  results can be cached by function hash.

## Step 6: C interoperability

**Import** (`Source/Interoperability/C_header_importer.cpp`, `create_function_declaration`):
- Set `lifetime_checking = Trusted` on every imported function.
- **Stretch goal:** if a parameter carries `[[clang::lifetimebound]]`, set `Checked` and add
  it to `dependencies` for the result. libclang exposes this attribute only as
  `CXCursor_UnexposedAttr`, so recognizing it may need `clang_tokenize` on the attribute
  extent. Try this before committing to it.

**Export** (`Source/Interoperability/C_header_exporter.cpp`):
- Emit a guarded macro once per header:
  ```c
  #if defined(__clang__)
  #define IRIS_LIFETIMEBOUND [[clang::lifetimebound]]
  #else
  #define IRIS_LIFETIMEBOUND
  #endif
  ```
- Append `IRIS_LIFETIMEBOUND` to every parameter that appears in the result's dependency
  list, including implied single-input dependencies. Clang's `lifetimebound` applies to the
  return value only, so dependencies of additional output parameters are not exported.
  `is_independent` exports no attribute.
- Add a test in `C_header_exporter.tests.cpp`.

## Step 7: Tooling

- The language server gets the new diagnostics for free if the check runs inside
  `process_module`. Check that the source ranges land on the offending `&x`, `return` or
  assignment.
- Hover on a function shows its `where` clauses, through the formatter.

## Step 8: Roll out on existing code

- Build all Examples and the standard library modules with the check enabled. For each
  error, add the clause, restructure the code, or wrap it in `unsafe` with a comment. Each
  fix is evidence for or against a rule.
- Benchmark the `rts-game` build before and after, using a scratch build directory. The
  target is under 1% of total build time.

---

## Test cases

`Lifetime_analysis.tests.cpp`:

Accepted:
- `min(a, b)` with `where result depends_on a, b`, returning either.
- Getter with one pointer input: `function data(v: *View) -> (r: *Int32) { return v->data; }`.
- Returning `&global`, null, or a pointer from a C call.
- `&p->field` and `&(*p)[i]` returned when `p` is the dependency.
- Calling `min(&x, &y)` and using the result in the same scope as `x` and `y`.
- Anything inside `unsafe { }`.
- `is_independent` returning `&global` or a C allocation, with two pointer inputs.
- Storing the result of an `is_independent` call in a global or an outer-scope variable.

Rejected:
- `return &local;` and `return &by_value_param;`
- `return b;` when only `a` is listed.
- Two pointer inputs, a pointer result and no clause (validation error).
- `var r = min(&x, &y); return r;` (the dependency is carried through the call).
- A struct literal holding `&local` that is returned.
- Inner-scope `&x` assigned to an outer variable.
- `&local` stored to a global, or through `*out`.
- Returning a capturing lambda.
- `is_independent` returning one of its inputs.

Clause validation:
- Unknown name, a non-pointer output, a non-pointer input, a duplicate clause,
  both `is_independent` and `depends_on` for the same output.

---

## Future work

1. `where *out depends_on a`, for storing through pointer parameters (closes check 4's gap).
2. Struct dependency parameters, so `View` values can cross function boundaries with
   precise lifetimes.
3. An `invalidates self` effect on mutating functions (resize, clear), to catch iterator
   invalidation.
4. Liveness-based (NLL-style) checking, to remove the lexical false positives.
5. `depends_on` on function pointer and lambda types.
6. Emitting `captures(none)` / `noalias` LLVM attributes where the analysis proves them.
   This doesn't change the ABI.

## Open questions

1. **Keywords.** Do `where`, `depends_on`, `is_independent` and `unsafe` become reserved everywhere, or only
   contextually (tree-sitter keyword extraction)? Search Examples and the standard library
   for existing identifiers with these names.
