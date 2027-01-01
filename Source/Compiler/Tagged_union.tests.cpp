#include <catch2/catch_test_macros.hpp>

import std;
import iris.compiler.diagnostic;
import iris.core;

namespace iris::compiler
{
    // Defined in Validation.tests.cpp.
    std::pmr::vector<iris::compiler::Diagnostic> validate_module_text(
        std::string_view input_text,
        std::span<std::string_view const> input_dependencies_text
    );

    // Defined in Validation.tests.cpp.
    std::pmr::vector<Diagnostic> parse_and_collect_parser_diagnostics(std::string_view input_text);

    // Defined in Validation_code_generation.tests.cpp.
    void test_generate_code(std::string_view input_text);
    std::string generate_code(std::string_view input_text, bool debug);

    // The declarations that the tests use. The text of a test starts at line 1.
    static constexpr std::string_view g_declarations = R"(
struct Box
{
    width: Float32 = 1.0f32;
    height: Float32 = 2.0f32;
}

tagged_union Shape
{
    none;
    circle: Float32;
    box: Box;
}

export function create() -> (shape: Shape);
export function use(value: Float32) -> ();
)";

    static std::string create_module_text(std::string_view const input_text, std::string_view const safety_level)
    {
        // On one line, so that the lines of the test start at 1.
        std::string declarations{ g_declarations };
        std::replace(declarations.begin(), declarations.end(), '\n', ' ');
        return std::format("@memory_safety(\"{}\") module Test; {}{}", safety_level, declarations, input_text);
    }

    // Each expected diagnostic is "<line>: <message>", in the order they are reported.
    static void test_tagged_union(
        std::string_view const input_text,
        std::vector<std::string> const& expected_diagnostics,
        std::string_view const safety_level = "checked"
    )
    {
        std::string const text = create_module_text(input_text, safety_level);

        REQUIRE(parse_and_collect_parser_diagnostics(text).empty());

        std::vector<std::string> actual_diagnostics;
        for (Diagnostic const& diagnostic : validate_module_text(text, {}))
            actual_diagnostics.push_back(std::format("{}: {}", diagnostic.range.start.line, std::string_view{diagnostic.message}));

        CHECK(actual_diagnostics == expected_diagnostics);
    }

    static void test_accepted_tagged_union(std::string_view const input_text)
    {
        test_tagged_union(input_text, {});
        test_generate_code(create_module_text(input_text, "checked"));
    }

    // ---- Declarations ----

    TEST_CASE("Tagged unions report invalid declarations", "[Validation][Tagged_union]")
    {
        test_tagged_union(R"(
tagged_union Duplicate
{
    first: Int32;
    first: Float32;
}

tagged_union Reserved
{
    tag: Int32;
}

tagged_union No_data
{
    first;
    second;
}

tagged_union Empty
{
}

enum Taken_tag
{
    a,
}

tagged_union Taken
{
    a: Int32;
}
)",
            {
                "5: Duplicate enum value name 'Duplicate_tag.first'.",
                "10: The tagged union 'Reserved' cannot have a member named 'tag', because '.tag' reads which member is active.",
                "13: The tagged union 'No_data' needs a member that has a type. Use an enum if no member carries data.",
                "19: The tagged union 'Empty' needs a member that has a type. Use an enum if no member carries data.",
                "28: Duplicate declaration name 'Taken_tag'.",
            }
        );

        test_tagged_union(R"(
tagged_union Unknown_type
{
    first: Missing;
}
)",
            {
                "4: Type 'Missing' does not exist.",
            }
        );
    }

    TEST_CASE("Tagged unions with an existing enum need a member for each value", "[Validation][Tagged_union]")
    {
        test_tagged_union(R"(
enum Kind
{
    a,
    b = 4,
    c,
}

enum Repeated
{
    a = 1,
    b = 1,
}

tagged_union Good: Kind
{
    c: Int32;
    b;
    a;
}

tagged_union Missing_members: Kind
{
    b: Int32;
}

tagged_union Extra_member: Kind
{
    a: Int32;
    b;
    c;
    d: Int32;
}

tagged_union Repeated_member: Kind
{
    a: Int32;
    b;
    c;
    c;
}

tagged_union Repeated_value: Repeated
{
    a: Int32;
    b;
}

tagged_union Not_an_enum: Int32
{
    a: Int32;
}

tagged_union Not_an_enum_either: Box
{
    a: Int32;
}
)",
            {
                "22: The tagged union 'Missing_members' has no member for 'Kind.a' and 'Kind.c'.",
                "32: The enum 'Kind' has no value named 'd'.",
                "40: Duplicate tagged union member name 'Repeated_member.c'.",
                "43: The enum 'Repeated' cannot be a tag, because 'a' and 'b' have the same value.",
                "49: The tag of the tagged union 'Not_an_enum' must be an enum.",
                "54: The tag of the tagged union 'Not_an_enum_either' must be an enum.",
            }
        );
    }

    // ---- Creating ----

    TEST_CASE("Tagged unions accept one member or the default of the first one", "[Validation][Tagged_union]")
    {
        test_accepted_tagged_union(R"(
struct Holder
{
    first: Shape = {};
    second: Shape = { circle: 2.0f32 };
}

var g_shape: Shape = { box: { width: 3.0f32 } };

using Alias = Shape;

function run() -> (result: Shape)
{
    var a: Shape = {};
    var b: Shape = { none: {} };
    var c: Alias = { circle: 1.0f32 };
    mutable d: Shape = { box: {} };
    d = { box: { height: 2.0f32 } };
    d = c;
    use(g_shape.box.width);
    var holder: Holder = { second: { none: {} } };
    return { circle: holder.second.circle };
}
)");
    }

    TEST_CASE("Tagged unions report values that cannot be created", "[Validation][Tagged_union]")
    {
        test_tagged_union(R"(
tagged_union Pointer
{
    address: *Int32;
    none;
}

function run() -> ()
{
    var a: Shape = { circle: 1.0f32, box: {} };
    var b: Shape = { square: 1.0f32 };
    var c: Shape = { circle: 1 };
    var d: Shape = { none: 1 };
    var e: Shape = { none: { a: 1 } };
    var f: Shape = zero_initialized {};
    var g: Shape = uninitialized {};
    var h: Shape = explicit { circle: 1.0f32 };
    var i: Shape = 1.0f32;
    var j: Shape = { circle: {} };
    var k: Pointer = {};
}
)",
            {
                "10: Only one member of the tagged union 'Shape' can have a value.",
                "11: 'Shape.square' does not exist.",
                "12: Cannot assign value of type 'Int32' to member 'Shape.circle' of type 'Float32'.",
                "13: 'Shape.none' carries no data. Write '{ none: {} }'.",
                "14: 'Shape.none' carries no data. Write '{ none: {} }'.",
                "15: A tagged union can only be created with '{ member: value }', or with '{}' for its first member.",
                "16: A tagged union can only be created with '{ member: value }', or with '{}' for its first member.",
                "17: A tagged union can only be created with '{ member: value }', or with '{}' for its first member.",
                "18: Expression type 'Float32' does not match expected type 'Shape'.",
                "20: '{}' makes a pointer null. Give it a value, use Optional::<*T>, or do it in an unsafe block.",
            }
        );
    }

    // ---- Reading and writing ----

    TEST_CASE("Tagged unions accept reading the tag and the members", "[Validation][Tagged_union]")
    {
        test_accepted_tagged_union(R"(
function run(shape: Shape, pointer: *mutable Shape) -> (result: Shape_tag)
    where pointer is_invalidated
{
    if shape.tag == Shape.circle
    {
        use(shape.circle);
    }
    use(pointer->box.width);
    use(create().circle);
    pointer->circle = 2.0f32;
    pointer->box.width += 2.0f32;
    *pointer = { none: {} };
    mutable copy = shape;
    copy.circle = 1.0f32;
    var kind: Shape_tag = Shape.box;
    if pointer->tag == kind
    {
        return Shape_tag.none;
    }
    return shape.tag;
}
)");
    }

    TEST_CASE("Tagged unions report invalid accesses", "[Validation][Tagged_union]")
    {
        test_tagged_union(R"(
function run(shape: Shape, pointer: *mutable Shape) -> ()
{
    mutable copy = shape;
    copy.tag = Shape.circle;
    pointer->tag = Shape.circle;
    shape.circle = 1.0f32;
    var a = shape.none;
    var b = pointer->none;
    var c = shape.square;
    var d = pointer->square;
    var e = Shape.square;
    var f = Shape.tag;
    var g: Int32 = Shape.circle;
    var h: Float32 = Shape.circle;
    var i = &shape.circle;
    var j = &pointer->box.width;
    var k = &shape.tag;
    var l = &pointer->tag;
}
)",
            {
                "5: The tag of a tagged union can only be read. Assign the whole tagged union, as in 'shape = { circle: 2.0f32 }', to change the active member.",
                "6: The tag of a tagged union can only be read. Assign the whole tagged union, as in 'shape = { circle: 2.0f32 }', to change the active member.",
                "7: Cannot modify non-mutable value.",
                "8: 'Shape.none' carries no data. Compare '.tag' with 'Shape.none' instead.",
                "9: 'Shape.none' carries no data. Compare '.tag' with 'Shape.none' instead.",
                "10: Member 'square' does not exist in the type 'Shape'.",
                "11: Member 'square' does not exist in the type 'Shape'.",
                "12: Member 'square' does not exist in the type 'Shape'.",
                "13: Member 'tag' does not exist in the type 'Shape'.",
                "14: Expression type 'Shape_tag' does not match expected type 'Int32'.",
                "15: Expression type 'Shape_tag' does not match expected type 'Float32'.",
                "18: Cannot take the address of the tag of a tagged union. Copy the tag instead.",
                "19: Cannot take the address of the tag of a tagged union. Copy the tag instead.",
            }
        );
    }

    // ---- Switch ----

    TEST_CASE("A switch over a tagged union binds the member of its case", "[Validation][Tagged_union][Switch_expression]")
    {
        test_accepted_tagged_union(R"(
function area(shape: Shape) -> (result: Float32)
{
    switch shape
    {
    case Shape.none:
        return 0.0f32;
    case Shape.circle as radius:
        return radius * radius;
    case Shape.box as box:
        return box.width * box.height;
    }
}

function change(shape: *mutable Shape) -> ()
{
    switch shape
    {
    case Shape.none:
    case Shape_tag.box:
        break;
    case Shape.circle as radius:
        *radius = 2.0f32;
    }
    switch *shape
    {
    case Shape.box as box:
        use(box.width);
    default:
    }
}

lambda Getter() -> (value: Float32);

function lambdas(shape: Shape) -> ()
{
    switch create()
    {
    case Shape.circle as radius:
    {
        var get: Getter = lambda() => radius;
        use(get());
        break;
    }
    case Shape.box as radius:
        use(radius.width);
        break;
    case Shape.none:
    }
}
)");
    }

    TEST_CASE("A switch over a tagged union reports invalid cases", "[Validation][Tagged_union][Switch_expression]")
    {
        test_tagged_union(R"(
function run(shape: Shape, pointer: *Shape, radius: Float32) -> ()
{
    switch shape
    {
    case Shape.circle as value:
    }
    switch pointer
    {
    case Shape.circle:
    case Shape.none:
    case Shape.circle:
    default:
    }
    switch shape
    {
    case Shape.none as nothing:
        break;
    case Shape.circle as radius:
        use(1.0f32);
    case Shape.box as box:
        use(box.width);
        use(box);
        break;
    }
    switch pointer
    {
    case Shape.circle as value:
        use(*value);
        break;
    default:
    }
    switch shape
    {
    case Shape.circle as value:
        value = 2.0f32;
        break;
    case 1:
    default:
    }
}
)",
            {
                "4: The switch has no case for 'Shape.none' and 'Shape.box'. Add the missing cases, or a 'default:' case.",
                "12: This value already has a case on line 10.",
                "17: 'Shape.none' carries no data, so its case cannot have 'as nothing'.",
                "19: Duplicate variable name 'radius'.",
                "21: The case before this one goes on here, and then 'box' may not be the active member. End that case with 'break;'.",
                "23: Argument 0 type is 'Float32' but 'Box' was provided.",
                "36: Cannot modify non-mutable value.",
                "38: Switch case value type 'Int32' does not match switch condition type 'Shape_tag'.",
            }
        );

        test_tagged_union(R"(
function run(shape: Shape) -> ()
{
    switch shape
    {
    case Shape.circle as value:
        break;
    default:
        use(value);
    }
}
)",
            {
                "9: Variable 'value' does not exist.",
            }
        );

        test_tagged_union(R"(
function run(shape: Shape) -> ()
{
    switch shape
    {
    case Shape.square:
    default:
    }
}
)",
            {
                "6: Member 'square' does not exist in the type 'Shape'.",
            }
        );
    }

    TEST_CASE("Pointers in the members of a tagged union keep where they point", "[Validation][Tagged_union][Lifetimes]")
    {
        test_tagged_union(R"(
tagged_union Text
{
    none;
    view: Array_slice::<Int32>;
}

function get_view() -> (result: Array_slice::<Int32>)
{
    var values: Constant_array::<Int32, 2> = [1, 2];
    var text: Text = { view: values };
    switch text
    {
    case Text.view as view:
        return view;
    default:
        return {};
    }
}
)",
            {
                "15: Returning a pointer to local variable 'values', which is destroyed when the function returns.",
            }
        );
    }

    // ---- Pointers into members ----

    static std::string dead_message(std::uint32_t const line, std::string_view const name, std::string_view const target, std::uint32_t const assignment_line)
    {
        return std::format("{}: '{}' may point into a member of {} that is no longer active after the assignment on line {}. Get it again after the assignment.", line, name, target, assignment_line);
    }

    static std::string missing_clause_message(std::uint32_t const line, std::string_view const name)
    {
        return std::format("{}: This can change the active member of a tagged union, and callers may have pointers to the old one. Add 'where {} is_invalidated' to this function, so that they get them again.", line, name);
    }

    TEST_CASE("Assigning a tagged union invalidates the pointers into its members", "[Validation][Tagged_union][Lifetimes]")
    {
        test_tagged_union(R"(
function get_circle(shape: *mutable Shape) -> (circle: *mutable Float32)
{
    return &shape->circle;
}
function run() -> ()
{
    mutable shape: Shape = { circle: 1.0f32 };
    mutable pointer = &shape.circle;
    use(*pointer);
    shape = { circle: 2.0f32 };
    use(*pointer);
    pointer = &shape.circle;
    use(*pointer);
    pointer = get_circle(&shape);
    shape = {};
    use(*pointer);
    var whole = &shape;
    shape = { circle: 3.0f32 };
    use(whole->circle);
    var width = &shape.box.width;
    *whole = {};
    use(*width);
}
)",
            {
                dead_message(12, "pointer", "'shape'", 11),
                dead_message(17, "pointer", "'shape'", 16),
                dead_message(23, "width", "'shape'", 22),
            }
        );
    }

    TEST_CASE("Assigning a member of a tagged union keeps the pointers into it", "[Validation][Tagged_union][Lifetimes]")
    {
        test_accepted_tagged_union(R"(
struct Holder
{
    first: Shape = {};
    second: Shape = {};
    count: Float32 = 0.0f32;
}
function run() -> ()
{
    mutable shape: Shape = { box: {} };
    var width = &shape.box.width;
    shape.box = { width: 2.0f32 };
    shape.box.height = 3.0f32;
    use(*width);

    mutable holder: Holder = {};
    var circle = &holder.first.circle;
    var count = &holder.count;
    holder.second = { none: {} };
    use(*circle);
    holder.first = {};
    use(*count);

    var values: Constant_array::<Shape, 2> = [{ circle: 1.0f32 }, {}];
    var copy = values[0].circle;
    use(copy);
}
)");
    }

    TEST_CASE("Assigning what contains a tagged union invalidates the pointers into its members", "[Validation][Tagged_union][Lifetimes]")
    {
        test_tagged_union(R"(
struct Holder
{
    first: Shape = {};
    shapes: Array_slice::<mutable Shape> = {};
}
function whole() -> ()
{
    mutable holder: Holder = {};
    var circle = &holder.first.circle;
    holder = {};
    use(*circle);
}
function element(shapes: Array_slice::<mutable Shape>) -> ()
    where shapes is_invalidated
{
    var circle = &shapes[0u64].circle;
    shapes[1u64] = {};
    use(*circle);
}
function behind_pointer(holder: *mutable Holder) -> ()
    where holder is_invalidated
{
    var circle = &holder->shapes[0u64].circle;
    holder->first = {};
    use(*circle);
    holder->shapes[0u64] = {};
    use(*circle);
}
function loop() -> ()
{
    mutable shape: Shape = { circle: 1.0f32 };
    var circle = &shape.circle;
    for index in 0 to 3
    {
        use(*circle);
        shape = { circle: 2.0f32 };
    }
}
)",
            {
                dead_message(12, "circle", "'holder'", 11),
                dead_message(19, "circle", "'shapes'", 18),
                dead_message(28, "circle", "'holder->shapes'", 27),
                dead_message(36, "circle", "'shape'", 37),
            }
        );
    }

    TEST_CASE("Functions say that they change the active member of what a parameter points to", "[Validation][Tagged_union][Lifetimes]")
    {
        test_tagged_union(R"(
struct Holder
{
    shape: Shape = {};
}
function missing(shape: *mutable Shape) -> ()
{
    *shape = {};
    *shape = { none: {} };
}
function missing_member(holder: *mutable Holder) -> ()
{
    holder->shape = {};
}
function replace(shape: *mutable Shape) -> ()
    where shape is_invalidated
{
    *shape = {};
}
function missing_call(holder: *mutable Holder) -> ()
{
    replace(&holder->shape);
}
function change_member(shape: *mutable Shape) -> ()
{
    shape->circle = 1.0f32;
}
function in_unsafe(shape: *mutable Shape) -> ()
{
    unsafe
    {
        *shape = {};
    }
}
function run(shape: *mutable Shape, circle: *Float32) -> ()
    where shape is_invalidated
{
    use(*circle);
    replace(shape);
}
function call() -> ()
{
    mutable shape: Shape = { circle: 1.0f32 };
    var circle = &shape.circle;
    change_member(&shape);
    use(*circle);
    run(&shape, circle);
    replace(&shape);
    use(*circle);
}
)",
            {
                missing_clause_message(8, "shape"),
                missing_clause_message(13, "holder"),
                "22: 'replace' invalidates what was obtained from 'holder'. Add 'where holder is_invalidated' to this function, so that its callers know.",
                "47: The argument 'circle' may point into 'shape', which 'run' invalidates. Pass a copy, or add 'where circle is_invalidated' to 'run' if it does not use 'circle' afterwards.",
                "49: 'circle' may point into 'shape', which 'run' invalidated on line 47. Get it again after the call.",
            }
        );
    }

    TEST_CASE("The results of calls only die when their type can be in a tagged union", "[Validation][Tagged_union][Lifetimes]")
    {
        test_tagged_union(R"(
struct Unit
{
    health: Int32 = 1;
}
struct State
{
    shape: Shape = {};
    unit: Unit = {};
    name: C_string = ""c;
}
struct View
{
    width: Optional::<*Float32> = null;
}
function get_unit(state: *State) -> (unit: *Unit);
function get_name(state: *State) -> (name: C_string);
function get_box(state: *State) -> (box: *Box);
function get_view(state: *State) -> (view: View);
function read(value: Int32) -> ();
function read_name(value: C_string) -> ();
function read_view(value: View) -> ();
function run(state: *mutable State) -> ()
    where state is_invalidated
{
    var unit = get_unit(state);
    var name = get_name(state);
    var box = get_box(state);
    var view = get_view(state);
    state->shape = {};
    read(unit->health);
    read_name(name);
    use(box->width);
    read_view(view);
}
)",
            {
                dead_message(33, "box", "'state->shape'", 30),
                dead_message(34, "view", "'state->shape'", 30),
            }
        );
    }

    TEST_CASE("A case of a switch over a pointer binds a pointer to the member", "[Validation][Tagged_union][Lifetimes]")
    {
        test_tagged_union(R"(
function run(shape: *mutable Shape) -> ()
    where shape is_invalidated
{
    switch shape
    {
    case Shape.circle as radius:
        *radius = 2.0f32;
        *shape = { box: {} };
        use(*radius);
        break;
    default:
    }
}
function read_only(shape: *Shape) -> ()
{
    switch shape
    {
    case Shape.circle as radius:
        *radius = 2.0f32;
    default:
    }
}
function local() -> (result: *Float32)
{
    mutable shape: Shape = { circle: 1.0f32 };
    switch &shape
    {
    case Shape.circle as radius:
        return radius;
    default:
        return &shape.circle;
    }
}
function by_value() -> ()
{
    mutable shape: Shape = { circle: 1.0f32 };
    switch shape
    {
    case Shape.circle as radius:
        shape = { box: {} };
        use(radius);
    default:
    }
}
)",
            {
                dead_message(10, "radius", "'shape'", 9),
                "20: Cannot modify non-mutable value.",
                "30: Returning a pointer to local variable 'shape', which is destroyed when the function returns.",
                "32: Returning a pointer to local variable 'shape', which is destroyed when the function returns.",
            }
        );
    }

    // ---- Owned members ----

    static constexpr std::string_view g_owned_declarations = R"(
struct Set
{
    values: Array_slice::<owned Int32> = {};
}

tagged_union Text
{
    none;
    characters: Array_slice::<owned Int32>;
    pointer: *owned Int32;
    set: Set;
    count: Int32;
}

export function create_characters() -> (value: Array_slice::<owned Int32>);
export function destroy_characters(value: Array_slice::<owned Int32>) -> ();
export function destroy_pointer(value: *owned Int32) -> ();
export function destroy_set(value: Set) -> ();
export function create_text() -> (value: Text);
export function destroy_text(value: Text) -> ();
export function read(value: Array_slice::<Int32>) -> ();
export function read_pointer(value: *Int32) -> ();
export function read_set(value: *Set) -> ();
export function read_text(value: *Text) -> ();
)";

    static std::string create_owned_text(std::string_view const input_text)
    {
        std::string declarations{ g_owned_declarations };
        std::replace(declarations.begin(), declarations.end(), '\n', ' ');
        return declarations + std::string{ input_text };
    }

    TEST_CASE("A tagged union with owned members owns memory", "[Validation][Tagged_union][Ownership]")
    {
        test_accepted_tagged_union(create_owned_text(R"(
function free_text(text: Text) -> ()
{
    switch move text
    {
    case Text.none:
        break;
    case Text.characters as characters:
        destroy_characters(move characters);
        break;
    case Text.pointer as pointer:
        destroy_pointer(move pointer);
        break;
    case Text.set as set:
        destroy_set(move set);
        break;
    case Text.count:
    }
}
function borrow() -> ()
{
    var text: Text = { characters: create_characters() };
    defer destroy_text(move text);
    switch text
    {
    case Text.characters as characters:
        read(characters);
        break;
    case Text.pointer as pointer:
        read_pointer(pointer);
        break;
    default:
    }
    switch &text
    {
    case Text.set as set:
        read_set(set);
        break;
    default:
    }
    read_text(&text);
}
function take_result() -> (value: Array_slice::<owned Int32>)
{
    switch create_text()
    {
    case Text.none:
    case Text.count:
        return {};
    case Text.characters as characters:
        return move characters;
    case Text.pointer as pointer:
        destroy_pointer(move pointer);
        return {};
    case Text.set as set:
        destroy_set(move set);
        return {};
    }
}
)"));
    }

    TEST_CASE("Owned members of tagged unions are not copied or lost", "[Validation][Tagged_union][Ownership]")
    {
        test_tagged_union(create_owned_text(R"(
function copies(text: Text) -> ()
{
    var copy = text;
    var characters = text.characters;
    switch text
    {
    case Text.characters as value:
        destroy_characters(value);
        break;
    case Text.set as set:
        break;
    default:
    }
    destroy_text(move text);
}
function ignores(text: Text) -> ()
{
    switch move text
    {
    case Text.characters:
        break;
    default:
    }
}
function never_freed() -> ()
{
    var text: Text = { characters: create_characters() };
}
function binding_never_freed(text: Text) -> ()
{
    switch move text
    {
    case Text.none:
    case Text.count:
        break;
    case Text.characters as characters:
        destroy_characters(move characters);
        break;
    case Text.pointer as pointer:
        break;
    case Text.set as set:
        destroy_set(move set);
    }
}
function used_after_move(text: Text) -> ()
{
    destroy_text(move text);
    switch text
    {
    case Text.count as count:
        break;
    default:
    }
}
)"),
            {
                "4: 'text' owns memory, so it cannot be copied. Use 'move text' to hand it over, or store it in a type without 'owned' to borrow it.",
                "5: This value owns memory, so it cannot be copied. Use 'take(&place)' from 'iris.memory' to move it out, or store it in a type without 'owned' to borrow it.",
                "9: Argument 0 type is 'Array_slice::<owned Int32>' but 'Array_slice::<mutable Int32>' was provided.",
                "11: 'Text.set' owns memory, so 'as set' cannot copy it. Use 'switch &value' to get a pointer to it, or 'switch move value' to take it.",
                "19: The 'default:' case ignores 'Text.pointer' and 'Text.set', so the memory that they own is never freed. Add cases that take them.",
                "21: This case ignores 'Text.characters', which owns memory, so it is never freed. Use 'case Text.characters as value:', and move the value to the function that frees it.",
                "28: 'text' owns memory that is not freed when its scope ends. Move it to the function that frees it, or to a new owner.",
                "40: 'pointer' owns memory that is not freed when its scope is left on line 41. Move it to the function that frees it, or to a new owner.",
                "49: 'text' was moved on line 48, so it no longer holds a value. Assign it again first, or borrow it instead of moving it.",
            }
        );
    }

    // ---- Type constructors ----

    static constexpr std::string_view g_generic_declarations = R"(
export enum Result_kind
{
    error,
    value,
    pending,
}

export type_constructor Result(Value_type: Type, Error_type: Type)
{
    return tagged_union: Result_kind
    {
        value: Value_type;
        error: Error_type;
        pending;
    };
}

export type_constructor Pair(T: Type)
{
    return struct
    {
        first: T = {};
        second: T = {};
    };
}

export using Int_result = Result::<Int32, Int8>;

export function use_integer(value: Int32) -> ();
)";

    static std::string create_generic_text(std::string_view const input_text)
    {
        std::string declarations{ g_generic_declarations };
        std::replace(declarations.begin(), declarations.end(), '\n', ' ');
        return declarations + std::string{ input_text };
    }

    TEST_CASE("Type constructors can return tagged unions", "[Validation][Tagged_union]")
    {
        test_accepted_tagged_union(create_generic_text(R"(
struct Holder
{
    result: Result::<Float32, Int32> = { pending: {} };
    nested: Result::<Pair::<Int32>, Result::<Int8, Int8>> = {};
}
function parse(value: Int32) -> (result: Int_result)
{
    if value < 0
    {
        return { error: 1i8 };
    }
    return { value: value };
}
function_constructor value_or(T: Type, E: Type)
{
    return function (result: *Result::<T, E>, other: T) -> (value: T)
    {
        switch result
        {
        case Result_kind.value as value:
            return *value;
        default:
            return other;
        }
    };
}
function run(holder: *mutable Holder) -> (result: Int32)
    where holder is_invalidated
{
    var result: Result::<Int32, Int8> = parse(1);
    use_integer(value_or::<Int32, Int8>(&result, 2));
    holder->nested = { error: { value: 2i8 } };
    holder->nested = { value: { second: 3 } };
    use_integer(holder->nested.value.second);
    if holder->result.tag == Result_kind.pending
    {
        return @member_count::<Int_result>() as Int32;
    }
    switch parse(2)
    {
    case Int_result.value as value:
        return value;
    case Result.error:
    case Result_kind.pending:
        return 0;
    }
}
)"));
    }

    TEST_CASE("Instances of tagged unions report the same errors", "[Validation][Tagged_union][Lifetimes]")
    {
        test_tagged_union(create_generic_text(R"(
function creates() -> ()
{
    var first: Result::<Int32, Int8> = { value: 1, error: 1i8 };
    var second: Result::<Int32, Int8> = { other: 1 };
    var third: Int_result = { pending: 1 };
}
function switches(result: Result::<Int32, Int8>, named: Int_result) -> ()
{
    switch result
    {
    case Result_kind.value as value:
        use_integer(value);
    }
    switch named
    {
    case Int_result.pending as pending:
    }
}
function replaces(result: *mutable Result::<Int32, Int8>) -> ()
{
    var pointer = &result->value;
    *result = { pending: {} };
    use_integer(*pointer);
}
)"),
            {
                "4: Only one member of the tagged union 'Result::<Int32, Int8>' can have a value.",
                "5: 'Result::<Int32, Int8>.other' does not exist.",
                "6: 'Int_result.pending' carries no data. Write '{ pending: {} }'.",
                "10: The switch has no case for 'Result_kind.error' and 'Result_kind.pending'. Add the missing cases, or a 'default:' case.",
                "15: The switch has no case for 'Int_result.error' and 'Int_result.value'. Add the missing cases, or a 'default:' case.",
                "17: 'Int_result.pending' carries no data, so its case cannot have 'as pending'.",
                missing_clause_message(23, "result"),
                dead_message(24, "pointer", "'result'", 23),
            }
        );
    }

    TEST_CASE("Type constructors can return unions", "[Validation][Union]")
    {
        static constexpr std::string_view declarations = R"(
type_constructor Either(First: Type, Second: Type)
{
    return union
    {
        first: First;
        second: Second;
    };
}
using Number = Either::<Int32, Float32>;
)";

        test_accepted_tagged_union(std::string{declarations} + R"(
struct Holder
{
    number: Number = { first: 1 };
    nested: Either::<Either::<Int8, Int16>, Optional::<Either::<Int8, Int16>>> = {};
}
var g_number: Number = { second: 2.0f32 };
function read(holder: *mutable Holder, number: Either::<Int32, Float32>) -> (result: Int32)
{
    holder->number = number;
    holder->nested.first.second = 2i16;
    var pointer = &holder->number;
    return pointer->first + (*pointer).first + g_number.first;
}
)");

        test_tagged_union(std::string{declarations} + R"(
function run(number: Number, pointer: *Either::<Int32, Float32>) -> (result: Int32)
{
    var a: Number = { third: 1 };
    var b: Either::<Int32, Float32> = { first: 1.0f32 };
    var c = number.third;
    return pointer->second;
}
)",
            {
                "14: 'Number.third' does not exist.",
                "15: Cannot assign value of type 'Float32' to member 'Either::<Int32, Float32>.first' of type 'Int32'.",
                "16: Member 'third' does not exist in the type 'Number'.",
                "17: Function 'run' expects a return value of type 'Int32', but 'Float32' was provided.",
            }
        );
    }

    TEST_CASE("The tagged union of a type constructor is checked where it is declared", "[Validation][Tagged_union]")
    {
        test_tagged_union(R"(
enum Kind
{
    a,
    b,
}
type_constructor Missing(T: Type)
{
    return tagged_union: Kind
    {
        a: T;
        c: Int32;
    };
}
type_constructor Not_an_enum(T: Type)
{
    return tagged_union: Int32
    {
        a: T;
    };
}
)",
            {
                "7: The tagged union 'Missing' has no member for 'Kind.b'.",
                "12: The enum 'Kind' has no value named 'c'.",
                "17: The tag of the tagged union 'Not_an_enum' must be an enum.",
            }
        );
    }
}
