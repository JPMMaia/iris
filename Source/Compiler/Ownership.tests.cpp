#include <iosfwd>

namespace iris::compiler
{
    struct Diagnostic;
    std::ostream& operator<<(
        std::ostream& output_stream,
        Diagnostic const& diagnostic
    );
}

using iris::compiler::operator<<;
#include <catch2/catch_test_macros.hpp>

import std;
import iris.common.filesystem_common;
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

    static std::string read_memory_module()
    {
        std::filesystem::path const path = iris::common::get_json_module_file_path().parent_path() / "memory.iris";
        std::ifstream stream{ path, std::ios::binary };
        REQUIRE(stream.good());
        return std::string{ std::istreambuf_iterator<char>{ stream }, std::istreambuf_iterator<char>{} };
    }

    // The declarations that the tests use. The text of a test starts at line 1.
    static constexpr std::string_view g_declarations = R"(
struct Set
{
    values: Array_slice::<owned Int32> = {};
    names: Array_slice::<owned Int32> = {};
    allocator: Optional::<*Int32> = null;
    count: Int32 = 0;
}

struct Node
{
    next: Optional::<*owned Int32> = null;
}

function create() -> (value: Array_slice::<owned Int32>);
function destroy(value: Array_slice::<owned Int32>) -> ();
function read(value: Array_slice::<Int32>) -> ();
function create_pointer() -> (value: *owned Int32);
function destroy_pointer(value: *owned Int32) -> ();
function read_pointer(value: *Int32) -> ();
function create_set() -> (value: Set);
function destroy_set(value: Set) -> ();
function read_set(value: *Set) -> ();
function condition() -> (value: Bool);
)";

    // Each expected diagnostic is "<line>: <message>", in the order they are reported.
    static void test_ownership(
        std::string_view const input_text,
        std::vector<std::string> const& expected_diagnostics,
        std::string_view const safety_level = "checked",
        Diagnostic_severity const expected_severity = Diagnostic_severity::Error,
        bool const ignores_leaks = true
    )
    {
        // On one line, so that the lines of the test start at 1.
        std::string declarations{ g_declarations };
        std::replace(declarations.begin(), declarations.end(), '\n', ' ');
        std::string const text = std::format("@memory_safety(\"{}\") module Test; import iris.memory as memory; {}{}", safety_level, declarations, input_text);

        REQUIRE(parse_and_collect_parser_diagnostics(text).empty());

        std::string const memory_module = read_memory_module();
        std::array<std::string_view, 1> const dependencies{ memory_module };
        std::pmr::vector<Diagnostic> const diagnostics = validate_module_text(text, dependencies);

        std::vector<std::string> actual_diagnostics;
        for (Diagnostic const& diagnostic : diagnostics)
        {
            // Most tests are about something else, and do not free everything. test_leaks checks these.
            std::string_view const message = diagnostic.message;
            if (ignores_leaks && (message.contains("is not freed") || message.contains("never freed") || message.contains("still owns the memory")))
                continue;

            actual_diagnostics.push_back(std::format("{}: {}", diagnostic.range.start.line, std::string_view{diagnostic.message}));
            CHECK(diagnostic.severity == expected_severity);
        }

        CHECK(actual_diagnostics == expected_diagnostics);
    }

    static void test_leaks(std::string_view const input_text, std::vector<std::string> const& expected_diagnostics)
    {
        test_ownership(input_text, expected_diagnostics, "checked", Diagnostic_severity::Error, false);
    }

    static std::string copy_message(std::uint32_t const line, std::string_view const name)
    {
        return std::format("{0}: '{1}' owns memory, so it cannot be copied. Use 'move {1}' to hand it over, or store it in a type without 'owned' to borrow it.", line, name);
    }

    static std::string copy_place_message(std::uint32_t const line)
    {
        return std::format("{}: This value owns memory, so it cannot be copied. Use 'take(&place)' from 'iris.memory' to move it out, or store it in a type without 'owned' to borrow it.", line);
    }

    static std::string moved_message(std::uint32_t const line, std::string_view const name, std::uint32_t const move_line, bool const is_in_loop = false)
    {
        return std::format("{}: '{}' was moved on line {}{}, so it no longer holds a value. Assign it again first, or borrow it instead of moving it.", line, name, move_line, is_in_loop ? " in an earlier iteration of the loop" : "");
    }

    static std::string borrowed_message(std::uint32_t const line, std::string_view const name, std::string_view const owner, std::uint32_t const move_line)
    {
        return std::format("{}: {} may point into '{}', which was moved on line {}. Borrow it again from the new owner.", line, name, owner, move_line);
    }

    // ---- Copies ----

    TEST_CASE("Ownership accepts moves, borrows and new values", "[Validation][Ownership]")
    {
        test_ownership(R"(
function run() -> (result: Array_slice::<owned Int32>)
{
    var a = create();
    read(a);
    var view: Array_slice::<Int32> = a;
    read(view);
    read(a.view(0u64, 1u64));
    var length = a.length;
    var element = a[0u64];
    a[0u64] = element;
    var b = move a;
    mutable set: Set = { values: move b, names: create() };
    read(set.values);
    read_set(&set);
    set.count = 1;
    var other = move set;
    destroy_set(move other);
    var pointer = create_pointer();
    read_pointer(pointer);
    var value = *pointer;
    destroy_pointer(move pointer);
    var optional: Optional::<*owned Int32> = create_pointer();
    if optional.has_value
    {
        read_pointer(optional.value);
        destroy_pointer((move optional).value);
    }
    var last = create();
    return move last;
}
)", {});
    }

    TEST_CASE("Ownership rejects copies", "[Validation][Ownership]")
    {
        test_ownership(R"(
function by_value(value: Array_slice::<owned Int32>, set: *mutable Set) -> (result: Array_slice::<owned Int32>)
{
    var a = value;
    mutable b: Array_slice::<owned Int32> = value;
    b = value;
    destroy(value);
    var c = *set;
    var d = set->values;
    set->values = value;
    var e: Set = { values: value, names: set->names };
    var f = condition() ? value : create();
    var g: Constant_array::<Array_slice::<owned Int32>, 2> = [value, create()];
    var h = (value);
    var i = g[0u64];
    return value;
}
)",
            {
                copy_message(4, "value"),
                copy_message(5, "value"),
                copy_message(6, "value"),
                copy_message(7, "value"),
                copy_place_message(8),
                copy_place_message(9),
                copy_message(10, "value"),
                copy_message(11, "value"),
                copy_place_message(11),
                copy_message(12, "value"),
                copy_message(13, "value"),
                copy_message(14, "value"),
                copy_place_message(15),
                copy_message(16, "value"),
            }
        );
    }

    TEST_CASE("Ownership rejects copies through builtins, pipelines, unions and lambdas", "[Validation][Ownership]")
    {
        test_ownership(R"(
lambda Callback() -> (result: Int32);

union Either
{
    owner: Array_slice::<owned Int32>;
    number: Int32;
}

function run(value: Array_slice::<owned Int32>, sets: Array_slice::<Set>) -> ()
{
    mutable array: Fixed_capacity_array::<Array_slice::<owned Int32>, 4> = [];
    array.push(value);
    array.push(create());
    var callback: Callback = lambda() => value[0u64];
    pipeline counts(set: Set)
    {
        map set.count => count;
    }
}
)",
            {
                "6: The union member 'Either.owner' cannot own memory. Use a type without 'owned'.",
                copy_message(13, "value"),
                "15: A lambda copies what it captures, and 'value' owns memory. Capture a pointer or a slice that borrows from 'value' instead.",
                "16: A pipeline copies its elements, and 'set' owns memory. Loop over the indices and use the elements in place instead.",
            }
        );
    }

    TEST_CASE("Ownership rejects turning a borrowed value into an owned one", "[Validation][Ownership]")
    {
        test_ownership(R"(
function run(slice: Array_slice::<mutable Int32>, pointer: *mutable Int32) -> ()
{
    destroy(slice);
    destroy_pointer(pointer);
}
)",
            {
                "4: Argument 0 type is 'Array_slice::<owned Int32>' but 'Array_slice::<mutable Int32>' was provided.",
                "5: Argument 0 type is '*owned Int32' but '*mutable Int32' was provided.",
            }
        );

        // Writing a borrowed slice through such a pointer would replace the owned one.
        test_ownership(R"(
function replace(place: *mutable Array_slice::<mutable Int32>) -> ();

function run() -> ()
{
    mutable a = create();
    replace(&a);
    destroy(move a);
}
)",
            { "7: Argument 0 type is '*mutable Array_slice::<mutable Int32>' but '*mutable Array_slice::<owned Int32>' was provided." }
        );

        test_ownership(R"(
function run(pointer: *mutable Int32) -> ()
{
    var a = reinterpret_as::<*owned Int32>(pointer);
    unsafe
    {
        var b = reinterpret_as::<*owned Int32>(pointer);
    }
}
)",
            { "4: 'reinterpret_as' to a type that owns memory makes a new owner. Do it in an unsafe block." }
        );
    }

    TEST_CASE("Ownership checks the arguments of deduced calls", "[Validation][Ownership]")
    {
        test_ownership(R"(
function_constructor release(T: Type)
{
    return function (value: Array_slice::<owned T>) -> ()
    {
    };
}

function_constructor store(T: Type)
{
    return function (place: *mutable T, value: T) -> ()
    {
        *place = move value;
    };
}

function run(borrowed: Array_slice::<mutable Int32>) -> ()
{
    mutable a = create();
    release(a);
    release(borrowed);
    mutable b = create();
    store(&a, b);
    store(&a, move b);
    release(move a);
    mutable number = 1;
    store(&number, 2);
}
)",
            {
                copy_message(20, "a"),
                "21: Argument 0 must own its memory, but 'Array_slice::<mutable Int32>' does not.",
                copy_message(23, "b"),
            }
        );
    }

    TEST_CASE("Ownership checks each instance of a function constructor", "[Validation][Ownership]")
    {
        test_ownership(R"(
function_constructor get(T: Type)
{
    return function (values: Array_slice::<T>, index: Uint64) -> (value: T)
    {
        return values[index];
    };
}

function run(numbers: Array_slice::<Int32>) -> ()
{
    var number = get::<Int32>(numbers, 0u64);
}
)", {});

        test_ownership(R"(
function_constructor get(T: Type)
{
    return function (values: Array_slice::<T>, index: Uint64) -> (value: T)
    {
        return values[index];
    };
}

function run(sets: Array_slice::<Set>) -> ()
{
    var set = get::<Set>(sets, 0u64);
    destroy_set(move set);
}
)", { copy_place_message(6) });
    }

    TEST_CASE("Ownership tells apart instances of owned and borrowed views", "[Validation][Ownership]")
    {
        test_ownership(R"(
struct Particle
{
    x: Int32 = 0;
}

type_constructor Box(T: Type)
{
    return struct
    {
        value: T = {};
    };
}

function run(owned_view: Box::<Soa_array_view::<owned Particle>>, borrowed: Box::<Soa_array_view::<Particle>>, owned_slice: Box::<Array_slice::<owned Int32>>) -> ()
{
    var a = borrowed;
    var b = borrowed;
    var c = owned_view;
    var d = owned_slice;
}
)",
            { copy_message(19, "owned_view"), copy_message(20, "owned_slice") }
        );

        // The leak check remembers the answer for each instance.
        test_leaks(R"(
struct Particle
{
    x: Int32 = 0;
}

type_constructor Box(T: Type)
{
    return struct
    {
        value: T = {};
    };
}

function run(borrowed: Box::<Soa_array_view::<Particle>>) -> ()
{
}

function leak(view: Box::<Soa_array_view::<owned Particle>>) -> ()
{
}
)",
            { "19: 'view' owns memory that is not freed when its scope ends. Move it to the function that frees it, or to a new owner." }
        );
    }

    // ---- Moves ----

    TEST_CASE("Ownership rejects using a variable after it was moved", "[Validation][Ownership]")
    {
        test_ownership(R"(
function run() -> ()
{
    var a = create();
    destroy(move a);
    read(a);
    destroy(move a);
    var length = a.length;
    mutable set = create_set();
    destroy_set(move set);
    set.count = 1;
    var count = set.count;
    var pointer = &set;
    set = create_set();
    set.count = 2;
    destroy_set(move set);
    var number = 1;
    var other = move number;
    var sum = number + other;
}
)",
            {
                moved_message(6, "a", 5),
                moved_message(7, "a", 5),
                moved_message(8, "a", 7),
                moved_message(11, "set", 10),
                moved_message(12, "set", 10),
                moved_message(13, "set", 10),
                moved_message(19, "number", 18),
            }
        );
    }

    TEST_CASE("Ownership follows moves through branches and loops", "[Validation][Ownership]")
    {
        test_ownership(R"(
function branches() -> ()
{
    var a = create();
    if condition()
    {
        destroy(move a);
    }
    read(a);

    var b = create();
    if condition()
    {
        destroy(move b);
        return;
    }
    destroy(move b);

    var c = create();
    if condition()
    {
        destroy(move c);
    }
    else
    {
        destroy(move c);
    }
}

function loops() -> ()
{
    var a = create();
    while condition()
    {
        destroy(move a);
    }

    mutable b = create();
    while condition()
    {
        destroy(move b);
        b = create();
    }
    destroy(move b);

    for index in 0 to 4
    {
        var c = create();
        destroy(move c);
    }

    var d = create();
    while condition()
    {
        destroy(move d);
        break;
    }
}
)",
            {
                moved_message(9, "a", 7),
                moved_message(35, "a", 35, true),
            }
        );
    }

    TEST_CASE("Ownership follows moves in deferred statements", "[Validation][Ownership]")
    {
        test_ownership(R"(
function good() -> (result: Int32)
{
    var a = create();
    defer destroy(move a);
    read(a);
    if condition()
    {
        return a[0u64];
    }
    return 1;
}

function bad() -> (result: Array_slice::<owned Int32>)
{
    var a = create();
    defer destroy(move a);
    return move a;
}

function borrowed() -> (result: Array_slice::<Int32>)
{
    var a = create();
    defer destroy(move a);
    var view: Array_slice::<Int32> = a;
    return view;
}
)",
            {
                moved_message(17, "a", 18),
                borrowed_message(26, "The returned value", "a", 24),
            }
        );
    }

    TEST_CASE("Ownership rejects borrows that outlive a move", "[Validation][Ownership]")
    {
        test_ownership(R"(
function run() -> ()
{
    var a = create();
    var view: Array_slice::<Int32> = a;
    var element = &a[0u64];
    var place = &a;
    var part = a.view(0u64, 1u64);
    var b = move a;
    read(view);
    read_pointer(element);
    read(*place);
    read(part);

    var again: Array_slice::<Int32> = b;
    read(again);
    destroy(move b);
}

function members() -> ()
{
    var set = create_set();
    var values: Array_slice::<Int32> = set.values;
    var allocator = set.allocator;
    destroy_set(move set);
    read(values);
    if allocator.has_value
    {
        read_pointer(allocator.value);
    }
}
)",
            {
                borrowed_message(10, "'view'", "a", 9),
                borrowed_message(11, "'element'", "a", 9),
                borrowed_message(12, "'place'", "a", 9),
                borrowed_message(13, "'part'", "a", 9),
                borrowed_message(26, "'values'", "set", 25),
            }
        );
    }

    TEST_CASE("Ownership rejects borrowing and moving in the same expression", "[Validation][Ownership]")
    {
        test_ownership(R"(
struct Pair
{
    view: Array_slice::<Int32> = {};
    owner: Array_slice::<owned Int32> = {};
}

function use_both(view: Array_slice::<Int32>, owner: Array_slice::<owned Int32>) -> ();
function use_both_reversed(owner: Array_slice::<owned Int32>, view: Array_slice::<Int32>) -> ();

function run() -> ()
{
    var a = create();
    use_both(a, move a);
    var b = create();
    use_both_reversed(move b, b);
    var c = create();
    var pair: Pair = { view: c, owner: move c };
    var d = create();
    var e = create();
    use_both(d, move e);
    destroy(move d);
}
)",
            {
                borrowed_message(14, "This value", "a", 14),
                moved_message(16, "b", 16),
                borrowed_message(18, "This value", "c", 18),
            }
        );
    }

    TEST_CASE("Move takes a variable", "[Validation][Ownership]")
    {
        std::string const message = "'move' takes a local variable or a parameter. To move something out of a member, an element, a global or memory behind a pointer, use 'take(&place)' from 'iris.memory'.";

        // It is not a safety rule, so it is an error at every level.
        for (std::string_view const level : { "checked", "unchecked" })
        {
            test_ownership(R"(
mutable g_values: Array_slice::<owned Int32> = {};

function run(set: *mutable Set, value: Array_slice::<owned Int32>) -> ()
{
    destroy(move set->values);
    destroy(move g_values);
    destroy_set(move *set);
    destroy(move create());
    destroy(move value);
}
)",
                {
                    std::format("6: {}", message),
                    std::format("7: {}", message),
                    std::format("8: {}", message),
                    std::format("9: {}", message),
                },
                level
            );
        }
    }

    // ---- take ----

    TEST_CASE("Take moves out of a place", "[Validation][Ownership]")
    {
        test_ownership(R"(
mutable g_values: Array_slice::<owned Int32> = {};

function clear(set: *mutable Set) -> ()
    where set is_invalidated
{
    destroy(memory.take(&set->values));
    var names = memory.take(&set->names);
    destroy(move names);
}

function clear_without_clause(set: *mutable Set) -> ()
{
    destroy(memory.take(&set->values));
}

function run() -> ()
{
    mutable set = create_set();
    var values: Array_slice::<Int32> = set.values;
    var names: Array_slice::<Int32> = set.names;
    var old = memory.take(&set.values);
    read(names);
    read(values);
    clear(&set);
    read(old);
    destroy(move old);
    destroy_set(move set);
    destroy(memory.take(&g_values));

    mutable sets: Constant_array::<Set, 2> = [create_set(), create_set()];
    var first = memory.take(&sets[0u64]);
    var second = memory.take(&sets[1u64]);
    destroy_set(move first);
    destroy_set(move second);

    mutable node: Node = { next: create_pointer() };
    var next = memory.take(&node.next);
    if next.has_value
    {
        destroy_pointer((move next).value);
    }
}
)",
            {
                "14: 'take' invalidates what was obtained from 'set'. Add 'where set is_invalidated' to this function, so that its callers know.",
                "24: 'values' may point into 'set.values', which 'take' invalidated on line 22. Get it again after the call.",
            }
        );
    }

    TEST_CASE("Take keeps what the value points into", "[Validation][Ownership]")
    {
        test_ownership(R"(
struct Holder
{
    owner: Array_slice::<owned Int32> = {};
    view: Optional::<*Int32> = null;
}

function run() -> (result: Holder)
{
    var number = 1;
    mutable holder: Holder = { owner: create(), view: &number };
    return memory.take(&holder);
}
)",
            { "12: Returning a pointer to local variable 'number', which is destroyed when the function returns." }
        );
    }

    TEST_CASE("A new owned value does not depend on the inputs of the function", "[Validation][Ownership]")
    {
        test_ownership(R"(
struct View
{
    values: Array_slice::<Int32> = {};
}

function copy(a: Array_slice::<Int32>, b: *Int32) -> (result: Array_slice::<owned Int32>);
function copy_views(a: Array_slice::<Int32>) -> (result: Array_slice::<owned View>);
function copy_two_views(a: Array_slice::<Int32>, b: Array_slice::<Int32>) -> (result: Array_slice::<owned View>);

function run() -> ()
{
    var a = create();
    var b = copy(a, &a[0u64]);
    var views = copy_views(a);
    destroy(move a);
    read(b);
    read(views[0u64].values);
    destroy(move b);
}
)",
            {
                "9: 'result' may point into more than one input. Add 'where result depends_on a, b' with only the inputs it can point into, or 'where result is_independent' if it points into none.",
                borrowed_message(18, "'views'", "a", 16),
            }
        );
    }

    // ---- Leaks ----

    TEST_CASE("Leaks accepts values that are freed or handed over", "[Validation][Ownership]")
    {
        test_leaks(R"(
struct Owner
{
    values: Array_slice::<owned Int32> = {};
}

function free_all(value: Array_slice::<owned Int32>, set: Set) -> (result: Array_slice::<owned Int32>)
{
    var a = create();
    defer destroy(move a);
    if condition()
    {
        destroy_set(move set);
        return move value;
    }

    destroy_set(move set);
    mutable b = create();
    while condition()
    {
        destroy(move b);
        b = create();
        if condition()
        {
            break;
        }
    }
    destroy(move b);

    mutable c: Array_slice::<owned Int32> = {};
    c = create();
    destroy(memory.take(&c));

    var owner: Owner = { values: create() };
    destroy((move owner).values);

    var optional: Optional::<*owned Int32> = create_pointer();
    if optional.has_value
    {
        destroy_pointer((move optional).value);
    }

    mutable sets: Constant_array::<Set, 2> = [create_set(), create_set()];
    for index in 0u64 to 2u64
    {
        destroy_set(memory.take(&sets[index]));
    }
    return move value;
}

function release(value: Array_slice::<owned Int32>) -> ()
{
    memory.release(move value);
}

function empty() -> ()
{
    mutable a: Array_slice::<owned Int32> = {};
    var set: Set = {};
    var optional: Optional::<*owned Int32> = null;
}
)", {});
    }

    TEST_CASE("Leaks rejects values that are not freed on some path", "[Validation][Ownership]")
    {
        test_leaks(R"(
function parameter(value: Array_slice::<owned Int32>) -> ()
{
}

function early_return() -> ()
{
    var a = create();
    if condition()
    {
        return;
    }
    destroy(move a);
}

function one_branch() -> ()
{
    var a = create();
    if condition()
    {
        destroy(move a);
    }
}

function loop() -> ()
{
    while condition()
    {
        var a = create();
        if condition()
        {
            continue;
        }
        destroy(move a);
    }
}

function overwritten() -> ()
{
    mutable a = create();
    a = create();
    destroy(move a);
}

function indirect() -> ()
{
    var set = create_set();
    var optional: Optional::<*owned Int32> = create_pointer();
}

function in_unsafe() -> ()
{
    unsafe
    {
        var a = create();
    }
}
)",
            {
                "2: 'value' owns memory that is not freed when its scope ends. Move it to the function that frees it, or to a new owner.",
                "8: 'a' owns memory that is not freed when its scope is left on line 11. Move it to the function that frees it, or to a new owner.",
                "18: 'a' owns memory that is not freed when its scope ends. Move it to the function that frees it, or to a new owner.",
                "29: 'a' owns memory that is not freed when its scope is left on line 32. Move it to the function that frees it, or to a new owner.",
                "41: 'a' still owns the memory that it got on line 40, so assigning to it leaks that memory. Move it to the function that frees it first.",
                "47: 'set' owns memory that is not freed when its scope ends. Move it to the function that frees it, or to a new owner.",
                "48: 'optional' owns memory that is not freed when its scope ends. Move it to the function that frees it, or to a new owner.",
            }
        );
    }

    TEST_CASE("Leaks rejects call results that nothing owns", "[Validation][Ownership]")
    {
        test_leaks(R"(
function run() -> ()
{
    read(create());
    var view: Array_slice::<Int32> = create();
    destroy(create());
    unsafe
    {
        create();
        read(create());
    }
}
)",
            {
                "4: This call returns memory that the caller owns, and it is only borrowed here, so it is never freed. Store it in a variable that owns it first.",
                "5: This call returns memory that the caller owns, and it is only borrowed here, so it is never freed. Store it in a variable that owns it first.",
            }
        );

        // Found with the flow of the function, which is only checked when the rest is valid.
        test_leaks(R"(
function run() -> ()
{
    create();
    unsafe
    {
        create();
    }
}
)",
            { "4: This call returns memory that the caller owns, and nothing stores it, so it is never freed." }
        );
    }

    // ---- Levels ----

    TEST_CASE("Ownership follows the safety level", "[Validation][Ownership]")
    {
        std::string_view const text = R"(
function run() -> ()
{
    var a = create();
    var b = a;
    destroy(move b);
    read(b);
    unsafe
    {
        var c = a;
        read(b);
    }
}
)";
        std::vector<std::string> const expected{ copy_message(5, "a"), moved_message(7, "b", 6) };
        test_ownership(text, { expected[0] });
        test_ownership(text, expected, "warn", Diagnostic_severity::Warning);
        test_ownership(text, {}, "unchecked");
    }

    TEST_CASE("Ownership generates code", "[Validation][Ownership]")
    {
        std::string const text = R"(module Test;

struct Set
{
    values: Array_slice::<owned Int32> = {};
    count: Int32 = 0;
}

export function create() -> (value: Array_slice::<owned Int32>);
export function destroy(value: Array_slice::<owned Int32>) -> ();
export function read(value: Array_slice::<Int32>) -> ();
export function destroy_pointer(value: *owned Int32) -> ();

function take_values(set: *mutable Set) -> (value: Array_slice::<owned Int32>)
    where set is_invalidated
{
    unsafe
    {
        var value = set->values;
        set->values = {};
        return move value;
    }
}

function run(pointer: *owned Int32) -> (result: Set)
{
    var a = create();
    read(a);
    a[0u64] = 1;
    var b = move a;
    defer destroy(create());
    mutable set: Set = { values: move b, count: 1 };
    destroy(take_values(&set));
    read(set.values.view(0u64, 0u64));
    var optional: Optional::<*owned Int32> = move pointer;
    if optional.has_value
    {
        destroy_pointer((move optional).value);
    }
    return move set;
}
)";
        test_generate_code(text);

        // 'owned' and 'move' cost nothing. The spaces keep the columns of the messages in the runtime checks.
        auto const replace = [](std::string value, std::string_view const from, std::string_view const to) -> std::string
        {
            for (std::size_t position = value.find(from); position != std::string::npos; position = value.find(from, position + to.size()))
                value.replace(position, from.size(), to);
            return value;
        };
        std::string const plain_text = replace(replace(text, "owned", "mutable"), "move ", "     ");
        std::string const code = generate_code(text, false);
        CHECK(!code.empty());
        CHECK(code == generate_code(plain_text, false));
    }
}
