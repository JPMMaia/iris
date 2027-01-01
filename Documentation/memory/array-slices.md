---
sidebar_position: 3
---

# Array Slices

An `Array_slice::<T>` is a **non-owning view** into a contiguous region of memory. It carries a `data` pointer and a `length` count. Slices do not own the underlying memory.

## Type Syntax

| Type | Meaning |
|---|---|
| `Array_slice::<T>` | Read-only view of `T` elements |
| `Array_slice::<mutable T>` | Read-write view of `T` elements |

`Array_slice::<owned T>` is a mutable slice that owns its elements. It is moved instead of copied, and converts to the other two: see [Ownership](memory-safety.md#ownership).

## Accessing a Slice

```iris
export function take(integers: Array_slice::<Int32>) -> ()
{
    var data:   *Int32  = integers.data;
    var length: Uint64  = integers.length;

    var v0 = integers[0];
    var v1 = integers[1];
    var v2 = integers[index];
}
```

Use `->` to access `data`, `length` and `view(start, end)` through a pointer to a slice, such as the one that a [`switch`](../language/structs-enums-unions.md#tagged-unions) over a tagged union gives. `values->length` means the same as `(*values).length`:

```iris
function count(values: *Array_slice::<Int32>) -> (count: Uint64)
{
    return values->length;
}
```

## Creating a Slice

### From a Constant Array

A `Constant_array` can be passed directly where a slice is expected — the compiler creates a temporary slice automatically:

```iris
var a: Constant_array::<Int32, 4> = [0, 1, 2, 3];
take(a);       // implicit slice of the whole array
take([]);      // empty slice
take([4]);     // one-element slice
```

Assign an array to a slice variable to keep the slice, or call `view(start, end)` on the array for part of it:

```iris
mutable storage: Constant_array::<Int32, 4> = [0, 0, 0, 0];
var buffer: Array_slice::<mutable Int32> = storage;
var middle = storage.view(1u64, 3u64);   // elements 1 and 2, checked against the array's length
```

`view` works on a `Fixed_capacity_array` too, where the range is checked against the number of elements pushed. See [Arrays](arrays.md#viewing-part-of-an-array--viewstart-end).

A mutable slice needs an array you can modify: a `mutable` local or global, or one you reach through a `*mutable` pointer. The same rule applies to `Fixed_capacity_array`. A non-mutable array only converts to a read-only `Array_slice::<T>`:

```iris
function fill(values: Array_slice::<mutable Int32>) -> () { ... }

function update(holder: *Holder, mutable_holder: *mutable Holder) -> ()
{
    var fixed: Constant_array::<Int32, 2> = [1, 2];
    fill(fixed);                    // error: cannot create a mutable slice of a non-mutable array
    fill(holder->values);           // error: holder points to data that cannot be modified
    fill(mutable_holder->values);   // ok
    var read: Array_slice::<Int32> = fixed;   // ok: read-only slice
}
```

A temporary array, such as an array literal (`fill([1, 2])`) or a value returned by a call, can back a mutable slice, because no other code can see it.

### From a Pointer

`create_array_slice_from_pointer` wraps a raw pointer and a length. The compiler cannot check the length, so a [checked module](memory-safety.md) only allows it in an `unsafe` block:

```iris
var b = 0;
var c: *Int32 = &b;
var d = create_array_slice_from_pointer(c, 1u64);
take(d);
```

For a mutable view:

```iris
mutable f = 0;
var g: *mutable Int32 = &f;
var h: Array_slice::<mutable Int32> = create_array_slice_from_pointer(g, 1u64);
var i: *mutable Int32 = h.data;
var j: *mutable Int32 = &h.data[0];
```

### Manual Initialisation

A slice can also be initialised by setting its fields directly. Like `create_array_slice_from_pointer`, this trusts the length, so a checked module only allows it in an `unsafe` block (`{}`, the empty slice, is always allowed):

```iris
var value = 0;
var s0: Array_slice::<Int32> = {
    data:   &value,
    length: 1u64
};
```

## Copying Between Slices

The standard library module `iris.slice` has `copy`, the checked replacement for `memcpy` and `memmove`. It copies every element of `source` to the start of `destination`, which must be at least as long: a shorter destination aborts with the message `precondition 'destination is at least as long as source' failed!`. The two may overlap.

```iris
import iris.slice as slice;

var source: Constant_array::<Int32, 3> = [1, 2, 3];
mutable storage: Constant_array::<Int32, 4> = [0, 0, 0, 0];
var destination: Array_slice::<mutable Int32> = storage;

slice.copy(destination, source);              // element type deduced: storage is [1, 2, 3, 0]
slice.copy::<Int32>(destination.view(1u64, 4u64), destination.view(0u64, 3u64));   // overlapping
```

## Reinterpreting a Slice

`reinterpret_slice::<U>(source)` looks at the same memory as an `Array_slice::<U>`, for example to hash or write values as bytes. `source` can be an `Array_slice`, a `String_view`, a `Constant_array` or a `Fixed_capacity_array`. The compiler computes the length from the element sizes, so you never write it:

```iris
var position_bytes = reinterpret_slice::<Uint8>(positions);      // Float32 -> Uint8: length * 4
var raw = reinterpret_slice::<Int64>(heights);                   // Decimal7 -> Int64: same length
var bits = reinterpret_slice::<mutable Uint32>(float_buffer);    // Float32 -> Uint32: same length
```

`reinterpret_slice::<mutable U>` gives a mutable slice and needs a mutable source: a mutable slice, or an array declared `mutable`.

Both element types must be plain data: integers, floats, decimals, `Simd` of those, and structs or `Constant_array`s made only of them. Pointers, slices, views and `String_view` are rejected, because reinterpreting them could create an address or a length. The result type `U` cannot be `Bool` or an enum, because some bit patterns are not valid values of those types. The source may hold them, so reading a `Bool` slice as `Uint8` is fine. A struct with padding bytes is rejected, because the padding has no defined value.

The size of `U` must divide the size of the source's element type, and `U` must not need more alignment than it. Then every source element splits into whole `U` elements that are correctly aligned, so the result is right for any source and nothing is checked at run time. The other direction, such as reading `Uint8` bytes as `Uint32`, is a compile error: whether the bytes split evenly and are aligned depends on the source's length and address, which are only known at run time. Copy the elements instead, for example with `iris.slice.copy` into a `Uint32` array.

`reinterpret_slice` is allowed in a checked module. Use it instead of `create_array_slice_from_pointer(reinterpret_as::<*U>(slice.data), ...)`.

## Slices in Structs

```iris
struct My_struct
{
    slice: Array_slice::<Int32> = {};
}

var v0: My_struct = {};   // slice.data = null, slice.length = 0
```

## Key Properties

- Slices do not own their data. The compiler rejects a slice that outlives a local array (see [Lifetimes](memory-safety.md#lifetimes)), but keeping heap memory alive is up to you.
- The `data` pointer inside a `*mutable` slice allows in-place modification.
- Slice length is always `Uint64`.
- Indexing a slice is bounds-checked; `data` and `length` cannot be assigned.
