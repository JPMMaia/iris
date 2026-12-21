#ifndef IRIS_BUILTIN
#define IRIS_BUILTIN

#include <stdint.h>
#include <stdbool.h>

// Define IRIS_ENABLE_COUNTED_BY to tell clang how many elements a slice's data points at, so
// -fsanitize=array-bounds and __builtin_dynamic_object_size can use it. The count is declared after
// the pointer, which clang only accepts with -fexperimental-late-parse-attributes.
#if defined(IRIS_ENABLE_COUNTED_BY) && defined(__has_attribute)
#  if __has_attribute(counted_by)
#    define IRIS_COUNTED_BY(count) __attribute__((counted_by(count)))
#  endif
#endif
#ifndef IRIS_COUNTED_BY
#  define IRIS_COUNTED_BY(count)
#endif

// Define IRIS_ENABLE_NULLABILITY to tell clang which pointers may be null: a *T of Iris is never null,
// and an Optional::<*T> may be. 'iris' defines it when it imports a header.
#if defined(IRIS_ENABLE_NULLABILITY) && defined(__clang__)
#  define IRIS_NONNULL _Nonnull
#  define IRIS_NULLABLE _Nullable
#else
#  define IRIS_NONNULL
#  define IRIS_NULLABLE
#endif

// Define IRIS_ENABLE_LIFETIMEBOUND to tell clang which parameters the result of a function may point
// into, so -Wdangling and -Wreturn-stack-address can use it.
#if defined(IRIS_ENABLE_LIFETIMEBOUND) && defined(__has_attribute)
#  if __has_attribute(lifetimebound)
#    define IRIS_LIFETIMEBOUND __attribute__((lifetimebound))
#  endif
#endif
#ifndef IRIS_LIFETIMEBOUND
#  define IRIS_LIFETIMEBOUND
#endif

struct Array_slice_Int8{ int8_t* data IRIS_COUNTED_BY(size); uint64_t size; };
struct Array_slice_Int16{ int16_t* data IRIS_COUNTED_BY(size); uint64_t size; };
struct Array_slice_Int32{ int32_t* data IRIS_COUNTED_BY(size); uint64_t size; };
struct Array_slice_Int64{ int64_t* data IRIS_COUNTED_BY(size); uint64_t size; };
struct Array_slice_Uint8{ uint8_t* data IRIS_COUNTED_BY(size); uint64_t size; };
struct Array_slice_Uint16{ uint16_t* data IRIS_COUNTED_BY(size); uint64_t size; };
struct Array_slice_Uint32{ uint32_t* data IRIS_COUNTED_BY(size); uint64_t size; };
struct Array_slice_Uint64{ uint64_t* data IRIS_COUNTED_BY(size); uint64_t size; };

// A String_view: characters that are not null-terminated in general.
typedef struct String_view{ char const* data IRIS_COUNTED_BY(size); uint64_t size; } String_view;

// A null-terminated string that is never null.
typedef char const* C_string;
// A null-terminated string, or null.
typedef char const* Optional_C_string;

typedef int32_t Decimal1;
typedef int32_t Decimal2;
typedef int32_t Decimal3;
typedef int32_t Decimal4;
typedef int32_t Decimal5;
typedef int32_t Decimal6;
typedef int64_t Decimal7;
typedef int64_t Decimal8;
typedef int64_t Decimal9;
typedef int64_t Decimal10;
typedef int64_t Decimal11;
typedef int64_t Decimal12;
typedef int64_t Decimal13;
typedef int64_t Decimal14;
typedef int64_t Decimal15;
typedef int64_t Decimal16;
typedef int64_t Decimal17;
typedef int64_t Decimal18;

#endif
