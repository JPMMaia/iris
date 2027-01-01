---
sidebar_position: 5
---

# String Views

A `String_view` is a **non-owning, read-only view of characters**. It carries a `data` pointer and a `length`, like an `Array_slice::<C_char>`, and every index into it is bounds-checked. It is the type of an unsuffixed string literal.

```iris
var greeting = "hello";          // String_view
var c_string = "hello"c;         // C_string, for C functions
```

A `String_view` is not null-terminated in general. String literals are the exception: their characters are followed by a `0` in memory, so `"abc".data` is also a valid C string.

## Members

| Member | Type | Meaning |
|---|---|---|
| `data` | `*C_char` | Pointer to the first character |
| `length` | `Uint64` | Number of characters |

```iris
var text = "abc";
var length = text.length;        // 3
var first = text[0u64];          // 'a', checked against length
var tail = text.view(1u64, 3u64); // "bc", checked against length
```

`data` and `length` cannot be assigned: build a new view instead.

Use `->` to access them through a `*String_view`: `text->length`, `text->view(1u64, 3u64)`.

## Creating a String View

| Builtin | Length | Checked module |
|---|---|---|
| `"abc"` | the literal's length | yes |
| `create_string_view_from_c_string(value: C_string)` | characters before the first `0` | yes |
| `create_string_view_from_c_string(value: *C_char)` | characters before the first `0`, trusting that there is one | no: use an `unsafe` block, or get a `C_string` first |
| `create_string_view_from_array(array: Constant_array::<C_char, N>)` | characters before the first `0`, at most `N` | yes |
| `create_string_view_from_pointer(data: *C_char, length: Uint64)` | `length`, trusted | no: use an `unsafe` block or an unchecked module |

```iris
mutable buffer: Constant_array::<C_char, 8> = zero_initialized {};
buffer[0] = 'x';
buffer[1] = 'y';
var text = create_string_view_from_array(buffer);   // "xy"; never reads past the 8 characters
```

## Passing to Slice Code

A `String_view` converts to `Array_slice::<C_char>`, which has the same layout, so functions that take read-only character slices accept strings.

## The `iris.string` Module

The standard library module `iris.string` works on `String_view` with checked indexing (to copy elements between slices of any type, see `iris.slice.copy` in [Array Slices](array-slices.md)):

| Function | Result |
|---|---|
| `equals(a, b)` | `Bool` |
| `compare(a, b)` | `Int32`, negative, zero or positive like `strcmp` |
| `starts_with(value, prefix)`, `ends_with(value, suffix)` | `Bool` |
| `find_character(value, character)`, `find(value, needle)` | `Optional::<Uint64>`, the index of the first match |
| `copy_into(destination: Array_slice::<mutable C_char>, source)` | copied length; truncates and always writes a terminating `0` |
| `to_c_string(buffer: Array_slice::<mutable C_char>, source)` | `C_string`, the buffer after `copy_into` |

```iris
import iris.string as string;

mutable buffer: Constant_array::<C_char, 32> = zero_initialized {};
var name = string.to_c_string(buffer, "player");
stdio.puts(name);
```

## In C Headers

Exported C headers spell the type as `String_view`, declared in `iris_builtin.h` as `struct String_view { char const* data; uint64_t size; }`.
