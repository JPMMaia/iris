---
sidebar_position: 1
---

# Pointers

Iris uses explicit pointers with C-like semantics. Pointer types are not hidden behind references — you always know when you are operating through a pointer.

## Pointer Types

| Type | Meaning |
|---|---|
| `*T` | Immutable pointer to `T` |
| `*mutable T` | Mutable pointer to `T` (allows writing through the pointer) |
| `*C_char` | Pointer to characters, which are not known to be null-terminated |
| `C_string` | A null-terminated C string that is never null, such as `"text"c`. It converts to `*C_char`. See [String Literals](../language/variables-and-types.md#string-literals) |

`*owned T` is a `*mutable T` that owns the memory it points to. It is moved instead of copied: see [Ownership](memory-safety.md#ownership).

## Address-Of (`&`)

Take the address of a variable, array element, or struct field with `&`:

```iris
var a = 1;
var pointer_a = &a;            // type: *Int32

var integers: *Int32 = ...;
var p0 = &integers[1];         // address of second element

var instance: My_struct = {};
var p1 = &instance.v1;         // address of struct field
```

A pointer cannot outlive the variable it points to: returning `&a` for a local `a` is an error. See
[Lifetimes](memory-safety.md#lifetimes).

## Dereference (`*`)

Read the value a pointer points to:

```iris
var dereferenced_a = *pointer_a;
```

## Member Access Through Pointer (`->`)

Access a struct field through a pointer using `->`:

```iris
export function get_v0(instance: *My_struct) -> (result: Int32)
{
    return instance->v0;
}
```

This is equivalent to `(*instance).v0`.

## Writing Through a Pointer

Write to the location a mutable pointer points to:

```iris
export function pointers(external_pointer: *mutable Int32) -> ()
{
    mutable p0 = offset_pointer(external_pointer, 2i64);
    *p0 = 0;   // write 0 at external_pointer + 2
}
```

## Pointer Arithmetic

`offset_pointer(ptr, offset)` moves a pointer by `offset` elements (not bytes):

```iris
mutable p = offset_pointer(base_ptr, 2i64);
```

Neither `offset_pointer` nor indexing a pointer (`pointer[i]`) is bounds-checked, so a [checked module](memory-safety.md) only allows them in an `unsafe` block. Prefer an `Array_slice` and its `view(start, end)`.

## Null Pointers

A `*T` or `*mutable T` is never null. Use [`Optional::<*T>`](../language/optional-type.md) for a pointer
that may be null, and test it before using it:

```iris
export function read(parameter: Optional::<*Int32>) -> (result: Int32)
{
    if parameter.has_value
    {
        return *parameter.value;
    }

    return -1;
}
```

An `Optional::<*T>` is the bare pointer, so it costs nothing, and `*T` converts to it. A
[checked module](memory-safety.md#null-pointers) rejects `null` for a `*T`. Function pointers are the
exception: they may be null.

## Void Pointers

`*Byte` (or `*mutable Byte`) serves as a generic untyped pointer:

```iris
var raw: *mutable Byte = allocate(64u64, 8u64);
var typed: *mutable Int32 = reinterpret_as::<*mutable Int32>(raw);
```

