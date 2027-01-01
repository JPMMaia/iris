---
sidebar_position: 2
---

# Exporting as a C Header

Iris can generate a C-compatible header file from an Iris module. This lets C and C++ code call Iris functions and use Iris functions and types as if they were regular C declarations.

## Artifact Configuration

Add an `"export_c_header"` source entry to your `iris_artifact.json`, listing the Iris modules you want to export:

```json
{
    "name": "Artifact_name",
    "version": "0.1.0",
    "type": "library",
    "dependencies": [],
    "sources": [
        {
            "type": "iris",
            "include": [ "./**/*.iris" ]
        },
        {
            "type": "export_c_header",
            "include": [ "./module_a.iris" ]
        }
    ]
}
```

The build system reads the listed Iris modules and generates a `.h` file alongside the compiled library.

:::caution TODO
Explain linkage names
:::

:::caution TODO
Explain where headers are exported to
:::

## What Gets Exported

Declarations marked `export` in the listed modules (and all of their private dependencies) are included in the generated header.

**`module_a.iris`:**

```iris
module my_library.module_a;

import my_library.module_b as mb;

export function my_interface(value: mb.My_struct) -> (c: Int32)
{
    return value.a + value.b;
}
```

The generated `module_a.h` will contain a C function declaration for `my_interface`, with `mb.My_struct` translated to its C-compatible struct representation.

## Enums

An enum is exported as a C enum. Each value has the name of the enum before it, because C enum values
do not have their own scope:

```iris
module my_library.shapes;

export enum Kind
{
    Circle = 1,
    Box,
    Both = Circle + Box * 2,
}
```

```c
typedef enum my_library_shapes_Kind
{
    my_library_shapes_Kind_Circle = 1,
    my_library_shapes_Kind_Box = 2,
    my_library_shapes_Kind_Both = 5,
} my_library_shapes_Kind;
```

The values are always written as numbers. They can be calculated from integer constants, operators, casts
and constants of other modules. Any other expression, such as a reflection call, is an error when the
header is generated.

When another module imports the header, the enum gets its Iris names back: `Kind.Circle`, not
`my_library_shapes_Kind_Circle`.

## Pointers and Optionals

A pointer is exported with its nullability. A `*T` is never null, and an
[`Optional::<*T>`](../language/optional-type.md) may be:

```c
struct my_module_Node* IRIS_NONNULL find_root(struct my_module_Node const* IRIS_NULLABLE node);
```

`IRIS_NONNULL` and `IRIS_NULLABLE` come from `iris_builtin.h`. They expand to nothing unless you define
`IRIS_ENABLE_NULLABILITY` and compile with clang, where they are `_Nonnull` and `_Nullable`. `iris`
defines it when it imports a header, so importing an exported header gives the same types back. See
[Importing C Libraries](./importing-c.md#pointers-and-optional).

The pointers that the exporter adds itself, which are the `data` of a slice, function pointers and the
`user_data` of a lambda, are `IRIS_NULLABLE`, because an empty slice and a `null` function are null.

An `Optional::<T>` of any other `T` gets a generated struct, written after `T` and before anything that
uses it. Two headers can contain the same struct, so each one has an include guard:

```c
#ifndef IRIS_DEFINED_Optional_Int32
#define IRIS_DEFINED_Optional_Int32
struct Optional_Int32
{
    int32_t value;
    bool has_value;
};
#endif
```

The struct's members are generated from the same declaration the compiler lays out, so the header
and the compiled type always agree.

## Tagged Unions

A [tagged union](../language/structs-enums-unions.md#tagged-unions) is exported as a struct with its tag and a union:

```iris
module my_library;

export tagged_union Shape
{
    none;
    circle: Float32;
    size: Int32;
}
```

```c
/** IRIS_META v=1 module=my_library name=Shape_tag kind=enum */
typedef enum my_library_Shape_tag
{
    my_library_Shape_tag_none = 0,
    my_library_Shape_tag_circle = 1,
    my_library_Shape_tag_size = 2,
} my_library_Shape_tag;

/** IRIS_META v=1 module=my_library name=Shape kind=tagged_union data=Shape_tag { none; circle: Float32; size: Int32; } */
struct my_library_Shape
{
    my_library_Shape_tag tag;
    union
    {
        float circle;
        int32_t size;
    } value;
};
```

Members without data are only in the enum. C code has to set `tag` and the member of `value` that belongs to it. Iris
checks the tag, so a number that is not one of the members aborts the program.

A member cannot have a name that is a keyword of C, such as `int`.

## Slices

An `Array_slice::<T>` is exported as a struct with a pointer and a size:

```c
struct Array_slice_Float32
{
    float* IRIS_NULLABLE data IRIS_COUNTED_BY(size);
    uint64_t size;
};
```

`iris_builtin.h` has the slices of integers. A struct, union, enum or lambda has its slice in the header that
defines it. All others are written in the header that uses them. For example, the slice of `*Int32` is
`Array_slice_pointer_to_Int32`.

Slices of functions, `Simd_mask`, `Soa_array` and `Soa_array_view` have no C type, and give an error.

## Type Aliases

An alias is exported as a `typedef`:

```iris
module my_library;

export using Id = Uint32;
```

```c
/** IRIS_META v=1 module=my_library name=Id kind=alias */
typedef uint32_t my_library_Id;
```

An alias that names an instance of a generic type is exported as a `struct` with the name of the alias, or as a `union` if
the type constructor returns one. If the instance is a tagged union, it is exported [like one](#tagged-unions). An alias of a type that C does not
have, such as `Soa_array`, is not exported, and using it in an exported function is an error.

## C Strings

A `C_string` is exported as `C_string` and an `Optional::<C_string>` as `Optional_C_string`. Both are
typedefs of `char const*` in `iris_builtin.h`, and importing the header gives the same types back.

## Limitations

- Generics (function/type constructors) are not exported. An instance of a type constructor is only exported if it has an [alias](#type-aliases).
- Iris-specific features (e.g. named return values, contracts) are dropped in the C header — only the ABI-compatible signature remains.
- The header does not include handwritten C headers. If a module exports something that uses their types, include them before the exported header.
