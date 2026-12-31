#include "c_interface.h"

#include <my_library/shapes.hpp>

extern "C" my_library_shapes_Kind next_kind(my_library_shapes_Kind kind)
{
    switch (kind)
    {
    case my_library_shapes_Kind_Circle: return my_library_shapes_Kind_Box;
    case my_library_shapes_Kind_Box: return my_library_shapes_Kind_Both;
    case my_library_shapes_Kind_Both: return my_library_shapes_Kind_Flag;
    case my_library_shapes_Kind_Flag: return my_library_shapes_Kind_Negative;
    case my_library_shapes_Kind_Negative: return my_library_shapes_Kind_Hexadecimal;
    case my_library_shapes_Kind_Hexadecimal: return my_library_shapes_Kind_Circle;
    }
    return my_library_shapes_Kind_Circle;
}

extern "C" my_library_shapes_Holder create_holder(my_library_shapes_Kind kind)
{
    my_library_shapes_Holder holder = {};
    holder.kind = kind;
    holder.maybe_kind.value = next_kind(kind);
    holder.maybe_kind.has_value = true;
    return holder;
}

extern "C" my_library_shapes_Payload create_payload(float width)
{
    my_library_shapes_Payload payload = {};
    payload.box.width = width;
    return payload;
}

// -100 if C++ does not know the value under any of its names.
extern "C" int32_t get_number(my_library_shapes_Kind kind)
{
    switch (kind)
    {
    case my_library_shapes_Kind_Circle:
    case my_library_shapes_Kind_Box:
    case my_library_shapes_Kind_Both:
    case my_library_shapes_Kind_Flag:
    case my_library_shapes_Kind_Negative:
    case my_library_shapes_Kind_Hexadecimal:
        return static_cast<int32_t>(kind);
    }
    return -100;
}

extern "C" float c_interface_sum(Array_slice_Float32 values, Optional_Float32 first)
{
    float result = first.has_value ? first.value : 0.0f;
    for (uint64_t index = 0; index < values.size; ++index)
        result += values.data[index];
    return result;
}

extern "C" void c_interface_scale(Array_slice_Float32 values, float factor)
{
    for (uint64_t index = 0; index < values.size; ++index)
        values.data[index] *= factor;
}

extern "C" Array_slice_Float32 c_interface_skip(Array_slice_Float32 values, uint64_t count)
{
    return { values.data + count, values.size - count };
}

extern "C" Optional_my_library_shapes_Kind c_interface_find_kind(Array_slice_my_library_shapes_Kind kinds, int32_t number)
{
    Optional_my_library_shapes_Kind result = {};
    for (uint64_t index = 0; index < kinds.size; ++index)
    {
        if (static_cast<int32_t>(kinds.data[index]) == number)
        {
            result.value = kinds.data[index];
            result.has_value = true;
        }
    }
    return result;
}

extern "C" Fixed_capacity_array_Int32_4 c_interface_push(Fixed_capacity_array_Int32_4 values, int32_t value)
{
    values.values[values.length] = value;
    values.length += 1;
    return values;
}

extern "C" my_library_shapes_Track c_interface_create_track(Array_slice_Float32 points)
{
    my_library_shapes_Track track = {};
    track.points = points;
    track.limit.value = 5.0f;
    track.limit.has_value = true;
    track.recent = c_interface_push(track.recent, 7);
    return track;
}

extern "C" Optional_Float32 c_interface_get_maximum_with_iris(Array_slice_Float32 values, Optional_Float32 limit)
{
    return my_library::shapes::get_maximum(values, limit);
}
