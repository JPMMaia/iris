# Memory Safety Roadmap

## Goal

Code in `checked` modules can't corrupt memory, or does so only through a runtime check that aborts
with a clear message. All of this stays **C compatible**: no ABI changes, C can call Iris and Iris
can call C, and every annotation is erased before codegen.

This document orders the work. Each phase gets its own detailed plan in `Plans/` when it starts
(the lifetime phase already has one: `Plans/lifetimes.md`).

---

## Where Iris stands today

| Bug class | Share of real-world memory bugs | Iris today |
|---|---|---|
| Out of bounds | Large | **Mostly covered.** Runtime checks are on by default (`--no-bounds-checks` disables them) for slices, constant arrays, `Fixed_capacity_array`, SoA arrays/views and SIMD lanes (`Expressions.cpp`, `create_bounds_check_instructions`). **Not covered:** indexing a raw pointer (`pointer[i]`) and `offset_pointer` |
| Heap use-after-free / double free | Large, often the largest in C++ | Not covered |
| Invalidation (pointer into storage that moved) | Medium | Covered since phase 5 for functions with an `is_invalidated` clause, except through function pointers, C functions and pointers stored behind another pointer |
| Null dereference | Medium | Covered since phase 4: `*T` is never null in a checked module, and C pointers are imported as `Optional::<*T>`. Function pointers are still nullable |
| Uninitialized reads | Small to medium | Covered since phase 5 for everything that holds an address or a length. Variable declarations need an initializer. `uninitialized` instantiation and `create_stack_array_uninitialized` are allowed for other types |
| Dangling stack pointers | Small | Covered since phase 3, except what C functions and function pointers store |
| Type confusion (union reads, casts) | Small | Not covered |
| Data races | Varies | Out of scope for this roadmap |

### What rts-game would hit

Measured with regex searches over rts-game (1,127 `.iris` files, ~389k lines), so the counts are
approximate:

| Pattern | Hits | Effect |
|---|---|---|
| Passing `&x` to a function | ~44k lines | **None.** The lifetime check only rejects pointers that escape (returned, stored in an outer variable or a global) |
| Indexing a raw pointer | ~2,300 sites in ~400 files | The main cost. About half index `*C_char` strings. Most of the rest index typed buffers passed alongside a separate count (`instances: *mutable shader_data.Instance`) |
| `= null` | ~4,500 lines in 658 files | Must change if pointers become non-null by default |
| `allocate` / `malloc` / `free` | ~500 lines in 115 files | Heap phase |
| `offset_pointer` | 56 lines in 29 files | Genuinely unsafe; stays in `unchecked` modules or `unsafe` blocks |
| `uninitialized` | 6 lines | Same |

The allocator already returns slices (`create_array` returns `Array_slice::<mutable T>`). The raw
pointers come from function parameters and C strings, not from allocation.

---

## Principles

1. **Safe replacements before restrictions.** A rule only becomes an error after the safe way to
   write the same code exists, and the Examples, the standard library and rts-game have been
   migrated to it. Migration is done by hand or by AI agents; there is no dedicated rewrite tool.
   The amount of `unsafe` a project needs mostly reflects which safe types it lacks.
2. **Safety levels per module, not scattered `unsafe` blocks.** Low-level modules (allocators, GPU
   uploads, C bindings) can be `unchecked` as a whole and export safe signatures. Game logic is
   `checked`. `unsafe { }` blocks are for the occasional exception inside a checked module.
3. **Runtime checks over bans.** A bounds-checked slice index or a generation-checked handle is
   safe without `unsafe`. Prefer moving a pattern onto a checked type over forbidding it.
4. **Every runtime check can be switched off** by a compiler flag, as bounds checks are today.
   Turning a check off trades its guarantee for speed, and that's the user's call per build.
5. **Function signatures carry the contracts.** Every compile-time check is local to one function
   and checks calls against callee signatures. Compilation cost stays linear, and checks can be
   parallelized and cached per function. Measure build time on rts-game at every phase.
6. **C is trusted by default, and checked when annotated.** Each Iris annotation maps to an
   existing Clang attribute, so the C header importer can read them and the exporter can emit them:

   | Iris | Clang attribute | Phase |
   |---|---|---|
   | Bounds-checked indexing of a struct pointer member | `__counted_by(n)` / `__sized_by(n)` on the member | 2 |
   | Non-null `*T` / `Optional::<*T>` | `_Nonnull` / `_Nullable` | 4 |
   | `where result depends_on a` | `[[clang::lifetimebound]]` | 3 |
   | Parameter captured beyond the call | `[[clang::lifetime_capture_by(X)]]` / `[[clang::noescape]]` | 3 |

---

## Phase 0: Safety levels and `unsafe` blocks

The foundation every later phase uses.

**Safety levels.** Each module has one of three:

| Level | Meaning |
|---|---|
| `checked` | Safety rules are errors |
| `warn` | Safety rules are warnings (useful while a module is being migrated) |
| `unchecked` | Safety rules are off. Signatures are still checked by callers (e.g. `depends_on`) |

- **Default per artifact** in `iris_artifact.json`, e.g. `"memory_safety": "checked"`.
- **Override per module** in source, before the `module` declaration, using the existing
  attribute syntax. Writing it in the file makes the exception visible to anyone reading the
  module:
  ```iris
  @memory_safety("unchecked")
  module maia.runtime.allocators.allocator;
  ```
- **The default is `checked`** (decided) for artifacts that don't set a level. Since each rule
  only lands once its safe replacement exists (principle 1), there is no separate rollout default:
  a project still migrating sets `"memory_safety": "warn"` in its `iris_artifact.json` until it's
  done.

**`unsafe { ... }` blocks.** Shipped here (`Block_expression::is_unsafe`). Inside one, the module behaves as `unchecked`.

- **Implementation:**
  - `Module::memory_safety` holds the attribute's raw text, and validation rejects invalid values.
  - `Block_expression::is_unsafe` marks an `unsafe` block, and `Scope::is_unsafe` carries it into
    nested blocks and lambdas.
  - The builder and the language server record each module's artifact default in
    `Declaration_database::default_memory_safety_levels` (`fill_default_memory_safety_levels`).
  - Rules call `get_effective_memory_safety_level` and report violations through
    `create_memory_safety_diagnostic`. It returns an error, a warning, or nothing, by level
    (`Source/Compiler/Validation.cppm`).
- Later, consider an `@unsafe` attribute on functions whose *callers* take on an obligation (e.g.
  `create_array_slice_from_pointer`). Calling one from a checked module would then require
  `unsafe`. Not needed for phase 0.

**Effort:** small.

## Phase 1: Runtime check switches (done)

Group the runtime checks so each can be disabled independently, and add the switches before the
checks they control exist:

| Switch | Controls | Exists today |
|---|---|---|
| `--no-bounds-checks` | Slice, array, SoA, SIMD and string-view indexing | Yes |
| `--no-decimal-overflow-checks` | Decimal arithmetic overflow | Yes |
| `--function-contracts disabled` | Preconditions and postconditions | Yes |
| `--no-optional-checks` | Forced unwrap (`.value`) of an empty `Optional` | Yes |
| `--no-handle-checks` | Generation check on pool handle access (phase 6) | Switch only |
| `--no-runtime-checks` | All of the above | Yes |

- Each switch feeds the codegen cache key and `build_state.json` (`Builder.cpp`), so toggling
  one rebuilds bitcode but not `.irisb` modules.
- The `.value` check on an empty `Optional` existed before this phase but was tied to
  `--function-contracts`. It now has its own switch (`Compilation_options::enable_optional_checks`).
  Phase 4 reuses it for unwrapping nullable pointers.
- `enable_handle_checks` has no consumer yet. Phase 6 adds it to `Expression_parameters`.
- `--no-runtime-checks` wins over the individual switches and over `iris_presets.json`.
- Compile-time rules (`checked` modules) are not affected by these switches. They cost nothing at
  runtime.

**Effort:** small.

## Phase 2: Spatial safety (bounds) - Done

The biggest bug class, and most of the machinery already exists. **Replacements first**, then
restrictions:

1. **A string view type**, `String_view {data: *C_char, length: Uint64}` (the type of `"abc"`
   literals, a dedicated compiler type), bounds-checked like a slice, with
   helpers for the common C-string operations (scan, compare, find, copy into a buffer) and
   cheap conversion from `*C_char` (via `strlen`) and from `Constant_array::<C_char, N>`. This
   covers about half of rts-game's pointer-indexing sites.
2. **Slice parameters** wherever a function takes a pointer and a separate count. Callers already
   have slices from `create_array`.
3. **Counted C struct members.** Upstream Clang (checked with 22.1.6) only accepts `counted_by` /
   `sized_by` on struct members, not on function parameters: that form exists only in Apple's
   `-fbounds-safety` fork, where `__counted_by` expands to nothing otherwise. Also, Iris passes an
   `Array_slice` as one struct by value, not as two C arguments. So the importer reads
   `counted_by` on struct pointer members, and indexing such a member is allowed in checked
   modules with a bounds check against its count member. Unannotated C keeps raw `*T`
   parameters, which callers pass from slices with `.data` (allowed: passing a pointer doesn't
   index it).
4. **Exporter:** annotate the `data` member of exported slice and string view structs with an
   opt-in `IRIS_COUNTED_BY(length)` macro. Opt-in because the count comes after the pointer,
   which Clang only accepts with `-fexperimental-late-parse-attributes`.

The detailed plan is `Plans/spatial_safety.md`.

Then the rules, in `checked` modules:

- `pointer[i]` and `offset_pointer` are errors.
- `create_array_slice_from_pointer` and `create_soa_array_view_from_pointer` are errors. These are
  the places where a length is trusted, and belong in `unchecked` modules like the allocators.
- Audit what's left: pointer casts between element types, `memcpy`-like builtins with lengths,
  views or slices made from ranges (check both ends).

**Payoff:** high. **Effort:** medium, mostly migrating the ~2,300 rts-game sites.

## Phase 3: Stack lifetimes - Done

**Done in the compiler, the standard library, the Examples and rts-game.**

`Plans/lifetimes.md`: `where result depends_on a, b`, `where result is_independent`, and the
`Lifetime_analysis` pass.

This moves earlier than before: it barely touches existing code, because passing `&x` down to a
function, by far the most common use, is always allowed. Its value for stack bugs alone is modest,
but its **origin tracking** is the foundation for phases 5 and 6. Without it there is no way to say
"this pointer came from that pool" or "this pointer into an array must not survive a resize".

**Payoff:** medium (high counting what it enables). **Effort:** medium-large.

## Phase 4: Non-null pointers - Done

**Done in the compiler, the standard library and the Examples.** See `Plans/non_null_pointers.md` for
what was built. rts-game is not migrated yet. Function pointers stay nullable.

- `*T` and `*mutable T` mean **never null**. Nullable pointers use the existing
  `Optional::<*T>`, and must be unwrapped (with `if` or `switch`) before they are dereferenced.
  A forced unwrap is a runtime check, controlled by `--no-optional-checks`.
- **ABI:** `Optional::<*T>` must be represented as a plain pointer with null as "none", so it stays
  C compatible. Check how it's laid out today (the importer's `--optional-pointers` mode suggests
  it already is). It may need a special case.
- `null` only converts to `Optional::<*T>`.
- **Struct defaults:** `bytes: *Byte = null` becomes `bytes: Optional::<*Byte> = null`. This is
  the main migration cost (~4,500 lines in rts-game).
- **C interop: imported C pointers are `Optional::<*T>` by default** (decided). This is sound: C
  gives no guarantee, so Iris code must check before dereferencing. The importer already does this
  for struct members with `--optional-pointers`, with per-member `raw_pointer_members=` overrides.
  Make it the default (retire the flag), extend it to function parameters and results, and import
  `_Nonnull` pointers as plain `*T`. Passing a non-null `*T` where C expects `Optional::<*T>` is an
  implicit conversion, so calls into C stay cheap to write. Exported non-null pointers get
  `_Nonnull`, and exported `Optional::<*T>` gets `_Nullable`.

**Payoff:** medium-high. **Effort:** medium (mostly migration).

## Phase 5: Explicit uninitialized memory, and invalidation - Done

**Done in the compiler and the Examples.** rts-game has no `is_invalidated` clauses yet.

**Uninitialized memory.** The default was already safe. In `checked` modules:
- `uninitialized` instantiation and `create_stack_array_uninitialized` are errors when the type
  contains an address, or a length that bounds checks trust. Reading garbage integers is a logic bug;
  reading garbage pointers is memory corruption. Other types stay allowed.
- `explicit` instantiation requires every member, even those with a default.

**Invalidation.** A pointer into storage that a mutation moves or frees, such as a dynamic array that
is resized or cleared:

```iris
function push(array: *mutable Dynamic_array, value: Int32) -> ()
    where array is_invalidated;

function reset(allocator: *mutable Linear_allocator) -> ()
    where *allocator is_invalidated;
```

- `where x is_invalidated`: after the call, any value borrowed from `x` is dead, and using it is an
  error. `x` itself stays valid.
- `where *x is_invalidated`: only memory obtained through `depends_on *x` is dead, so an `Allocator`
  made from an arena survives a reset of the arena.
- Builds on phase 3's origin tracking. Each origin also says how many loads and calls are between the
  variable and the value, which tells `&array` from `get(&array, i)`, and which member it came from.
- Functions that call something with the clause are checked a second time, as a graph of blocks that
  follows the order of the statements. So a pointer that is fetched again after `push` is valid.
- A function that passes its own input to an invalidating function needs the clause. The function that
  replaces or frees the memory itself is trusted to declare it (decided).
- Still open: clauses on function pointer and lambda types and on C functions, and pointers stored
  behind another pointer. Scope escapes are still lexical (see Precision in the lifetimes plan).

**Payoff:** low (uninitialized) + medium (invalidation). **Effort:** small + medium.

## Phase 6: Heap temporal safety (use-after-free)

The largest remaining class, and the one real design fork:

**Option A: generational handles (recommended first).**
- Standard library pools hand out handles `{index: Uint32, generation: Uint32}`. Each access checks
  the generation and aborts on a stale handle. `--no-handle-checks` disables the check.
- Fits game code like rts-game well, works across C (handles are plain integers), and needs almost
  no new language machinery.
- Phases 3 and 5 complete it: a pointer obtained from `get(pool, handle)` `depends_on pool`, and
  `destroy(pool, handle)` has `where pool is_invalidated`, so the pointer can't survive a deletion.
- Raw `allocate`/`deallocate` stays available in `unchecked` modules (the allocators themselves).

**Option B: ownership.**
- An owning pointer type that is moved, not copied, and is freed automatically (or at a
  `defer`). Borrows from it are tracked by phase 3.
- Rust-like and the most thorough, but intrusive: move semantics touch assignment, function
  parameters, struct members and generics.

**Decision deferred.** Revisit with the user before phase 6 starts. The current recommendation is
option A first, then B depending on how much `checked` code still needs raw allocation.

**Payoff:** high. **Effort:** option A medium, option B large.

## Parallel track: sanitizer builds

Independent of every phase, and cheap because Iris already goes through LLVM:

- `--sanitize=address` (later `undefined`): add the LLVM sanitizer passes to the pipeline, compile
  with the right function attributes, and link the runtime.
- Use it in the test runner to catch what the compile-time checks miss, especially in `unchecked`
  modules and at C boundaries.

**Payoff:** medium (tests only). **Effort:** small to medium (mostly linker and runtime plumbing,
per platform).

---

## Order and dependencies

| Order | Phase | Depends on | Payoff | Effort |
|---|---|---|---|---|
| 1 | 0. Safety levels and `unsafe` blocks | — | Enables everything | Small |
| 2 | 1. Runtime check switches | — | Control over cost | Small |
| 3 | 2. Spatial safety (string view, slices, then rules) | 0 | High | Medium |
| 4 | 3. Stack lifetimes (done) | 0 | Medium (foundation) | Medium-large |
| 5 | 4. Non-null pointers (done, except migrating rts-game) | 0, 1 | Medium-high | Medium |
| 6 | 5. Uninitialized + invalidation (done) | 0, 3 | Low + medium | Small + medium |
| 7 | 6A. Generational handles | 1, 3, 5 | High | Medium |
| — | Sanitizer builds | — | Medium (testing) | Small–medium |
| later | 6B. Ownership | 3, 5 | High | Large |

---

## Open decisions

1. **Phase 6 (deferred until that phase starts).** Generational handles, ownership, or both.
