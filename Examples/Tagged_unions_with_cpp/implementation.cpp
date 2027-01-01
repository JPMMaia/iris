#include "c_interface.h"

#include <cstddef>

#include <my_library/shapes.hpp>

namespace shapes = my_library::shapes;

static_assert(offsetof(my_library_shapes_Shape, tag) == 0, "The tag comes first.");
static_assert(offsetof(my_library_shapes_Shape, value) == 4, "The members come after the tag.");
static_assert(offsetof(my_library_shapes_Command, value) == 8, "The members are aligned.");

extern "C" float cpp_get_area(my_library_shapes_Shape shape)
{
    switch (shape.tag)
    {
    case my_library_shapes_Shape_tag_none: return 0.0f;
    case my_library_shapes_Shape_tag_circle: return shape.value.circle * shape.value.circle * 3.0f;
    case my_library_shapes_Shape_tag_box: return shape.value.box.width * shape.value.box.height;
    }
    return -1.0f;
}

extern "C" my_library_shapes_Shape cpp_create_circle(float radius)
{
    my_library_shapes_Shape shape = {};
    shape.tag = my_library_shapes_Shape_tag_circle;
    shape.value.circle = radius;
    return shape;
}

extern "C" void cpp_make_box(my_library_shapes_Shape* shape)
{
    *shape = shapes::create_box(5.0f);
}

extern "C" my_library_shapes_Small cpp_double_small(my_library_shapes_Small small)
{
    if (small.tag == my_library_shapes_Small_tag_number)
        small.value.number *= 2;
    return small;
}

extern "C" my_library_shapes_Command cpp_move_down(my_library_shapes_Command command)
{
    if (command.tag == my_library_geometry_Command_kind_Move_to)
        command.value.Move_to.y += 1;
    return command;
}

extern "C" my_library_shapes_Value cpp_create_value(int32_t member)
{
    static int32_t numbers[] = { 4, 5, 6 };

    my_library_shapes_Value value = {};
    value.tag = static_cast<my_library_shapes_Value_tag>(member);
    switch (value.tag)
    {
    case my_library_shapes_Value_tag_integer:
        value.value.integer = 1234567890123;
        break;
    case my_library_shapes_Value_tag_integers:
        value.value.integers = { numbers, 3 };
        break;
    case my_library_shapes_Value_tag_maybe:
        value.value.maybe = { 2.5, true };
        break;
    case my_library_shapes_Value_tag_pointer:
        value.value.pointer = &numbers[1];
        break;
    case my_library_shapes_Value_tag_numbers:
        value.value.numbers[2] = 9;
        break;
    case my_library_shapes_Value_tag_shape:
        value.value.shape = cpp_create_circle(4.0f);
        break;
    }
    return value;
}

extern "C" my_library_shapes_Scene cpp_create_scene(void)
{
    static my_library_shapes_Shape shapes[] = { cpp_create_circle(1.0f), cpp_create_circle(2.0f) };

    my_library_shapes_Scene scene = {};
    scene.second = cpp_create_circle(3.0f);
    scene.shapes = { shapes, 2 };
    return scene;
}

extern "C" my_library_shapes_Shape cpp_create_unknown(void)
{
    my_library_shapes_Shape shape = {};
    shape.tag = static_cast<my_library_shapes_Shape_tag>(100);
    return shape;
}

extern "C" float cpp_get_area_with_iris(float radius)
{
    shapes::Shape const shape = cpp_create_circle(radius);
    return shapes::get_area(shape);
}

extern "C" int32_t cpp_double_small_with_iris(int16_t number)
{
    shapes::Small small = {};
    small.tag = my_library_shapes_Small_tag_number;
    small.value.number = number;
    shapes::Small const result = shapes::double_small(small);
    return result.tag == my_library_shapes_Small_tag_number ? result.value.number : -1;
}

extern "C" int64_t cpp_move_right_with_iris(int64_t x)
{
    shapes::Command command = {};
    command.tag = my_library_geometry_Command_kind_Move_to;
    command.value.Move_to = { x, 2, 3 };
    shapes::Command const result = shapes::move_right(command);
    return result.value.Move_to.x * 100 + result.value.Move_to.y * 10 + result.value.Move_to.z;
}

extern "C" My_choice cpp_choose(uint8_t value)
{
    My_choice choice = {};
    choice.tag = My_choice_tag_yes;
    choice.value.yes = value;
    return choice;
}

extern "C" void cpp_move_particle(my_library_shapes_Particle* particle)
{
    particle->position[2] += 5.0f;
    particle->wide.tag = my_library_shapes_Wide_tag_vector;
    particle->wide.value.vector = particle->position;
}

extern "C" void cpp_fill_wide(my_library_shapes_Wide* wide)
{
    static_assert(offsetof(my_library_shapes_Wide, value) == 16, "The vector is aligned to 16 bytes.");
    wide->tag = my_library_shapes_Wide_tag_byte;
    wide->value.byte = 200;
}

extern "C" uint64_t cpp_size_of_wide(void) { return sizeof(my_library_shapes_Wide); }
extern "C" uint64_t cpp_size_of_shape(void) { return sizeof(my_library_shapes_Shape); }
extern "C" uint64_t cpp_size_of_small(void) { return sizeof(my_library_shapes_Small); }
extern "C" uint64_t cpp_size_of_command(void) { return sizeof(my_library_shapes_Command); }
extern "C" uint64_t cpp_size_of_value(void) { return sizeof(my_library_shapes_Value); }
extern "C" uint64_t cpp_size_of_scene(void) { return sizeof(my_library_shapes_Scene); }

extern "C" uint64_t cpp_size_of_target_or_numbers(void) { return sizeof(my_library_shapes_Target_or_numbers); }

extern "C" my_library_shapes_Number cpp_create_number(int32_t value)
{
    my_library_shapes_Number number = {};
    number.first = value;
    return number;
}

extern "C" my_library_shapes_Target_or_numbers cpp_create_numbers(void)
{
    static my_library_shapes_Number numbers[] = { cpp_create_number(1), cpp_create_number(20) };

    my_library_shapes_Target_or_numbers value = {};
    value.second = { numbers, 2 };
    return value;
}

extern "C" int64_t cpp_sum_target(my_library_shapes_Target_or_numbers value)
{
    return value.first.x + value.first.y + value.first.z;
}

extern "C" float cpp_get_second_with_iris(float value)
{
    shapes::Number number = {};
    number.second = value;
    return shapes::get_second(number);
}
