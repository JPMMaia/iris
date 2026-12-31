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

Parameters that the result may point into are marked with `IRIS_LIFETIMEBOUND`. It expands to nothing unless you define `IRIS_ENABLE_LIFETIMEBOUND` and compile with clang, where it is `__attribute__((lifetimebound))`. Then clang warns when C or C++ code keeps the result of a call longer than its argument.

## Lifetimes

A pointer to a local variable is only valid until the block that declares the variable ends. The compiler follows pointers through variables, structs, slices, lambdas, pipelines and calls, and a checked module rejects the ones that outlive what they point to:

| Operation | Use instead |
|---|---|
| returning a pointer, a slice or a string that points to a local variable or a by-value parameter | return the value, or write to memory that the caller provides |
| storing a pointer to a variable of an inner block in a variable of an outer block | declare the variable in the outer block |
| storing a pointer to a local variable in a global variable, or through a pointer parameter | store the value, or allocate the memory |
| storing a pointer parameter where another parameter points | declare it with [`where *out depends_on a`](../language/functions.md#lifetime-clauses) |
| storing a pointer parameter in a global variable | store the value, or do it in an unsafe block and say who keeps it alive |

```iris
function get_slice() -> (result: Array_slice::<Int32>)
{
    var values: Constant_array::<Int32, 2> = [1, 2];
    return values;    // error: Returning a pointer to local variable 'values', ...
}
```

Passing `&value` down to a function is always allowed.

### What a Result Points Into

A call is checked with the declaration of the function alone. When a function returns something that holds a pointer:

- With one input that holds a pointer, the result is assumed to point into it.
- With more than one, the function needs a [`where` clause](../language/functions.md#lifetime-clauses) that says which inputs it can point into.

```iris
function min(a: *Int32, b: *Int32) -> (result: *Int32)
    where result depends_on a, b
{
    return *a < *b ? a : b;
}
```

A function that returns memory from an allocator needs a clause even when the allocator is its only input: `where value depends_on *allocator`. The implied dependency is on the `Allocator` value itself, which is often a local variable of the caller.

The body is checked against the clause, and so is every caller: the result of `min(&x, &y)` cannot outlive `x` or `y`.

What a function stores in memory that it allocates counts as part of the result. This function returns a job that leads to `value`, so its clause must list it:

```iris
function start(allocator: *Allocator, value: *Int32) -> (job: *mutable Job)
    where job depends_on *allocator, value
{
    var job = allocate(allocator);
    job->value = value;
    return job;
}
```

### Invalidation

A pointer into an array dies when the array moves its elements. A function that does this declares it with [`where array is_invalidated`](../language/functions.md#lifetime-clauses), and its callers may not use a pointer that they obtained before the call:

```iris
var first = get(&array, 0u64);
push(&array, 1);
use(*first);    // error: 'first' may point into 'array', which 'push' invalidated on line 2. Get it again after the call.
```

The order of the statements matters here, unlike in the rules above. Assigning `first` again after `push` makes it valid, and a branch that returns does not affect what comes after it. In a loop, a pointer from before the loop is dead from the second iteration on.

An argument that was obtained from the invalidated input is an error too, since the function may read it after it moved the elements. When the function does not, as in `remove(list, node)`, declare both: `where list is_invalidated` and `where node is_invalidated`.

The compiler does not check that a function which replaces or frees memory itself has the clause. It is required only when the function calls another one that invalidates its input.

### Pointers into Tagged Unions

A pointer to a member of a [tagged union](../language/structs-enums-unions.md#tagged-unions) dies when the union is assigned, since another member may be active afterwards:

```iris
mutable shape: Shape = { circle: 2.0f32 };
var radius = &shape.circle;
shape = { box: {} };
use(*radius);    // error: 'radius' may point into a member of 'shape' that is no longer active
```

Assigning the member itself, as in `shape.circle = 3.0f32`, keeps the pointer valid. A function that assigns a tagged union through a parameter needs `is_invalidated` for that parameter:

```iris
function reset(shape: *mutable Shape) -> ()
    where shape is_invalidated
{
    *shape = {};
}
```

### C Functions and Handles

The result of a C function points into the parameters that the header marks with Clang's `lifetimebound`, or that the artifact lists under [`lifetimes`](../interop/importing-c.md#result-lifetimes). The results of other C functions are trusted.

A pointer to a C type that is only declared, such as a Vulkan handle, does not count as a pointer here. No Iris variable can have such a type, so its address is never that of a local variable.

### What Is Not Checked

- C functions without `lifetimebound` or an entry in `lifetimes`: their results are trusted. What a C function stores is never checked.
- Memory that is freed or moved by a function without an `is_invalidated` clause.
- What a function pointer or a lambda stores or invalidates through its parameters, since their types have no clauses.
- Pointers into a member of a tagged union that is a global variable.
- Invalidated pointers that are stored in a global variable, or behind a pointer that does not come from a parameter.

Nothing is reported inside an `unsafe` block, but a pointer that was stored in one is still followed after it.

## Ownership

Memory that was allocated has to be freed exactly once. A type marked with `owned` says who does it:

| Type | Meaning |
|---|---|
| `*owned T`, `Array_slice::<owned T>`, `Soa_array_view::<owned T>` | the only owner of the memory. It can be written to, like `mutable` |
| `*T`, `*mutable T`, `Array_slice::<T>`, ... | borrows memory that something else owns |

A struct, an array or an `Optional` that contains an owned value is owned too. `owned` does not change the layout or the generated code, and nothing is freed automatically: call the function that frees the memory, often in a `defer`.

An owned value cannot be copied, since two owners would free the memory twice. It is handed over with `move`, or borrowed:

```iris
var a = create_array::<Int32>(10u64);    // returns an Array_slice::<owned Int32>
var b = a;                               // error: 'a' owns memory, so it cannot be copied
var c = move a;
read(a);                                 // error: 'a' was moved
read(c);                                 // 'read' takes an Array_slice::<Int32>, so it borrows
var view: Array_slice::<Int32> = c;      // borrows too
destroy_array::<Int32>(move c);          // takes an Array_slice::<owned Int32>
read(view);                              // error: 'view' may point into 'c', which was moved
```

- `move` is needed whenever a variable gives up its value, also in `return move c;`. The result of a call has no other owner, so it needs no `move`.
- A moved variable can be used again after it is assigned a new value. When only some paths move it, it counts as moved after them.
- `move` works on every type, so generic code can write `move element` for any `T`. The variable cannot be used afterwards, whatever its type.
- `defer destroy_array::<Int32>(move c);` moves `c` when the scope ends, so `c` can be used until then.
- `move` takes a local variable or a parameter. For a member, an element, a global, or memory behind a pointer, use `take` from the standard library module `iris.memory`. It moves the value out and leaves `{}` behind:

```iris
import iris.memory as memory;

function destroy_numbers(numbers: *mutable Numbers) -> ()
    where numbers is_invalidated
{
    destroy_array::<Int32>(memory.take(&numbers->values));
}
```

`take` invalidates the place, so a function that takes something out of its input needs an [`is_invalidated`](#invalidation) clause, and its callers cannot use a pointer into the old memory.

A checked module also rejects:

| Operation | Use instead |
|---|---|
| a borrowed pointer or slice where an owned one is expected | the owned value; or, where the memory is allocated, `reinterpret_as` in an unsafe block |
| a lambda that captures an owned value | capture a pointer or a slice that borrows from it |
| an owned union member | a struct or a tagged union |
| a pipeline over owned elements | loop over the indices |

Memory that is never freed is reported too: an owned variable has to be moved on every path that leaves its scope, and cannot be assigned while it still owns memory. For structs, arrays and optionals, it is enough that the function moves or invalidates the variable somewhere.

### Tagged Unions

A member of a tagged union can own memory. `switch move` hands the active member over to the name after `as`, which has to be moved like any other owned variable:

```iris
tagged_union Text
{
    none;
    characters: Array_slice::<owned C_char>;
}

function destroy_text(text: Text) -> ()
{
    switch move text
    {
    case Text.characters as characters:
        destroy_array::<C_char>(move characters);
        break;
    case Text.none:
    }
}
```

A case or `default:` that ignores an owned member is reported, since nothing would free it. A `switch` without `move` borrows: `switch text` gives an `Array_slice::<C_char>`. A member that has no borrowed form, such as a struct that owns memory, needs `switch &text`.

### Results of Calls

The result of a call has to be stored before a part of it is used, since nothing could free the rest:

```iris
var first = create_array::<Int32>(10u64)[0u64];    // error: nothing frees the array
print(concatenate(a, b).data);                     // error: nothing frees the string
var values = create_buffer().values;               // 'values' is the new owner
```

The last line is only valid when `values` is the only member of the buffer that owns memory, and when it is handed to an owner.

A borrow that is stored behind a parameter must still be valid when the function returns, after its deferred statements, because the caller can read it:

```iris
function fill(table: *mutable Table) -> ()
{
    var rows = create_array::<Int32>(4u64);
    defer destroy_array::<Int32>(move rows);
    table->rows = rows;                      // error: the caller is left with freed rows
}
```

Store another value there before the function returns, as in `table->rows = {};`, or give the caller the memory. To store both the owner and a borrow, move first, and then borrow from the new owner:

```iris
holder->owner = move rows;
holder->borrowed = holder->owner;
```

An assignment only replaces what was stored under the same name, and `tables[index]` may be another element each time. To store something in an element and replace it later, use a pointer to the element: `var table = &tables[index];`. What a call stores, as its `depends_on` clause says, is replaced by assigning the whole value, as in `*table = {};`, or by passing it to a function that invalidates it and stores nothing there, such as `clear`.

The function that frees the memory is the last owner. It calls `release` from `iris.memory`, which does nothing at runtime, to say so:

```iris
function destroy_block(value: *owned Block) -> ()
{
    free(value);
    memory.release(move value);
}
```

Not checked:

- C functions that copy or free memory, such as `memmove` on owned elements.
- Borrowed pointers that are stored in a global variable, or behind a pointer that does not come from a parameter.
- A place that is read after `take` emptied it. It holds `{}`, which is a valid value, so this does not corrupt memory, but the program may stop at a bounds check or do the wrong thing. Passing `&loaded` to a function after `memory.take(&loaded.buffer)` is not reported either. Take the whole struct, or pass the function only the member that it needs.

## Null Pointers

A `*T`, a `*mutable T` and a `C_string` are never null. A pointer that may be null is an [`Optional::<*T>`](../language/optional-type.md), which is the same bytes. A checked module rejects the operations that would break that:

| Operation | Use instead |
|---|---|
| `null` where a `*T` is expected: a variable, argument, return value, struct member or default | `Optional::<*T>` |
| `pointer == null` and `pointer != null` of a `*T`, whose result is always the same | remove it, or make the pointer an `Optional::<*T>` |
| `zero_initialized` of a type that contains a `*T` or a `C_string` | give it a value, or make it an `Optional` |
| `{}` of a `*T`, or of an array of them, and `[]` for an array of them | give every element a value, or use `Optional::<*T>` elements |
| instantiating a struct of an unchecked module without giving a value to a `*T` member that defaults to `null` | give the member a value |

A struct member needs a default value, and `null` isn't one for a `*T`. Declare the member as an `Optional::<*T>` when there is nothing else to point it at.

Converting an `Optional::<*T>` to a `*T` without reading `.value` is a type error at every level. Function pointers may be null: check them before calling them.

## Uninitialized Memory

A variable always needs an initial value. `uninitialized {}` and `create_stack_array_uninitialized` leave the memory as it was, which is only a logic error for numbers but corrupts memory for an address or a length. So a checked module rejects both for a type that contains a pointer, a function pointer, a lambda, a `C_string`, a slice, a view or a `Fixed_capacity_array`, also inside an `Optional`, a struct, a union or an array:

| Operation | Use instead |
|---|---|
| `uninitialized {}` of such a type | give it a value, or `{}` when it has defaults |
| `create_stack_array_uninitialized::<T>(length)` of such a type | a `Constant_array` or `Fixed_capacity_array`, or an `unsafe` block when a C function fills it |

`explicit {}` requires a value for every member, even for those with a default.
