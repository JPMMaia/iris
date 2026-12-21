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

    // Each expected diagnostic is "<line>: <message>", in the order they are reported.
    static void test_lifetimes(
        std::string_view const input_text,
        std::vector<std::string> const& expected_diagnostics,
        Diagnostic_severity const expected_severity = Diagnostic_severity::Error,
        std::span<std::string_view const> const input_dependencies_text = {}
    )
    {
        // The conversion skips what it cannot parse, and then nothing would be checked.
        REQUIRE(parse_and_collect_parser_diagnostics(input_text).empty());

        std::pmr::vector<Diagnostic> const diagnostics = validate_module_text(input_text, input_dependencies_text);

        std::vector<std::string> actual_diagnostics;
        for (Diagnostic const& diagnostic : diagnostics)
        {
            actual_diagnostics.push_back(std::format("{}: {}", diagnostic.range.start.line, std::string_view{diagnostic.message}));
            CHECK(diagnostic.severity == expected_severity);
        }

        CHECK(actual_diagnostics == expected_diagnostics);
    }

    // ---- Accepted ----

    TEST_CASE("Lifetimes accept returning the inputs that a result depends on", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

struct View
{
    data: Optional::<*Int32> = null;
    values: Constant_array::<Int32, 4> = [0, 0, 0, 0];
}

function min(a: *Int32, b: *Int32) -> (result: *Int32)
    where result depends_on a, b
{
    if *a < *b
    {
        return a;
    }
    return b;
}

function get_data(view: *View) -> (result: Optional::<*Int32>)
{
    return view->data;
}

function get_element(view: *View, index: Uint64) -> (result: *Int32)
{
    return &view->values[index];
}

function get_slice_element(values: Array_slice::<Int32>, index: Uint64) -> (result: *Int32)
{
    return &values[index];
}

function get_slice(view: *View) -> (result: Array_slice::<Int32>)
{
    return view->values;
}

function use_result() -> (result: Int32)
{
    var x = 1;
    var y = 2;
    var smallest = min(&x, &y);
    return *smallest;
}

function load_from_local(data: *Int32) -> (result: Optional::<*Int32>)
{
    var view: View = { data: data };
    var pointer = &view;
    return pointer->data;
}
)", {});
    }

    TEST_CASE("Lifetimes accept returning globals, literals and null", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

var g_value = 1;

function get_global(a: *Int32, b: *Int32) -> (result: *Int32)
    where result is_independent
{
    return &g_value;
}

function get_text() -> (result: String_view)
{
    return "text";
}

function get_c_text() -> (result: C_string)
{
    return "text"c;
}

function get_null() -> (result: Optional::<*Int32>)
{
    return null;
}

mutable g_pointer: Optional::<*Int32> = null;

function store_independent_result() -> ()
{
    var x = 1;
    var y = 1;
    g_pointer = get_global(&x, &y);
}
)", {});
    }

    TEST_CASE("Lifetimes accept a store through a pointer to a local in the same scope", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

struct View
{
    data: Optional::<*Int32> = null;
}

function run() -> ()
{
    var x = 1;
    mutable view: View = {};
    var out = &view;
    out->data = &x;
}
)", {});
    }

    TEST_CASE("Lifetimes accept a store through a call result that leads to a local in the same scope", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

struct Arena
{
    data: Array_slice::<mutable Int32> = {};
}

struct Allocator
{
    allocate_function: function<(allocator: Optional::<*Arena>) -> (memory: *mutable View)> = null;
    arena: Optional::<*Arena> = null;
}

struct View
{
    data: Optional::<*Int32> = null;
}

function get(arena: *Arena) -> (result: Allocator)
{
    return explicit { allocate_function: null, arena: arena };
}

function allocate(allocator: *Allocator) -> (result: *mutable View)
    where result depends_on *allocator
{
    return allocator->allocate_function(allocator->arena);
}

function store_in_local_arena() -> ()
{
    var arena: Arena = {};
    var allocator = get(&arena);
    var value = 1;
    var view = allocate(&allocator);
    view->data = &value;
}

function store_in_given_arena(arena: *Arena) -> ()
{
    var allocator = get(arena);
    var value = 1;
    var view = allocate(&allocator);
    view->data = &value;
}

function store_in_unknown_memory(allocator: *Allocator) -> ()
{
    var value = 1;
    var view = allocator->allocate_function(null);
    view->data = &value;
}
)",
            {
                "44: Storing a pointer to local variable 'value' through a pointer to memory that may outlive it.",
                "51: Storing a pointer to local variable 'value' through a pointer to memory that may outlive it.",
            }
        );
    }

    TEST_CASE("Lifetimes report nothing in unsafe blocks and unchecked modules", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

function run() -> (result: *Int32)
{
    var x = 1;
    unsafe
    {
        return &x;
    }
}
)", {});

        test_lifetimes(R"(@memory_safety("unchecked")
module Test;

function run(a: *Int32, b: *Int32) -> (result: *Int32)
{
    var x = 1;
    return &x;
}
)", {});
    }

    // ---- Returns ----

    TEST_CASE("Lifetimes reject returning a pointer to a local", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

struct View
{
    data: Optional::<*Int32> = null;
}

function return_local() -> (result: *Int32)
{
    var x = 1;
    return &x;
}

function return_parameter(value: Int32) -> (result: *Int32)
{
    return &value;
}

function return_struct() -> (result: View)
{
    var x = 1;
    var view: View = { data: &x };
    return view;
}

function return_literal() -> (result: View)
{
    var x = 1;
    return { data: &x };
}

function return_optional() -> (result: Optional::<*Int32>)
{
    var x = 1;
    mutable pointer: Optional::<*Int32> = null;
    pointer = &x;
    return pointer;
}

function return_ternary(condition: Bool, a: *Int32) -> (result: *Int32)
{
    var x = 1;
    return condition ? a : &x;
}
)",
            {
                "11: Returning a pointer to local variable 'x', which is destroyed when the function returns.",
                "16: Returning a pointer to parameter 'value', which is destroyed when the function returns.",
                "23: Returning a pointer to local variable 'x', which is destroyed when the function returns.",
                "29: Returning a pointer to local variable 'x', which is destroyed when the function returns.",
                "37: Returning a pointer to local variable 'x', which is destroyed when the function returns.",
                "43: Returning a pointer to local variable 'x', which is destroyed when the function returns.",
            }
        );
    }

    TEST_CASE("Lifetimes reject returning a local array as a slice or a string", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

function convert() -> (result: Array_slice::<Int32>)
{
    var values: Constant_array::<Int32, 2> = [1, 2];
    return values;
}

function convert_first() -> (result: Array_slice::<Int32>)
{
    var values: Constant_array::<Int32, 2> = [1, 2];
    var slice: Array_slice::<Int32> = values;
    return slice;
}

function view_array() -> (result: Array_slice::<Int32>)
{
    var values: Constant_array::<Int32, 2> = [1, 2];
    return values.view(0u64, 1u64);
}

function create_text() -> (result: C_string)
{
    mutable buffer: Constant_array::<C_char, 8> = zero_initialized {};
    return create_c_string_from_array(buffer);
}

function create_stack_array(length: Uint64) -> (result: Array_slice::<Int32>)
{
    return create_stack_array_uninitialized::<Int32>(length);
}
)",
            {
                "6: Returning a pointer to local variable 'values', which is destroyed when the function returns.",
                "13: Returning a pointer to local variable 'values', which is destroyed when the function returns.",
                "19: Returning a pointer to local variable 'values', which is destroyed when the function returns.",
                "25: Returning a pointer to local variable 'buffer', which is destroyed when the function returns.",
                "30: Returning a pointer to a stack array, which is destroyed when the function returns.",
            }
        );
    }

    TEST_CASE("Lifetimes reject returning an input that the result does not depend on", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

function first(a: *Int32, b: *Int32) -> (result: *Int32)
    where result depends_on a
{
    return b;
}

function independent(a: *Int32) -> (result: *Int32)
    where result is_independent
{
    return a;
}
)",
            {
                "6: 'result' may point into 'b', but 'b' is not in its 'depends_on' list.",
                "12: 'result' may point into 'a', but it is declared as 'is_independent'.",
            }
        );
    }

    TEST_CASE("Lifetimes are carried through calls", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

function first(a: *Int32, b: *Int32) -> (result: *Int32)
    where result depends_on a
{
    return a;
}

function identity(a: *Int32) -> (result: *Int32)
{
    return a;
}

function bad_first(b: *Int32) -> (result: *Int32)
{
    var x = 1;
    var pointer = first(&x, b);
    return pointer;
}

function good_first(a: *Int32) -> (result: *Int32)
{
    var x = 1;
    var pointer = first(a, &x);
    return pointer;
}

function bad_identity() -> (result: *Int32)
{
    var x = 1;
    return identity(&x);
}

function bad_function_pointer(callback: function<(a: *Int32) -> (result: *Int32)>) -> (result: *Int32)
{
    var x = 1;
    return callback(&x);
}
)",
            {
                "18: Returning a pointer to local variable 'x', which is destroyed when the function returns.",
                "31: Returning a pointer to local variable 'x', which is destroyed when the function returns.",
                "37: Returning a pointer to local variable 'x', which is destroyed when the function returns.",
            }
        );
    }

    TEST_CASE("Lifetimes assume every input when a callee has no clause", "[Validation][Lifetimes]")
    {
        std::vector<std::string_view> const dependencies
        {
            R"(@memory_safety("unchecked")
module Dependency;

export function pick(a: *Int32, b: *Int32) -> (result: *Int32)
{
    return a;
}
)"
        };

        test_lifetimes(R"(module Test;

import Dependency as dependency;

function run(a: *Int32) -> (result: *Int32)
{
    var x = 1;
    return dependency.pick(a, &x);
}
)",
            { "8: Returning a pointer to local variable 'x', which is destroyed when the function returns." },
            Diagnostic_severity::Error,
            dependencies
        );
    }

    TEST_CASE("Lifetimes tell a parameter from what is stored where it points", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

struct Arena
{
    data: Array_slice::<mutable Int32> = {};
}

struct Allocator
{
    arena: Optional::<*Arena> = null;
}

function allocate(allocator: *Allocator, name: *Int32) -> (result: *mutable Int32)
    where result depends_on *allocator
{
    return &allocator->arena.value->data[0];
}

function get_field(allocator: *Allocator) -> (result: *Optional::<*Arena>)
    where result depends_on *allocator
{
    return &allocator->arena;
}

function get_arena(allocator: *Allocator) -> (result: Optional::<*Arena>)
    where result is_independent
{
    return allocator->arena;
}

function covered(allocator: *Allocator, name: *Int32) -> (result: Optional::<*Arena>)
    where result depends_on allocator
{
    return allocator->arena;
}

function good(arena: *Arena) -> (result: *mutable Int32)
{
    var name = 1;
    var allocator: Allocator = { arena: arena };
    return allocate(&allocator, &name);
}

function bad() -> (result: *mutable Int32)
{
    var name = 1;
    var arena: Arena = {};
    var allocator: Allocator = { arena: &arena };
    return allocate(&allocator, &name);
}
)",
            {
                "22: 'result' may point into 'allocator', but 'allocator' is not in its 'depends_on' list.",
                "28: 'result' may point into '*allocator', but it is declared as 'is_independent'.",
                "49: Returning a pointer to local variable 'arena', which is destroyed when the function returns.",
            }
        );
    }

    TEST_CASE("Lifetimes are carried through method calls", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

struct Box
{
    value: Int32 = 0;
}

function get(box: *Box) -> (result: *Int32)
{
    return &box->value;
}

function run() -> (result: *Int32)
{
    var box: Box = {};
    return box.get();
}

function run_through_pointer(box: *Box) -> (result: *Int32)
{
    return box->get();
}
)",
            { "16: Returning a pointer to local variable 'box', which is destroyed when the function returns." }
        );
    }

    // ---- Stores ----

    TEST_CASE("Lifetimes reject storing a pointer in a variable that outlives it", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

struct View
{
    data: Optional::<*Int32> = null;
}

function assign(outer: *Int32) -> ()
{
    mutable pointer = outer;
    {
        var inner = 1;
        pointer = &inner;
    }
}

function assign_member() -> ()
{
    mutable view: View = {};
    var out = &view;
    if true
    {
        var inner = 1;
        view.data = &inner;
        out->data = &inner;
    }
}

function push() -> ()
{
    mutable pointers: Fixed_capacity_array::<*Int32, 4> = {};
    if true
    {
        var inner = 1;
        pointers.push(&inner);
    }
}
)",
            {
                "13: Storing a pointer to local variable 'inner' in local variable 'pointer', which outlives it.",
                "24: Storing a pointer to local variable 'inner' in local variable 'view', which outlives it.",
                "25: Storing a pointer to local variable 'inner' in local variable 'view', which outlives it.",
                "35: Storing a pointer to local variable 'inner' in local variable 'pointers', which outlives it.",
            }
        );
    }

    TEST_CASE("Lifetimes reject storing a pointer in a global or through a parameter", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

struct View
{
    data: Optional::<*Int32> = null;
}

mutable g_pointer: Optional::<*Int32> = null;
mutable g_view: View = {};

function store_local() -> ()
{
    var x = 1;
    g_pointer = &x;
    g_view.data = &x;
}

function store_parameter(value: *Int32) -> ()
{
    g_pointer = value;
}

function store_through_parameter(out: *mutable View, value: *Int32) -> ()
{
    var x = 1;
    out->data = value;
    out->data = &x;
}
)",
            {
                "14: Storing a pointer to local variable 'x' in a global variable, which outlives it.",
                "15: Storing a pointer to local variable 'x' in a global variable, which outlives it.",
                "20: Storing a pointer from parameter 'value' in a global variable, which may outlive what it points to.",
                "27: Storing a pointer to local variable 'x' through a pointer to memory that may outlive it.",
            }
        );
    }

    TEST_CASE("Lifetimes follow pointers around a loop", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

function run(a: *Int32) -> (result: *Int32)
{
    var x = 1;
    mutable current = a;
    mutable next = a;
    for index in 0 to 2
    {
        current = next;
        next = &x;
    }
    return current;
}
)",
            { "13: Returning a pointer to local variable 'x', which is destroyed when the function returns." }
        );
    }

    TEST_CASE("Lifetimes are tracked through unsafe blocks", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

function run() -> (result: Optional::<*Int32>)
{
    var x = 1;
    mutable pointer: Optional::<*Int32> = null;
    unsafe
    {
        pointer = &x;
    }
    return pointer;
}
)",
            { "11: Returning a pointer to local variable 'x', which is destroyed when the function returns." }
        );
    }

    // ---- Lambdas and pipelines ----

    TEST_CASE("Lifetimes reject returning a capturing lambda through a variable", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

lambda Mapper(value: Int32) -> (result: Int32);

function create_adder(offset: Int32) -> (result: Mapper)
{
    var adder: Mapper = lambda(value) => value + offset;
    return adder;
}

function create_doubler() -> (result: Mapper)
{
    var doubler: Mapper = lambda(value) => value * 2;
    return doubler;
}
)",
            { "8: Returning a pointer to 'offset', which a lambda captured, which is destroyed when the function returns." }
        );
    }

    TEST_CASE("Lifetimes are checked in the body of a lambda", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

lambda Getter(value: *Int32) -> (result: *Int32);

function run(outside: *Int32) -> ()
{
    var good: Getter = lambda(value) => value;
    var captured: Getter = lambda(value) => outside;
    var bad: Getter = lambda(value) => {
        var x = 1;
        return &x;
    };
}
)",
            { "11: Returning a pointer to local variable 'x', which is destroyed when the function returns." }
        );
    }

    TEST_CASE("Lifetimes are carried through pipelines", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

struct Item
{
    name: String_view = "";
    value: Int32 = 0;
    pointer: Optional::<*Int32> = null;
}

function first_name(items: Array_slice::<Item>) -> (result: Optional::<String_view>)
{
    pipeline names(item: Item)
    {
        map item.name => name;
    }
    return names(items).first();
}

function first_local(items: Array_slice::<Item>) -> (result: Optional::<*Int32>)
{
    var x = 1;
    pipeline pointers(item: Item)
    {
        map &x => pointer;
    }
    return pointers(items).first().value;
}

function collect(items: Array_slice::<Item>) -> (result: Array_slice::<mutable Int32>)
{
    pipeline values(item: Item)
    {
        map item.value => value;
    }
    mutable buffer: Constant_array::<Int32, 4> = [0, 0, 0, 0];
    var slice: Array_slice::<mutable Int32> = buffer;
    return values(items).into(slice);
}

function store_in_elements(items: Array_slice::<mutable Item>) -> ()
{
    var x = 1;
    pipeline every(item: mutable Item)
    {
    }
    for item in every(items)
    {
        item.pointer = &x;
    }
}

function escape_elements(items: Array_slice::<Item>) -> (result: Optional::<*Int32>)
{
    mutable found: Optional::<*Int32> = null;
    pipeline every(item: Item)
    {
    }
    for item in every(items)
    {
        found = item.pointer;
    }
    return found;
}
)",
            {
                "26: Returning a pointer to local variable 'x', which is destroyed when the function returns.",
                "37: Returning a pointer to local variable 'buffer', which is destroyed when the function returns.",
                "48: Storing a pointer to local variable 'x' through a pointer to memory that may outlive it.",
            }
        );
    }

    // ---- Clauses ----

    TEST_CASE("Validates that a result with several pointer inputs has a clause", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

function pick(a: *Int32, count: Int32, b: Array_slice::<Int32>) -> (result: *Int32)
{
    return a;
}

function declared(a: *Int32, b: *Int32) -> (result: *Int32);

function with_callback(a: *Int32, callback: function<() -> ()>) -> (result: *Int32)
{
    return a;
}

function value(a: *Int32, b: *Int32) -> (result: Int32)
{
    return *a;
}
)",
            {
                "3: 'result' may point into more than one input. Add 'where result depends_on a, b' with only the inputs it can point into, or 'where result is_independent' if it points into none.",
                "8: 'result' may point into more than one input. Add 'where result depends_on a, b' with only the inputs it can point into, or 'where result is_independent' if it points into none.",
            }
        );
    }

    TEST_CASE("Lifetime rules are warnings in a warn module", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(@memory_safety("warn")
module Test;

function pick(a: *Int32, b: *Int32) -> (result: *Int32)
{
    var x = 1;
    return &x;
}
)",
            {
                "4: 'result' may point into more than one input. Add 'where result depends_on a, b' with only the inputs it can point into, or 'where result is_independent' if it points into none.",
                "7: Returning a pointer to local variable 'x', which is destroyed when the function returns.",
            },
            Diagnostic_severity::Warning
        );
    }

    TEST_CASE("Validates the names in a lifetime clause at every safety level", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(@memory_safety("unchecked")
module Test;

function unknown_output(a: *Int32) -> (result: *Int32)
    where other depends_on a;

function unknown_input(a: *Int32) -> (result: *Int32)
    where result depends_on b;

function value_output(a: *Int32) -> (result: Int32)
    where result depends_on a;

function value_input(a: Int32) -> (result: *Int32)
    where result depends_on a;

function duplicate_input(a: *Int32) -> (result: *Int32)
    where result depends_on a, *a;

function duplicate_clause(a: *Int32) -> (result: *Int32)
    where result depends_on a
    where result is_independent;
)",
            {
                "5: 'other' is not an output parameter of the function.",
                "8: 'b' is not an input parameter of the function.",
                "11: 'result' does not hold a pointer, so it cannot have a lifetime dependency.",
                "14: 'a' does not hold a pointer, so nothing can depend on its lifetime.",
                "17: 'a' is listed more than once.",
                "21: 'result' already has a 'where' clause. An output has a single clause, which lists every input.",
            }
        );
    }

    TEST_CASE("Lifetimes are checked in instances of function constructors", "[Validation][Lifetimes]")
    {
        test_lifetimes(R"(module Test;

function_constructor pick(T: Type)
{
    return function (a: *T, b: *T) -> (result: *T)
        where result depends_on a
    {
        return a;
    };
}

function_constructor identity(T: Type)
{
    return function (value: T) -> (result: T)
        where result depends_on value
    {
        return value;
    };
}

function good(a: *Int32) -> (result: *Int32)
{
    var x = 1;
    var number = identity::<Int32>(1);
    var same = identity::<*Int32>(a);
    return pick::<Int32>(same, &x);
}

function bad(b: *Int32) -> (result: *Int32)
{
    var x = 1;
    return pick::<Int32>(&x, b);
}

function bad_deduced(b: *Int32) -> (result: *Int32)
{
    var x = 1;
    return pick(&x, b);
}
)",
            {
                "32: Returning a pointer to local variable 'x', which is destroyed when the function returns.",
                "38: Returning a pointer to local variable 'x', which is destroyed when the function returns.",
            }
        );

        test_lifetimes(R"(module Test;

function_constructor return_local(T: Type)
{
    return function (value: T) -> (result: *T)
    {
        return &value;
    };
}

function run() -> ()
{
    var pointer = return_local::<Int32>(1);
}
)",
            { "7: Returning a pointer to parameter 'value', which is destroyed when the function returns." }
        );
    }
}
