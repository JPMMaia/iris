#include "c_interface.h"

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
