---
sidebar_position: 2
---

# Type Constructors

A **type constructor** is a compile-time function that generates a new struct, union or tagged union type.

## Declaration

```iris
export type_constructor Dynamic_array(element_type: Type)
{
    return struct
    {
        data: Optional::<*mutable element_type> = null;
        length: Uint64 = 0u64;
        capacity: Uint64 = 0u64;
    };
}
```

- The parameter `element_type: Type` is resolved at compile time.
- The body returns a `struct`, `union` or `tagged_union` expression.

## Instantiation — Explicit Type Arguments

```iris
var instance_1: Dynamic_array::<Int32> = {};
var instance_2: Dynamic_array::<Float32> = {};
```

## `using` Alias for a Concrete Instantiation

Assign a concrete instantiation to an alias so you don't have to repeat the type arguments:

```iris
using My_dynamic_array = Dynamic_array::<Float32>;

var arr: My_dynamic_array = {};
```

## Tagged Unions

A type constructor can return a [tagged union](../language/structs-enums-unions.md#tagged-unions). It needs an enum that
exists already, which is the tag of every instance:

```iris
export enum Result_kind
{
    value,
    error,
}

export type_constructor Result(Value_type: Type, Error_type: Type)
{
    return tagged_union: Result_kind
    {
        value: Value_type;
        error: Error_type;
    };
}
```

The cases can name the type constructor, the enum, or an alias of the instance:

```iris
function value_or_zero(result: Result::<Int32, C_string>) -> (value: Int32)
{
    switch result
    {
    case Result.value as value:
        return value;
    case Result.error:
        return 0;
    }
}
```

## Unions

A type constructor can also return a plain [union](../language/structs-enums-unions.md#unions):

```iris
export type_constructor Slot(Value_type: Type)
{
    return union
    {
        value: Value_type;
        next_free: Uint32;
    };
}

var slot: Slot::<Float64> = { next_free: 3u32 };
```

The rules are the ones of every plain union. It does not know which member is active, so the code that uses it must know,
and its members cannot own memory. That also counts for the type arguments: `Slot::<*owned Int32>` is an error.

## Key Properties

| Feature | Behaviour |
|---|---|
| Instantiation | At compile time — each unique type argument combination creates a new, distinct type |
| Memory layout | Identical to a hand-written type with the concrete types substituted |
| `using` alias | Can alias any instantiation to a shorter name |
