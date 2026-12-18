---
sidebar_position: 6
---

# Optional

`Optional::<T>` holds either a value of type `T` or nothing. It is the type to reach for when a
function might not produce a result, in place of returning a zeroed struct, a `null` pointer, or a
separate `-> (success: Bool)` output.

```iris
export function find_index(values: Array_slice::<Int32>, target: Int32) -> (result: Optional::<Uint64>)
{
    for index in 0u64 to values.length
    {
        if values[index] == target
        {
            return create_optional(index);
        }
    }

    return create_optional::<Uint64>();
}
```

## Members

| Member | Type | Meaning |
|---|---|---|
| `.has_value` | `Bool` | whether a value is present |
| `.value` | `T` | the value — valid only when `.has_value` is `true` |

```iris
var found = find_index(values, 42);

if found.has_value
{
    print_integer(found.value);
}
```

Reading `.value` when `.has_value` is `false` is a programming error. The compiler emits a check that
reports the module and function and aborts. Build with `--no-optional-checks` to remove it, in which
case the read returns unspecified data. Always test `.has_value` first.

The check is skipped when it would repeat the test: inside `if x.has_value`, also when it is joined to
other conditions with `&&`, where `x` is a parameter or a local variable that isn't `mutable`.

## Construction

```iris
var empty_0: Optional::<Int32> = {};              // empty
var empty_1 = create_optional::<Int32>();          // empty, type given explicitly
var present = create_optional(1);                  // present, type deduced from the argument
```

An `Optional::<*T>` is the bare pointer, so it converts directly from pointers: `null` is the empty
value and any pointer assignable to `*T` is the present one. No `create_optional` call is needed.

```iris
var no_pointer: Optional::<*Int32> = null;   // empty, same as {}
var some_pointer: Optional::<*Int32> = p;    // present, from a *Int32 or a *mutable Int32
```

The pointer's own assignment rules still apply: a `*mutable T` narrows to an `Optional::<*T>`, but a
`*T` does not widen to an `Optional::<*mutable T>`. This is what lets a C API whose pointers are
imported as optionals keep taking plain pointers. One optional pointer converts to another in the same
way: an `Optional::<*mutable T>` to an `Optional::<*T>`, and an `Optional::<C_string>` to an
`Optional::<*C_char>`.

An `Optional::<*T>` never converts to a `*T`, because that would lose the null case. Read `.value`
instead.

A ternary or an array literal that mixes a pointer with `null` is optional:

```iris
var parent = has_parent ? &node : null;   // Optional::<*Node>
```

An `Optional::<*T>` can be compared with `null`, which is the same as testing `.has_value`.

`{}` is the same empty value a struct member gets by default:

```iris
export struct Config
{
    timeout: Optional::<Int32> = {};
}
```

## Representation

`Optional::<T>` is laid out through the same C ABI machinery as any other struct, so it can cross
the C boundary:

| `T` | Representation |
|---|---|
| a pointer (`*U` or `*mutable U`) | the bare pointer — `.has_value` is a null test, and there is no wrapper |
| anything else | `struct { T value; Bool has_value; }` |

The pointer case costs nothing over a raw pointer: `Optional::<*U>` and `*U` are the same bytes.
That is what lets an existing C API be read as optional without changing its ABI.

## Generic code

`Optional::<T>` works inside a `function_constructor`, where `T` may be a type parameter:

```iris
export function_constructor first(value_type: Type)
{
    return function (values: Array_slice::<value_type>) -> (result: Optional::<value_type>)
    {
        if values.length == 0u64
        {
            return create_optional::<value_type>();
        }

        return create_optional(values[0]);
    };
}
```

## C interoperability

See [Exporting as a C Header](../interop/exporting-as-c-header.md) and
[Importing C Libraries](../interop/importing-c.md) for how `Optional::<T>` is spelled in a C header
and how C pointers are imported as optionals.
