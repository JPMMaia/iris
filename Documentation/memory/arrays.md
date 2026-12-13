---
sidebar_position: 2
---

# Arrays

Iris has two array forms: **constant arrays** (compile-time fixed size), and **stack arrays** (mutable fixed-size).

## Constant Arrays — `Constant_array::<T, N>`

A fixed-size array whose length is a compile-time constant.

```iris
// Inference: type and size deduced from the literal
mutable a: Constant_array::<Int32, 4> = [0, 1, 2, 3];

// Element access
var b = a[3];

// Element assignment (requires mutable)
a[0] = 0;
a[1] = 1;
```

Constant arrays can also live inside structs:

```iris
struct My_struct
{
    a: Constant_array::<Int32, 4> = [0, 2, 4, 6];
}

var instance: My_struct = {};
var e = instance.a[0];   // 0
```

## Viewing Part of an Array — `view(start, end)`

`array.view(start, end)` returns an [`Array_slice`](array-slices.md) of the elements from `start` up to, but not including, `end`. It works on a `Constant_array` and on a `Fixed_capacity_array`, on a local, on a struct member, and through a pointer:

```iris
mutable values: Constant_array::<Int32, 5> = [1, 2, 3, 4, 5];
var middle = values.view(1u64, 4u64);        // 2, 3, 4

function window(holder: *Holder, base: Uint64, count: Uint64) -> (result: Array_slice::<Int32>)
{
    return holder->values.view(base, base + count);
}

function first_two(values: *Constant_array::<Int32, 4>) -> (result: Array_slice::<Int32>)
{
    return values->view(0u64, 2u64);
}
```

It means the same as converting the array to a slice and then calling `view` on the slice, without the temporary variable.

- **Range check**: at run time, `start <= end` and `end <=` the array's length are checked. The length is `N` for a `Constant_array::<T, N>`, and the number of elements pushed (`.length`, not the capacity) for a `Fixed_capacity_array`. An out-of-range view aborts with `Out-of-bounds view in '<module>.<function>'!`. Build with `--no-bounds-checks` to remove the check.
- **Mutability**: the result is `Array_slice::<mutable T>` when the array can be modified (a `mutable` local or global, or an array reached through a `*mutable` pointer), and `Array_slice::<T>` otherwise. So a view of a non-mutable array is read-only.
- Both `start` and `end` are required.

```iris
var fixed: Constant_array::<Int32, 2> = [1, 2];
fixed.view(0u64, 1u64)[0u64] = 3;            // error: cannot modify a non-mutable value

values.view(0u64, 2u64)[0u64] = 10;          // values is mutable, so its view is too
```

## Stack Array with Loop

A common pattern is allocating a fixed-size array on the stack and iterating over it:

```iris
mutable values: Constant_array::<Int32, 8> = [0, 0, 0, 0, 0, 0, 0, 0];

for index in 0 to 8
{
    values[index] = index * 2;
}
```

## Stack Arrays

:::caution TODO
Explain stack arrays
:::
