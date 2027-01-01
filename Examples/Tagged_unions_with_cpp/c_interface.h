#ifndef C_INTERFACE
#define C_INTERFACE

// Generated from shapes.iris.
#include <my_library/shapes.h>

#ifdef __cplusplus
extern "C" {
#endif

float cpp_get_area(struct my_library_shapes_Shape shape);
struct my_library_shapes_Shape cpp_create_circle(float radius);
void cpp_make_box(struct my_library_shapes_Shape* _Nonnull shape);
struct my_library_shapes_Small cpp_double_small(struct my_library_shapes_Small small);
struct my_library_shapes_Command cpp_move_down(struct my_library_shapes_Command command);
struct my_library_shapes_Value cpp_create_value(int32_t member);
struct my_library_shapes_Scene cpp_create_scene(void);
struct my_library_shapes_Shape cpp_create_unknown(void);

// They call the functions of shapes.iris.
float cpp_get_area_with_iris(float radius);
int32_t cpp_double_small_with_iris(int16_t number);
int64_t cpp_move_right_with_iris(int64_t x);

uint64_t cpp_size_of_shape(void);
uint64_t cpp_size_of_small(void);
uint64_t cpp_size_of_command(void);
uint64_t cpp_size_of_value(void);
uint64_t cpp_size_of_scene(void);
uint64_t cpp_size_of_wide(void);
struct My_choice cpp_choose(uint8_t value);
void cpp_move_particle(struct my_library_shapes_Particle* _Nonnull particle);
void cpp_fill_wide(struct my_library_shapes_Wide* _Nonnull wide);

uint64_t cpp_size_of_target_or_numbers(void);
union my_library_shapes_Number cpp_create_number(int32_t value);
union my_library_shapes_Target_or_numbers cpp_create_numbers(void);
int64_t cpp_sum_target(union my_library_shapes_Target_or_numbers value);
float cpp_get_second_with_iris(float value);

#ifdef __cplusplus
}
#endif

#endif
