import iris.compiler;
import iris.compiler.clang_code_generation;
import iris.compiler.compile_time_pass;
import iris.compiler.pass_test_helpers;
import iris.core;
import iris.core.declarations;
import iris.core.formatter;
import iris.parser.convertor;

#include <catch2/catch_test_macros.hpp>

import std;

namespace iris::compiler
{
    struct Compile_time_runtime_context
    {
        iris::compiler::LLVM_data llvm_data;
        iris::compiler::Clang_context_pointer clang_context;
    };

    static Compile_time_runtime_context create_compile_time_runtime_context(
        iris::Module const& core_module,
        iris::Declaration_database const& declaration_database
    )
    {
        iris::compiler::Compilation_options const options =
        {
            .is_optimized = false,
            .debug = true,
        };

        iris::compiler::LLVM_data llvm_data = iris::compiler::initialize_llvm(options);

        iris::compiler::Clang_context_pointer clang_context = iris::compiler::create_clang_context(
            *llvm_data.context,
            *llvm_data.clang_data,
            "Iris_clang_module"
        );

        return Compile_time_runtime_context
        {
            .llvm_data = std::move(llvm_data),
            .clang_context = std::move(clang_context),
        };
    }

    static std::pmr::string run_compile_time_pass_and_format(
        std::string_view const input_text,
        std::string_view const function_name,
        Simd_target_info const simd_target_info = {}
    )
    {
        iris::compiler::tests::Parsed_module_context context = iris::compiler::tests::parse_module_context(input_text, {});
        iris::Module& core_module = context.core_module();

        iris::Function_declaration* function_declaration = iris::compiler::tests::find_mutable_function_declaration(core_module, function_name);
        REQUIRE(function_declaration != nullptr);

        iris::Function_definition* function_definition = iris::compiler::tests::find_mutable_function_definition(core_module, function_name);
        REQUIRE(function_definition != nullptr);

        Compile_time_runtime_context runtime_context = create_compile_time_runtime_context(core_module, context.declaration_database);

        std::pmr::polymorphic_allocator<> output_allocator;
        std::pmr::polymorphic_allocator<> temporaries_allocator;

        Compile_time_parameters const parameters =
        {
            .dependencies = core_module.dependencies,
            .output_allocator = output_allocator,
            .temporaries_allocator = temporaries_allocator,
            .llvm_context = *runtime_context.llvm_data.context,
            .llvm_data_layout = runtime_context.llvm_data.data_layout,
            .simd_target_info = simd_target_info,
            .declaration_database = context.declaration_database,
            .clang_context = *runtime_context.clang_context,
            .is_test_mode = false,
        };

        run_compile_time_pass_on_function(
            core_module.name,
            *function_declaration,
            *function_definition,
            parameters
        );

        return iris::compiler::tests::format_core_module_to_text(core_module);
    }

    static void run_compile_time_pass(
        iris::compiler::tests::Parsed_module_context& context,
        std::string_view const function_name
    )
    {
        iris::Module& core_module = context.core_module();

        iris::Function_declaration* function_declaration = iris::compiler::tests::find_mutable_function_declaration(core_module, function_name);
        REQUIRE(function_declaration != nullptr);

        iris::Function_definition* function_definition = iris::compiler::tests::find_mutable_function_definition(core_module, function_name);
        REQUIRE(function_definition != nullptr);

        Compile_time_runtime_context runtime_context = create_compile_time_runtime_context(core_module, context.declaration_database);

        std::pmr::polymorphic_allocator<> output_allocator;
        std::pmr::polymorphic_allocator<> temporaries_allocator;

        Compile_time_parameters const parameters =
        {
            .dependencies = core_module.dependencies,
            .output_allocator = output_allocator,
            .temporaries_allocator = temporaries_allocator,
            .llvm_context = *runtime_context.llvm_data.context,
            .llvm_data_layout = runtime_context.llvm_data.data_layout,
            .declaration_database = context.declaration_database,
            .clang_context = *runtime_context.clang_context,
            .is_test_mode = false,
        };

        run_compile_time_pass_on_function(
            core_module.name,
            *function_declaration,
            *function_definition,
            parameters
        );
    }

    TEST_CASE("Evaluates compile_time if with true condition", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_if;

var g_debug = true;

export function run_0() -> (result: Int32)
{
    compile_time if g_debug
    {
        return 0;
    }
    else
    {
        return 1;
    }
}
)";

        std::string_view const expected = R"(module compile_time_if;

var g_debug = true;

export function run_0() -> (result: Int32)
{
    {
        return 0;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_0");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time if with false condition via logical not", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_if;

var g_debug = true;

export function run_1() -> (result: Int32)
{
    compile_time if !g_debug
    {
        return 2;
    }
    else
    {
        return 3;
    }
}
)";

        std::string_view const expected = R"(module compile_time_if;

var g_debug = true;

export function run_1() -> (result: Int32)
{
    {
        return 3;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_1");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time if with all branch conditions false", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_if;

var g_value = 2;

export function run_0() -> (result: Int32)
{
    compile_time if g_value == 0
    {
        return 0;
    }
    else if g_value == 1
    {
        return 1;
    }

    return 2;
}
)";

        std::string_view const expected = R"(module compile_time_if;

var g_value = 2;

export function run_0() -> (result: Int32)
{
    {
    }
    return 2;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_0");

        CHECK(expected == actual);
    }

    TEST_CASE("Propagates compile_time var declaration and removes runtime local", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_var;

export function run() -> (result: Int32)
{
    compile_time var is_enabled = true;

    compile_time if is_enabled
    {
        return 7;
    }
    else
    {
        return 8;
    }
}
)";

        std::string_view const expected = R"(module compile_time_var;

export function run() -> (result: Int32)
{
    {
        return 7;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Propagates compile_time var declaration to expressions", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_var;

function take(a: Int32)

export function run() -> ()
{
    compile_time var v0 = 1;
    take(v0);

    {
        take(v0);
    }

    for index in 0 to v0
    {
        take(v0 + 2);
    }
}
)";

        std::string_view const expected = R"(module compile_time_var;

export function run() -> ()
{
    take(1);

    {
        take(1);
    }

    for index in 0 to 1
    {
        take(1 + 2);
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Unrolls compile_time for loop", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_for;

function foo(index: Uint64) -> ()
{
}

function run() -> ()
{
    compile_time for index in 0u64 to 3u64
    {
        foo(index);
    }
}
)";

        std::string_view const expected = R"(module compile_time_for;

function foo(index: Uint64) -> ()
{
}

function run() -> ()
{
    {
        {
            foo(0u64);
        }
        {
            foo(1u64);
        }
        {
            foo(2u64);
        }
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Unrolls compile_time for loop with an unsigned index compared in a compile_time if", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_for;

function foo(index: Uint64) -> ()
{
}

function run() -> ()
{
    compile_time for index in 0u64 to 3u64
    {
        compile_time if index > 0u64
        {
            foo(index);
        }
    }
}
)";

        std::string_view const expected = R"(module compile_time_for;

function foo(index: Uint64) -> ()
{
}

function run() -> ()
{
    {
        {
            {
            }
        }
        {
            {
                foo(1u64);
            }
        }
        {
            {
                foo(2u64);
            }
        }
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Unrolls compile_time for loop keeping the width of the range begin type", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_for;

function bar(index: Uint32) -> ()
{
}

function run() -> ()
{
    compile_time for index in 0u32 to 2u32
    {
        bar(index);
    }
}
)";

        std::string_view const expected = R"(module compile_time_for;

function bar(index: Uint32) -> ()
{
}

function run() -> ()
{
    {
        {
            bar(0u32);
        }
        {
            bar(1u32);
        }
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection size_of", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

export function run_size() -> (result: Int32)
{
    compile_time if @size_of::<Int32>() == 4u64
    {
        return 1;
    }
    else
    {
        return 0;
    }
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

export function run_size() -> (result: Int32)
{
    {
        return 1;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_size");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection simd_lane_count", "[Compile_time_pass][Passes][Simd]")
    {
        std::string_view const input = R"(module compile_time_reflection;

using Lane = Float32;

export function run_simd_lane_count() -> (result: Int32)
{
    compile_time if @simd_lane_count::<Float32>() == 8u64 && @simd_lane_count::<Lane>() == 8u64 && @simd_lane_count::<Float64>() == 4u64 && @simd_lane_count::<Int8>() == 32u64 && @simd_lane_count::<Simd_mask::<Int16>>() == 16u64 && @simd_lane_count::<Simd::<Float64, 16>>() == 16u64
    {
        return 1;
    }
    else
    {
        return 0;
    }
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

using Lane = Float32;

export function run_simd_lane_count() -> (result: Int32)
{
    {
        return 1;
    }
}
)";

        // An AVX2 target: 256-bit vectors.
        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_simd_lane_count", Simd_target_info{ .preferred_vector_bits = 256 });

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection alignment_of", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

export function run_alignment() -> (result: Int32)
{
    compile_time if @alignment_of::<Int32>() >= 1u64
    {
        return 1;
    }
    else
    {
        return 0;
    }
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

export function run_alignment() -> (result: Int32)
{
    {
        return 1;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_alignment");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection type_name", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

export function run_type_name() -> ()
{
    var value = @type_name::<Int32>();
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

export function run_type_name() -> ()
{
    var value = "Int32"c;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_type_name");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection member_count", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_member_count() -> (result: Int32)
{
    var value = @member_count::<Pair>();
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_member_count() -> (result: Int32)
{
    var value = 2u64;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_member_count");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection member_type", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_member_type() -> ()
{
    var value: @member_type::<Pair>(0u64) = 0;
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_member_type() -> ()
{
    var value: Int32 = 0;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_member_type");

        CHECK(expected == actual);
    }

    TEST_CASE("member_type records iris.builtin Type_kind import usage", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

import iris.builtin as Builtin;

struct Metadata
{
    kind: Builtin.Type_kind = Builtin.Type_kind.Int;
}

export function run_member_type_usage() -> ()
{
    var value: @member_type::<Metadata>(0u64) = Builtin.Type_kind.Struct;
}
)";

        iris::compiler::tests::Parsed_module_context context = iris::compiler::tests::parse_module_context(input, {});
        run_compile_time_pass(context, "run_member_type_usage");

        Import_module_with_alias const* const builtin_import = find_import_module_with_alias(context.core_module().dependencies, "Builtin");
        REQUIRE(builtin_import != nullptr);

        auto const location = std::find(
            builtin_import->usages.begin(),
            builtin_import->usages.end(),
            "Type_kind"
        );

        CHECK(location != builtin_import->usages.end());
    }

    TEST_CASE("Evaluates compile_time reflection type_of", "[Compile_time_pass][Passes][Type_of]")
    {
        std::string_view const input = R"(module compile_time_reflection;

export function run_type_of() -> ()
{
    var value: @type_of(0u64) = 0u64;
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

export function run_type_of() -> ()
{
    var value: Uint64 = 0u64;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_type_of");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection type_of in constructor type argument", "[Compile_time_pass][Passes][Type_of]")
    {
        std::string_view const input = R"(module compile_time_reflection;

function external_function(value: *Int32) -> ()
{
}

export function run_type_of_reinterpret(pointer: *Int32) -> ()
{
    var value = reinterpret_as::<@type_of(external_function)>(pointer);
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

function external_function(value: *Int32) -> ()
{
}

export function run_type_of_reinterpret(pointer: *Int32) -> ()
{
    var value = reinterpret_as::<function<(value: *Int32) -> ()>>(pointer);
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_type_of_reinterpret");

        CHECK(expected == actual);
    }

    TEST_CASE("Rewrites check equality to print json difference before checking", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_check;

function run(lhs: Int32, rhs: Int32) -> ()
{
    check(lhs == rhs);
}
)";

        std::string_view const expected = R"(module compile_time_check;

import iris.json as iris_json;

function run(lhs: Int32, rhs: Int32) -> ()
{
    {
        var __condition = lhs == rhs;
        check(__condition);
        if !__condition
        {
            iris_json.print_json_difference::<Int32>(&lhs, &rhs);
        }
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Rewrites check equality to print json difference before checking 2", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_check;

function run(lhs: Int32, rhs: Int32) -> ()
{
    check((1+2) == (3+4));
}
)";

        std::string_view const expected = R"(module compile_time_check;

import iris.json as iris_json;

function run(lhs: Int32, rhs: Int32) -> ()
{
    {
        var __lhs = (1 + 2);
        var __rhs = (3 + 4);
        var __condition = __lhs == __rhs;
        check(__condition);
        if !__condition
        {
            iris_json.print_json_difference::<Int32>(&__lhs, &__rhs);
        }
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("check equality records iris.json print_json_difference import usage", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_check;

import iris.json as iris_json;

function run(lhs: Int32, rhs: Int32) -> ()
{
    check(lhs == rhs);
}
)";

        iris::compiler::tests::Parsed_module_context context = iris::compiler::tests::parse_module_context(input, {});
        run_compile_time_pass(context, "run");

        Import_module_with_alias const* const json_import = find_import_module_with_alias(context.core_module().dependencies, "iris_json");
        REQUIRE(json_import != nullptr);

        auto const location = std::find(
            json_import->usages.begin(),
            json_import->usages.end(),
            "print_json_difference"
        );

        CHECK(location != json_import->usages.end());
    }

    TEST_CASE("Evaluates compile_time reflection member_offset", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_member_offset() -> (result: Int32)
{
    var value = @member_offset::<Pair>(1u64);
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_member_offset() -> (result: Int32)
{
    var value = 32u64;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_member_offset");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection member_name", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_member_name() -> ()
{
    var value = @member_name::<Pair>(1u64);
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_member_name() -> ()
{
    var value = "second"c;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_member_name");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection member_access", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_member_access(pair: Pair) -> ()
{
    var value = @member_access::<Pair>(pair, 1u64);
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_member_access(pair: Pair) -> ()
{
    var value = pair.second;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_member_access");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection member_access as an assignment target", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_member_access_assign(pair: *mutable Pair) -> ()
{
    @member_access::<Pair>(pair, 0u64) = 3;
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_member_access_assign(pair: *mutable Pair) -> ()
{
    pair.first = 3;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_member_access_assign");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection enum_count", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

enum Stance
{
    Aggressive = 0,
    Defensive = 1,
    Passive = 2,
}

export function run_enum_count() -> ()
{
    var value = @enum_count::<Stance>();
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

enum Stance
{
    Aggressive = 0,
    Defensive = 1,
    Passive = 2,
}

export function run_enum_count() -> ()
{
    var value = 3u64;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_enum_count");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection enum_name", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

enum Stance
{
    Aggressive = 0,
    Defensive = 1,
}

export function run_enum_name() -> ()
{
    var value = @enum_name::<Stance>(1u64);
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

enum Stance
{
    Aggressive = 0,
    Defensive = 1,
}

export function run_enum_name() -> ()
{
    var value = "Defensive"c;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_enum_name");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection enum_value for an explicit value", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

enum Component_id
{
    Movement = 6,
    Building = 7,
    Resource = 8,
}

export function run_enum_value() -> ()
{
    var value = @enum_value::<Component_id>(2u64);
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

enum Component_id
{
    Movement = 6,
    Building = 7,
    Resource = 8,
}

export function run_enum_value() -> ()
{
    var value = 8;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_enum_value");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection enum_value for calculated values", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

enum Mode
{
    First = 4,
    Second,
}

enum Component_id
{
    Negative = -3,
    Inverted = ~1,
    Hexadecimal = 0xF + 0x1,
    Shifted = 1 << 4,
    Sum = Shifted + 4,
    After_sum,
    From_enum = Mode.Second as Int32,
}

export function run_enum_value() -> ()
{
    var a = @enum_value::<Component_id>(0u64);
    var b = @enum_value::<Component_id>(1u64);
    var c = @enum_value::<Component_id>(2u64);
    var d = @enum_value::<Component_id>(3u64);
    var e = @enum_value::<Component_id>(4u64);
    var f = @enum_value::<Component_id>(5u64);
    var g = @enum_value::<Component_id>(6u64);
}

export function run_enum_access() -> ()
{
    compile_time if Component_id.After_sum == Component_id.Sum
    {
        var a = 1;
    }
    else
    {
        var a = 2;
    }

    compile_time if Component_id.Negative < Component_id.Hexadecimal
    {
        var b = 1;
    }
    else
    {
        var b = 2;
    }
}
)";

        std::pmr::string const values = run_compile_time_pass_and_format(input, "run_enum_value");
        CAPTURE(values);
        CHECK(values.find("var a = -3;\n    var b = -2;\n    var c = 16;\n    var d = 16;\n    var e = 20;\n    var f = 21;\n    var g = 5;\n") != std::pmr::string::npos);

        std::pmr::string const access = run_compile_time_pass_and_format(input, "run_enum_access");
        CAPTURE(access);
        CHECK(access.find("var a = 1;") == std::pmr::string::npos);
        CHECK(access.find("var a = 2;") != std::pmr::string::npos);
        CHECK(access.find("var b = 1;") != std::pmr::string::npos);
        CHECK(access.find("var b = 2;") == std::pmr::string::npos);
    }

    TEST_CASE("Evaluates compile_time reflection enum_value for an implicit value", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

enum Component_id
{
    Movement = 6,
    Building,
    Resource,
}

export function run_enum_value_implicit() -> ()
{
    var value = @enum_value::<Component_id>(2u64);
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

enum Component_id
{
    Movement = 6,
    Building,
    Resource,
}

export function run_enum_value_implicit() -> ()
{
    var value = 8;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_enum_value_implicit");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection member_access inside a compile_time for", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

function consume(value: Int32) -> ()
{
}

export function run_member_access_loop(pair: Pair) -> ()
{
    compile_time for index in 0u64 to @member_count::<Pair>()
    {
        consume(@member_access::<Pair>(pair, index));
    }
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

function consume(value: Int32) -> ()
{
}

export function run_member_access_loop(pair: Pair) -> ()
{
    {
        {
            consume(pair.first);
        }
        {
            consume(pair.second);
        }
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_member_access_loop");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection get_type_kind", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

export function run_get_type_kind() -> ()
{
    var kind = @get_type_kind::<Int32>();
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

export function run_get_type_kind() -> ()
{
    var kind = Type_kind.Int;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_get_type_kind");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection get_type_kind for Decimal", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

export function run_get_type_kind_decimal() -> ()
{
    var kind = @get_type_kind::<Decimal4>();
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

export function run_get_type_kind_decimal() -> ()
{
    var kind = Type_kind.Decimal;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_get_type_kind_decimal");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection decimal_scale", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

export function run_decimal_scale() -> ()
{
    var scale = @decimal_scale::<Decimal4>();
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

export function run_decimal_scale() -> ()
{
    var scale = 4u32;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_decimal_scale");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time var, if and Type_kind", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

export function run() -> ()
{
    compile_time var kind = @get_type_kind::<Int32>();
    compile_time if kind == Type_kind.Int
    {
        return 0;
    }
    else
    {
        return 1;
    }
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

export function run() -> ()
{
    {
        return 0;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time if comparing a reflection call to Type_kind inline", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

export function run() -> ()
{
    compile_time if @get_type_kind::<Int32>() == Type_kind.Int
    {
        return 0;
    }
    else
    {
        return 1;
    }
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

export function run() -> ()
{
    {
        return 0;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection element_type", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_element_type() -> ()
{
    var text: @element_type::<*C_char>() = 0;
    var target: @element_type::<*mutable Pair>() = {};
    var slice_element: @element_type::<Array_slice::<Float32>>() = 0.0f32;
    var array_element: @element_type::<Constant_array::<Uint16, 4>>() = 0u16;
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

struct Pair
{
    first: Int32 = 0;
    second: Int32 = 0;
}

export function run_element_type() -> ()
{
    var text: C_char = 0;
    var target: Pair = {};
    var slice_element: Float32 = 0.0f32;
    var array_element: Uint16 = 0u16;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_element_type");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time reflection element_type in constructor type argument", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

export function run_element_type_argument(values: Array_slice::<Float32>) -> ()
{
    var value = reinterpret_as::<@element_type::<Array_slice::<Float32>>()>(values.data);
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

export function run_element_type_argument(values: Array_slice::<Float32>) -> ()
{
    var value = reinterpret_as::<Float32>(values.data);
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_element_type_argument");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time enum access", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

enum My_enum
{
    value_0 = 0,
}

export function run() -> ()
{
    compile_time var value = My_enum.value_0;
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

enum My_enum
{
    value_0 = 0,
}

export function run() -> ()
{
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time enum access with implicit values", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

enum My_enum
{
    A = 1,
    B,
    C,
}

export function run() -> (result: Int32)
{
    compile_time if My_enum.B == 2
    {
        compile_time if My_enum.C == 3
        {
            return 1;
        }
        else
        {
            return 2;
        }
    }
    else
    {
        return 3;
    }
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

enum My_enum
{
    A = 1,
    B,
    C,
}

export function run() -> (result: Int32)
{
    {
        {
            return 1;
        }
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time enum access after explicit reset", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_reflection;

enum My_enum
{
    A = 3,
    B,
    C,
    D = 20,
    E,
}

export function run() -> (result: Int32)
{
    compile_time if My_enum.E == 21
    {
        return 1;
    }
    else
    {
        return 0;
    }
}
)";

        std::string_view const expected = R"(module compile_time_reflection;

enum My_enum
{
    A = 3,
    B,
    C,
    D = 20,
    E,
}

export function run() -> (result: Int32)
{
    {
        return 1;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time binary equal", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_binary_expression;

export function run_equal() -> (result: Int32)
{
    compile_time if 2i64 == 2i64
    {
        return 11;
    }
    else
    {
        return 12;
    }
}
)";

        std::string_view const expected = R"(module compile_time_binary_expression;

export function run_equal() -> (result: Int32)
{
    {
        return 11;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_equal");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time binary not_equal", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_binary_expression;

export function run_not_equal() -> (result: Int32)
{
    compile_time if 2i64 != 2i64
    {
        return 21;
    }
    else
    {
        return 22;
    }
}
)";

        std::string_view const expected = R"(module compile_time_binary_expression;

export function run_not_equal() -> (result: Int32)
{
    {
        return 22;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_not_equal");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time binary less_than", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_binary_expression;

export function run_less_than() -> (result: Int32)
{
    compile_time if 2i64 < 5i64
    {
        return 31;
    }
    else
    {
        return 32;
    }
}
)";

        std::string_view const expected = R"(module compile_time_binary_expression;

export function run_less_than() -> (result: Int32)
{
    {
        return 31;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_less_than");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time binary less_than_or_equal_to", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_binary_expression;

export function run_less_than_or_equal_to() -> (result: Int32)
{
    compile_time if 8i64 <= 5i64
    {
        return 41;
    }
    else
    {
        return 42;
    }
}
)";

        std::string_view const expected = R"(module compile_time_binary_expression;

export function run_less_than_or_equal_to() -> (result: Int32)
{
    {
        return 42;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_less_than_or_equal_to");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time binary greater_than", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_binary_expression;

export function run_greater_than() -> (result: Int32)
{
    compile_time if 8i64 > 5i64
    {
        return 51;
    }
    else
    {
        return 52;
    }
}
)";

        std::string_view const expected = R"(module compile_time_binary_expression;

export function run_greater_than() -> (result: Int32)
{
    {
        return 51;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_greater_than");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time binary greater_than_or_equal_to", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_binary_expression;

export function run_greater_than_or_equal_to() -> (result: Int32)
{
    compile_time if 3i64 >= 7i64
    {
        return 61;
    }
    else
    {
        return 62;
    }
}
)";

        std::string_view const expected = R"(module compile_time_binary_expression;

export function run_greater_than_or_equal_to() -> (result: Int32)
{
    {
        return 62;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_greater_than_or_equal_to");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time binary logical_and with both true", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_binary_expression;

export function run_logical_and_true() -> (result: Int32)
{
    compile_time if true && true
    {
        return 71;
    }
    else
    {
        return 72;
    }
}
)";

        std::string_view const expected = R"(module compile_time_binary_expression;

export function run_logical_and_true() -> (result: Int32)
{
    {
        return 71;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_logical_and_true");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time binary logical_and with one false", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_binary_expression;

export function run_logical_and_false() -> (result: Int32)
{
    compile_time if true && false
    {
        return 81;
    }
    else
    {
        return 82;
    }
}
)";

        std::string_view const expected = R"(module compile_time_binary_expression;

export function run_logical_and_false() -> (result: Int32)
{
    {
        return 82;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_logical_and_false");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time binary logical_or with one true", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_binary_expression;

export function run_logical_or_true() -> (result: Int32)
{
    compile_time if false || true
    {
        return 91;
    }
    else
    {
        return 92;
    }
}
)";

        std::string_view const expected = R"(module compile_time_binary_expression;

export function run_logical_or_true() -> (result: Int32)
{
    {
        return 91;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_logical_or_true");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time binary logical_or with both false", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_binary_expression;

export function run_logical_or_false() -> (result: Int32)
{
    compile_time if false || false
    {
        return 101;
    }
    else
    {
        return 102;
    }
}
)";

        std::string_view const expected = R"(module compile_time_binary_expression;

export function run_logical_or_false() -> (result: Int32)
{
    {
        return 102;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_logical_or_false");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time binary chained logical_and with integer comparisons", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_binary_expression;

var g_value = 1;
var g_debug = true;

export function run_chained_and() -> (result: Int32)
{
    compile_time if g_value == 1 && g_debug
    {
        return 111;
    }
    else
    {
        return 112;
    }
}
)";

        std::string_view const expected = R"(module compile_time_binary_expression;

var g_value = 1;

var g_debug = true;

export function run_chained_and() -> (result: Int32)
{
    {
        return 111;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_chained_and");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time binary chained logical_or with integer comparisons", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_binary_expression;

var g_value = 2;

export function run_chained_or() -> (result: Int32)
{
    compile_time if (g_value == 0) || (g_value == 2)
    {
        return 121;
    }
    else
    {
        return 122;
    }
}
)";

        std::string_view const expected = R"(module compile_time_binary_expression;

var g_value = 2;

export function run_chained_or() -> (result: Int32)
{
    {
        return 121;
    }
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run_chained_or");

        CHECK(expected == actual);
    }

    TEST_CASE("Evaluates compile_time for recursive expressions", "[Compile_time_pass][Passes]")
    {
        std::string_view const input = R"(module compile_time_recursive;

using System = function<(world: *mutable World) -> ()>;

struct World
{
    system: Array_slice::<System> = {};
}

function run() -> ()
{
    var a = @size_of::<World>();
    var b = @size_of::<System>();
}
)";

        std::string_view const expected = R"(module compile_time_recursive;

using System = function<(world: *mutable World) -> ()>;

struct World
{
    system: Array_slice::<System> = {};
}

function run() -> ()
{
    var a = 16u64;
    var b = 8u64;
}
)";

        std::pmr::string const actual = run_compile_time_pass_and_format(input, "run");

        CHECK(expected == actual);
    }
}
