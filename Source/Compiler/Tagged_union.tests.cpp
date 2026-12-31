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
                "16: A pointer to a member of a tagged union can be used after another member becomes the active one. Copy the member, or do it in an unsafe block.",
                "17: A pointer to a member of a tagged union can be used after another member becomes the active one. Copy the member, or do it in an unsafe block.",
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
    unsafe
    {
        switch shape
        {
        case Shape.none:
        case Shape_tag.box:
            break;
        case Shape.circle as radius:
            *radius = 2.0f32;
        }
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
                "28: A pointer to a member of a tagged union can be used after another member becomes the active one. Copy the member, or do it in an unsafe block.",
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

    TEST_CASE("Tagged unions cannot own memory yet", "[Validation][Tagged_union]")
    {
        test_tagged_union(R"(
tagged_union Text
{
    none;
    characters: Array_slice::<owned Int32>;
}
)",
            {
                "5: The tagged union member 'Text.characters' cannot own memory. Use a type without 'owned'.",
            }
        );
    }
}
