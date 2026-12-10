---
sidebar_position: 10
---

# SIMD Vectors

`Simd::<T>` holds several values of type `T`, called *lanes*, and operates on all of them with one instruction. Code written with `Simd` is portable: the number of lanes is chosen by the compiler for the target CPU, and the program asks for it instead of hard-coding it.

```iris
function sum(values: Array_slice::<Float32>) -> (result: Float32)
{
    var lanes = @simd_lane_count::<Float32>();
    mutable accumulator = simd_splat(0.0f32);
    mutable index = 0u64;
    while index + lanes <= values.length
    {
        accumulator += simd_load(values, index);
        index += lanes;
    }

    // Handle the last few values with a mask instead of a scalar loop.
    var tail = simd_mask_first_n::<Float32>(values.length - index);
    accumulator += simd_load_masked(values, index, tail, simd_splat(0.0f32));
    return simd_reduce_add(accumulator);
}
```

## Types

| Type | Meaning |
|---|---|
| `Simd::<T>` | Vector of `T` with the native width of the target |
| `Simd::<T, N>` | Vector of exactly `N` lanes. `N` is a power of two from 1 to 64 |
| `Simd_mask::<T>` / `Simd_mask::<T, N>` | One boolean per lane of the matching `Simd` type |

Lanes can be `Int8` to `Int64`, `Uint8` to `Uint64`, `Float16`, `Float32` or `Float64`.

`Simd::<T>` and `Simd::<T, N>` are different types, even when `N` happens to be the native width. This keeps code that compiles for one CPU compiling for every CPU.

`{}` creates a vector whose lanes are all zero (or a mask whose lanes are all false):

```iris
mutable lanes: Simd::<Int32, 4> = {};
```

## Native width

The native width is the vector register width that LLVM prefers for the target CPU, divided by the size of a lane:

| `--target-cpu` | Register width | `@simd_lane_count::<Float32>()` |
|---|---|---|
| `default` (baseline x86-64: SSE2, or AArch64: NEON) | 128 bits | 4 |
| `x86-64-v3` (AVX2) | 256 bits | 8 |
| `skylake-avx512` | 256 bits (LLVM prefers 256 on these CPUs) | 8 |
| `znver4` | 512 bits | 16 |
| `native` | Whatever the CPU running the compiler supports | |

The CPU is chosen with `iris build --target-cpu <cpu>`; `--target-features` adds or removes individual features, such as `+avx2`. The default stays the baseline so that the program runs on every CPU of the target architecture.

`@simd_lane_count::<T>()` returns the lane count as a `Uint64` constant. `T` can be a lane type (giving the native width) or a `Simd`/`Simd_mask` type:

```iris
var native = @simd_lane_count::<Float32>();            // 4 on baseline x86-64
var explicit = @simd_lane_count::<Simd::<Int8, 16>>();  // always 16
```

## Operators

Arithmetic, bitwise and comparison operators work lane by lane. A scalar operand of the lane type is copied to every lane:

```iris
var scaled = values * 2.0f32 + offset;
var masked_bits = (bits >> 2) & ~mask_bits;
```

| Operators | Lanes |
|---|---|
| `+ - * /`, unary `-` | Integers and floating point (unary `-` on signed and floating point) |
| `% & \| ^ << >> ~` | Integers |
| `== != < <= > >=` | All; the result is a `Simd_mask` |
| `& \| ^ ! == !=` | Masks |

Compound assignment (`+=`, `*=`, ...) is supported. `&&` and `||` are not: use `&` and `|` to combine masks lane by lane.

A single lane is read or written with `v[i]`, which is bounds checked:

```iris
mutable v: Simd::<Int32, 4> = {};
v[2] = 5;
```

## Builtins

The type arguments of a builtin are the type arguments of the `Simd` it works on: `::<T>` for the native width, `::<T, N>` for an explicit width. When they are left out, `T` is deduced from the other arguments and the width is native.

```iris
var a = simd_load(values, index);                // Simd::<Float32> from an Array_slice::<Float32>
var b = simd_load::<Float32, 4>(values, index);  // Simd::<Float32, 4>
var mask = simd_mask_first_n::<Float32>(count);  // T cannot be deduced from a count
```

| Builtin | Description |
|---|---|
| `simd_splat(value)` | Every lane set to `value` |
| `simd_load(values, offset)` | Loads lanes from `values[offset]` onwards |
| `simd_load_aligned(values, offset)` | Same, but the address must be aligned to the vector size |
| `simd_load_masked(values, offset, mask, fallback)` | Loads the active lanes; the others come from `fallback` |
| `simd_store(values, offset, vector)` | Stores lanes to `values[offset]` onwards |
| `simd_store_aligned(values, offset, vector)` | Same, but the address must be aligned to the vector size |
| `simd_store_masked(values, offset, vector, mask)` | Stores only the active lanes |
| `simd_mask_first_n::<T>(count)` | Mask whose first `count` lanes are active |
| `simd_select(mask, if_true, if_false)` | Picks each lane from `if_true` or `if_false` |
| `simd_any(mask)`, `simd_all(mask)` | Whether any or all lanes are active |
| `simd_reduce_add(vector)` | Sum of the lanes. Floating point lanes are added in any order |
| `simd_reduce_min(vector)`, `simd_reduce_max(vector)` | Smallest or largest lane |
| `simd_min(a, b)`, `simd_max(a, b)` | Lane-wise minimum and maximum |
| `simd_abs(vector)` | Lane-wise absolute value |
| `simd_sqrt(vector)` | Lane-wise square root (floating point lanes) |
| `simd_fma(a, b, addend)` | Lane-wise `a * b + addend` with a single rounding (floating point lanes) |

Loads and stores take an `Array_slice` (or a `Constant_array`) and are bounds checked: every lane accessed must be inside the slice. Masked loads and stores only check the active lanes, so they are the way to handle the tail of an array.

## C interoperability

A `Simd` value is passed to and returned from functions in vector registers, as the C ABI does for GCC and Clang vector types. The C header exporter writes `Simd::<T, N>` as `T __attribute__((vector_size(N * sizeof(T))))`. Types with the native width and `Simd_mask` types cannot be exported, since a C header cannot know the target CPU.

## Not supported yet

- Scalable vectors (Arm SVE, RISC-V V), whose width is only known at run time. The width slot is reserved for them: `Simd::<Float32, scalable>`.
- Choosing the implementation at run time based on the CPU (function multiversioning).
- Constructing a vector from an array literal, converting between lane types with `as`, and shuffles.
