---
sidebar_position: 6
---

# Memory Safety

Each module has a **memory safety level**. It decides what happens when code does something the compiler cannot check.

| Level | Unchecked operations |
|---|---|
| `checked` (default) | are errors |
| `warn` | are warnings |
| `unchecked` | are allowed |

Set the level for every module of an artifact in `iris_artifact.json`:

```json
{
    "name": "my_game",
    "memory_safety": "warn"
}
```

A module can override it:

```iris
@memory_safety("unchecked")
module my_game.platform;
```

## Unsafe Blocks

An `unsafe` block allows unchecked operations inside a `checked` or `warn` module. Keep it small, and say in a comment why the code is correct:

```iris
unsafe
{
    // The driver maps the buffer at this address, and it holds element_count values.
    var values = reinterpret_as::<*mutable Uint32>(host_address);
    values[index] = 0u32;
}
```

## Bounds (Spatial Safety)

Indexing an `Array_slice`, `String_view`, `Constant_array`, `Fixed_capacity_array` or SoA view is checked against its length at run time, and so are `view(start, end)` ranges on slices, string views, SoA views and arrays. For a `Fixed_capacity_array` the length is the number of elements pushed, not the capacity. Out-of-bounds accesses abort with a message such as `Out-of-bounds array slice access in 'my_module.my_function'!` or `Out-of-bounds view in 'my_module.my_function'!`. `create_c_string_from_array` is checked the same way: it aborts with `C string has no null terminator in 'my_module.my_function'!`. So is `create_c_string_from_suffix`, with `Out-of-bounds C string suffix in 'my_module.my_function'!`. Build with `--no-bounds-checks` to remove the checks.

A checked module rejects the operations that skip those checks:

| Operation | Use instead |
|---|---|
| `pointer[index]` | index an `Array_slice` or `String_view` |
| `offset_pointer(pointer, offset)` | `slice.view(start, end)` or `array.view(start, end)` |
| `create_array_slice_from_pointer`, `create_string_view_from_pointer`, `create_soa_array_view_from_pointer` | assign an array to a slice, `view()`, `create_string_view_from_c_string`; or create the view in an unchecked module and pass it to checked code |
| `create_string_view_from_c_string` of a `*C_char` | pass a `C_string`: a `"..."c` literal, or `create_c_string_from_array(buffer)` |
| `create_c_string_from_pointer(pointer)` | `create_c_string_from_array(buffer)`, which checks that there is a terminator; or declare the C function to return a `C_string` (see [Importing C](../interop/importing-c.md#c-strings)) |
| `{ data: ..., length: ... }` for a slice or view (`{}` is fine) | as above; for part of an array, `{ data: &array[first], length: count }` becomes `array.view(first, first + count)` |
| `reinterpret_as` from a non-pointer value (such as an integer) to a pointer | keep the pointer you were given |
| `reinterpret_as` to or from a slice, a view, or a struct or array that contains a pointer | create the slice with `view()` or from an array |
| `create_array_slice_from_pointer(reinterpret_as::<*U>(slice.data), ...)` to see a slice as another element type | [`reinterpret_slice::<U>(slice)`](array-slices.md#reinterpreting-a-slice), which computes the length and checks the element types |

Taking an address (`&value`), passing pointers to C functions, and reading `slice.data` are allowed: they do not index anything. So are `reinterpret_as` from one pointer type to another (including function pointers) and from a pointer to an integer: they change how memory is read, which is type safety rather than bounds, and indexing the result is checked by its own rule.

`reinterpret_slice` is allowed too, with no run-time check: both element types must be plain data, and the target element must evenly divide the source element in size and need no more alignment, so the new length is exact and every element is aligned.

C functions such as `memcpy` stay callable, but nothing checks the length you pass them. Between slices, prefer `iris.slice.copy(destination, source)`, which checks it.

### Counted C Struct Members

A pointer member of an imported C struct that is annotated with `counted_by` can be indexed in a checked module. The index is checked against the count member of the same struct:

```c
struct Buffer
{
    size_t count;
    int* values __attribute__((counted_by(count)));
};
```

```iris
var value = buffer.values[index];    // checked against buffer.count
var other = pointer->values[index];  // checked against pointer->count
```

`sized_by` is accepted for byte-sized elements. Clang accepts these attributes on struct members only.

### Exported Headers

Slices and string views in exported C headers mark their `data` member with `IRIS_COUNTED_BY(size)`. It expands to nothing unless you define `IRIS_ENABLE_COUNTED_BY` and compile with clang's `-fexperimental-late-parse-attributes` (the count member comes after the pointer). Then clang's `-fsanitize=array-bounds` and `__builtin_dynamic_object_size` know each slice's length.

## Null Pointers

A `*T`, a `*mutable T` and a `C_string` are never null. A pointer that may be null is an [`Optional::<*T>`](../language/optional-type.md), which is the same bytes. A checked module rejects the operations that would break that:

| Operation | Use instead |
|---|---|
| `null` where a `*T` is expected: a variable, argument, return value, struct member or default | `Optional::<*T>` |
| `pointer == null` and `pointer != null` of a `*T`, whose result is always the same | remove it, or make the pointer an `Optional::<*T>` |
| `zero_initialized` or `uninitialized` of a type that contains a `*T` or a `C_string` | give it a value, or make it an `Optional` |
| `{}` of a `*T`, or of an array of them, and `[]` for an array of them | give every element a value, or use `Optional::<*T>` elements |
| instantiating a struct of an unchecked module without giving a value to a `*T` member that defaults to `null` | give the member a value |

A struct member needs a default value, and `null` isn't one for a `*T`. Declare the member as an `Optional::<*T>` when there is nothing else to point it at.

Converting an `Optional::<*T>` to a `*T` without reading `.value` is a type error at every level. Function pointers may be null: check them before calling them.
