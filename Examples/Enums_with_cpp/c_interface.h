#ifndef C_INTERFACE
#define C_INTERFACE

// Generated from shapes.iris.
#include <my_library/shapes.h>

#ifdef __cplusplus
extern "C" {
#endif

int32_t get_number(my_library_shapes_Kind kind);
my_library_shapes_Kind next_kind(my_library_shapes_Kind kind);
struct my_library_shapes_Holder create_holder(my_library_shapes_Kind kind);
union my_library_shapes_Payload create_payload(float width);

#ifdef __cplusplus
}
#endif

#endif
