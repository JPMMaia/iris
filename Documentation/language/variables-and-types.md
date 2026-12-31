---
sidebar_position: 2
---

# Variables & Types

## Variables

Declare a variable with `var`. Variables are **immutable by default**:

```iris
var my_constant_variable = 1;
```

To allow reassignment, use `mutable`:

```iris
mutable my_mutable_variable = 2;
my_mutable_variable = 3;   // OK
```

Types are inferred from the initialiser in most cases. You can also annotate the type explicitly:

```iris
var x: Int32 = 42;
mutable y: Float32 = 3.14f32;
```

## Built-in Integer Types

| Type | Size | Signed | Literal suffix |
|---|---|---|---|
| `Int8` | 8-bit | ✓ | `1i8` |
| `Int16` | 16-bit | ✓ | `1i16` |
| `Int32` | 32-bit | ✓ | `1` (default) |
| `Int64` | 64-bit | ✓ | `1i64` |
| `Uint8` | 8-bit | — | `1u8` |
| `Uint16` | 16-bit | — | `1u16` |
| `Uint32` | 32-bit | — | `1u32` |
| `Uint64` | 64-bit | — | `1u64` |

An integer can be written in hexadecimal, with upper or lower case digits: `0xFF`, `0x3F800000u32`. Only the
suffixes in this table can follow it, because `b`, `c`, `d` and `f` are also digits: `0x1f32` is the number 7986, not
a `Float32`. Use a cast for other types: `0xFF as C_int`.

## Built-in Float Types

| Type | Size | Literal suffix |
|---|---|---|
| `Float16` | 16-bit | `1f16` |
| `Float32` | 32-bit | `1f32` |
| `Float64` | 64-bit | `1f64` |

## Built-in Decimal Types

`DecimalN` is a signed fixed-point type where `N` is the decimal scale.

Valid types are `Decimal1` through `Decimal18`.

| Type range | Backing integer | Literal suffix |
|---|---|---|
| `Decimal1` - `Decimal6` | `Int32` | `dN` (for example `1.25d2`) |
| `Decimal7` - `Decimal18` | `Int64` | `dN` (for example `1.25d7`) |

For arithmetic constraints and cross-scale behavior, see [Decimal Types](./decimal-types.md).

## Boolean

```iris
var my_true_boolean = true;
var my_false_boolean = false;
```

`Bool` is the type; literals are `true` and `false`.

## C-Compatible Types

Iris provides a set of types that map exactly to C equivalents, useful when interfacing with C libraries:

| Iris type | C equivalent | Literal suffix |
|---|---|---|
| `C_char` | `char` | `1cc` |
| `C_short` | `short` | `1cs` |
| `C_int` | `int` | `1ci` |
| `C_long` | `long` | `1cl` |
| `C_long_long` | `long long` | `1cll` |
| `C_unsigned_char` | `unsigned char` | `1cuc` |
| `C_unsigned_short` | `unsigned short` | `1cus` |
| `C_unsigned_int` | `unsigned int` | `1cui` |
| `C_unsigned_long` | `unsigned long` | `1cul` |
| `C_unsigned_long_long` | `unsigned long long` | `1cull` |
| `C_bool` | `_Bool` / `bool` | `1cb` |
| `C_string` | `char const*`, never null and null-terminated | `"text"c` |

## String Literals

Append `c` to a string literal to produce a `C_string`, a null-terminated C string:

```iris
var greeting = "Hello"c;   // type: C_string
```

A `C_string` is a read-only pointer to characters that end with a `0`, and it is never null. It has the layout of `char const*` and converts to `*C_char`, so it can be passed to any C function. A `*C_char` does not convert back, because nothing says that its characters are terminated:

| Get a `C_string` from | With | Checked module |
|---|---|---|
| a literal | `"text"c` | yes |
| a `Constant_array::<C_char, N>` or `Array_slice::<C_char>` | `create_c_string_from_array(characters)`, which aborts when there is no `0` before the end | yes |
| the tail of another `C_string` | `create_c_string_from_suffix(text, offset)`, which aborts when `offset` is greater than the length, and gives an empty string when it is equal | yes |
| a `*C_char` | `create_c_string_from_pointer(value)`, which gives an `Optional::<C_string>` that is empty for `null` | no: use an `unsafe` block |

`Optional::<C_string>` is the nullable form: it is the bare pointer, and `null` is the empty value. `zero_initialized` of a type that contains a `C_string` would make it null, and `uninitialized` would leave it with any address, so they need an `unsafe` block in a checked module. Comparing two `C_string` values with `==` would compare their addresses, and indexing one would need its length, so both are errors: convert it to a `String_view` with `create_string_view_from_c_string` first.

### Multi-line strings

A literal written with `"""` may span several lines and may contain unescaped `"`. It ends at the first `"""`:

```iris
var usage = """
Usage: tool [options]
  -h   show "help"
"""c;
```

The content is **verbatim**: nothing is stripped. Leading indentation is kept, and so is the line break that follows the opening delimiter. The literal above is exactly these bytes:

```
\nUsage: tool [options]\n  -h   show "help"\n
```

If you indent the literal to line up with the surrounding code, that indentation becomes part of the value.

Two restrictions follow from the delimiter rules:

- a `"""` literal cannot end with a `"` — write it as `\"` in a single-line literal instead
- a `"..."` literal cannot span lines; a line break inside one is a parse error

### Escape sequences

The same escapes are recognised in both string forms and in char literals:

| Escape | Byte | Meaning |
|---|---|---|
| `\\` | 0x5C | backslash |
| `\"` | 0x22 | double quote |
| `\'` | 0x27 | single quote |
| `\n` | 0x0A | line feed |
| `\t` | 0x09 | tab |
| `\r` | 0x0D | carriage return |
| `\0` | 0x00 | null |

Any other escape is a compile error, so a Windows path has to double its separators:

```iris
var path = "C:\\Users\\me"c;
```

## Char Literals

A char literal is written with single quotes and has type `C_char`. It uses the escape table
above:

```iris
var letter = 'a';
var newline = '\n';
var quote = '\'';
```

## Global Variables

Variables declared outside of any function are module-level globals:

```iris
var g_global_0 = 0;
mutable g_global_1 = 0;
```

Global `var` values are constant after initialisation. Global `mutable` values can be written by any function.
