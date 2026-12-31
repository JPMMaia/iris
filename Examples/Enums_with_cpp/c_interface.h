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

// The IRIS_META comments give these functions the Iris types of slices and optionals, as in a header that Iris
// exports. Without them, Iris sees structs.

/** IRIS_META v=1 module=c_interface name=sum kind=function */
float c_interface_sum(struct Array_slice_Float32 values, struct Optional_Float32 first);
/** IRIS_META v=1 module=c_interface name=scale kind=function mutable_slices=values */
void c_interface_scale(struct Array_slice_Float32 values, float factor);
/** IRIS_META v=1 module=c_interface name=skip kind=function */
struct Array_slice_Float32 c_interface_skip(struct Array_slice_Float32 values IRIS_LIFETIMEBOUND, uint64_t count);
/** IRIS_META v=1 module=c_interface name=find_kind kind=function */
struct Optional_my_library_shapes_Kind c_interface_find_kind(struct Array_slice_my_library_shapes_Kind kinds, int32_t number);
/** IRIS_META v=1 module=c_interface name=push kind=function */
struct Fixed_capacity_array_Int32_4 c_interface_push(struct Fixed_capacity_array_Int32_4 values, int32_t value);
/** IRIS_META v=1 module=c_interface name=create_track kind=function */
struct my_library_shapes_Track c_interface_create_track(struct Array_slice_Float32 points IRIS_LIFETIMEBOUND);
/** IRIS_META v=1 module=c_interface name=get_maximum_with_iris kind=function */
struct Optional_Float32 c_interface_get_maximum_with_iris(struct Array_slice_Float32 values, struct Optional_Float32 limit);

#ifdef __cplusplus
}
#endif

#endif
