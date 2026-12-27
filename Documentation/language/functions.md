---
sidebar_position: 4
---

# Functions

## Declaration Syntax

```iris
function add(lhs: Int32, rhs: Int32) -> (result: Int32)
{
    return lhs + rhs;
}
```

- Parameters are `name: Type` pairs separated by commas.
- Return type is specified after `->` using the same `name: Type` syntax. The name is part of the declaration but is just a label — you still use `return`.
- A function that returns nothing uses `-> ()`.

## Export

Functions are private by default. Add `export` to make them accessible from other modules:

```iris
export function my_interface(value: My_struct) -> (c: Int32)
{
    return value.a + value.b;
}
```

## Named Entry Point

Use `@unique_name` to bind an exported function to a specific linker symbol (required for the C runtime `main`):

```iris
@unique_name("main")
export function main() -> (result: Int32)
{
    return 0;
}
```

## Implicit Arguments (Method-Style Calls)

A function whose first parameter is a pointer can be called with `.` or `->` syntax on that pointer's pointee:

```iris
export function get_v0(instance: *My_struct) -> (result: Int32)
{
    return instance->v0;
}

function run() -> ()
{
    mutable instance: My_struct = {};

    // Method-style: compiler automatically passes &instance
    var a = instance.get_v0();

    // Pointer-style: explicit pointer, same result
    var ptr = &instance;
    var b = ptr->get_v0();
}
```

### Visibility

The function is looked up in the module that declares the receiver's type, and that module must be
the current module or one it imports directly. Reaching the module only transitively — through
another import — is not enough:

```iris
module app;

import holder as holder_module;   // holder imports thing, app does not

function run() -> ()
{
    mutable holder: holder_module.Holder = {};
    var thing = holder_module.get_thing(&holder);
    thing->reset();               // error: 'reset' is declared in module 'thing'
}
```

Add `import thing as thing_module;` to make the call resolve.

## Variadic Functions

Append `...` after the last named parameter to accept additional C-style variadic arguments:

```iris
function foo(first: Int32, ...) -> ()
{
}
```

Variadic functions are primarily used when declaring or wrapping C functions (e.g. `printf`).

## Function Pointers

The type syntax for a function pointer is `function<(params) -> (returns)>`:

```iris
struct My_struct
{
    a: function<(lhs: Int32, rhs: Int32) -> (result: Int32)> = null;
}

function run() -> ()
{
    // Assign a function to a variable
    var a = add;
    var r0 = a(1, 2);

    // Call through a struct field
    var b: My_struct = { a: add };
    var r1 = b.a(3, 4);
}
```

## Function Contracts

Preconditions and postconditions can be attached to any function. They are checked at runtime in debug builds:

```iris
export function run(x: Int32) -> (result: Int32)
    precondition "x >= 0" { x >= 0 }
    precondition "x <= 8" { x <= 8 }
    postcondition "result >= 0" { result >= 0 }
    postcondition "result <= 64" { result <= 64 }
{
    if x == 8
    {
        return 64;
    }

    return x * x;
}
```

The quoted string is the message emitted on violation; the block is the boolean expression to evaluate.

## Lifetime Clauses

A `where` clause says which inputs the result can point into. It comes after the contracts:

```iris
function find(values: Array_slice::<Int32>, name: String_view) -> (result: *Int32)
    precondition "values is not empty" { values.length > 0u64 }
    where result depends_on values
{
    return &values[0];
}
```

| Clause | Meaning |
|---|---|
| `where result depends_on a, b` | the result points into `a` or `b`, so it cannot outlive either |
| `where result depends_on *a` | the result points where the pointers stored in `*a` point, so it can outlive `*a` itself |
| `where result is_independent` | the result points into no input, for example into a global table |
| `where *out depends_on a` | the function may store a pointer that leads to `a` where the input `out` points |
| `where a is_invalidated` | every pointer that was obtained from the input `a` is dead after the call |
| `where *a is_invalidated` | only the memory that was allocated from the input `a` is dead after the call |

`result` is the name of the output parameter. The clause is required when the result holds a pointer and more than one input does. Function pointers do not count. With a single such input the result is assumed to depend on it, and a clause is only needed to say `is_independent`.

Use `*a` when `a` points to a value that only leads to the memory, such as an allocator:

```iris
function read_bytes(path: C_string, allocator: *Allocator) -> (bytes: Array_slice::<mutable Uint8>)
    where bytes depends_on *allocator;
```

The caller can then return `bytes` even if its `Allocator` is a local variable, but not if the arena that the allocator points to is one. `depends_on allocator` would reject both.

A function that stores one input where another one points says so with `*` before the output. The clause is required, and the caller then keeps the input alive for as long as the memory it was stored in:

```iris
function add_job(jobs: *mutable Jobs, graph: *Graph) -> ()
    where *jobs depends_on graph
{
    jobs->items[jobs->count] = graph;
    jobs->count += 1u64;
}
```

A function that moves or frees what an input holds says so with `is_invalidated`:

```iris
function push(array: *mutable Dynamic_array, value: Int32) -> ()
    where array is_invalidated;

function reset(allocator: *mutable Linear_allocator) -> ()
    where *allocator is_invalidated;
```

`array` itself can still be used after `push`, but a pointer to one of its elements has to be obtained again. After `reset`, an `Allocator` that was made from the linear allocator can still be used, but the memory that came from it cannot. There is one clause for each input, and the clause is required in a function that passes one of its own inputs to such a function.

`where`, `depends_on`, `is_independent` and `is_invalidated` are only keywords in a clause, so they can still be used as names. See [Memory Safety](../memory/memory-safety.md#lifetimes) for what is checked.
