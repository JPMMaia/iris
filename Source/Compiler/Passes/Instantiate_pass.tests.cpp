import iris.compiler;
import iris.compiler.all_passes;
import iris.compiler.clang_code_generation;
import iris.compiler.lambda_database;
import iris.compiler.clang_data;
import iris.compiler.instantiate_pass;
import iris.compiler.pass_test_helpers;
import iris.core;
import iris.core.declarations;
import iris.core.formatter;
import iris.core.hash;
import iris.core.string_hash;
import iris.parser.convertor;

#include <catch2/catch_test_macros.hpp>

import std;

namespace iris::compiler
{
    struct Instantiate_runtime_context
    {
        iris::compiler::LLVM_data llvm_data;
        iris::compiler::Clang_context_pointer clang_context;
    };

    static Instantiate_runtime_context create_instantiate_runtime_context(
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

        return Instantiate_runtime_context
        {
            .llvm_data = std::move(llvm_data),
            .clang_context = std::move(clang_context),
        };
    }

    static std::pmr::string run_instantiate_pass_and_format(
        std::string_view const input_text,
        std::span<std::string_view const> const input_dependencies_text,
        std::string_view const function_name
    )
    {
        iris::compiler::tests::Parsed_module_context context = iris::compiler::tests::parse_module_context(input_text, input_dependencies_text);
        iris::Module& core_module = context.core_module();

        iris::Function_declaration* function_declaration = iris::compiler::tests::find_mutable_function_declaration(core_module, function_name);
        REQUIRE(function_declaration != nullptr);

        iris::Function_definition* function_definition = iris::compiler::tests::find_mutable_function_definition(core_module, function_name);
        REQUIRE(function_definition != nullptr);

        Instantiate_runtime_context runtime_context = create_instantiate_runtime_context(core_module, context.declaration_database);

        std::pmr::vector<iris::Module const*> sorted_modules;
        sorted_modules.reserve(context.dependencies().size() + 1);
        for (iris::Module const& dependency_module : context.dependencies())
            sorted_modules.push_back(&dependency_module);
        sorted_modules.push_back(&core_module);

        std::pmr::polymorphic_allocator<> output_allocator;
        std::pmr::polymorphic_allocator<> temporaries_allocator;

        Lambda_database lambda_database;

        All_passes_parameters const parameters =
        {
            .target_module_name = core_module.name,
            .sorted_core_modules = sorted_modules,
            .llvm_context = *runtime_context.llvm_data.context,
            .llvm_data_layout = runtime_context.llvm_data.data_layout,
            .declaration_database = context.declaration_database,
            .lambda_database = lambda_database,
            .clang_context = *runtime_context.clang_context,
            .dependencies = core_module.dependencies,
            .instanced_declarations = core_module.instanced_declarations,
            .definitions = core_module.definitions,
            .output_allocator = output_allocator,
            .temporaries_allocator = temporaries_allocator,
            .is_test_mode = false,
        };

        run_instantiate_pass_on_function(
            core_module.name,
            *function_declaration,
            *function_definition,
            parameters
        );

        return iris::compiler::tests::format_core_module_to_text(core_module);
    }

    static std::pmr::string run_instantiate_pass_and_format(
        std::string_view const input_text,
        std::span<std::string_view const> const input_dependencies_text
    )
    {
        iris::compiler::tests::Parsed_module_context context = iris::compiler::tests::parse_module_context(input_text, input_dependencies_text);
        iris::Module& core_module = context.core_module();

        Instantiate_runtime_context runtime_context = create_instantiate_runtime_context(core_module, context.declaration_database);

        std::pmr::vector<iris::Module const*> sorted_modules;
        sorted_modules.reserve(context.dependencies().size() + 1);
        for (iris::Module const& dependency_module : context.dependencies())
            sorted_modules.push_back(&dependency_module);
        sorted_modules.push_back(&core_module);

        std::pmr::polymorphic_allocator<> output_allocator;
        std::pmr::polymorphic_allocator<> temporaries_allocator;

        Lambda_database lambda_database;

        All_passes_parameters const parameters =
        {
            .target_module_name = core_module.name,
            .sorted_core_modules = sorted_modules,
            .llvm_context = *runtime_context.llvm_data.context,
            .llvm_data_layout = runtime_context.llvm_data.data_layout,
            .declaration_database = context.declaration_database,
            .lambda_database = lambda_database,
            .clang_context = *runtime_context.clang_context,
            .dependencies = core_module.dependencies,
            .instanced_declarations = core_module.instanced_declarations,
            .definitions = core_module.definitions,
            .output_allocator = output_allocator,
            .temporaries_allocator = temporaries_allocator,
            .is_test_mode = false,
        };

        run_instantiate_pass_on_module(core_module, parameters);

        return iris::compiler::tests::format_core_module_to_text(core_module);
    }

    static bool has_import_usage(
        iris::Module_dependencies const& dependencies,
        std::string_view const alias,
        std::string_view const usage
    )
    {
        Import_module_with_alias const* const import_alias = find_import_module_with_alias(dependencies, alias);
        if (import_alias == nullptr)
            return false;

        return std::find(import_alias->usages.begin(), import_alias->usages.end(), usage) != import_alias->usages.end();
    }

    static bool has_import_usage_for_module(
        iris::Module_dependencies const& dependencies,
        std::string_view const module_name,
        std::string_view const usage
    )
    {
        Import_module_with_alias const* const import_alias = find_import_module_with_module_name(dependencies, module_name);
        if (import_alias == nullptr)
            return false;

        return std::find(import_alias->usages.begin(), import_alias->usages.end(), usage) != import_alias->usages.end();
    }

    TEST_CASE("Replaces function constructor calls after instantiation", "[Instantiate_pass][Passes]")
    {
        std::string_view const input = R"(module Function_constructor;

export function_constructor add(value_type: Type)
{
    return function (first: value_type, second: value_type) -> (result: value_type)
    {
        return first + second;
    };
}

function run() -> ()
{
    var a = add::<Int32>(1, 2);
    var b = add::<Float32>(3.0f32, 4.0f32);
    var c = add(1u32, 2u32);
}
)";

        std::string_view const expected = R"(module Function_constructor;

export function_constructor add(value_type: Type)
{
    return function (first: value_type, second: value_type) -> (result: value_type)
    {
        return first + second;
    };
}

@unique_name("Function_constructor__at__add__at__17767816870030916945")
function Function_constructor__at__add__at__17767816870030916945(first: Int32, second: Int32) -> (result: Int32)
{
    return first + second;
}

@unique_name("Function_constructor__at__add__at__13835038193234868660")
function Function_constructor__at__add__at__13835038193234868660(first: Float32, second: Float32) -> (result: Float32)
{
    return first + second;
}

@unique_name("Function_constructor__at__add__at__7997375056941093376")
function Function_constructor__at__add__at__7997375056941093376(first: Uint32, second: Uint32) -> (result: Uint32)
{
    return first + second;
}

function run() -> ()
{
    var a = Function_constructor__at__add__at__17767816870030916945(1, 2);
    var b = Function_constructor__at__add__at__13835038193234868660(3.0f32, 4.0f32);
    var c = Function_constructor__at__add__at__7997375056941093376(1u32, 2u32);
}
)";

        std::pmr::string const actual = run_instantiate_pass_and_format(input, {}, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Replaces type constructor usages after instantiation", "[Instantiate_pass][Passes]")
    {
        std::string_view const input = R"(module Type_constructor;

export type_constructor Dynamic_array(element_type: Type)
{
    return struct
    {
        data: *element_type = null;
        length: Uint64 = 0u64;
    };
}

function run(instance_0: Dynamic_array::<Float16>) -> ()
{
    var instance_1: Dynamic_array::<Int32> = {};
}
)";

        std::string_view const expected = R"(module Type_constructor;

export type_constructor Dynamic_array(element_type: Type)
{
    return struct
    {
        data: *element_type = null;
        length: Uint64 = 0u64;
    };
}

@unique_name("Type_constructor__at__Dynamic_array__at__1921096279545076101")
struct Type_constructor__at__Dynamic_array__at__1921096279545076101
{
    data: *Float16 = null;
    length: Uint64 = 0u64;
}

@unique_name("Type_constructor__at__Dynamic_array__at__8796008789442667680")
struct Type_constructor__at__Dynamic_array__at__8796008789442667680
{
    data: *Int32 = null;
    length: Uint64 = 0u64;
}

function run(instance_0: Type_constructor__at__Dynamic_array__at__1921096279545076101) -> ()
{
    var instance_1: Type_constructor__at__Dynamic_array__at__8796008789442667680 = {};
}
)";

        std::pmr::string const actual = run_instantiate_pass_and_format(input, {}, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Instantiates members of structs", "[Instantiate_pass][Passes]")
    {
        std::string_view const input = R"(module Type_constructor;

export type_constructor Dynamic_array(element_type: Type)
{
    return struct
    {
        data: *element_type = null;
        length: Uint64 = 0u64;
    };
}

struct My_array
{
    data: Dynamic_array::<Int32> = {};
}
)";

        std::string_view const expected = R"(module Type_constructor;

export type_constructor Dynamic_array(element_type: Type)
{
    return struct
    {
        data: *element_type = null;
        length: Uint64 = 0u64;
    };
}

@unique_name("Type_constructor__at__Dynamic_array__at__8796008789442667680")
struct Type_constructor__at__Dynamic_array__at__8796008789442667680
{
    data: *Int32 = null;
    length: Uint64 = 0u64;
}

struct My_array
{
    data: Type_constructor__at__Dynamic_array__at__8796008789442667680 = {};
}
)";

        std::pmr::string const actual = run_instantiate_pass_and_format(input, {});

        CHECK(expected == actual);
    }

    TEST_CASE("Instantiates nested function constructor calls across module boundary", "[Instantiate_pass][Passes]")
    {
        std::string_view const dependency = R"(module iris.json;

import another_module as am;

function use_internal() -> ()
{
}

export function_constructor to_json(value_type: Type)
{
    return function(value: *value_type) -> ()
    {
        use_internal();
        am.foo();
    };
}

export function_constructor print_json(value_type: Type)
{
    return function(value: *value_type) -> ()
    {
        to_json::<value_type>(value);
    };
}
)";

        std::string_view const input = R"(module json_usage;

import iris.json as iris_json;

function run(value: *Int32) -> ()
{
    iris_json.print_json::<Int32>(value);
}
)";


        std::string_view const expected = R"(module json_usage;

import iris.json as iris_json;
import another_module as am;

function run(value: *Int32) -> ()
{
    iris.json__at__print_json__at__11944091517957075316(value);
}

@unique_name("iris.json.use_internal")
function iris.json.use_internal() -> ()
{
}

@unique_name("iris.json__at__to_json__at__14337162453210386423")
function iris.json__at__to_json__at__14337162453210386423(value: *Int32) -> ()
{
    iris.json.use_internal();
    am.foo();
}

@unique_name("iris.json__at__print_json__at__11944091517957075316")
function iris.json__at__print_json__at__11944091517957075316(value: *Int32) -> ()
{
    iris.json__at__to_json__at__14337162453210386423(value);
}
)";
        std::array<std::string_view, 1> const dependencies = { dependency };
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Instantiates function constructor calls print_json", "[Instantiate_pass][Passes]")
    {
        std::string_view const input = R"(module json_usage;

function_constructor to_json(value_type: Type)
{
    return function(value: *value_type) -> ()
    {
    };
}

function_constructor print_json(value_type: Type)
{
    return function(value: *value_type) -> ()
    {
        to_json::<value_type>(value);
    };
}

export function run(value: *Int32) -> ()
{
    print_json::<Int32>(value);
}
)";

        std::string_view const expected = R"(module json_usage;

function_constructor to_json(value_type: Type)
{
    return function (value: *value_type) -> ()
    {
    };
}

@unique_name("json_usage__at__to_json__at__15538507724022955306")
function json_usage__at__to_json__at__15538507724022955306(value: *Int32) -> ()
{
}

function_constructor print_json(value_type: Type)
{
    return function (value: *value_type) -> ()
    {
        to_json::<value_type>(value);
    };
}

@unique_name("json_usage__at__print_json__at__4838214516180769282")
function json_usage__at__print_json__at__4838214516180769282(value: *Int32) -> ()
{
    json_usage__at__to_json__at__15538507724022955306(value);
}

export function run(value: *Int32) -> ()
{
    json_usage__at__print_json__at__4838214516180769282(value);
}
)";

        std::pmr::string const actual = run_instantiate_pass_and_format(input, {}, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Rewrites nested constructor calls across modules", "[Instantiate_pass][Passes]")
    {
        std::string_view const dependency = R"(module iris.json_nested;

function use_internal() -> ()
{
}

export function_constructor to_json(value_type: Type)
{
    return function(value: *value_type) -> ()
    {
        if true
        {
            use_internal();
        }
    };
}
)";

        std::string_view const input = R"(module json_nested_usage;

import iris.json_nested as json_nested;

function run(value: *Int32) -> ()
{
    json_nested.to_json::<Int32>(value);
}
)";

        std::string_view const expected = R"(module json_nested_usage;

import iris.json_nested as json_nested;

@unique_name("iris.json_nested.use_internal")
function iris.json_nested.use_internal() -> ()
{
}

function run(value: *Int32) -> ()
{
    iris.json_nested__at__to_json__at__7014527333063429389(value);
}

@unique_name("iris.json_nested__at__to_json__at__7014527333063429389")
function iris.json_nested__at__to_json__at__7014527333063429389(value: *Int32) -> ()
{
    if true
    {
        iris.json_nested.use_internal();
    }
}
)";
        std::array<std::string_view, 1> const dependencies = { dependency };
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Imports the module a nested instance comes from when the target does not", "[Instantiate_pass][Passes]")
    {
        std::string_view const inner = R"(module nested_inner;

export function helper() -> ()
{
}

export function_constructor make(value_type: Type)
{
    return function(value: *value_type) -> ()
    {
        helper();
    };
}
)";

        std::string_view const outer = R"(module nested_outer;

import nested_inner as nested_inner;

export function_constructor wrap(value_type: Type)
{
    return function(value: *value_type) -> ()
    {
        nested_inner.make::<value_type>(value);
    };
}
)";

        std::string_view const input = R"(module nested_usage;

import nested_outer as nested_outer;

function run(value: *Int32) -> ()
{
    nested_outer.wrap::<Int32>(value);
}
)";

        std::array<std::string_view, 2> const dependencies = { inner, outer };
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies, "run");

        CHECK(actual.find("import nested_inner as iris_instance_import_nested_inner;") != std::pmr::string::npos);
        CHECK(actual.find("iris_instance_import_nested_inner.helper();") != std::pmr::string::npos);
    }

    TEST_CASE("Duplicates private function dependencies recursively across modules", "[Instantiate_pass][Passes]")
    {
        std::string_view const dependency = R"(module iris.json_recursive;

function private_leaf() -> ()
{
}

function private_mid() -> ()
{
    private_leaf();
}

export function_constructor to_json(value_type: Type)
{
    return function(value: *value_type) -> ()
    {
        private_mid();
    };
}
)";

        std::string_view const input = R"(module json_recursive_usage;

import iris.json_recursive as json_recursive;

function run(value: *Int32) -> ()
{
    json_recursive.to_json::<Int32>(value);
}
)";

        std::string_view const expected = R"(module json_recursive_usage;

import iris.json_recursive as json_recursive;

@unique_name("iris.json_recursive.private_leaf")
function iris.json_recursive.private_leaf() -> ()
{
}

function run(value: *Int32) -> ()
{
    iris.json_recursive__at__to_json__at__12744411881746136702(value);
}

@unique_name("iris.json_recursive.private_mid")
function iris.json_recursive.private_mid() -> ()
{
    iris.json_recursive.private_leaf();
}

@unique_name("iris.json_recursive__at__to_json__at__12744411881746136702")
function iris.json_recursive__at__to_json__at__12744411881746136702(value: *Int32) -> ()
{
    iris.json_recursive.private_mid();
}
)";
        std::array<std::string_view, 1> const dependencies = { dependency };
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Rewrites nested constructor calls across modules 2", "[Instantiate_pass][Passes]")
    {
        std::string_view const dependency = R"(module iris.json_nested;

export struct Write_stream
{
    write: function<(value: *C_char) -> ()> = null;
}

function print_to_stdout(value: *C_char) -> ()
{
}

export function_constructor print_json(value_type: Type)
{
    return function(value: *value_type) -> ()
    {
        var stream: Write_stream = explicit {
            write: print_to_stdout
        };
    };
}
)";

        std::string_view const input = R"(module json_nested_usage;

import iris.json_nested as json_nested;

function run(value: *Int32) -> ()
{
    json_nested.print_json::<Int32>(value);
}
)";

        std::string_view const expected = R"(module json_nested_usage;

import iris.json_nested as json_nested;

function run(value: *Int32) -> ()
{
    iris.json_nested__at__print_json__at__15638429719736336031(value);
}

@unique_name("iris.json_nested.print_to_stdout")
function iris.json_nested.print_to_stdout(value: *C_char) -> ()
{
}

@unique_name("iris.json_nested__at__print_json__at__15638429719736336031")
function iris.json_nested__at__print_json__at__15638429719736336031(value: *Int32) -> ()
{
    var stream: json_nested.Write_stream = explicit {
        write: iris.json_nested.print_to_stdout
    };
}
)";
        std::array<std::string_view, 1> const dependencies = { dependency };
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies, "run");

        CHECK(expected == actual);
    }

    TEST_CASE("Adds import usages for rewritten constructor accesses", "[Instantiate_pass][Passes]")
    {
        std::string_view const dependency = R"(module iris.json_usage_test;

import another_module as am;

function use_internal() -> ()
{
}

export function_constructor to_json(value_type: Type)
{
    return function(value: *value_type) -> ()
    {
        use_internal();
        am.foo();
    };
}

export function_constructor print_json(value_type: Type)
{
    return function(value: *value_type) -> ()
    {
        to_json::<value_type>(value);
    };
}
)";

        std::string_view const input = R"(module json_usage_test;

import iris.json_usage_test as iris_json;

function run(value: *Int32) -> ()
{
    iris_json.print_json::<Int32>(value);
}
)";

        std::array<std::string_view, 1> const dependencies = { dependency };
        iris::compiler::tests::Parsed_module_context context = iris::compiler::tests::parse_module_context(input, dependencies);
        iris::Module& core_module = context.core_module();

        iris::Function_declaration* function_declaration = iris::compiler::tests::find_mutable_function_declaration(core_module, "run");
        REQUIRE(function_declaration != nullptr);

        iris::Function_definition* function_definition = iris::compiler::tests::find_mutable_function_definition(core_module, "run");
        REQUIRE(function_definition != nullptr);

        Instantiate_runtime_context runtime_context = create_instantiate_runtime_context(core_module, context.declaration_database);

        std::pmr::vector<iris::Module const*> sorted_modules;
        sorted_modules.reserve(context.dependencies().size() + 1);
        for (iris::Module const& dependency_module : context.dependencies())
            sorted_modules.push_back(&dependency_module);
        sorted_modules.push_back(&core_module);

        std::pmr::polymorphic_allocator<> output_allocator;
        std::pmr::polymorphic_allocator<> temporaries_allocator;

        Lambda_database lambda_database;

        All_passes_parameters const parameters =
        {
            .target_module_name = core_module.name,
            .sorted_core_modules = sorted_modules,
            .llvm_context = *runtime_context.llvm_data.context,
            .llvm_data_layout = runtime_context.llvm_data.data_layout,
            .declaration_database = context.declaration_database,
            .lambda_database = lambda_database,
            .clang_context = *runtime_context.clang_context,
            .dependencies = core_module.dependencies,
            .instanced_declarations = core_module.instanced_declarations,
            .definitions = core_module.definitions,
            .output_allocator = output_allocator,
            .temporaries_allocator = temporaries_allocator,
            .is_test_mode = false,
        };

        run_instantiate_pass_on_function(
            core_module.name,
            *function_declaration,
            *function_definition,
            parameters
        );

        CHECK(!has_import_usage(core_module.dependencies, "iris_json", "use_internal"));
        CHECK(has_import_usage_for_module(core_module.dependencies, "another_module", "foo"));
    }

    TEST_CASE("Instantiates function constructors assigned to global variables", "[Instantiate_pass][Passes]")
    {
        std::string_view const input = R"(module Test;

export function_constructor foo(Value_type: Type)
{
    return function (value: Value_type) -> ()
    {
    };
}

var bar = foo::<Float32>;
)";

        std::pmr::string const actual = run_instantiate_pass_and_format(input, {});

        std::string_view const expected = R"(module Test;

export function_constructor foo(Value_type: Type)
{
    return function (value: Value_type) -> ()
    {
    };
}

@unique_name("Test__at__foo__at__13299378529032138137")
function Test__at__foo__at__13299378529032138137(value: Float32) -> ()
{
}

var bar = Test__at__foo__at__13299378529032138137;
)";

        CHECK(expected == actual);
    }

    TEST_CASE("Instantiates function constructors assigned to global variables across module boundary", "[Instantiate_pass][Passes]")
    {
        std::string_view const dependency = R"(module iris.functions;

export function_constructor to_json(Value_type: Type)
{
    return function (value: *Value_type) -> ()
    {
    };
}
)";

        std::string_view const input = R"(module Test;

import iris.functions as fns;

var bar = fns.to_json::<Int32>;
)";

        std::array<std::string_view, 1> const dependencies = { dependency };
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies);

        std::string_view const expected = R"(module Test;

import iris.functions as fns;

var bar = iris.functions__at__to_json__at__822345616742601800;

@unique_name("iris.functions__at__to_json__at__822345616742601800")
function iris.functions__at__to_json__at__822345616742601800(value: *Int32) -> ()
{
}
)";

        CHECK(expected == actual);
    }

    TEST_CASE("Instantiates typed function constructors assigned to global variables", "[Instantiate_pass][Passes]")
    {
        std::string_view const input = R"(module Test;

export function_constructor foo(Value_type: Type)
{
    return function (value: Value_type) -> ()
    {
    };
}

var bar: function<(value: Float32) -> ()> = foo::<Float32>;
)";

        std::pmr::string const actual = run_instantiate_pass_and_format(input, {});

        std::string_view const expected = R"(module Test;

export function_constructor foo(Value_type: Type)
{
    return function (value: Value_type) -> ()
    {
    };
}

@unique_name("Test__at__foo__at__13299378529032138137")
function Test__at__foo__at__13299378529032138137(value: Float32) -> ()
{
}

var bar: function<(value: Float32) -> ()> = Test__at__foo__at__13299378529032138137;
)";

        CHECK(expected == actual);
    }

    TEST_CASE("Instantiates typed function constructors assigned to global variables across module boundary", "[Instantiate_pass][Passes]")
    {
        std::string_view const dependency = R"(module iris.functions;

export function_constructor to_json(Value_type: Type)
{
    return function (value: *Value_type) -> ()
    {
    };
}
)";

        std::string_view const input = R"(module Test;

import iris.functions as fns;

var bar: function<(value: *Int32) -> ()> = fns.to_json::<Int32>;
)";

        std::array<std::string_view, 1> const dependencies = { dependency };
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies);

        std::string_view const expected = R"(module Test;

import iris.functions as fns;

var bar: function<(value: *Int32) -> ()> = iris.functions__at__to_json__at__822345616742601800;

@unique_name("iris.functions__at__to_json__at__822345616742601800")
function iris.functions__at__to_json__at__822345616742601800(value: *Int32) -> ()
{
}
)";

        CHECK(expected == actual);
    }

    TEST_CASE("Does not instantiate functions using global variable that are already instantiated in imported modules", "[Instantiate_pass][Passes]")
    {
        std::string_view const dependency = R"(module iris.functions;

function_constructor to_json(Value_type: Type)
{
    return function (value: *Value_type) -> ()
    {
    };
}

export var to_json_int32 = to_json::<Int32>;
)";

        std::string_view const input = R"(module Test;

import iris.functions as fns;

function run() -> ()
{
    var a = 0;
    fns.to_json_int32(&a);
}
)";

        std::array<std::string_view, 1> const dependencies = { dependency };
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies);

        std::string_view const expected = R"(module Test;

import iris.functions as fns;

function run() -> ()
{
    var a = 0;
    fns.to_json_int32(&a);
}
)";

        CHECK(expected == actual);
    }

    TEST_CASE("Does not instantiate types using alias that are already instantiated in imported modules", "[Instantiate_pass][Passes]")
    {
        std::string_view const dependency = R"(module type_constructors;

type_constructor Dynamic_array(element_type: Type)
{
    return struct
    {
        data: *element_type = null;
        length: Uint64 = 0u64;
    };
}

export using Dynamic_array_int32 = Dynamic_array::<Int32>;
)";

        std::string_view const input = R"(module Test;

import type_constructors as type_constructors;

function run() -> ()
{
    var a: type_constructors.Dynamic_array_int32 = {};
}
)";

        std::array<std::string_view, 1> const dependencies = { dependency };
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies);

        std::string_view const expected = R"(module Test;

import type_constructors as type_constructors;

function run() -> ()
{
    var a: type_constructors.Dynamic_array_int32 = {};
}
)";

        CHECK(expected == actual);
    }

    TEST_CASE("Struct member types are also replaced", "[Instantiate_pass][Passes]")
    {
        std::string_view const input = R"(module Test;

type_constructor Vector3(Value_type: Type)
{
    return struct
    {
        x: Value_type = 0 as Value_type;
        y: Value_type = 0 as Value_type;
        z: Value_type = 0 as Value_type;
    };
}

type_constructor Transform(Value_type: Type)
{
    return struct
    {
        translation: Vector3::<Value_type> = {};
        scale: Vector3::<Value_type> = {};
    };
}

using Transformf32 = Transform::<Float32>;
)";

        std::array<std::string_view, 0> const dependencies = {};
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies);

        std::string_view const expected = R"(module Test;

type_constructor Vector3(Value_type: Type)
{
    return struct
    {
        x: Value_type = 0 as Value_type;
        y: Value_type = 0 as Value_type;
        z: Value_type = 0 as Value_type;
    };
}

@unique_name("Test__at__Vector3__at__9154931941353184484")
struct Test__at__Vector3__at__9154931941353184484
{
    x: Float32 = 0 as Float32;
    y: Float32 = 0 as Float32;
    z: Float32 = 0 as Float32;
}

type_constructor Transform(Value_type: Type)
{
    return struct
    {
        translation: Vector3::<Value_type> = {};
        scale: Vector3::<Value_type> = {};
    };
}

@unique_name("Test__at__Transform__at__15889164068375548787")
struct Test__at__Transform__at__15889164068375548787
{
    translation: Test__at__Vector3__at__9154931941353184484 = {};
    scale: Test__at__Vector3__at__9154931941353184484 = {};
}

using Transformf32 = Test__at__Transform__at__15889164068375548787;
)";

        CHECK(expected == actual);
    }

    TEST_CASE("Types are replaced recursively", "[Instantiate_pass][Passes]")
    {
        std::string_view const input = R"(module Test;

export type_constructor Hash_map_node(Key_type: Type, Value_type: Type)
{
    return struct
    {
        key: Key_type = {};
        value: Value_type = {};
    };
}

export type_constructor Hash_map(Key_type: Type, Value_type: Type)
{
    return struct
    {
        slots: Soa_array_view::<mutable Hash_map_node::<Key_type, Value_type>> = {};
        count: Uint64 = 0u64;
        capacity: Uint64 = 0u64;
    };
}

export function_constructor create_hash_map(Key_type: Type, Value_type: Type)
{
    return function (capacity: Uint64, allocator: *alloc.Allocator) -> (map: Hash_map::<Key_type, Value_type>)
    {
        var slots_size_bytes = calculate_soa_array_size_bytes::<Hash_map_node::<Key_type, Value_type>>(capacity);
        var memory = allocator->allocate(slots_size_bytes, 8u64);
        var slots_raw_memory = reinterpret_as::<*mutable Void>(memory);
        var slots = create_soa_array_view_from_pointer::<Hash_map_node::<Key_type, Value_type>>(slots_raw_memory, slots_size_bytes);

        return explicit {
            slots: slots,
            count: 0u64,
            capacity: capacity
        };
    };
}

function run() -> ()
{
    var hash_map = create_hash_map::<Uint64, Uint64>(1u64, null);
}
)";

        std::array<std::string_view, 0> const dependencies = {};
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies);

        std::string_view const expected = R"(module Test;

export type_constructor Hash_map_node(Key_type: Type, Value_type: Type)
{
    return struct
    {
        key: Key_type = {};
        value: Value_type = {};
    };
}

@unique_name("Test__at__Hash_map_node__at__16012875981245960104")
struct Test__at__Hash_map_node__at__16012875981245960104
{
    key: Uint64 = {};
    value: Uint64 = {};
}

export type_constructor Hash_map(Key_type: Type, Value_type: Type)
{
    return struct
    {
        slots: Soa_array_view::<mutable Hash_map_node::<Key_type, Value_type>> = {};
        count: Uint64 = 0u64;
        capacity: Uint64 = 0u64;
    };
}

@unique_name("Test__at__Hash_map__at__12744662031646597179")
struct Test__at__Hash_map__at__12744662031646597179
{
    slots: Soa_array_view::<mutable Test__at__Hash_map_node__at__16012875981245960104> = {};
    count: Uint64 = 0u64;
    capacity: Uint64 = 0u64;
}

export function_constructor create_hash_map(Key_type: Type, Value_type: Type)
{
    return function (capacity: Uint64, allocator: *Allocator) -> (map: Hash_map::<Key_type, Value_type>)
    {
        var slots_size_bytes = calculate_soa_array_size_bytes::<Hash_map_node::<Key_type, Value_type>>(capacity);
        var memory = allocator->allocate(slots_size_bytes, 8u64);
        var slots_raw_memory = reinterpret_as::<*mutable Void>(memory);
        var slots = create_soa_array_view_from_pointer::<Hash_map_node::<Key_type, Value_type>>(slots_raw_memory, slots_size_bytes);

        return explicit {
            slots: slots,
            count: 0u64,
            capacity: capacity
        };
    };
}

@unique_name("Test__at__create_hash_map__at__10328779258422446284")
function Test__at__create_hash_map__at__10328779258422446284(capacity: Uint64, allocator: *Allocator) -> (map: Test__at__Hash_map__at__12744662031646597179)
{
    var slots_size_bytes = calculate_soa_array_size_bytes::<Test__at__Hash_map_node__at__16012875981245960104>(capacity);
    var memory = allocator->allocate(slots_size_bytes, 8u64);
    var slots_raw_memory = reinterpret_as::<*mutable Void>(memory);
    var slots = create_soa_array_view_from_pointer::<Test__at__Hash_map_node__at__16012875981245960104>(slots_raw_memory, slots_size_bytes);

    return explicit {
        slots: slots,
        count: 0u64,
        capacity: capacity
    };
}

function run() -> ()
{
    var hash_map = Test__at__create_hash_map__at__10328779258422446284(1u64, null);
}
)";

        CHECK(expected == actual);
    }

    TEST_CASE("Variables of an instantiated function hide the declarations of its module", "[Instantiate_pass][Passes]")
    {
        std::string_view const library_text = R"(module Library;

import Items as items;

export mutable count: Int32 = 1;

export function get(x: Int32) -> (result: Int32)
{
    return x;
}

export function_constructor read(T: Type)
{
    return function (value: T, count: Int32, items: items.Item) -> (result: Int32)
        precondition "count" { count > 0 }
        postcondition "result" { result > 0 }
    {
        for index in 0 to 2
        {
            var get = count;
            var a = get;
        }
        var b = get(items.x);
        return b + count;
    };
}
)";

        std::string_view const items_text = R"(module Items;

export struct Item
{
    x: Int32 = 1;
}
)";

        std::string_view const input = R"(module User;

import Items as items;
import Library as library;

function run(item: items.Item) -> ()
{
    var a = library.read::<Int32>(1, 2, item);
}
)";

        std::array<std::string_view, 2> const dependencies = { items_text, library_text };
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies, "run");

        INFO(actual);
        CHECK(actual.contains("{ count > 0 }"));
        CHECK(actual.contains("{ result > 0 }"));
        CHECK(actual.contains("var get = count;"));
        CHECK(actual.contains("var a = get;"));
        CHECK(actual.contains("var b = library.get(items.x);"));
        CHECK(actual.contains("return b + count;"));
    }

    TEST_CASE("An instantiated function names the module directly when a variable has the name of the import alias", "[Instantiate_pass][Passes]")
    {
        std::string_view const library_text = R"(module My.Library;

export function get(x: Int32) -> (result: Int32)
{
    return x;
}

export function_constructor read(T: Type)
{
    return function (library: Int32, value: T) -> (result: Int32)
    {
        return get(library);
    };
}
)";

        std::string_view const input = R"(module User;

import My.Library as library;

function run() -> ()
{
    var a = library.read::<Int32>(1, 2);
}
)";

        std::array<std::string_view, 1> const dependencies = { library_text };
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies, "run");

        INFO(actual);
        CHECK(actual.contains("return module:My.Library.get(library);"));
    }

    TEST_CASE("A variable with the name of an import alias is the receiver of a generic function", "[Instantiate_pass][Passes]")
    {
        std::string_view const library_text = R"(module Library;

export type_constructor Box(T: Type)
{
    return struct
    {
        x: T = {};
    };
}

export function_constructor first(T: Type)
{
    return function (box: *Box::<T>, other: T) -> (result: T)
    {
        return box->x;
    };
}
)";

        std::string_view const input = R"(module User;

import Library as library;

function run(library: library.Box::<Int32>) -> ()
{
    var a = library.first(1);
}
)";

        std::array<std::string_view, 1> const dependencies = { library_text };
        std::pmr::string const actual = run_instantiate_pass_and_format(input, dependencies, "run");

        INFO(actual);
        CHECK(actual.contains("(&library, 1);"));
    }
}
