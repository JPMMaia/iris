# Plan: a builtin `C_string` type

## Context

`*C_char` is used for two different things: "a pointer to some characters" and "a null-terminated string". The compiler can't tell them apart. As a result, `create_string_view_from_c_string(value: *C_char)` runs an unbounded `strlen` (`Source/Compiler/Expressions.cpp:5394`) and is still **accepted in checked modules** (`Validation.tests.cpp:12344` expects no diagnostic). Any checked module can pass it `&buffer[0]` of a full buffer, or `view.data` of a `String_view` (which is not terminated), and read past the end.

The RTS game shows the scale: 4,554 `*C_char` uses, about 19,600 `"..."c` literals and only 19 `String_view` mentions. Its bounds-safety migration (`ca7fe06`) added about 200 `create_string_view_from_c_string` calls, and each one relies on a terminator nobody checked. Most `*C_char` values there come from literals (1,868 `return "..."c;`). The values that can't be proven are buffers returned as strings (~42 sites) and strings returned by your own C wrappers (`usd_scene.h` alone has 172 `char const*`).

**Outcome:** a builtin `C_string` type. It is a **non-null**, read-only pointer to a null-terminated string, with the same layout and ABI as `char const*`. Literals and reflection produce it, it converts implicitly to `*C_char` so every C call keeps working, and getting one from a raw `*C_char` is an unchecked operation. `Optional::<C_string>` covers the nullable case and is the bare pointer.

**Scope:** the iris repo only (compiler, standard library, examples, docs). Migrating the RTS game is a separate plan.

Use TDD as in `Plans/bounds_safety_followups.md`: write the test first, see it fail, implement, see it pass. Validation tests go in `Source/Compiler/Validation.tests.cpp` and codegen tests in `Source/Compiler/Compiler.tests.cpp`. Do not reference this plan in source comments. Step 0 is to copy this plan to `Plans/c_string.md`.

---

## 1. The type in Core

- `Source/Core/Core.cppm`: add `Fundamental_type::C_string`. Append it at the end of the enum so the ordinals stored in existing `.irisb` files stay valid (check with the Binary_serializer). The JSON and binary serializers are generated from this enum by `Tools/code_generator`, so rebuild and check `Source/JSON_serializer/Generated.cppm`.
- `Source/Core/Types.cpp/.cppm`:
  - rename the current `create_c_string_type_reference(bool is_mutable)` (which builds `*C_char`) to `create_c_char_pointer_type_reference(bool is_mutable)`
  - add `create_c_string_type_reference()` and `is_c_string_type_reference()`, returning or checking `Fundamental_type::C_string`
  - change `is_c_string()` (Types.cpp:896) to recognize `Fundamental_type::C_string`. Keep the `*C_char` form too, only for constant expressions (see §6).
  - `is_optional_represented_as_pointer` (Types.cpp:74): also true when the value type is `C_string`
  - type name formatting (Types.cpp ~1260): "C_string"
- Everything that switches over `Fundamental_type` needs a `C_string` case. Find them with `git grep -n 'Fundamental_type::String_view'`. They are in `Core/Formatter.cpp`, `Compiler/Types.cpp` (LLVM type: `ptr`), `Compiler/Debug_info_formatter.cpp` (debug type `char const*`), `Compiler/Clang_code_generation.cpp` (clang `const char*`), `Compiler/Passes/Compile_time_pass.cpp`, `Interoperability/C_header_exporter.cpp` and `C_header_importer.cpp`.
- `Source/Parser/Type_name_parser.cpp`: map `"C_string"`. `Source/Language_server/Completion.cpp` and `Tools/vscode/.../completion.test.ts`: add `C_string`.

**Decide at each call site of the old helper** (about 12, `git grep create_c_string_type_reference`):

| Site | New type |
|---|---|
| `Parser/Convertor.cpp:2778` (`"..."c` literal) | `C_string` |
| `Analysis.cpp:4122`, `Compile_time_pass.cpp:1393/1570/1671` (`member_name`, `type_name`, `enum_name`) | `C_string` |
| `Test_framework.cpp:268` (check message parameter) | `C_string` |
| `Validation.cpp:4102` (`create_string_view_from_c_string` parameter) | `C_string`, see §4 |
| `Analysis.cpp:2709` (`String_view.data`), `Expressions.cpp:4416`, `Validation.cpp:4116` (`create_string_view_from_pointer`) | stays `*C_char` (`create_c_char_pointer_type_reference`) |
| `C_header_importer.tests.cpp:1387` | stays `*mutable C_char` |

## 2. Conversion and non-null rules (`Source/Compiler/Validation.cpp`)

In `can_assign_type` and `are_compatible_types` (around lines 148-300):
- `C_string` → `*C_char`: allowed. `C_string` → `*mutable C_char`: rejected.
- `*C_char` → `C_string`: rejected. Message: `A *C_char is not known to be null-terminated. Use a "..."c literal, create_c_string_from_array(), or create_c_string_from_pointer() in an unsafe block.`
- `null` → `C_string`: rejected (`C_string cannot be null. Use Optional::<C_string>.`). `null` → `Optional::<C_string>`: allowed, and `C_string` → `Optional::<C_string>`: allowed. These come for free from the Optional-pointer rules once `is_optional_represented_as_pointer` is extended; check the `is_pointer(...) && is_null_pointer_type(...)` branches at 148-163.
- Slices and arrays: `Array_slice::<C_string>` / `Constant_array::<C_string, N>` → `Array_slice::<*C_char>` is allowed **only when the destination is immutable**. The slice branch (around line 304) currently recurses on element types without checking that, so a mutable `*C_char` slice could write an unterminated pointer into C_string storage. Add the check there.
- Pointers keep exact element types: `*C_string` does not convert to `**C_char`. This matches what pointers do today; add a test to confirm.
- `==` / `!=` on `C_string` are errors (they would compare addresses). The message points to `iris.string.equals` after `create_string_view_from_c_string`, or to `strcmp`. Indexing a `C_string` is an error too: convert it to a `String_view` first.
- `zero_initialized` and `uninitialized` on a type that contains a non-Optional `C_string` (directly or through struct, array or union members) produce null. Report this through `create_memory_safety_diagnostic`, so it is an error in checked modules, a warning in warn modules, and allowed in `unsafe`. Add the predicate next to `contains_view_or_embedded_pointer`.
- Struct members of type `C_string` need a non-null default. `{}` without one is already an error, because members need defaults.

## 3. Builtins (registered next to `create_string_view_from_c_string`: `Core/Core.cpp:715`, `Validation.cpp` ~4096, `Analysis.cpp` ~3211, `Expressions.cpp` ~5394)

| Builtin | Meaning | Checked module |
|---|---|---|
| `create_c_string_from_array(characters)` | Takes a `Constant_array::<C_char, N>` or `Array_slice::<C_char>` (including mutable ones), checks that there is a `0` before `length`, and returns a pointer to the first character. If there is no `0`, it aborts with `C string has no null terminator in '<module>.<function>'!`. Like the other bounds checks, the check is removed with `--no-bounds-checks`. | yes |
| `create_c_string_from_pointer(value: *C_char) -> Optional::<C_string>` | null gives an empty optional. Otherwise it trusts the terminator. It costs nothing (it is a bit-cast). | no: memory-safety diagnostic (`'create_c_string_from_pointer' trusts that the characters are null-terminated. ...`) |
| `create_string_view_from_c_string(value: C_string)` | as today | yes |
| `create_string_view_from_c_string(value: *C_char)` | still accepted, for migration | no: new diagnostic `'create_string_view_from_c_string' of a *C_char trusts that it is null-terminated. Pass a C_string, or do it in an unsafe block.` |

Codegen for `create_c_string_from_array`: reuse `create_string_length_instructions` with the array or slice length as the limit (as `create_string_view_from_array` does at Expressions.cpp:5404), then compare the result with the length and abort if they are equal. Reuse the same abort helper as the existing out-of-bounds checks (Expressions.cpp ~2203).

## 4. Spatial-safety diagnostics (`validate_spatial_safety`, Validation.cpp ~2727)

- Add the two diagnostics from §3 in the builtin-call branch, next to the `create_array_slice_from_pointer` check (~2804). To report the `create_string_view_from_c_string` case only for `*C_char` arguments, look up the argument type through `get_expression_type_from_type_info`.
- Update the spatial-safety test input and expected diagnostics in `Validation.tests.cpp` (~12329): `var i = create_string_view_from_c_string(characters)` with `characters: *C_char` now gets a diagnostic. Add a `C_string` parameter case that gets none.

## 5. Code generation

- A `C_string` value is an LLVM `ptr`, and `Optional::<C_string>` is the same `ptr`. Converting to `*C_char` or `Optional::<C_string>` is a no-op. Find the place where implicit conversions are lowered (where `String_view` → `Array_slice` is treated as a no-op, `Expressions.cpp` ~4812 / `Validation.cpp` ~4447) and add these there.
- Constant expressions (`Expressions.cpp:6550`, `Core/Formatter.cpp:1157`): `is_c_string` now matches `C_string`, so literals keep producing `create_c_string_constant`. The formatter keeps printing `"..."c`.
- `create_string_view_from_c_string(C_string)` needs no null check, because the type is non-null.
- Compile-time evaluation (`Compile_time_pass.cpp:976-983`): treat `C_string` constants like the current `*C_char` constants.

## 6. C interop

- `share/iris/include/iris_builtin.h`: add
  ```c
  // A null-terminated string that is never null.
  typedef char const* C_string;
  // A null-terminated string, or null.
  typedef char const* Optional_C_string;
  ```
- **Exporter** (`C_header_exporter.cpp` ~435): `C_string` → `C_string`, and `Optional::<C_string>` → `Optional_C_string`. Find where `Optional::<*T>` is exported today and special-case it there.
- **Importer** (`C_header_importer.cpp`, the `CXType_Typedef` branch ~632): a typedef named `C_string` whose canonical type is `char const*` → `Fundamental_type::C_string`. `Optional_C_string` → `Optional::<C_string>`. Do not also import these typedefs as aliases. Plain `char const*` stays `*C_char`, because the C spelling doesn't say whether it is a string.
- **String-literal macros** (such as `PRIi64`) currently import as `*C_char` constants. They should import as `C_string` (literals are terminated). Find the macro constant import path and its test.
- Your own headers (for example the RTS USD wrapper) can then `#include "iris_builtin.h"` and write `C_string maia_editor_usd_get_scene_prim_name(...)`. This is how the RTS migration avoids needing `unsafe` around every getter.

## 7. Standard library, examples, docs

- `share/iris/libraries/Iris_standard_library/string.iris`: `to_c_string` returns `C_string`. Build it from `buffer.data` in an `unsafe` block, with a comment that `copy_into` wrote a `0` inside the buffer (the precondition guarantees a non-empty buffer), so no rescan is needed.
- `json.iris`: `Write_stream.write: function<(value: C_string) -> ()>`, `get_format_specifier -> C_string`, and `write_format_specifier(buffer, specifier: C_string)`. In `write_decimal`, `stream.write(&buffer[0])` becomes `stream.write(create_c_string_from_array(buffer))`. Check `create_format_specifier`, which returns `buffer.data`.
- Examples: `Reflection_json` (`append_to_buffer`, `render`, `equals`), `Decimal_arithmetic` (`opaque_int32(text: *C_char)` → `C_string`), `String_views`, and `Examples/txt/*` (`if_expressions`, `ternary_condition_pointer_mutability`, `compare_global_array_element`). Literal-only signatures change to `C_string`. Buffer-returning functions use `create_c_string_from_array`. Tests that are specifically about `*C_char` mutability or ternaries keep `*C_char`. Also update the tree-sitter corpus `if_expressions.txt` if the example changes.
- `Source/Compiler/Test_framework.cpp` (~200-219): `g_test_names` and `get_test_source_file` can become `C_string`. Check what the C++ harness expects from the ABI; the bytes are the same.
- Docs:
  - `Documentation/language/variables-and-types.md`: `C_string` in the types table, and `"..."c` is a `C_string`
  - `Documentation/memory/pointers.md`: replace the `*C_char` "C strings" row
  - `Documentation/memory/string-views.md`: creation table and `to_c_string`
  - `Documentation/memory/memory-safety.md`: the new rows (`create_string_view_from_c_string` of `*C_char`, `create_c_string_from_pointer`, `zero_initialized` with a `C_string`)
  - `Documentation/interop/importing-c.md` and `exporting-as-c-header.md`: the `C_string` / `Optional_C_string` typedefs
  - `Documentation/compile-time/constants-and-reflection.md`: reflection returns `C_string`
  - `Documentation/getting-started/first-project.md`

## Tests (written first in each step)

- **Validation:**
  - every conversion rule in §2, both accepted and rejected, including the mutable-slice case and `*C_string` → `**C_char`
  - `null` → `C_string` is rejected; `Optional::<C_string>` accepts `null` and `C_string`
  - `==` and indexing on `C_string` are rejected
  - `zero_initialized` of a struct with a `C_string` gets the diagnostic in checked, warn and unchecked modules and in `unsafe`
  - the builtins' argument and diagnostic rules
- **Codegen / run time:**
  - a literal passed to `puts`
  - `create_c_string_from_array` on a terminated buffer; an unterminated buffer aborts; `--no-bounds-checks` removes the check
  - `create_c_string_from_pointer(null)` is empty
  - `Optional::<C_string>` has the size of a pointer
  - reflection names have type `C_string`
- **Interop:**
  - exporting a function with `C_string` / `Optional::<C_string>` parameters gives the typedefs
  - importing a header that uses them round-trips
  - a string macro imports as `C_string`
  - plain `char const*` stays `*C_char`
- Core hash/formatter tests for the new fundamental type (`Source/Core/Hash.tests.cpp`).

## Verification

1. Build, then run the full test suite: Core, Compiler (`Validation.tests.cpp`, `Compiler.tests.cpp`, `Builder.tests.cpp`), Interoperability, Language_server, and the VS Code extension completion test.
2. Build and run the examples that change (`Reflection_json`, `String_views`, `Decimal_arithmetic`, `Test_framework`, `Export_and_import_c_header`) and check their output.
3. Spot-check with `iris check` on a small module with `memory_safety: "warn"`: one that calls `create_string_view_from_c_string(&buffer[0])` should warn, and the `C_string` version should not.
