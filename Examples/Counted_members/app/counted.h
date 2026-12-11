#ifndef COUNTED_H
#define COUNTED_H

#include <stddef.h>

// Upstream clang accepts counted_by on a struct member whose count is declared before it.
typedef struct Buffer
{
    size_t count;
    int* values __attribute__((counted_by(count)));
} Buffer;

typedef struct Signed_buffer
{
    int count;
    int* values __attribute__((counted_by(count)));
} Signed_buffer;

#endif
