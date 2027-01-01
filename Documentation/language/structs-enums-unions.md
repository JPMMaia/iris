---
sidebar_position: 5
---

# Structs, Enums & Unions

## Structs

Structs group named fields with mandatory default values:

```iris
export struct My_struct
{
    a: Int32 = 1;
    b: Int32 = 2;
}
```

### Instantiation

Use `{}` to create an instance. Omitted fields receive their defaults; supply only the fields you want to override:

```iris
var instance_0: My_struct = {};           // a=1, b=2
var instance_1: My_struct = { b: 3 };    // a=1, b=3
var instance_2: My_struct = explicit { a: 10, b: 11 };  // all fields explicit
```

`explicit {}` requires every field to be named — useful when you want the compiler to catch missing fields.

### Mutation

Struct fields can be mutated on `mutable` instances:

```iris
mutable instance: My_struct = {};
instance.a = 0;
instance = explicit { a: 10, b: 11 };
```

### Nested Structs

```iris
export struct My_struct_2
{
    a: My_struct = {};
    b: My_struct = { a: 2 };
    c: My_struct = { a: 3, b: 4 };
}
```

---

## Enums

Enums declare a set of named integer constants:

```iris
export enum My_enum
{
    Value_0 = 0,
    Value_1,               // implicitly Value_0 + 1 = 1
    Value_2 = Value_1 + 3, // 4
    Value_3 = 1 << 3,      // 8
    Value_10 = 10,
    Value_11,              // 11
}
```

A value is an `Int32` that the compiler calculates. It can use integers, characters, `true` and `false`, values of the
same enum that come before it, values of other enums and global constants, with operators and casts between them, such as
`'a' as Int32` or `Other_enum.Value as Int32 + 1`. Anything else, such as a function call, a floating-point number or
`@size_of`, is an error.

Access values with `My_enum.Value_0`. Use `switch` to branch on enum values. Every value needs a case, unless there is
a `default:` case:

```iris
switch enum_argument
{
case My_enum.Value_0:
case My_enum.Value_1:
    return 0;
case My_enum.Value_10:
    return 1;
default:
    return 2;
}
```

See [Control Flow](./control-flow.md#switch-over-an-enum).

---

## Unions

A union stores one of several possible fields in the same memory:

```iris
export union My_union
{
    a: Int32;
    b: Float32;
}
```

Initialise by naming the active member:

```iris
var instance_0: My_union = { a: 2 };
var instance_1: My_union = { b: 3.0f32 };
```

Access the active member by its field name. A union does not know which member is active, and reading another one gives
garbage. Use a [tagged union](#tagged-unions) unless the layout has to match a union of C. A
[type constructor](../generics/type-constructors.md#unions) can return a union.

---

## Tagged Unions

A tagged union also stores which member is active:

```iris
export tagged_union Shape
{
    none;               // carries no data
    circle: Float32;
    box: Box;
}
```

An instance names exactly one member. `{}` is the first member with its default value:

```iris
mutable shape: Shape = {};       // none
shape = { circle: 2.0f32 };
shape = { box: { width: 5.0f32 } };
shape = { none: {} };            // how to write a member without data
```

### Reading the Active Member

A [`switch`](./control-flow.md#switch-over-a-tagged-union) has a case for every member, and `as` names its value:

```iris
switch shape
{
case Shape.none:
    return 0.0f32;
case Shape.circle as radius:
    return radius * radius * 3.14f32;
case Shape.box as box:
    return box.width * box.height;
}
```

`shape.tag` is the active member, and can be compared with `Shape.circle`. It can be read but not assigned.

`shape.circle` reads the member directly. If it is not the active one, the program prints a message and aborts. The same
goes for `shape.circle = 3.0f32`, which changes the value of the member but not which one is active. To change the active
member, assign the whole union: `shape = { circle: 3.0f32 };`. The option `--no-tagged-union-checks` of `iris build`
removes these checks.

### The Tag

Iris creates an enum with the names of the members for each tagged union. For `Shape` it is `Shape_tag`, and `Shape.circle`
is the same value as `Shape_tag.circle`. To use an enum that exists already, write it after the name:

```iris
export enum Command_kind
{
    Quit = 3,
    Resize = 9,
}

export tagged_union Command: Command_kind
{
    Quit;
    Resize: Box;
}
```

The members must have the same names as the values of the enum, and every value needs a member.

### Rules

- At least one member must carry data. Otherwise, use an enum.
- Members can [own memory](../memory/memory-safety.md#tagged-unions), which the members of a plain union cannot.
- A [type constructor](../generics/type-constructors.md#tagged-unions) can return a tagged union.
- Tagged unions can be [exported to C](../interop/exporting-as-c-header.md#tagged-unions).

---

## Type Aliases

`using` creates a compile-time alias for any existing type:

```iris
using My_int = Int64;

export using My_alias_to_enum = My_enum;
```

