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
import iris.compiler;
import iris.compiler.analysis;
import iris.compiler.diagnostic;
import iris.compiler.validation;
import iris.core;
import iris.core.declarations;
import iris.core.types;
import iris.parser.convertor;
import iris.parser.parse_tree;
import iris.parser.parser;

namespace iris::compiler
{
    void print_diagnostics(std::span<Diagnostic const> const diagnostics)
    {
        std::fprintf(stderr, "[\n");
        for (std::size_t index = 0; index < diagnostics.size(); ++index)
        {
            std::pmr::string const diagnostic_string = diagnostic_to_string(diagnostics[index], {}, {});
            std::fprintf(stderr, "    %s", diagnostic_string.c_str());
            std::fprintf(stderr, index + 1 == diagnostics.size() ? ",\n" : "\n");
        }
        std::fprintf(stderr, "]\n");
    }

    std::pmr::vector<Diagnostic> parse_and_collect_parser_diagnostics(std::string_view const input_text)
    {
        iris::parser::Parser parser = iris::parser::create_parser();

        iris::parser::Parse_tree parse_tree = iris::parser::parse(
            parser,
            std::pmr::u8string{ reinterpret_cast<char8_t const*>(input_text.data()), input_text.size() }
        );

        std::pmr::vector<Diagnostic> diagnostics = create_parser_diagnostics(
            std::filesystem::path{"test.iris"},
            parse_tree,
            {},
            {}
        );

        iris::parser::destroy_tree(std::move(parse_tree));
        iris::parser::destroy_parser(std::move(parser));

        return diagnostics;
    }

    // Defined in Validation_code_generation.tests.cpp.
    void test_generate_code(std::string_view input_text);

    std::pmr::vector<iris::compiler::Diagnostic> validate_module_text(
        std::string_view const input_text,
        std::span<std::string_view const> const input_dependencies_text
    )
    {
        Declaration_database declaration_database = create_declaration_database();

        Analysis_options const options
        {
            .validate = true,
        };

        std::pmr::vector<iris::Module> dependency_core_modules;
        dependency_core_modules.reserve(1 + input_dependencies_text.size());

        {
            std::optional<iris::Module> builtin_module = iris::parser::parse_and_convert_to_module(iris::common::get_builtin_module_file_path(), {}, {});
            REQUIRE(builtin_module.has_value());
            dependency_core_modules.push_back(std::move(builtin_module.value()));
            add_declarations(declaration_database, dependency_core_modules.back());
        }

        for (std::size_t index = 0; index < input_dependencies_text.size(); ++index)
        {
            std::string_view const dependency_text = input_dependencies_text[index];

            std::optional<iris::Module> dependency_module = iris::parser::parse_and_convert_to_module(
                dependency_text,
                std::nullopt,
                {},
                {}
            );
            REQUIRE(dependency_module.has_value());
            dependency_core_modules.push_back(std::move(dependency_module.value()));

            add_declarations(declaration_database, dependency_core_modules.back());
            Analysis_result const result = process_module(
                dependency_core_modules.back(),
                declaration_database,
                options,
                {}
            );
            REQUIRE(result.diagnostics.empty());
        }

        std::optional<iris::Module> core_module = iris::parser::parse_and_convert_to_module(
            input_text,
            std::nullopt,
            {},
            {}
        );
        REQUIRE(core_module.has_value());

        add_declarations(declaration_database, core_module.value());

        Analysis_result result = process_module(
            core_module.value(),
            declaration_database,
            options,
            {}
        );

        return std::move(result.diagnostics);
    }

    void test_validate_module(
        std::string_view const input_text,
        std::span<std::string_view const> const input_dependencies_text,
        std::span<iris::compiler::Diagnostic const> const expected_diagnostics
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> const actual_diagnostics = validate_module_text(input_text, input_dependencies_text);

        if (actual_diagnostics.size() != expected_diagnostics.size())
        {
            std::fprintf(stderr, "actual_diagnostics.size() != expected_diagnostics.size()\n");

            std::fprintf(stderr, "actual_diagnostics = ");
            print_diagnostics(actual_diagnostics);

            std::fprintf(stderr, "\nexpected_diagnostics = ");
            print_diagnostics(expected_diagnostics);
        }

        REQUIRE(actual_diagnostics.size() == expected_diagnostics.size());

        for (std::size_t index = 0; index < actual_diagnostics.size(); ++index)
        {
            iris::compiler::Diagnostic const& actual_diagnostic = actual_diagnostics[index];
            iris::compiler::Diagnostic const& expected_diagnostic = expected_diagnostics[index];
            CHECK(actual_diagnostic == expected_diagnostic);
        }
    }

    // Validation accepts the module, and so does code generation. Prefer this to
    // test_validate_module for accepted code, so that `iris check` and `iris build` agree.
    void test_validate_and_compile(std::string_view const input_text)
    {
        test_validate_module(input_text, {}, {});
        test_generate_code(input_text);
    }

    TEST_CASE("Validates that a import alias is a not a duplicate", "[Validation][Import]")
    {
        std::string_view const input = R"(module Test;

import module_a as module_a;
import module_b as module_a;
)";

        std::string_view const module_a_input = "module module_a;";
        std::string_view const module_b_input = "module module_b;";
        
        std::pmr::vector<std::string_view> const dependencies = { module_a_input, module_b_input };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(4, 20, 4, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Duplicate import alias 'module_a'.",
                .related_information = {},
            }
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that a import module exists", "[Validation][Import]")
    {
        std::string_view const input = R"(module Test;

import my.module_a as my_module;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 8, 3, 19),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot find module 'my.module_a'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that an alias is not defined in terms of itself", "[Validation][Alias]")
    {
        std::string_view const input = R"(module Test;

using X = X;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            {
                .range = create_source_range(3, 7, 3, 8),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Alias 'X' is defined in terms of itself.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that two aliases are not defined in terms of each other", "[Validation][Alias]")
    {
        std::string_view const input = R"(module Test;

using A = B;
using B = A;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            {
                .range = create_source_range(3, 7, 3, 8),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Alias 'A' is defined in terms of itself.",
                .related_information = {},
            },
            {
                .range = create_source_range(4, 7, 4, 8),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Alias 'B' is defined in terms of itself.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Allows an alias chain that is not a cycle", "[Validation][Alias]")
    {
        std::string_view const input = R"(module Test;

using A = Int32;
using B = A;
using C = B;
)";

        test_validate_module(input, {}, {});
    }

    TEST_CASE("Reports a syntax error at the token that caused it", "[Validation][Parser]")
    {
        std::string_view const input = R"(module Test;

export function f() -> (result: Int32)
{
    return 1
}
)";

        std::pmr::vector<Diagnostic> const diagnostics = parse_and_collect_parser_diagnostics(input);

        REQUIRE(diagnostics.size() == 1);
        CHECK(diagnostics[0].source == Diagnostic_source::Parser);
        CHECK(diagnostics[0].severity == Diagnostic_severity::Error);
        CHECK(diagnostics[0].file_path == std::filesystem::path{"test.iris"});
        CHECK(diagnostics[0].range.start.line == 5);
        CHECK(diagnostics[0].message == "Unexpected token.");
    }

    TEST_CASE("Reports no parser diagnostics for a file that parses", "[Validation][Parser]")
    {
        std::string_view const input = R"(module Test;

export function f() -> (result: Int32)
{
    return 1;
}
)";

        std::pmr::vector<Diagnostic> const diagnostics = parse_and_collect_parser_diagnostics(input);

        CHECK(diagnostics.empty());
    }

    TEST_CASE("Validates that a declaration name is not a duplicate", "[Validation][Declaration]")
    {
        std::string_view const input = R"(module Test;

struct My_type
{
}

union My_type
{
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            {
                .range = create_source_range(7, 7, 7, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Duplicate declaration name 'My_type'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a declaration name is not a builtin type", "[Validation][Declaration]")
    {
        std::string_view const input = R"(module Test;

struct Int32
{
}

union Float32
{
}

using true = Float32;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 8, 3, 13),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Invalid declaration name 'Int32' which is a reserved keyword.",
                .related_information = {},
            },
            {
                .range = create_source_range(7, 7, 7, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Invalid declaration name 'Float32' which is a reserved keyword.",
                .related_information = {},
            },
            {
                .range = create_source_range(11, 7, 11, 11),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Invalid declaration name 'true' which is a reserved keyword.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that enum member names are different from each other", "[Validation][Enum]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    a = 0,
    b = 1,
    b = 2,
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 5, 7, 6),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Duplicate enum value name 'My_enum.b'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that enum values are signed 32-bit integers", "[Validation][Enum]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    a = 0,
    b = 1i16,
    c = 2.0f32,
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 9, 6, 13),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Enum value 'My_enum.b' must be a Int32 type.",
                .related_information = {},
            },
            {
                .range = create_source_range(7, 9, 7, 15),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Enum value 'My_enum.c' must be a Int32 type.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that enum values can be computed at compile-time", "[Validation][Enum]")
    {
        std::string_view const input = R"(module Test;

function get_value() -> (result: Int32)
{
    return 0;
}

enum My_enum
{
    a = 0,
    b = 1 + 2,
    c = a + b,
    d = get_value(),
    e = -1,
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(13, 9, 13, 20),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "The value of 'My_enum.d' must be computable at compile-time.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Allows enum values to be computed using enum values", "[Validation][Enum]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    a = 1,
    b = 2,
    c = 4,
    d = a | b | c,
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validate that enum value can only be calculated using previous enum values", "[Validation][Enum]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    a = 1,
    b = a,
    c = d,
    d = d,
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 9, 7, 10),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "The value of 'My_enum.c' must be computable at compile-time.",
                .related_information = {},
            },
            {
                .range = create_source_range(8, 9, 8, 10),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "The value of 'My_enum.d' must be computable at compile-time.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Allows enum values to use constants, other enums and operators", "[Validation][Enum]")
    {
        std::string_view const input = R"(module Test;

enum First
{
    a = Second.b as Int32,
    c,
}

enum Second
{
    b = g_base + 1,
}

var g_base: Int32 = 4;
var g_is_set: Bool = true;

enum Third
{
    character = 'a' as Int32,
    escaped = '\n' as Int32,
    bool = g_is_set as Int32,
    comparison = ((3u32 < 4u32 && !(1 == 2)) as Int32) * 2,
    negative = -7 / 2,
    wrapped = (200u8 as Int8) as Int32,
    c_type = (5 as C_int) as Int32,
}

// Two values with the same number would be an error.
function run(value: Third, first: First) -> (result: Int32)
{
    switch first
    {
    case First.a: return 0;
    case First.c: return 1;
    }

    switch value
    {
    case Third.character: return 0;
    case Third.escaped: return 1;
    case Third.bool: return 2;
    case Third.comparison: return 6;
    case Third.negative: return 3;
    case Third.wrapped: return 4;
    case Third.c_type: return 5;
    }
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Validates that the compiler can calculate enum values", "[Validation][Enum]")
    {
        std::string_view const input = R"(module Test;

enum Size
{
    a = 1,
    b = @size_of::<Int32>() as Int32,
    c,
}

enum Division
{
    a = 1 / 0,
}

enum Decimal
{
    a = (1.5f32 * 2.0f32) as Int32,
}

enum First
{
    a = (Second.a as Int32) | (Second.b as Int32),
}

enum Second
{
    a = (First.a as Int32) | (First.a as Int32),
    b = First.a as Int32,
}
)";

        auto const create_error = [](iris::Source_range const range, std::string_view const name) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{std::format("The compiler cannot calculate the value of '{}'. Use integers, characters, 'true' or 'false', other enum values and global constants, with operators and casts between them.", name)},
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            create_error(create_source_range(6, 9, 6, 37), "Size.b"),
            create_error(create_source_range(12, 9, 12, 14), "Division.a"),
            create_error(create_source_range(17, 9, 17, 35), "Decimal.a"),
            create_error(create_source_range(22, 9, 22, 50), "First.a"),
            create_error(create_source_range(27, 9, 27, 48), "Second.a"),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that type and type of value match", "[Validation][Global_variable]")
    {
        std::string_view const input = R"(module Test;

var my_global_0: Float32 = 2.0f32;
var my_global_1: Int32 = 2.0f32;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(4, 26, 4, 32),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Float32' does not match expected type 'Int32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates constant arrays whose element type is an alias", "[Validation][Alias]")
    {
        std::string_view const input = R"(module Test;

using Seconds = Decimal7;

function run() -> ()
{
    var matching: Constant_array::<Seconds, 2> = [0.5d7, 1.5d7];
    var too_short: Constant_array::<Seconds, 3> = [0.5d7, 1.5d7];
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(8, 51, 8, 65),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Constant_array::<Decimal7, 2>' does not match expected type 'Constant_array::<Seconds, 3>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that expression only uses compile time expressions", "[Validation][Global_variable]")
    {
        std::string_view const input = R"(module Test;

function get_value() -> (result: Int32)
{
    return 0;
}

var my_global_0 = 0;
var my_global_1 = get_value();
var my_global_2 = get_value;
var my_global_3 = [0, 1, 2];
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 19, 9, 30),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "The value of 'my_global_1' must be computable at compile-time.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that pointers to global macros do not exist", "[Validation][Global_variable]")
    {
        std::string_view const input = R"(module Test;

mutable my_global_0 = 0;
var my_global_1 = 0;
macro my_global_2 = 0;

function run() -> ()
{
    var a = &my_global_0;
    var b = &my_global_1;
    var c = &my_global_2;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(11, 13, 11, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot take address of a global macro.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that Soa_array element type can only be a struct", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

var particles: Soa_array::<Int32, 4> = {};
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(8, 28, 8, 33),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Soa_element_type_not_a_struct,
                .message = "Soa_array element type must be a struct type.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Soa_array element type must exist", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

var particles: Soa_array::<Unknown_particle, 4> = {};
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 28, 3, 44),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Type 'Unknown_particle' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Soa_array with struct element type is valid", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

using Particle_array = Soa_array::<Particle, 4>;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Soa_array contains data, length and view", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
    y: Float32 = 0.0f32;
}

function run() -> ()
{
    mutable particles: Soa_array::<Particle, 4> = {};

    var length: Uint64 = particles.length;
    var data = particles.data;
    var view = particles.view();
    var subview = particles.view(1, 3);
    var random = particles.random;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(17, 18, 17, 34),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'random' does not exist in the type 'Soa_array::<Particle, 4>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Soa_array view expects zero or two arguments", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

function run() -> ()
{
    mutable particles: Soa_array::<Particle, 4> = {};
    var a = particles.view();
    var b = particles.view(1, 3);
    var c = particles.view(1);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(13, 13, 13, 30),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 0 or 2 arguments, but 1 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Soa_array_view element type can only be a struct", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

using Particle_view = Soa_array_view::<Int32>;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 40, 3, 45),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Soa_element_type_not_a_struct,
                .message = "Soa_array_view element type must be a struct type.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Soa_array_view element type must exist", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

using Particle_view = Soa_array_view::<Unknown_particle>;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 40, 3, 56),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Type 'Unknown_particle' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Soa_array_view with struct element type is valid", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

using Particle_view = Soa_array_view::<Particle>;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Soa_array_view rejects unknown members", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
    y: Float32 = 0.0f32;
}

function run(view: Soa_array_view::<Particle>) -> ()
{
    var data = view.data;
    var length = view.length;
    var start_index = view.start_index;
    var end_index = view.end_index;
    var random = view.random;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 18, 15, 29),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'random' does not exist in the type 'Soa_array_view::<Particle>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Soa_array_view can initialize typed variables", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

function run() -> ()
{
    mutable view: Soa_array_view::<Particle> = {};
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Soa_array_view mutable elements can be modified through immutable view binding", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
    y: Float32 = 0.0f32;
}

function run() -> ()
{
    var view: Soa_array_view::<mutable Particle> = {};

    view[1] = {
        x: 3.0f32,
        y: 4.0f32
    };
    view->x[2] = 1.0f32;
    view->y[3] = 2.0f32;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a view of a Soa_array_view or an Array_slice takes a start and an end", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

function run(view: Soa_array_view::<mutable Particle>, slice: Array_slice::<Int32>, count: Uint32) -> ()
{
    var a: Soa_array_view::<mutable Particle> = view.view(0u64, count as Uint64);
    var b: Array_slice::<Int32> = slice.view(1u64, 2u64);
    var c = view.view();
    var d = slice.view(1u64);
    var e: Array_slice::<mutable Int32> = slice.view(0u64, 1u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(12, 13, 12, 24),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 2 arguments (start and end), but 0 were provided.",
                .related_information = {},
            },
            iris::compiler::Diagnostic
            {
                .range = create_source_range(13, 13, 13, 29),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 2 arguments (start and end), but 1 were provided.",
                .related_information = {},
            },
            iris::compiler::Diagnostic
            {
                .range = create_source_range(14, 43, 14, 65),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Array_slice::<Int32>' does not match expected type 'Array_slice::<mutable Int32>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Soa_array_view with immutable element type cannot be assigned to Soa_array_view with mutable element type", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

function inspect(view: Soa_array_view::<Particle>) -> ()
{
}

function run(view: Soa_array_view::<Particle>, mutable_view: Soa_array_view::<mutable Particle>) -> ()
{
    var a: Soa_array_view::<Particle> = mutable_view;
    var b: Soa_array_view::<mutable Particle> = view;

    inspect(mutable_view);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 49, 15, 53),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Soa_array_view::<Particle>' does not match expected type 'Soa_array_view::<mutable Particle>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that Soa_array_view with generic element type can be assigned as member when instantiating type constructor", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Test_archetype_a
{
    x: Float32 = 0.0f32;
}

type_constructor Archetypes(T: Type)
{
    return struct
    {
        a: Soa_array_view::<mutable T>;
    };
}

using Test_archetypes = Archetypes::<Test_archetype_a>;

function run(view: Soa_array_view::<mutable Test_archetype_a>) -> (result: Test_archetypes)
{
    return {
        a: view,
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that struct member names are different from each other", "[Validation][Struct]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
    b: Int32 = 0;
    b: Int32 = 0;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 5, 7, 6),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Duplicate struct member name 'My_struct.b'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that member default values types must match member types", "[Validation][Struct]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
    b: Int32 = 0.0f32;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 16, 6, 22),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Float32' does not match expected type 'Int32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that member default values only use compile time expressions", "[Validation][Struct]")
    {
        std::string_view const input = R"(module Test;

import Module_a as ma;

function get_value() -> (result: Int32)
{
    return 0;
}

struct My_struct
{
    a: Int32 = 0;
    b: Int32 = get_value();
    c: Int32 = ma.g_constant;
    d: Int32 = ma.g_non_constant;
}
)";

        std::string_view const module_a = R"(module Module_a;
var g_constant = 0;
mutable g_non_constant = 0;
)";

        std::pmr::vector<std::string_view> const dependencies = { module_a };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(13, 16, 13, 27),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "The value of 'My_struct.b' must be computable at compile-time.",
                .related_information = {},
            },
            {
                .range = create_source_range(15, 16, 15, 33),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "The value of 'My_struct.d' must be computable at compile-time.",
                .related_information = {},
            }
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that member default values are values, not types", "[Validation][Struct]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = Int32;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 16, 5, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "The value of 'My_struct.a' must be computable at compile-time.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that instantiate expressions work with non-union types including primitives", "[Validation][Struct]")
    {
        std::string_view const input = R"(module Test;

struct My_struct_0
{
    a: Int32 = 0;
}

union My_union_0
{
    a: Int32;
    b: Float32;
}

struct My_struct_1
{
    a: My_struct_0 = {};
    b: My_struct_1 = explicit {
        a: 1
    };
    c: My_union_0 = {
        b: 1.0f32
    };
    d: Int32 = {};
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that instantiate expressions work with primitive types in function scope", "[Validation][Struct]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A = 0,
    B = 1,
}

function foo() -> ()
{
    var a: Int32 = {};
    var b: Float32 = {};
    var c: Bool = {};
    var d: Optional::<*Int32> = {};
    var e: My_enum = {};
    var f: Constant_array::<Int32, 4> = {};
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that primitive instantiate expressions cannot have named members", "[Validation][Struct]")
    {
        std::string_view const input = R"(module Test;

function foo() -> ()
{
    var a: Int32 = { x: 1 };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 20, 5, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Primitive types cannot have named members in instantiate expressions.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that union member names are different from each other", "[Validation][Union]")
    {
        std::string_view const input = R"(module Test;

union My_union
{
    a: Int32;
    b: Float32;
    b: Float64;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 5, 7, 6),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Duplicate union member name 'My_union.b'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    
    TEST_CASE("Validates that precondition and postcondition must evaluate to a boolean", "[Validation][Function_contracts]")
    {
        std::string_view const input = R"(module Test;

function add(first: Int32, second: Int32) -> (result: Int32)
    precondition "first > 0 && second > 0" { first > 0 && second > 0 }
    precondition "first" { first }
    postcondition "result > 0" { result > 0 }
    postcondition "result" { result }
{
    return first + second;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 28, 5, 33),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression type 'Int32' does not match expected type 'Bool'.",
                .related_information = {},
            },
            {
                .range = create_source_range(7, 30, 7, 36),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression type 'Int32' does not match expected type 'Bool'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that precondition can only reference function inputs, global constants, enum values and call functions", "[Validation][Function_contracts]")
    {
        std::string_view const input = R"(module Test;

var g_my_constant = 0;
mutable g_my_mutable = 0;

enum My_enum
{
    First = 0,
}

function check_precondition(value: Int32) -> (result: Bool)
{
    return value > 0;
}

function add(first: Int32, second: Int32) -> (result: Int32)
    precondition "validate with function" { check_precondition(first) }
    precondition "validate with global constant" { first + g_my_constant > 0 }
    precondition "validate with global non-constant" { first + g_my_mutable > 0 }
    precondition "validate with enum value" { first > (My_enum.First as Int32) }
    precondition "validate with function output" { result > 0 }
    precondition "validate with unknown variable" { beep > 0 }
{
    return first + second;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(19, 64, 19, 76),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot use mutable global variable in function preconditions and postconditions. Consider making the global constant.",
                .related_information = {},
            },
            {
                .range = create_source_range(21, 52, 21, 58),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'result' does not exist.",
                .related_information = {},
            },
            {
                .range = create_source_range(22, 53, 22, 57),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'beep' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that postcondition can only reference function inputs, function outputs, global constants, enum values and call functions", "[Validation][Function_contracts]")
    {
        std::string_view const input = R"(module Test;

var g_my_constant = 0;
mutable g_my_mutable = 0;

enum My_enum
{
    First = 0,
}

function check_postcondition(value: Int32) -> (result: Bool)
{
    return value > 0;
}

function add(first: Int32, second: Int32) -> (result: Int32)
    postcondition "validate with function" { check_postcondition(result) }
    postcondition "validate with global constant" { result + g_my_constant > 0 }
    postcondition "validate with global non-constant" { result + g_my_mutable > 0 }
    postcondition "validate with enum value" { result > (My_enum.First as Int32) }
    postcondition "validate with function input" { first + second == result }
    postcondition "validate with unknown variable" { beep > 0 }
{
    return first + second;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(19, 66, 19, 78),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot use mutable global variable in function preconditions and postconditions. Consider making the global constant.",
                .related_information = {},
            },
            {
                .range = create_source_range(22, 54, 22, 58),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'beep' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that alias type can be return from function", "[Validation][Function_contracts]")
    {
        std::string_view const input = R"(module Test;

using My_alias = *mutable Int32;

function foo(parameter: My_alias) -> (result: My_alias)
{
    var value: My_alias = parameter;
    return value;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that instantiated types can be used correctly through alias", "[Validation][Function_constructors]")
    {
        std::string_view const input = R"(module Test;

export type_constructor Vector3(Value_type: Type)
{
    return struct
    {
        x: Value_type = 0 as Value_type;
        y: Value_type = 0 as Value_type;
        z: Value_type = 0 as Value_type;
    };
}

export using Vector3f32 = Vector3::<Float32>;

export function get_vector3f32() -> (value: Vector3f32)
{
    return
    {
        x: 1.0f32,
        y: 2.0f32,
        z: 3.0f32,
    };
}

export function use_vector3f32(value: Vector3f32) -> ()
{
    var x = value.x;
}

export function use_vector3f32_pointer(value: *Vector3f32) -> ()
{
    var x = value->x;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that struct members can be accessed through an alias of a struct", "[Validation][Alias]")
    {
        std::string_view const input = R"(module Test;

export struct Resources
{
    count: Uint32 = 0u32;
    total: Uint32 = 0u32;
}

export using Resources_alias = Resources;

export function read_through_alias(resources: *Resources_alias) -> (count: Uint32)
{
    return resources->count;
}

export function double_through_alias(resources: *Resources_alias) -> (doubled: Uint32)
{
    return resources->count * 2u32;
}

export function sum_through_alias(resources: *Resources_alias) -> (total: Uint32)
{
    mutable total = 0u32;

    for i in 0u32 to resources->count
    {
        total = total + i;
    }

    return total;
}

export function read_value_through_alias(resources: Resources_alias) -> (count: Uint32)
{
    return resources.count;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that alias to instantiated type can be initialized in local scope", "[Validation][Function_constructors]")
    {
        std::string_view const input = R"(module Test;

export type_constructor Vector3(Value_type: Type)
{
    return struct
    {
        x: Value_type = 0 as Value_type;
        y: Value_type = 0 as Value_type;
        z: Value_type = 0 as Value_type;
    };
}

using Vector3f32 = Vector3::<Float32>;

function run() -> ()
{
    var value: Vector3f32 = {
        x: 1.0f32,
        y: 2.0f32,
        z: 3.0f32,
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that alias to instantiated type enforces member assignment types", "[Validation][Function_constructors]")
    {
        std::string_view const input = R"(module Test;

export type_constructor Vector3(Value_type: Type)
{
    return struct
    {
        x: Value_type = 0 as Value_type;
        y: Value_type = 0 as Value_type;
        z: Value_type = 0 as Value_type;
    };
}

using Vector3f32 = Vector3::<Float32>;

function run() -> ()
{
    var value: Vector3f32 = {
        x: 1,
        y: 2.0f32,
        z: 3.0f32,
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(18, 12, 18, 13),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Cannot assign value of type 'Int32' to member 'Vector3f32.x' of type 'Float32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that function constructors can be assigned to global variables", "[Validation][Function_constructors]")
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

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that function constructors from imported modules can be assigned to global variables", "[Validation][Function_constructors]")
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

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        std::array<std::string_view, 1> const dependencies = { dependency };
        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that typed function constructors can be assigned to global variables", "[Validation][Function_constructors]")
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

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that typed imported function constructors can be assigned to global variables", "[Validation][Function_constructors]")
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

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        std::array<std::string_view, 1> const dependencies = { dependency };
        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that calling a function stored in a global variable from another module works", "[Validation][Function_constructors]")
    {
        std::string_view const dependency = R"(
module iris.functions;

function_constructor create_add(Value_type: Type)
{
    return function(lhs: Value_type, rhs: Value_type) -> (result: Value_type)
    {
        return lhs + rhs;
    };
}

export var add_f32 = create_add::<Float32>;
)";

        std::string_view const input = R"(
module Test;

import iris.functions as fns;

function run() -> ()
{
    var result = fns.add_f32(1.0f32, 2.0f32);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        std::array<std::string_view, 1> const dependencies = { dependency };
        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Alias type is interchangeable with raw instantiated type in member assignment", "[Validation][Function_constructors]")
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

using Vector3f64 = Vector3::<Float64>;

struct Transformf64
{
    translation: Vector3::<Float64> = {};
}

function run() -> ()
{
    var v: Vector3f64 = {};
    mutable t: Transformf64 = {
        translation: v
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Raw instantiated-type value is accepted by function expecting alias type parameter", "[Validation][Function_constructors]")
    {
        std::string_view const input = R"(module Test;

type_constructor Quaternion(Value_type: Type)
{
    return struct
    {
        w: Value_type = 1 as Value_type;
        x: Value_type = 0 as Value_type;
        y: Value_type = 0 as Value_type;
        z: Value_type = 0 as Value_type;
    };
}

using Quaternionf64 = Quaternion::<Float64>;

struct Transformf64
{
    rotation: Quaternion::<Float64> = {};
}

function use_rotation(rotation: Quaternionf64) -> ()
{
}

function run(t: Transformf64) -> ()
{
    use_rotation(t.rotation);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Instantiate expression type can be deduced for nested braces when member type is a raw instantiated type", "[Validation][Function_constructors]")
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

type_constructor Quaternion(Value_type: Type)
{
    return struct
    {
        w: Value_type = 1 as Value_type;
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
        rotation: Quaternion::<Value_type> = {};
    };
}

using Transformf64 = Transform::<Float64>;

function make_transform() -> (result: Transformf64)
{
    return {
        translation: {},
        rotation: {},
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    
    TEST_CASE("Validates that left hand side is either a module alias, a variable of type struct/union or an enum type", "[Validation][Access_expression]")
    {
        std::string_view const input = R"(module Test;

import Test_2 as My_module;

enum My_enum
{
    A = 0,
    B,
}

struct My_struct
{
    a: Int32 = 0;
    b: Int32 = 1;
}

union My_union
{
    a: Int32;
    b: Float32;
}

function run() -> ()
{
    var value_0 = My_enum.A;
    var value_1 = My_enum_2.A;
    
    var value_2: My_struct = {};
    var value_3 = value_2.a;

    var value_4 = value_4.b;

    var value_6: My_union = { b: 0.0f32 };
    var value_7 = value_6.b;

    var value_8 = My_module.My_enum.A;
    var value_9 = My_module.My_enum_2.A;
    var value_10 = My_module_2.My_enum.A;

    var value_11: My_module.My_struct = {};
    var value_12 = value_11.a;

    var value_13: My_module.My_union = { b: 0.0f32 };
    var value_14 = value_13.b;
}
)";

        std::string_view const test_2_input = R"(module Test_2;

export enum My_enum
{
    A = 0,
    B,
}

export struct My_struct
{
    a: Int32 = 0;
    b: Int32 = 1;
}

export union My_union
{
    a: Int32;
    b: Float32;
}
)";

        std::pmr::vector<std::string_view> const dependencies = { test_2_input };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(26, 19, 26, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'My_enum_2' does not exist.",
                .related_information = {},
            },
            {
                .range = create_source_range(31, 19, 31, 26),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'value_4' does not exist.",
                .related_information = {},
            },
            {
                .range = create_source_range(37, 19, 37, 38),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Declaration 'My_enum_2' does not exist in the module 'Test_2' (alias 'My_module').",
                .related_information = {},
            },
            {
                .range = create_source_range(38, 20, 38, 31),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'My_module_2' does not exist.",
                .related_information = {},
            },
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that a member name of local type exists", "[Validation][Access_expression]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A = 0,
    B,
}

struct My_struct
{
    a: Int32 = 0;
    b: Int32 = 1;
}

union My_union
{
    a: Int32;
    b: Float32;
}

function run() -> ()
{
    var value_0 = My_enum.A;
    var value_1 = My_enum.C;
    
    var value_2: My_struct = {};
    var value_3 = value_2.a;
    var value_4 = value_2.c;

    var value_5: My_union = { b: 0.0f32 };
    var value_6 = value_5.a;
    var value_7 = value_5.c;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(24, 19, 24, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'C' does not exist in the type 'My_enum'.",
                .related_information = {},
            },
            {
                .range = create_source_range(28, 19, 28, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'c' does not exist in the type 'My_struct'.",
                .related_information = {},
            },
            {
                .range = create_source_range(32, 19, 32, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'c' does not exist in the type 'My_union'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a member name of an imported type exists", "[Validation][Access_expression]")
    {
        std::string_view const input = R"(module Test;

import Test_2 as My_module;

function run() -> ()
{
    var value_0 = My_module.My_enum.A;
    var value_1 = My_module.My_enum.C;
    
    var value_2: My_module.My_struct = {};
    var value_3 = value_2.a;
    var value_4 = value_2.c;

    var value_5: My_module.My_union = { b: 0.0f32 };
    var value_6 = value_5.a;
    var value_7 = value_5.c;
}
)";

        std::string_view const test_2_input = R"(module Test_2;

export enum My_enum
{
    A = 0,
    B,
}

export struct My_struct
{
    a: Int32 = 0;
    b: Int32 = 1;
}

export union My_union
{
    a: Int32;
    b: Float32;
}
)";

        std::pmr::vector<std::string_view> const dependencies = { test_2_input };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(8, 19, 8, 38),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'C' does not exist in the type 'My_module.My_enum'.",
                .related_information = {},
            },
            {
                .range = create_source_range(12, 19, 12, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'c' does not exist in the type 'My_module.My_struct'.",
                .related_information = {},
            },
            {
                .range = create_source_range(16, 19, 16, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'c' does not exist in the type 'My_module.My_union'.",
                .related_information = {},
            },
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that a declaration from an imported module must be public", "[Validation][Access_expression]")
    {
        std::string_view const module_a = R"(module Module_a;

export function export_run() -> ()
{
}

function internal_run() -> ()
{
}
)";

        std::string_view const input = R"(module Test;

import Module_a as ma;

function run() -> ()
{
    ma.export_run();
    ma.internal_run();
}
)";

        std::pmr::vector<std::string_view> const dependencies = { module_a };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            {
                .range = create_source_range(8, 5, 8, 20),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'Module_a.internal_run' (alias 'ma') is not marked with export.",
                .related_information = {},
            }
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }


    TEST_CASE("Validates that assert must evaluate to a boolean", "[Validation][Assert_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> ()
{
    assert "value is not 0" { value != 0 };
    assert "value is not 0" { value };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 31, 6, 36),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression type 'Int32' does not match expected type 'Bool'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that left hand side type matches right hand side type", "[Validation][Assignment_expression]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    mutable value_0 = 0;
    value_0 = 1;
    value_0 = 1.0f32;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 15, 7, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expected type is 'Int32' but got 'Float32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that cannot add to struct when assigning", "[Validation][Assignment_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
}

function run() -> ()
{
    mutable value_0 = 0;
    value_0 += 1;

    mutable value_1: My_struct = {};
    var value_2: My_struct = {};
    value_1 += value_2;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(14, 5, 14, 23),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Binary operation '+' can only be applied to numeric types.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that left and right hand side expression types match", "[Validation][Binary_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> ()
{
    var a = value + 1;
    var b = value + 1.0f32;
    var c = true + 1.0f32;

    var d = &a;
    var e = &a;
    var t1 = e == d;
    var t2 = e == e;
    var t3 = d == a;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 13, 6, 27),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Binary expression requires both operands to be of the same type. Left side type 'Int32' does not match right hand side type 'Float32'.",
                .related_information = {},
            },
            {
                .range = create_source_range(7, 13, 7, 26),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Binary expression requires both operands to be of the same type. Left side type 'Bool' does not match right hand side type 'Float32'.",
                .related_information = {},
            },
            {
                .range = create_source_range(13, 14, 13, 20),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Binary expression requires both operands to be of the same type. Left side type '*Int32' does not match right hand side type 'Int32'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that in numeric operations both types must be numbers", "[Validation][Binary_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> ()
{
    var a = value + 1;
    var b = 1.0f32 + 2.0f32;
    var c = true + false;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 13, 7, 25),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Binary operation '+' can only be applied to numeric types.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that in comparison operations both types must be comparable 0", "[Validation][Binary_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
}

function run(value: Int32) -> ()
{
    var a = value < 1;

    var instance_0: My_struct = {};
    var instance_1: My_struct = {};
    var b = instance_0 < instance_1;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(14, 13, 14, 36),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Binary operation '<' can only be applied to numeric types.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that in comparison operations both types must be comparable 1", "[Validation][Binary_expression]")
    {
        std::string_view const input = R"(module Test;

using My_uint = Uint32;

function run(first: My_uint, second: My_uint) -> ()
{
    var a = first < second;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that in logical operations both types must be boolean", "[Validation][Binary_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> ()
{
    var a = true && false;
    var b = value && 1;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 13, 6, 23),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Binary operation '&&' can only be applied to a boolean value.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that in bitwise operations both types must be integers, bytes or enums", "[Validation][Binary_expression]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
    B,
}

function run(value: Int32) -> ()
{
    var a = value & 1;
    var b = 1.0f32 & 2.0f32;
    var c = My_enum.A & My_enum.B;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(12, 13, 12, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Binary operation '&' can only be applied to integers, bytes or enums.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that in bit shift operations the left type must be an integer or byte and the right side must be an integer", "[Validation][Binary_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> ()
{
    var a = value << 1;
    var b = 1.0f32 << 2.0f32;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 13, 6, 29),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Binary operation '<<' can only be applied to integers or bytes.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that in has operations both expressions must evaluate to enum values", "[Validation][Binary_expression]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
    B,
}

function run(value: My_enum) -> ()
{ 
    var a = value has My_enum.A;
    var b = 1 has 0;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(12, 13, 12, 20),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Binary operation 'has' can only be applied to enum values.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that functions can be compared", "[Validation][Binary_expression]")
    {
        std::string_view const input = R"(module Test;

using System_function = function<() ->()>;

function run(lhs: System_function, rhs: System_function) -> (result: Bool)
{ 
    return lhs == rhs;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that break can only be placed inside for loops, while loops and switch cases", "[Validation][Break_expression]")
    {
        std::string_view const input = R"(module Test;

function run(input: Int32) -> ()
{
    for index in 0 to 10
    {
        break;
    }

    while false
    {
        break;
    }

    switch (input)
    {
        case 0: {
            break;
        }
    }

    break;

    {
        break;
    }

    if false
    {
        break;
    }

    for index in 0 to 10
    {
        {
            break;
        }
    }

    for index in 0 to 10
    {
        if index % 2 == 0
        {
            break;
        }
    }

    while false
    {
        {
            break;
        }
    }

    while false
    {
        if input % 2 == 0
        {
            break;
        }
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(22, 5, 22, 10),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression 'break' can only be placed inside for loops, while loops and switch cases.",
                .related_information = {},
            },
            {
                .range = create_source_range(25, 9, 25, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression 'break' can only be placed inside for loops, while loops and switch cases.",
                .related_information = {},
            },
            {
                .range = create_source_range(30, 9, 30, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression 'break' can only be placed inside for loops, while loops and switch cases.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that break loop count is valid", "[Validation][Break_expression]")
    {
        std::string_view const input = R"(module Test;

function run(input: Int32) -> ()
{
    for index in 0 to 10
    {
        break 1;
    }

    while false
    {
        for index in 0 to 10
        {
            break 2;
        }
    }

    for index in 0 to 10
    {
        break 2;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(20, 15, 20, 16),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression 'break' loop count of 2 is invalid.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that can only call functions or expressions whose type is a function type", "[Validation][Call_expression]")
    {
        std::string_view const input = R"(module Test;

function foo() -> ()
{
}

function run() -> ()
{
    foo();

    var int_value = 0;
    int_value();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(12, 5, 12, 16),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression does not evaluate to a callable expression.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that functions pointers can be called through alias types", "[Validation][Call_expression]")
    {
        std::string_view const input = R"(module Test;

using System = function<() -> ()>;

function foo() -> ()
{
}

export function run() -> ()
{
    var system: System = foo;
    system();   
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that function call has the correct number of arguments", "[Validation][Call_expression]")
    {
        std::string_view const input = R"(module Test;

function foo_0() -> ()
{
}

function foo_1(v0: Int32) -> ()
{
}

function foo_2(v0: Int32, v1: Int32) -> ()
{
}

function run() -> ()
{
    foo_0();
    foo_0(0);

    foo_1(0);
    foo_1();
    foo_1(0, 0);

    foo_2(0, 0);
    foo_2();
    foo_2(0);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(18, 5, 18, 13),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 0 arguments, but 1 were provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(21, 5, 21, 12),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 1 arguments, but 0 were provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(22, 5, 22, 16),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 1 arguments, but 2 were provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(25, 5, 25, 12),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 2 arguments, but 0 were provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(26, 5, 26, 13),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 2 arguments, but 1 were provided.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that variadic function call has the correct number of arguments", "[Validation][Call_expression]")
    {
        std::string_view const input = R"(module Test;

function foo_0(first: Int32, second: Int32, ...) -> ()
{
}

function run() -> ()
{
    foo_0(0, 1);
    foo_0(0, 1, 2);
    foo_0(0);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(11, 5, 11, 13),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects at least 2 arguments, but 1 were provided.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that function call has the correct argument types", "[Validation][Call_expression]")
    {
        std::string_view const input = R"(module Test;

function foo_1(v0: Int32) -> ()
{
}

function foo_2(v0: Int32, v1: Float32) -> ()
{
}

function run() -> ()
{
    foo_1(0);
    foo_1(0.0f32);

    foo_2(0, 0.0f32);
    foo_2(0, 0);
    foo_2(0.0f32, 0);
    foo_2(0.0f32, 0.0f32);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(14, 11, 14, 17),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is 'Int32' but 'Float32' was provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(17, 14, 17, 15),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 1 type is 'Float32' but 'Int32' was provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(18, 11, 18, 17),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is 'Int32' but 'Float32' was provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(18, 19, 18, 20),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 1 type is 'Float32' but 'Int32' was provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(19, 11, 19, 17),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is 'Int32' but 'Float32' was provided.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that function call arguments are values, not types", "[Validation][Call_expression]")
    {
        std::string_view const input = R"(module Test;

function foo_1(v0: Int32) -> ()
{
}

function run() -> ()
{
    foo_1(Int32);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 11, 9, 16),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'Int32' does not exist.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that non-mutable pointer cannot be assigned to mutable pointer in a function call", "[Validation][Call_expression]")
    {
        std::string_view const input = R"(module Test;

function foo(v0: *Int32) -> ()
{
}

function foo_mutable(v0: *mutable Int32) -> ()
{
}

function run() -> ()
{
    mutable mutable_value = 0;
    foo(&mutable_value);
    foo_mutable(&mutable_value);

    var value = 0;
    foo(&value);
    foo_mutable(&value);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(19, 17, 19, 23),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is '*mutable Int32' but '*Int32' was provided.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    
    TEST_CASE("Validates that the numeric cast source type is a numeric type or an enum type", "[Validation][Cast_expression]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A = 0,
}

struct My_struct
{
    a: Int32 = 0;
}

function run(int_input: Int32, enum_input: My_enum) -> ()
{
    var value_0 = int_input as Int64;
    var value_1 = enum_input as Int64;

    var instance: My_struct = {};
    var value_2 = instance as Int64;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(19, 19, 19, 36),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply numeric cast from 'My_struct' to 'Int64'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the numeric cast destination type is a numeric type or an enum type", "[Validation][Cast_expression]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A = 0,
}

struct My_struct
{
    a: Int32 = 0;
}

function run(int_input: Int32, enum_input: My_enum) -> ()
{
    var value_0 = int_input as My_enum;
    var value_1 = enum_input as Int64;
    var value_2 = int_input as My_struct;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(17, 19, 17, 41),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply numeric cast from 'Int32' to 'My_struct'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Warn if cast source and destination types are the same (except when using alias)", "[Validation][Cast_expression]")
    {
        std::string_view const input = R"(module Test;

using My_int = Int32;

enum My_enum
{
    A = 0,
}

function run(int_input: Int32, enum_input: My_enum) -> ()
{
    var value_0 = int_input as Int64;
    var value_1 = int_input as My_int;
    var value_2 = int_input as Int32;
    var value_3 = enum_input as My_enum;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(14, 19, 14, 37),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Warning,
                .message = "Numeric cast from 'Int32' to 'Int32'.",
                .related_information = {},
            },
            {
                .range = create_source_range(15, 19, 15, 40),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Warning,
                .message = "Numeric cast from 'My_enum' to 'My_enum'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("A cast that only some instances of a function constructor need is not redundant", "[Validation][Cast_expression]")
    {
        std::string_view const input = R"(module Test;

function_constructor to_float64(T: Type)
{
    return function(value: T) -> (result: Float64)
    {
        return value as Float64;
    };
}

function use(a: Float32, b: Float64) -> (result: Float64)
{
    return to_float64::<Float32>(a) + to_float64::<Float64>(b);
}
)";

        test_validate_module(input, {}, {});
    }

    TEST_CASE("A warned cast passed as an argument still has its argument type validated", "[Validation][Cast_expression]")
    {
        std::string_view const input = R"(module Test;

function near(value: Float32) -> (result: Bool)
{
    return true;
}

function run(input: Decimal7) -> ()
{
    var result = near(input as Decimal7);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 23, 10, 40),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is 'Float32' but 'Decimal7' was provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(10, 23, 10, 40),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Warning,
                .message = "Numeric cast from 'Decimal7' to 'Decimal7'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the numeric cast destination type is a numeric type or an enum type using imported modules", "[Validation][Cast_expression]")
    {

        std::string_view const dependency = R"(module Dependency;

export using Flags = Uint32;

export enum My_enum
{
    A = 0,
}

export struct My_struct
{
    a: Int32 = 0;
}
)";

        std::string_view const input = R"(module Test;

import Dependency as dependency;

function run(int_input: Int32, enum_input: dependency.My_enum) -> ()
{
    var value_0 = int_input as dependency.My_enum;
    var value_1 = enum_input as dependency.Flags;
    var value_2 = int_input as dependency.My_struct;
}
)";

        std::pmr::vector<std::string_view> const dependencies = { dependency };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 19, 9, 52),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply numeric cast from 'Int32' to 'dependency.My_struct'.",
                .related_information = {},
            },
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates cast from imported global variable to imported enum", "[Validation][Cast_expression]")
    {
        std::string_view const dependency = R"(module Dependency;

export var my_global = 0ci;

export enum My_enum
{
    Value = 0,
}
)";

        std::string_view const input = R"(module Test;

import Dependency as dependency;

function run() -> ()
{
    var value_0 = dependency.my_global as dependency.My_enum;
}
)";

        std::pmr::vector<std::string_view> const dependencies = { dependency };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }


    TEST_CASE("Validates that continue can only be placed inside for loops and while loops", "[Validation][Continue_expression]")
    {
        std::string_view const input = R"(module Test;

function run(input: Int32) -> ()
{
    for index in 0 to 10
    {
        continue;
    }

    while false
    {
        continue;
    }

    continue;

    {
        continue;
    }

    if false
    {
        continue;
    }

    var value_0 = 0;
    switch (value_0)
    {
        case 0: {
            continue;
        }
    }

    for index in 0 to 10
    {
        {
            continue;
        }
    }

    for index in 0 to 10
    {
        if index % 2 == 0
        {
            continue;
        }

        var value_1 = 0;
        switch value_1
        {
            case 0: {
                continue;
            }
        }
    }

    while false
    {
        {
            continue;
        }
    }

    while false
    {
        if input % 2 == 0
        {
            continue;
        }

        var value_2 = 0;
        switch value_2
        {
            case 0: {
                continue;
            }
        }
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 5, 15, 13),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression 'continue' can only be placed inside for loops and while loops.",
                .related_information = {},
            },
            {
                .range = create_source_range(18, 9, 18, 17),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression 'continue' can only be placed inside for loops and while loops.",
                .related_information = {},
            },
            {
                .range = create_source_range(23, 9, 23, 17),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression 'continue' can only be placed inside for loops and while loops.",
                .related_information = {},
            },
            {
                .range = create_source_range(30, 13, 30, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression 'continue' can only be placed inside for loops and while loops.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that a type exists", "[Validation][Custom_type_reference]")
    {
        std::string_view const input = R"(module Test;

using My_int = Int32;
using My_type = My_struct;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(4, 17, 4, 26),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Type 'My_struct' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a type from an import module exists", "[Validation][Custom_type_reference]")
    {
        std::string_view const input = R"(module Test_a;

import Test_b as B;

using My_int = Int32;
using My_type = B.My_struct;
using My_type_2 = B.My_struct_2;
)";

        std::string_view const test_b_input = R"(module Test_b;

struct My_struct
{
    a: Int32 = 0;
}
)";

        std::pmr::vector<std::string_view> const dependencies = { test_b_input };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 19, 7, 32),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Type 'B.My_struct_2' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that the module alias accessed by the custom type reference exists", "[Validation][Custom_type_reference]")
    {
        std::string_view const input = R"(module Test_a;

using My_type = B.My_struct;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 17, 3, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                //.message = "Module alias 'B' does not exist.",
                .message = "Type 'My_struct' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that the expression types of a for loop range begin, end and step_by match", "[Validation][For_loop_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> ()
{
    for index in 0 to value step_by 1 {
    }

    for index in 0.0f32 to value step_by 1 {
    }

    for index in 0 to 10.0f32 step_by 1 {
    }

    for index in 0 to 10 step_by 1.0f32 {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(8, 28, 8, 33),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "For loop range end type 'Int32' does not match range begin type 'Float32'.",
                .related_information = {},
            },
            {
                .range = create_source_range(11, 23, 11, 30),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "For loop range end type 'Float32' does not match range begin type 'Int32'.",
                .related_information = {},
            },
            {
                .range = create_source_range(14, 34, 14, 40),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "For loop step_by type 'Float32' does not match range begin type 'Int32'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the expression types of a for loop range begin, end and step_by are numbers", "[Validation][For_loop_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
}

function run(value: Int32) -> ()
{
    for index in 0 to value step_by 1 {
    }

    for index in true to false step_by false {
    }

    var instance: My_struct = {};
    for index in instance to instance step_by instance {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(13, 18, 13, 22),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "For loop range begin type 'Bool' is not a number.",
                .related_information = {},
            },
            {
                .range = create_source_range(17, 18, 17, 26),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "For loop range begin type 'My_struct' is not a number.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that statements inside for loop are validated", "[Validation][For_loop_expression]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    for index in 0 to 2*value
    {
    }

    for index in 0 to 2
    {
        var x = value;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 25, 5, 30),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'value' does not exist.",
                .related_information = {},
            },
            {
                .range = create_source_range(11, 17, 11, 22),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'value' does not exist.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a for loop range and step accept complex expressions", "[Validation][For_loop_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
}

function run(ring: Uint32) -> ()
{
    for offset in 0u32 to (2u32 * ring + 1u32)
    {
    }

    var counts: Constant_array::<Int32, 4> = [0, 1, 2, 3];
    var instance: My_struct = {};

    for index in 0 to counts[0]
    {
    }

    for index in 0u32 to instance.a as Uint32
    {
    }

    for index in (0) to instance.a step_by (1)
    {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that function pointers with same type but different parameter names can be assigned", "[Validation][Function_pointer_type]")
    {
        std::string_view const input = R"(module Test;

using My_function = function<(a0: Int32) -> (r0: Int32)>;

function my_function(a1: Int32) -> (r0: Int32)
{
    return a1;
}

function run() -> ()
{
    var value: My_function = my_function;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that if condition expression type is boolean", "[Validation][If_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> ()
{
    if value == 0
    {
    }
    else if value == 1
    {
    }

    if value
    {
    }
    else if value
    {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            {
                .range = create_source_range(12, 8, 12, 13),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression type 'Int32' does not match expected type 'Bool'.",
                .related_information = {},
            },
            {
                .range = create_source_range(15, 13, 15, 18),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression type 'Int32' does not match expected type 'Bool'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the expression type of a if condition expression is a boolean", "[Validation][lf_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> (result: Int32)
{
    if value {
        return 0;
    }
    else if value == 0 {
        return 1;
    }
    else if true {
        return 2;
    }
    else if 1 {
        return 3;
    }
    else if 1cb {
        return 4;
    }

    return 5;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 8, 5, 13),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression type 'Int32' does not match expected type 'Bool'.",
                .related_information = {},
            },
            {
                .range = create_source_range(14, 13, 14, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression type 'Int32' does not match expected type 'Bool'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Allows compile_time if with compile-time computable condition", "[Validation][If_expression]")
    {
        std::string_view const input = R"(module Test;

var g_flag = true;

function run() -> ()
{
    compile_time if g_flag
    {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that compile_time if condition must be computable at compile-time", "[Validation][If_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Bool) -> ()
{
    compile_time if value
    {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 21, 5, 26),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Compile_time if condition must be computable at compile-time.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that compile_time if condition cannot use mutable global variable", "[Validation][If_expression]")
    {
        std::string_view const input = R"(module Test;

mutable g_flag = true;

function run() -> ()
{
    compile_time if g_flag
    {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 21, 7, 27),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Compile_time if condition must be computable at compile-time.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that members are not duplicate", "[Validation][Instantiate_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
    b: Int32 = 0;
    c: Int32 = 0;
}

function run(value: Int32) -> ()
{
    var instance_0: My_struct = {
        a: 0,
        a: 0
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            {
                .range = create_source_range(14, 9, 14, 10),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Duplicate instantiate member 'a'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that members are sorted", "[Validation][Instantiate_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
    b: Int32 = 0;
    c: Int32 = 0;
}

function run(value: Int32) -> ()
{
    var instance_0: My_struct = {
        a: 0,
        c: 0
    };

    var instance_1: My_struct = {
        c: 0,
        a: 0
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(17, 33, 20, 6),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Instantiate members are not sorted. They must appear in the order they were declarated in the struct declaration.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that all members exist if explicit is used", "[Validation][Instantiate_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
    b: Int32 = 0;
    c: Int32 = 0;
}

function run(value: Int32) -> ()
{
    var instance_0: My_struct = {
        a: 0,
        c: 0
    };

    var instance_1: My_struct = explicit {
        a: 0,
        c: 0
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(17, 33, 20, 6),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'My_struct.b' is not set. Explicit instantiate expression requires all members to be set.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that all members set by the instantiate expression are actual members", "[Validation][Instantiate_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
    b: Int32 = 0;
    c: Int32 = 0;
}

function run(value: Int32) -> ()
{
    var instance_0: My_struct = {
        a: 0,
        c: 0
    };

    var instance_1: My_struct = explicit {
        d: 0
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(18, 9, 18, 10),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'My_struct.d' does not exist.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that assigned value types match the member types", "[Validation][Instantiate_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
}

function run(value: Int32) -> ()
{
    var instance_0: My_struct = {
        a: 0.0f32
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(11, 12, 11, 18),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Cannot assign value of type 'Float32' to member 'My_struct.a' of type 'Int32'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates assignment of enum value to enum member", "[Validation][Instantiate_expression]")
    {
        std::string_view const dependency = R"(module Module_a;

export enum My_enum
{
    A = 0,
}
)";

        std::string_view const input = R"(module Test;

import Module_a as Module_a;

struct My_struct
{
    a: Module_a.My_enum = Module_a.My_enum.A;
}

function run() -> ()
{
    var instance_0: My_struct = {
        a: Module_a.My_enum.A
    };
}
)";

        std::pmr::vector<std::string_view> const dependencies = { dependency };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates assignment of pointers to instantiate members", "[Validation][Instantiate_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Optional::<*Int32> = null;
    b: Optional::<*mutable Int32> = null;
}

function run(p0: *Int32, p1: *mutable Int32) -> ()
{



    var instance_0: My_struct = {
        a: p0,
        b: p0
    };

    var instance_1: My_struct = {
        a: p1,
        b: p1
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(16, 12, 16, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Cannot assign value of type '*Int32' to member 'My_struct.b' of type 'Optional::<*mutable Int32>'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Deduces the type to instantiate from an argument of a call to an imported function", "[Validation][Instantiate_expression]")
    {
        std::string_view const dependency = R"(module My_module;

export struct My_struct
{
    a: Int32 = 0;
}

export function use(instance: My_struct) -> ()
{
}
)";

        std::string_view const input = R"(module Test;

import My_module as my_module;

function run() -> ()
{
    my_module.use({});
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        std::array<std::string_view, 1> const dependencies = { dependency };
        test_validate_module(input, dependencies, expected_diagnostics);
    }


    TEST_CASE("Validates function calls with implicit arguments", "[Validation][Implicit_arguments]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    v0: Int32 = 1;
    v1: Int32 = 2;
}

function get_v0(instance: *My_struct) -> (result: Int32)
{
    return instance->v0;
}

function run() -> ()
{
    mutable instance: My_struct = {};
    var a = instance.get_v0();

    var instance_pointer = &instance;
    var b = instance_pointer->get_v0();

    var c = instance.get_v1();
    var d = instance_pointer->get_v1();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(22, 13, 22, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'get_v1' does not exist in the type 'My_struct'.",
                .related_information = {},
            },
            {
                .range = create_source_range(23, 13, 23, 39),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression does not evaluate to a callable expression.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates implicit calls of a variable that has the name of an import alias", "[Validation][Implicit_arguments]")
    {
        std::string_view const library_text = R"(module Library;

export struct Item
{
    x: Int32 = 0;
}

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

function use_box(library: library.Box::<Int32>) -> ()
{
    var a = library.first(1);
}

function use_item(library: library.Item) -> ()
{
    var a = library.first(1);
}
)";

        std::array<std::string_view, 1> const dependencies = { library_text };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            {
                .range = create_source_range(12, 13, 12, 29),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot deduce arguments of implicit call of function constructor 'first'.",
                .related_information = {},
            }
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that implicit arguments are not added to function pointers that are members", "[Validation][Implicit_arguments]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    function_pointer: function<() -> ()> = null;
}

function run() -> ()
{
    mutable instance: My_struct = {};
    instance.function_pointer();

    var instance_pointer = &instance;
    instance_pointer->function_pointer();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a function that is on the same module as the instance exists", "[Validation][Implicit_arguments]")
    {
        std::string_view const input = R"(module Test;

import module_a as module_a;

struct Struct_with_function_pointer
{
    a: function<(lhs: Int32, rhs: Int32) -> (result: Int32)> = null;
}

function run() -> ()
{
    var a: module_a.My_struct = explicit {
        value: 0
    };
    
    var b: module_a.My_struct = explicit {
        value: 0
    };

    a.foo(b);

    var d: Struct_with_function_pointer = {};
    d.a(1, 2);
}
)";

        std::string_view const module_a_input = R"(module module_a;
                
struct My_struct
{
    value: Int32 = 0;
}

export function foo(a: *My_struct, b: My_struct) -> ()
{
}
)";
        
        std::pmr::vector<std::string_view> const dependencies = { module_a_input };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }


    TEST_CASE("Validates that a function of a transitively reachable module is not visible", "[Validation][Implicit_arguments]")
    {
        std::string_view const module_a_input = R"(module module_a;

export struct My_struct
{
    value: Int32 = 0;
}

export function reset(instance: *mutable My_struct) -> ()
{
    instance->value = 0;
}
)";

        std::string_view const module_b_input = R"(module module_b;

import module_a as module_a;

export struct Holder
{
    instance: module_a.My_struct = {};
}

export function get_instance(holder: *mutable Holder) -> (result: *mutable module_a.My_struct)
{
    return &holder->instance;
}
)";

        std::string_view const input = R"(module Test;

import module_b as module_b;

function run() -> ()
{
    mutable holder: module_b.Holder = {};
    var instance = module_b.get_instance(&holder);
    instance->reset();
}
)";

        std::pmr::vector<std::string_view> const dependencies = { module_a_input, module_b_input };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 5, 9, 22),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'reset' is declared in module 'module_a', which is not imported by 'Test'. Add 'import module_a as ...;'.",
                .related_information = {},
            },
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that a function of a directly imported module is visible", "[Validation][Implicit_arguments]")
    {
        std::string_view const module_a_input = R"(module module_a;

export struct My_struct
{
    value: Int32 = 0;
}

export function reset(instance: *mutable My_struct) -> ()
{
    instance->value = 0;
}
)";

        std::string_view const input = R"(module Test;

import module_a as module_a;

function run() -> ()
{
    mutable instance: module_a.My_struct = {};
    instance.reset();
}
)";

        std::pmr::vector<std::string_view> const dependencies = { module_a_input };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that cannot assign to non-mutable variable", "[Validation][Mutability]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var value = 0;
    value = 1;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 5, 6, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot modify non-mutable value.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that member_access can assign through a mutable pointer or variable", "[Validation][Mutability]")
    {
        std::string_view const input = R"(module Test;

struct Pair
{
    first: Int32 = 0;
    second: Optional::<*C_char> = null;
}

function run(pair: *mutable Pair) -> ()
{
    @member_access::<Pair>(pair, 0u64) = 1;
    @member_access::<Pair>(pair, 1u64) = "text"c;

    mutable local: Pair = {};
    @member_access::<Pair>(local, 0u64) = 2;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a parenthesized indirection keeps the pointer's mutability", "[Validation][Mutability]")
    {
        std::string_view const input = R"(module Test;

function run(values: *mutable Constant_array::<Int32, 4>) -> ()
{
    (*values)[0u64] = 1;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a parenthesized indirection of a non-mutable pointer cannot be assigned", "[Validation][Mutability]")
    {
        std::string_view const input = R"(module Test;

function run(values: *Constant_array::<Int32, 4>) -> ()
{
    (*values)[0u64] = 1;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 5, 5, 24),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot modify non-mutable value.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that member_access cannot assign through a non-mutable pointer", "[Validation][Mutability]")
    {
        std::string_view const input = R"(module Test;

struct Pair
{
    first: Int32 = 0;
}

function run(pair: *Pair) -> ()
{
    @member_access::<Pair>(pair, 0u64) = 1;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 5, 10, 43),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot modify non-mutable value.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that cannot assign to value of non-mutable pointer", "[Validation][Mutability]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    mutable mutable_value = 0;
    
    var pointer_0: *mutable Int32 = &mutable_value;
    *pointer_0 = 1;

    var pointer_1: *Int32 = &mutable_value;
    *pointer_1 = 2;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(11, 5, 11, 19),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot modify non-mutable value.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that cannot assign to member of value of non-mutable pointer", "[Validation][Mutability]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    member_0: Int32 = 0;
}

function run() -> ()
{
    mutable mutable_value: My_struct = {};
    
    var pointer_0: *mutable My_struct = &mutable_value;
    pointer_0->member_0 = 1;

    var pointer_1: *My_struct = &mutable_value;
    pointer_1->member_0 = 2;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(16, 5, 16, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot modify non-mutable value.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that cannot assign to member of non-mutable variable", "[Validation][Mutability]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    member_0: Int32 = 0;
}

function run() -> ()
{
    mutable mutable_value: My_struct = {};
    mutable_value.member_0 = 1;

    var value: My_struct = {};
    value.member_0 = 2;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(14, 5, 14, 23),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot modify non-mutable value.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that can assign to member of mutable variable of instantiated type", "[Validation][Mutability]")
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
    };
}

using Transformf32 = Transform::<Float32>;

function identity_transform() -> (transform: Transformf32)
{
    return explicit {
        translation: { x: 0.0f32, y: 0.0f32, z: 0.0f32 }
    };
}

function run() -> ()
{
    mutable transform = identity_transform();
    transform.translation = {};
    transform.translation.x = 2.0f32;

    var non_mutable_transform = identity_transform();
    non_mutable_transform.translation.x = 3.0f32;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(37, 5, 37, 49),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot modify non-mutable value.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that non-mutable pointer cannot be assigned to mutable pointer", "[Validation][Mutability]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    member_0: Int32 = 0;
}

function run() -> ()
{
    mutable mutable_int_value = 0;
    var pointer_0: *Int32 = &mutable_int_value;
    var pointer_1: *mutable Int32 = &mutable_int_value;

    var int_value = 0;
    var pointer_2: *Int32 = &int_value;
    var pointer_3: *mutable Int32 = &int_value;

    mutable mutable_struct_value: My_struct = {};
    var pointer_4: *My_struct = &mutable_struct_value;
    var pointer_5: *mutable My_struct = &mutable_struct_value;

    var struct_value: My_struct = {};
    var pointer_6: *My_struct = &struct_value;
    var pointer_7: *mutable My_struct = &struct_value;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(16, 37, 16, 47),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type '*Int32' does not match expected type '*mutable Int32'.",
                .related_information = {},
            },
            {
                .range = create_source_range(24, 41, 24, 54),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type '*My_struct' does not match expected type '*mutable My_struct'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that mutable pointer cannot be taken from a member of a non-mutable pointer", "[Validation][Mutability]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    member_0: Int32 = 0;
}

function run() -> ()
{
    mutable mutable_struct_value: My_struct = {};
    var pointer_0: *Int32 = &mutable_struct_value.member_0;
    var pointer_1: *mutable Int32 = &mutable_struct_value.member_0;

    var struct_value: My_struct = {};
    var pointer_2: *Int32 = &struct_value.member_0;
    var pointer_3: *mutable Int32 = &struct_value.member_0;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(16, 37, 16, 59),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type '*Int32' does not match expected type '*mutable Int32'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that null can only be assigned to pointer types in structs", "[Validation][Null_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Optional::<*Int32> = null;
    b: Int32 = null;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 16, 6, 20),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Null_pointer_type' does not match expected type 'Int32'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that null can only be assigned to pointer types in functions", "[Validation][Null_expression]")
    {
        std::string_view const input = R"(module Test;

function foo(pointer: Optional::<*Int32>, non_pointer: Int32) -> (result: Optional::<*Int32>)
{
    return null;
}

struct My_struct
{
    a: Optional::<*Int32> = null;
    b: Int32 = 0;
}

function run(value: Int32) -> (result: Int32)
{
    foo(null, null);

    mutable instance_1: My_struct = {};
    instance_1.a = null;
    instance_1.b = null;

    return null;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            {
                .range = create_source_range(16, 15, 16, 19),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 1 type is 'Int32' but 'Null_pointer_type' was provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(20, 20, 20, 24),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expected type is 'Int32' but got 'Null_pointer_type'.",
                .related_information = {},
            },
            {
                .range = create_source_range(22, 5, 22, 16),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Function 'run' expects a return value of type 'Int32', but 'Null_pointer_type' was provided.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that null can be assigned to function pointer types in structs", "[Validation][Null_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: function<() -> ()> = null;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that null can be assigned to a pointer alias", "[Validation][Null_expression]")
    {
        std::string_view const input = R"(module Test;

using My_pointer = Optional::<*Int32>;

struct My_struct
{
    a: My_pointer = null;
}

function run() -> ()
{
    var pointer: My_pointer = null;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that offset_pointer exists and it takes a Int64", "[Validation][Pointer]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Test;

export function run(external_pointer: *Int32) -> ()
{   
    var p0 = offset_pointer(external_pointer, 2i64);
    var p1 = offset_pointer(external_pointer, 2u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 47, 6, 51),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 1 type is 'Int64' but 'Uint64' was provided.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates the conversions that a C_string accepts", "[Validation][C_string]")
    {
        std::string_view const input = R"(module Test;

function take_pointer(value: *C_char) -> ()
{
}

function take_optional(value: Optional::<C_string>) -> ()
{
}

function take_slice(values: Array_slice::<*C_char>) -> ()
{
}

function get_name() -> (name: C_string)
{
    return "name"c;
}

export function run(name: C_string, names: Array_slice::<C_string>, array: Constant_array::<C_string, 2>) -> ()
{
    var a: C_string = "hello"c;
    var b: *C_char = a;
    var c: Optional::<C_string> = null;
    var d: Optional::<C_string> = a;
    take_pointer(name);
    take_pointer("literal"c);
    take_optional(null);
    take_optional(name);
    take_slice(names);
    take_slice(array);
    var e: C_string = get_name();
    var f: String_view = create_string_view_from_c_string(name);
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Validates the conversions that a C_string rejects", "[Validation][C_string]")
    {
        std::string_view const input = R"(module Test;

function take_mutable_pointer(value: *mutable C_char) -> ()
{
}

function take_mutable_slice(values: Array_slice::<mutable *C_char>) -> ()
{
}

export function run(name: C_string, characters: *C_char, names: Array_slice::<mutable C_string>, pointer: *C_string) -> ()
{
    var a: C_string = characters;
    var b: C_string = null;
    take_mutable_pointer(name);
    take_mutable_slice(names);
    var c: **C_char = pointer;
}
)";

        auto const create = [](iris::Source_range const range, std::string_view const message, std::optional<Diagnostic_code> const code = Diagnostic_code::Type_mismatch) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = code,
                .message = std::pmr::string{message},
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            create(create_source_range(13, 23, 13, 33), "Expression type '*C_char' does not match expected type 'C_string'. A *C_char is not known to be null-terminated. Use a \"...\"c literal, create_c_string_from_array(), or create_c_string_from_pointer() in an unsafe block."),
            create(create_source_range(14, 23, 14, 27), "Expression type 'Null_pointer_type' does not match expected type 'C_string'. C_string cannot be null. Use Optional::<C_string>."),
            create(create_source_range(15, 26, 15, 30), "Argument 0 type is '*mutable C_char' but 'C_string' was provided.", std::nullopt),
            create(create_source_range(16, 24, 16, 29), "Argument 0 type is 'Array_slice::<mutable *C_char>' but 'Array_slice::<mutable C_string>' was provided.", std::nullopt),
            create(create_source_range(17, 23, 17, 30), "Expression type '*C_string' does not match expected type '**C_char'."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Code generation accepts the C_string values that validation accepts", "[Validation][C_string][Null_safety]")
    {
        std::string_view const input = R"(module Test;

using Name = C_string;

struct Names
{
    required: Constant_array::<C_string, 2> = ["a"c, "b"c];
    optional: Constant_array::<Optional::<C_string>, 2> = ["a"c, null];
}

function maybe_name(present: Bool) -> (name: Optional::<C_string>)
{
    return present ? "name"c : null;
}

function take_optional(name: Optional::<C_string>) -> () {}
function take_optionals(names: Array_slice::<Optional::<C_string>>) -> () {}
function take_names(names: Array_slice::<C_string>) -> () {}

export function ternaries(c: Bool, name: C_string, characters: *C_char) -> ()
{
    var a: Optional::<C_string> = c ? "x"c : null;
    var b: Optional::<C_string> = c ? null : "x"c;
    var d: Optional::<C_string> = c ? "x"c : maybe_name(c);
    var e: Optional::<C_string> = c ? maybe_name(c) : "x"c;
    var f: *C_char = c ? name : characters;
    var g = c ? "x"c : null;
    take_optional(c ? "x"c : null);
}

export function lists(name: C_string, maybe: Optional::<C_string>) -> ()
{
    var a: Constant_array::<Optional::<C_string>, 3> = ["a"c, null, maybe];
    var b: Constant_array::<Optional::<C_string>, 2> = [name, "b"c];
    take_optionals(["a"c, "b"c]);
    take_optionals([null, name, maybe]);
    take_names(["a"c, name]);
    var c: Names = {};
    var d: Names = { optional: [maybe, "b"c] };
}

export function comparisons(name: Name, maybe: Optional::<C_string>) -> (result: Bool)
{
    var a = maybe == null;
    var b = null != maybe;
    return a || b;
}

export function builtins(buffer: Constant_array::<C_char, 8>, mutable_buffer: Array_slice::<mutable C_char>, characters: Array_slice::<C_char>, pointer: *C_char, offset: Uint64) -> (result: C_string)
    where result depends_on characters
{
    var a: C_string = create_c_string_from_array(buffer);
    var b: C_string = create_c_string_from_array(mutable_buffer);
    var c: C_string = create_c_string_from_array(characters);
    unsafe
    {
        var d: Optional::<C_string> = create_c_string_from_pointer(pointer);
        var e: String_view = create_string_view_from_c_string(pointer);
    }
    return create_c_string_from_suffix(c, offset);
}
)";

        test_validate_and_compile(input);
    }

    // Skips validation, to check that test_generate_code fails when code generation rejects the module.
    TEST_CASE("Reports a module that only code generation rejects", "[Validation][C_string][!shouldfail]")
    {
        std::string_view const input = R"(module Test;

function run(text: C_string) -> ()
{
    var a = text == null;
}
)";

        test_generate_code(input);
    }

    TEST_CASE("Code generation accepts the Optional pointers that validation accepts", "[Validation][Optional][Null_safety]")
    {
        std::string_view const input = R"(module Test;

struct Node
{
    value: Int32 = 0;
    next: Optional::<*mutable Node> = null;
}

function take_numbers(numbers: Array_slice::<Optional::<*Int32>>) -> () {}

export function access(node: Optional::<*mutable Node>) -> (result: Int32)
{
    if node.has_value
    {
        node.value->value = 1;
        return node.value->value;
    }
    return 0;
}

export function dereference(pointer: Optional::<*Int32>) -> (result: Int32)
{
    if pointer.has_value
    {
        return *pointer.value;
    }
    return 0;
}

export function index(values: Optional::<*Int32>) -> (result: Int32)
{
    if values.has_value
    {
        unsafe
        {
            return values.value[1u64];
        }
    }
    return 0;
}

export function convert(condition: Bool, pointer: *Int32, writable: *mutable Int32, optional: Optional::<*Int32>) -> ()
{
    var a: Optional::<*Int32> = condition ? pointer : null;
    var b: Optional::<*mutable Int32> = condition ? null : writable;
    var c: Optional::<*Int32> = condition ? optional : writable;
    var d: Constant_array::<Optional::<*Int32>, 3> = [pointer, null, optional];
    var e: Constant_array::<Optional::<*Int32>, 2> = [pointer, pointer];
    take_numbers([pointer, null]);
    take_numbers([pointer, writable]);
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Names the buffer to convert when its characters are passed as a C_string", "[Validation][C_string]")
    {
        std::string_view const input = R"(module Test;

using Buffer = Constant_array::<C_char, 4>;

struct State
{
    buffer: Buffer = [];
    slice: Array_slice::<C_char> = {};
}

function take(value: C_string) -> () {}
function take_optional(value: Optional::<C_string>) -> () {}
function take_list(values: Array_slice::<C_string>) -> () {}
function get_slice() -> (slice: Array_slice::<C_char>) { return {}; }

function run(slice: Array_slice::<C_char>, state: State, pointer: *mutable State, characters: *C_char, buffers: Constant_array::<Buffer, 2>) -> ()
{
    mutable buffer: Buffer = zero_initialized {};
    take(&buffer[0]);
    take(&(buffer)[0u64]);
    take((&slice[0]));
    take(slice.data);
    take(&state.buffer[0]);
    take(pointer->slice.data);
    take(&pointer->buffer[0]);
    take_optional(&buffer[0]);
    take_list(["a"c, &buffer[0]]);
    var a: C_string = &buffer[0];
    mutable b: C_string = "b"c;
    b = &buffer[0];
    take(&buffer[1]);
    take(characters);
    unsafe { take(&characters[0]); }
    take(&buffers[1][0]);
    take(get_slice().data);
}

struct Named
{
    name: C_string = ""c;
}

function make(buffer: Buffer) -> (named: Named)
{
    return { name: &buffer[0] };
}

function get(buffer: Buffer) -> (name: C_string)
{
    return &buffer[0];
}
)";

        std::string_view const general_hint = "A *C_char is not known to be null-terminated. Use a \"...\"c literal, create_c_string_from_array(), or create_c_string_from_pointer() in an unsafe block.";

        std::pmr::vector<std::string_view> const expected_hints =
        {
            "'*mutable C_char' was provided. Use create_c_string_from_array(buffer).",
            "'*mutable C_char' was provided. Use create_c_string_from_array(buffer).",
            "'*C_char' was provided. Use create_c_string_from_array(slice).",
            "'*C_char' was provided. Use create_c_string_from_array(slice).",
            "'*C_char' was provided. Use create_c_string_from_array(state.buffer).",
            "'*C_char' was provided. Use create_c_string_from_array(pointer->slice).",
            "'*mutable C_char' was provided. Use create_c_string_from_array(pointer->buffer).",
            "'*mutable C_char' was provided. Use create_c_string_from_array(buffer).",
            "Array element 1 type is 'C_string' but '*mutable C_char' was provided. Use create_c_string_from_array(buffer).",
            "does not match expected type 'C_string'. Use create_c_string_from_array(buffer).",
            "Expected type is 'C_string' but got '*mutable C_char'. Use create_c_string_from_array(buffer).",
            general_hint,
            general_hint,
            general_hint,
            general_hint,
            general_hint,
            "to member 'Named.name' of type 'C_string'. Use create_c_string_from_array(buffer).",
            "expects a return value of type 'C_string', but '*C_char' was provided. Use create_c_string_from_array(buffer).",
        };

        std::pmr::vector<iris::compiler::Diagnostic> const diagnostics = validate_module_text(input, {});
        CAPTURE(diagnostics);
        REQUIRE(diagnostics.size() == expected_hints.size());

        for (std::size_t index = 0; index < diagnostics.size(); ++index)
        {
            CAPTURE(diagnostics[index]);
            CHECK(diagnostics[index].message.ends_with(expected_hints[index]));
        }
    }

    TEST_CASE("Validates that C_string values cannot be compared or indexed", "[Validation][C_string]")
    {
        std::string_view const input = R"(module Test;

export function run(a: C_string, b: C_string) -> ()
{
    var c = a == b;
    var d = a != b;
    var e = a[0u64];
}
)";

        auto const create = [](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            create(create_source_range(5, 13, 5, 19), "Binary operation '==' on C_string values would compare their addresses. Compare their characters with iris.string.equals after create_string_view_from_c_string(), or call strcmp."),
            create(create_source_range(6, 13, 6, 19), "Binary operation '!=' on C_string values would compare their addresses. Compare their characters with iris.string.equals after create_string_view_from_c_string(), or call strcmp."),
            create(create_source_range(7, 13, 7, 20), "A C_string cannot be indexed. Convert it to a String_view with create_string_view_from_c_string() first."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    // A C_string is never null, whatever the memory safety level and even in an unsafe block, so
    // comparing one with null is always an error. An Optional::<C_string> can be compared with null.
    TEST_CASE("Validates that a C_string compared with null is never null", "[Validation][C_string][Null_safety]")
    {
        for (std::string_view const level : { "checked", "warn", "unchecked" })
        {
            std::string const input = std::format(R"(@memory_safety("{}")
module Test;

using Name = C_string;

export function run(text: C_string, name: Name, maybe: Optional::<C_string>) -> ()
{{
    var a = text == null;
    var b = null != text;
    var c = name == null;
    unsafe
    {{
        var d = text != null;
    }}
    var e = maybe == null;
    var f = maybe != null;
}}
)", level);

            auto const create = [](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
            {
                return iris::compiler::Diagnostic
                {
                    .range = range,
                    .source = Diagnostic_source::Compiler,
                    .severity = Diagnostic_severity::Error,
                    .message = std::pmr::string{message},
                    .related_information = {},
                };
            };

            std::string_view const always_false = "A C_string is never null, so this comparison is always false. Use Optional::<C_string> for a string that may be missing.";
            std::string_view const always_true = "A C_string is never null, so this comparison is always true. Use Optional::<C_string> for a string that may be missing.";

            std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
            {
                create(create_source_range(8, 13, 8, 25), always_false),
                create(create_source_range(9, 13, 9, 25), always_true),
                create(create_source_range(10, 13, 10, 25), always_false),
                create(create_source_range(13, 17, 13, 29), always_true),
            };

            INFO("memory_safety: " << level);
            test_validate_module(input, {}, expected_diagnostics);
        }
    }

    static std::string create_c_string_zero_initialized_input(std::string_view const level, bool const is_unsafe)
    {
        std::string_view const body = is_unsafe ?
            "    unsafe\n    {{\n        var a: Named = zero_initialized {{}};\n        var b: Named = uninitialized {{}};\n        var c: Optional_name = zero_initialized {{}};\n    }}\n" :
            "    var a: Named = zero_initialized {{}};\n    var b: Named = uninitialized {{}};\n    var c: Optional_name = zero_initialized {{}};\n";

        std::string const format = std::string{R"(@memory_safety("{}")
module Test;

struct Named
{{
    name: C_string = "name"c;
}}

struct Optional_name
{{
    name: Optional::<C_string> = null;
}}

export function run() -> ()
{{
)"} + std::string{body} + "}}\n";

        return std::vformat(format, std::make_format_args(level));
    }

    static std::pmr::vector<iris::compiler::Diagnostic> create_c_string_zero_initialized_diagnostics(Diagnostic_severity const severity)
    {
        auto const create = [&](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = severity,
                .message = std::pmr::string{message},
                .related_information = {},
            };
        };

        return
        {
            create(create_source_range(16, 20, 16, 39), "'zero_initialized' makes a C_string null. Give it a value, use Optional::<C_string>, or do it in an unsafe block."),
            create(create_source_range(17, 20, 17, 36), "'uninitialized' leaves a C_string with an unknown address or length. Give it a value, or do it in an unsafe block."),
        };
    }

    TEST_CASE("Validates zero_initialized and uninitialized of a type that contains a C_string", "[Validation][C_string][Memory_safety]")
    {
        test_validate_module(create_c_string_zero_initialized_input("checked", false), {}, create_c_string_zero_initialized_diagnostics(Diagnostic_severity::Error));
        test_validate_module(create_c_string_zero_initialized_input("warn", false), {}, create_c_string_zero_initialized_diagnostics(Diagnostic_severity::Warning));
        test_validate_and_compile(create_c_string_zero_initialized_input("unchecked", false));
        test_validate_and_compile(create_c_string_zero_initialized_input("checked", true));
    }

    // `{0}` is the safety level, and `{1}` and `{2}` surround the body.
    static std::string create_uninitialized_input(std::string_view const level, std::string_view const begin, std::string_view const end)
    {
        return std::format(R"(@memory_safety("{0}")
module Test;

struct Plain {{ value: Int32 = 0; values: Constant_array::<Float32, 4> = []; }}
struct Nullable {{ pointer: Optional::<*Int32> = null; }}
struct Nested {{ inner: Nullable = {{}}; }}
struct Callback {{ call: function<() -> ()> = null; }}
type_constructor Generic(T: Type) {{ return struct {{ value: T = {{}}; }}; }}

export function run(length: Uint64) -> ()
{{ {1}
    var a: Plain = uninitialized {{}};
    var b: Generic::<Int32> = uninitialized {{}};
    var c = create_stack_array_uninitialized::<Plain>(length);
    var d: Nullable = zero_initialized {{}};
    var e: Nullable = uninitialized {{}};
    var f: Nested = uninitialized {{}};
    var g: Callback = uninitialized {{}};
    var h: Array_slice::<Int32> = uninitialized {{}};
    var i: String_view = uninitialized {{}};
    var j: Generic::<Array_slice::<Int32>> = uninitialized {{}};
    var k: Constant_array::<Nullable, 2> = uninitialized {{}};
    var l = create_stack_array_uninitialized::<*Int32>(length);
    var m = create_stack_array_uninitialized::<Nested>(length);
{2} }}
)", level, begin, end);
    }

    static std::vector<std::string> find_uninitialized_diagnostics(std::string_view const level, std::string_view const begin, std::string_view const end, Diagnostic_severity const severity)
    {
        std::string const input = create_uninitialized_input(level, begin, end);
        REQUIRE(parse_and_collect_parser_diagnostics(input).empty());

        std::vector<std::string> messages;
        for (iris::compiler::Diagnostic const& diagnostic : validate_module_text(input, {}))
        {
            CHECK(diagnostic.severity == severity);
            messages.push_back(std::format("{}: {}", diagnostic.range.start.line, std::string_view{diagnostic.message}));
        }
        return messages;
    }

    TEST_CASE("Validates uninitialized memory that holds an address", "[Validation][Memory_safety]")
    {
        auto const create_message = [](int const line, std::string_view const name) -> std::string
        {
            return std::format("{}: 'uninitialized' leaves a {} with an unknown address or length. Give it a value, or do it in an unsafe block.", line, name);
        };
        auto const create_array_message = [](int const line, std::string_view const name) -> std::string
        {
            return std::format("{}: 'create_stack_array_uninitialized' leaves a {} in each element with an unknown address or length. Use an array with values, or do it in an unsafe block.", line, name);
        };

        std::vector<std::string> const expected
        {
            create_message(16, "pointer"),
            create_message(17, "pointer"),
            create_message(18, "function pointer"),
            create_message(19, "slice"),
            create_message(20, "String_view"),
            create_message(21, "slice"),
            create_message(22, "pointer"),
            create_array_message(23, "pointer"),
            create_array_message(24, "pointer"),
        };

        CHECK(find_uninitialized_diagnostics("checked", "", "", Diagnostic_severity::Error) == expected);
        CHECK(find_uninitialized_diagnostics("warn", "", "", Diagnostic_severity::Warning) == expected);
        CHECK(find_uninitialized_diagnostics("unchecked", "", "", Diagnostic_severity::Error).empty());
        CHECK(find_uninitialized_diagnostics("checked", "unsafe {", "}", Diagnostic_severity::Error).empty());
    }

    TEST_CASE("Validates the C_string builtins", "[Validation][C_string]")
    {
        std::string_view const input = R"(module Test;

export function run(buffer: Constant_array::<C_char, 8>, mutable_buffer: Array_slice::<mutable C_char>, characters: Array_slice::<C_char>, pointer: *C_char) -> ()
{
    var a: C_string = create_c_string_from_array(buffer);
    var b: C_string = create_c_string_from_array(mutable_buffer);
    var c: C_string = create_c_string_from_array(characters);
    unsafe
    {
        var d: Optional::<C_string> = create_c_string_from_pointer(pointer);
        var e: String_view = create_string_view_from_c_string(pointer);
    }
    var f = create_c_string_from_array(pointer);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(13, 40, 13, 47),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is 'Array_slice::<C_char>' but '*C_char' was provided.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates create_c_string_from_suffix", "[Validation][C_string][Memory_safety]")
    {
        std::string_view const input = R"(@memory_safety("checked")
module Test;

export function run(name: C_string, pointer: *C_char, maybe: Optional::<C_string>, offset: Uint64, small_offset: Int32) -> (result: C_string)
    where result is_independent
{
    var a: C_string = create_c_string_from_suffix(name, offset);
    var b: C_string = create_c_string_from_suffix("Ctrl+Z"c, 5u64);
    var c = create_c_string_from_suffix(pointer, offset);
    var d = create_c_string_from_suffix(maybe, offset);
    var e = create_c_string_from_suffix(name, small_offset);
    return create_c_string_from_suffix(b, 1u64);
}
)";

        auto const create = [](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            create(create_source_range(9, 41, 9, 48), "Argument 0 type is 'C_string' but '*C_char' was provided. A *C_char is not known to be null-terminated. Use a \"...\"c literal, create_c_string_from_array(), or create_c_string_from_pointer() in an unsafe block."),
            create(create_source_range(10, 41, 10, 46), "Argument 0 type is 'C_string' but 'Optional::<C_string>' was provided. The string may be missing. Test '.has_value' and use '.value'."),
            create(create_source_range(11, 47, 11, 59), "Argument 1 type is 'Uint64' but 'Int32' was provided."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the C_string builtins that trust a terminator are memory-safety diagnostics", "[Validation][C_string][Memory_safety][Spatial_safety]")
    {
        std::string_view const input = R"(@memory_safety("warn")
module Test;

export function run(pointer: *C_char, name: C_string) -> ()
{
    var a = create_c_string_from_pointer(pointer);
    var b = create_string_view_from_c_string(pointer);
    var c = create_string_view_from_c_string(name);
}
)";

        auto const create = [](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Warning,
                .message = std::pmr::string{message},
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            create(create_source_range(6, 13, 6, 50), "'create_c_string_from_pointer' trusts that the characters are null-terminated. Use a \"...\"c literal or create_c_string_from_array(), or do it in an unsafe block."),
            create(create_source_range(7, 13, 7, 54), "'create_string_view_from_c_string' of a *C_char trusts that it is null-terminated. Pass a C_string, or do it in an unsafe block."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that reflection names are C_string values", "[Validation][C_string]")
    {
        std::string_view const input = R"(module Test;

struct Named
{
    value: Int32 = 0;
}

enum Stance
{
    Defensive = 0,
}

export function run() -> ()
{
    var a: C_string = @member_name::<Named>(0u64);
    var b: C_string = @type_name::<Named>();
    var c: C_string = @enum_name::<Stance>(0u64);
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Validates String_view members, indexing, views and builtins", "[Validation][String_view]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Test;

function take_characters(characters: Array_slice::<C_char>) -> ()
{
}

export function run(c_string: *C_char, array: Constant_array::<C_char, 4>) -> ()
{
    var a: String_view = "hello";
    var b: Uint64 = a.length;
    var c: *C_char = a.data;
    var d: C_char = a[0u64];
    var e: String_view = a.view(1u64, 3u64);
    var f: String_view = create_string_view_from_c_string(c_string);
    var g: String_view = create_string_view_from_array(array);
    var h: String_view = create_string_view_from_pointer(c_string, 2u64);
    take_characters(a);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a String_view is read-only", "[Validation][String_view]")
    {
        std::string_view const input = R"(module Test;

function take_characters(characters: Array_slice::<mutable C_char>) -> ()
{
}

export function run() -> ()
{
    var a = "hello";
    take_characters(a);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 21, 10, 22),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is 'Array_slice::<mutable C_char>' but 'String_view' was provided.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that reinterpret_as has one instance argument", "[Validation][Reinterpret_as]")
    {
        std::string_view const input = R"(module Test;

export function run(external_pointer: *mutable Int32) -> ()
{   
    var p0 = reinterpret_as(external_pointer);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 14, 5, 46),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression does not evaluate to a callable expression.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that reinterpret_as has one argument", "[Validation][Reinterpret_as]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Test;

export function run(external_pointer: *mutable Int32) -> ()
{   
    var p0 = reinterpret_as::<*mutable Int64>();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 14, 5, 48),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 1 arguments, but 0 were provided.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that cannot assign constant c string to mutable c string", "[Validation][String]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var s0: *C_char = "abc"c;
    var s1: *mutable C_char = "abc"c;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 31, 6, 37),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'C_string' does not match expected type '*mutable C_char'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that returning mutable pointer to const pointer is allowed", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

mutable g_value: C_char = 0 as C_char;

function get_value() -> (result: *C_char)
{
    var pointer: *mutable C_char = &g_value;
    return pointer;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the expression type of a return expression matches the function output type", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

function run_void(value: Int32) -> ()
{
    if value == 0 {
        return;
    }
    else if value == 1 {
        return 1;
    }
}

function run_int32(value: Int32) -> (result: Int32)
{
    if value == 0 {
        return 1;
    }
    else if value == 1 {
        return;
    }

    return 2;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 9, 9, 17),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Function 'run_void' expects a return value of type 'Void', but 'Int32' was provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(19, 9, 19, 15),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function 'run_int32' expects a return value of type 'Int32', but none was provided.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the expression type of a return expression is defined", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> ()
{
    return Int32;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 12, 5, 17),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'Int32' does not exist.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a function with output has a return expression (empty case)", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
}

function run_2() -> (result: Int32)
{
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 10, 7, 36),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'Test.run_2': not all control paths return a value.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a function with output has a return expression (non-empty case)", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

function run() -> (result: Int32)
{
    var a = 1;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 10, 3, 34),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'Test.run': not all control paths return a value.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a function with output has a return expression on all if cases", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> (result: Int32)
{
    if value < 0
    {
        return 0;
    }
    else
    {
        if value % 2 == 0
        {
            return 1;
        }
        else
        {
        }
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 10, 3, 46),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'Test.run': not all control paths return a value.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a function with output has a return expression on all if cases (including else)", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> (result: Int32)
{
    if value < 0
    {
        return 0;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 10, 3, 46),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'Test.run': not all control paths return a value.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }
    
    TEST_CASE("Validates that a function with output has a return expression on all switch cases", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> (result: Int32)
{
    switch value
    {
    case 0: {
        return 0;
    }
    case 1: {
        break;
    }
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 10, 3, 46),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'Test.run': not all control paths return a value.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a function with output has a return expression when using a block", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> (result: Int32)
{
    {
        return 0;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that empty switch cases fall through to a case that returns", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> (result: Int32)
{
    switch value
    {
    case 0:
    case 1:
        return 1;
    case 2:
    {
        if value > 1
        {
            return 2;
        }
        return 3;
    }
    default:
        return 4;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a switch without a default case does not return on all paths", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> (result: Int32)
{
    switch value
    {
    case 0:
        return 0;
    case 1:
        return 1;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 10, 3, 46),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'Test.run': not all control paths return a value.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that an empty last switch case does not return", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> (result: Int32)
{
    switch value
    {
    case 0:
        return 0;
    default:
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 10, 3, 46),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'Test.run': not all control paths return a value.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @size_of parameter is a valid type", "[Validation][Size_of]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
}

function run() -> ()
{
    var int32_size = @size_of::<Int32>();
    var my_struct_size = @size_of::<My_struct>();
    var invalid = @size_of::<Foo>();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(12, 30, 12, 33),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Type 'Foo' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @size_of has only one type argument", "[Validation][Size_of]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var v0 = @size_of::<Int32>();
    var v1 = @size_of();
    var v2 = @size_of::<Int32>(v1);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 14, 6, 24),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@size_of requires only 1 type argument.",
                .related_information = {},
            },
            {
                .range = create_source_range(7, 14, 7, 35),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@size_of does not have any parameters.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that the expression type of the switch input is an integer or an enum value", "[Validation][Switch_expression]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
    B,
    C,
}

struct My_struct
{
    a: Int32 = 0;
}

function run(int_value: Int32, enum_value: My_enum) -> (result: Int32)
{
    switch int_value {
        default: {
            return 0;
        }
    }

    switch enum_value {
        default: {
            return 1;
        }
    }

    var instance: My_struct = {};
    switch instance {
        default: {
            return 2;
        }
    }

    var float_value = 0.0f32;
    switch float_value {
        default: {
            return 3;
        }
    }

    switch My_enum {
        default: {
            return 3;
        }
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(30, 12, 30, 20),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Switch condition type is 'My_struct' but expected an integer, an enum value or a tagged union.",
                .related_information = {},
            },
            {
                .range = create_source_range(37, 12, 37, 23),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Switch condition type is 'Float32' but expected an integer, an enum value or a tagged union.",
                .related_information = {},
            },
            {
                .range = create_source_range(43, 12, 43, 19),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Switch condition type is 'Void' but expected an integer, an enum value or a tagged union.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the expression type of the switch case is an integer or an enum value", "[Validation][Switch_expression]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
    B,
    C,
}

function run(int_value: Int32, enum_value: My_enum) -> (result: Int32)
{
    switch int_value {
        case 0: {
            return 0;
        }
        case 1.0f32: {
            return 1;
        }
        default: {
            return 2;
        }
    }

    switch enum_value {
        case My_enum.A:
        case My_enum.B:
        case My_enum.C: {
            return 3;
        }
    }

    return 4;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(16, 14, 16, 20),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Switch case value type 'Float32' does not match switch condition type 'Int32'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the expression type of the switch case must match the type of the input", "[Validation][Switch_expression]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
    B,
    C,
}

enum My_enum_2
{
    A,
    B,
    C,
}

function run(int_value: Int32, enum_value: My_enum) -> (result: Int32)
{
    switch int_value {
        case My_enum.A: {
            return 0;
        }
    }

    switch enum_value {
        case 0: {
            return 1;
        }
        case My_enum_2.A: {
            return 2;
        }
    }

    return 3;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(20, 14, 20, 23),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Switch case value type 'My_enum' does not match switch condition type 'Int32'.",
                .related_information = {},
            },
            {
                .range = create_source_range(26, 14, 26, 15),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Switch case value type 'Int32' does not match switch condition type 'My_enum'.",
                .related_information = {},
            },
            {
                .range = create_source_range(29, 14, 29, 25),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Switch case value type 'My_enum_2' does not match switch condition type 'My_enum'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the expression type of the switch case is a single constant expression", "[Validation][Switch_expression]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
    B,
    C,
}

function run(enum_value: My_enum) -> (result: Int32)
{
    var enum_value_2 = My_enum.A;
    switch enum_value {
        case enum_value_2: {
            return 1;
        }
    }

    return 2;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(14, 14, 14, 26),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Switch case expression must be computable at compile-time, and evaluate to an integer or an enum value.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    static std::vector<std::string> get_switch_messages(std::string_view const input, std::span<std::string_view const> const dependencies = {})
    {
        std::vector<std::string> messages;
        for (iris::compiler::Diagnostic const& diagnostic : validate_module_text(input, dependencies))
        {
            CHECK(diagnostic.severity == Diagnostic_severity::Error);
            messages.push_back(std::format("{}:{}: {}", diagnostic.range.start.line, diagnostic.range.start.column, std::string_view{diagnostic.message}));
        }
        return messages;
    }

    TEST_CASE("Validates that a switch has a case for every value of its enum", "[Validation][Switch_expression]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
    B,
    C = 5,
    Also_c = 2 + 3,
}

using My_alias = My_enum;

function missing_one(value: My_enum) -> ()
{
    switch value
    {
    case My_enum.A:
    case My_enum.C:
    }
}

function missing_all(value: My_alias) -> ()
{
    switch value
    {
    }
}

function complete(value: My_enum) -> ()
{
    switch value
    {
    case My_alias.A:
        break;
    case My_enum.B:
    case My_enum.Also_c:
    }
}

function with_default(value: My_enum) -> ()
{
    switch value
    {
    case My_enum.A:
        break;
    default:
    }
}

function duplicate(value: My_enum) -> ()
{
    switch value
    {
    case My_enum.C:
    case My_enum.A:
    case My_enum.Also_c:
    case My_enum.A:
    default:
    }
}

function integer(value: Int32) -> ()
{
    switch value
    {
    case 0:
    }
}
)";

        CHECK(get_switch_messages(input) == std::vector<std::string>{
            "15:12: The switch has no case for 'My_enum.B'. Add the missing cases, or a 'default:' case.",
            "24:12: The switch has no case for 'My_alias.A', 'My_alias.B' and 'My_alias.C'. Add the missing cases, or a 'default:' case.",
            "56:10: This value already has a case on line 54.",
            "57:10: This value already has a case on line 55.",
        });
    }

    TEST_CASE("Validates that a switch has a case for every value of an imported enum", "[Validation][Switch_expression]")
    {
        std::string_view const dependency = R"(module other;

export enum Letter
{
    A = 1,
    B,
    C,
    D,
    E,
    F,
    G,
    H,
}
)";
        std::string_view const input = R"(module Test;

import other as other;

function run(value: other.Letter) -> ()
{
    switch value
    {
    case other.Letter.A:
    }
}
)";
        std::array<std::string_view, 1> const dependencies{ dependency };
        CHECK(get_switch_messages(input, dependencies) == std::vector<std::string>{
            "7:12: The switch has no case for 'other.Letter.B', 'other.Letter.C', 'other.Letter.D', 'other.Letter.E', 'other.Letter.F' and 2 more. Add the missing cases, or a 'default:' case.",
        });
    }

    TEST_CASE("Validates that a switch with a case for every value of its enum returns", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
    B,
}

function run(value: My_enum, flag: Bool) -> (result: Int32)
{
    if flag
    {
        switch value
        {
        case My_enum.A:
            return 0;
        case My_enum.B:
        {
            return 1;
        }
        }
    }
    else
    {
        return 2;
    }
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Validates that a switch that misses a value of its enum gives one error", "[Validation][Return_expression]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
    B,
}

function run(value: My_enum) -> (result: Int32)
{
    switch value
    {
    case My_enum.A:
        return 0;
    }
}

function breaks(value: My_enum) -> (result: Int32)
{
    switch value
    {
    case My_enum.A:
        break;
    case My_enum.B:
        return 0;
    }
}
)";

        CHECK(get_switch_messages(input) == std::vector<std::string>{
            "11:12: The switch has no case for 'My_enum.B'. Add the missing cases, or a 'default:' case.",
            "18:10: 'Test.breaks': not all control paths return a value.",
        });
    }

    TEST_CASE("Validates that statements inside switch are validated", "[Validation][Switch_expression]")
    {
        std::string_view const input = R"(module Test;

function run(int_value: Int32) -> ()
{
    switch int_value
    {
        case 0:
        {
            var x = value;
        }
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 21, 9, 26),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'value' does not exist.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that the expression type of the condition expression is a boolean", "[Validation][Ternary_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> ()
{
    var result_0 = value == 0 ? 0 : 1;
    var result_1 = value ? 0 : 1;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 20, 6, 25),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression type 'Int32' does not match expected type 'Bool'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the expression type of the then and else expressions matches", "[Validation][Ternary_expression]")
    {
        std::string_view const input = R"(module Test;

function run(condition: Bool) -> ()
{
    var result_0 = condition ? 0 : 1;
    var result_1 = condition ? 0 : 1.0f32;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 20, 6, 42),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Ternary condition expression requires both branches to be of the same type. Left side type 'Int32' does not match right side type 'Float32'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }
    
    TEST_CASE("Validates that statements inside ternary condition are validated", "[Validation][Ternary_expression]")
    {
        std::string_view const input = R"(module Test;

function run(condition: Bool) -> ()
{
    var result_0 = condition ? value_1 : value_2;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 32, 5, 39),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'value_1' does not exist.",
                .related_information = {},
            },
            {
                .range = create_source_range(5, 42, 5, 49),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'value_2' does not exist.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates Type_kind", "[Validation][Type_kind]")
    {
        std::string_view const input = R"(module Test;

function run(parameter: Type_kind) -> ()
{
    var a = Type_kind.Struct;
    var b = Type_kind.Asd;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            {
                .range = create_source_range(6, 13, 6, 26),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'Asd' does not exist in the type 'Type_kind'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that numeric unary operations can only be applied to numbers", "[Validation][Unary_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
}

function run() -> ()
{
    mutable int_value = 0;
    mutable float_value = 0.0f32;

    var result_0 = -int_value;
    var result_1 = -float_value;
    
    var result_2 = ~int_value;
    var result_3 = ~float_value;

    var instance: My_struct = {};
    var result_4 = -instance;
    var result_5 = ~instance;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(16, 20, 16, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply unary operation '~' to expression.",
                .related_information = {},
            },
            {
                .range = create_source_range(19, 20, 19, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply unary operation '-' to expression.",
                .related_information = {},
            },
            {
                .range = create_source_range(20, 20, 20, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply unary operation '~' to expression.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that logical unary operations can only be applied to booleans", "[Validation][Unary_expression]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var boolean_value = true;
    var result_0 = !boolean_value;

    var int_value = 0;
    var result_1 = !int_value;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 20, 9, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply unary operation '!' to expression.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Allows taking the address of a dereferenced place", "[Validation][Unary_expression]")
    {
        std::string_view const input = R"(module Test;

function run(values: *mutable Constant_array::<Int32, 4>, value: *mutable Int32) -> ()
{
    var element = &(*values)[1];
    var same = &*value;
    var parenthesized = &(*value);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Allows taking the address of an element or field through a pointer-valued call result", "[Validation][Unary_expression]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Test;

struct Pair { first: Int32 = 0; second: Int32 = 0; }

function get(pair: *mutable Pair) -> (pointer: *mutable Pair)
{
    return pair;
}

function bytes(raw: *mutable Void) -> (pointer: *mutable Uint8)
{
    return reinterpret_as::<*mutable Uint8>(raw);
}

using Pair_pointer = *mutable Pair;
using Bytes_pointer = *mutable Uint8;

function get_alias(pair: *mutable Pair) -> (pointer: Pair_pointer)
{
    return pair;
}

function bytes_alias(raw: *mutable Void) -> (pointer: Bytes_pointer)
{
    return reinterpret_as::<Bytes_pointer>(raw);
}

function run(raw: *mutable Void, pair: *mutable Pair) -> ()
{
    var a = &reinterpret_as::<*mutable Uint8>(raw)[3u64];
    var b = &bytes(raw)[3u64];
    var c = &(bytes(raw)[3u64]);
    var d = &get(pair)->second;
    var e = &get_alias(pair)->first;
    var f = &bytes_alias(raw)[1u64];
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Allows taking the address of an element of a temporary slice or string view", "[Validation][Unary_expression]")
    {
        std::string_view const input = R"(module Test;

function get_slice(s: Array_slice::<mutable Int32>) -> (r: Array_slice::<mutable Int32>)
{
    return s;
}

function get_string_view(s: String_view) -> (r: String_view)
{
    return s;
}

function run(s: Array_slice::<mutable Int32>, t: String_view) -> ()
{
    var a = &get_slice(s)[0u64];
    var b = &(get_slice(s)[1u64]);
    var c = &get_string_view(t)[0u64];
}
)";

        test_validate_module(input, {}, {});
    }

    TEST_CASE("Reports the dereference error when assigning an instantiate expression through a non-pointer", "[Validation][Unary_expression]")
    {
        std::string_view const input = R"(module Test;

struct P { x: Int32 = 0; }

function f(s: Array_slice::<mutable P>) -> ()
{
    *s = explicit { x: 1 };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 5, 7, 6),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply unary operation '*' to expression.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates instantiate expressions of String_view", "[Validation][Instantiate_expression]")
    {
        std::string_view const input = R"(module Test;

struct Cursor
{
    text: String_view = {};
}

function f() -> ()
{
    var a: String_view = {};
    var c: Cursor = {};
    var d: Cursor = explicit { text: {} };
}
)";

        test_validate_module(input, {}, {});
    }

    TEST_CASE("Validates constant arrays of instantiate expressions", "[Validation][Constant_array_expression]")
    {
        std::string_view const input = R"(module Test;

struct J
{
    a: Int32 = 0;
    b: Optional::<*Int32> = null;
}

struct Inner
{
    x: Int32 = 0;
}

struct Outer
{
    inner: Inner = {};
    y: Int32 = 0;
}

function f(p: *Int32) -> ()
{
    var a: Constant_array::<J, 1> = [explicit { a: 1, b: p }];
    var b: Constant_array::<J, 2> = [{ a: 1, b: p }, {}];
    var c: Constant_array::<Outer, 2> = [{ inner: { x: 1 }, y: 2 }, explicit { inner: explicit { x: 3 }, y: 4 }];
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Rejects taking the address of an element or field of a temporary value", "[Validation][Unary_expression]")
    {
        std::string_view const input = R"(module Test;

struct Pair { first: Int32 = 0; second: Int32 = 0; }

function make_pair() -> (pair: Pair)
{
    return {};
}

function make_array(values: Constant_array::<Int32, 4>) -> (values: Constant_array::<Int32, 4>)
{
    return values;
}

function run(values: Constant_array::<Int32, 4>) -> ()
{
    var a = &make_pair().first;
    var b = &make_array(values)[0];
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(17, 13, 17, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply unary operation '&' to expression.",
                .related_information = {},
            },
            {
                .range = create_source_range(18, 13, 18, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply unary operation '&' to expression.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates unary operations related to pointers", "[Validation][Unary_expression]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var int_value = 0;
    var result_0 = &int_value;
    var result_1 = &0;

    var result_2 = *result_0;
    var result_3 = *result_2;
    var result_4 = *0;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 20, 7, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply unary operation '&' to expression.",
                .related_information = {},
            },
            {
                .range = create_source_range(10, 20, 10, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply unary operation '*' to expression.",
                .related_information = {},
            },
            {
                .range = create_source_range(11, 20, 11, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply unary operation '*' to expression.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that negating a unsigned integer is an error (except -1)", "[Validation][Unary_expression]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var a = -1u64;
    var b = -a;
    var c = -(a as Float32)
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 13, 6, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot apply unary operation '-' to unsigned integer.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that a variable declaration name is not a duplicate", "[Validation][Variable_declaration_expression]")
    {
        std::string_view const input = R"(module Test;

function run(c: Int32) -> ()
{
    var a = 0;
    var b = 1;
    var b = 2;
    var c = 3;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 9, 7, 10),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Duplicate variable name 'b'.",
                .related_information = {},
            },
            {
                .range = create_source_range(8, 9, 8, 10),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Duplicate variable name 'c'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a variable declaration right side expression type is not void", "[Validation][Variable_declaration_expression]")
    {
        std::string_view const input = R"(module Test;

function get_non_void_value() -> (result: Int32)
{
    return 0;
}

function get_void_value() -> ()
{
}

function run() -> ()
{
    var a = get_non_void_value();
    var b = get_void_value();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 13, 15, 29),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot assign expression of type 'void' to variable 'b'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }
    
    
    TEST_CASE("Validates that a variable declaration with type name is not a duplicate", "[Validation][Variable_declaration_with_type_expression]")
    {
        std::string_view const input = R"(module Test;

function run(c: Int32) -> ()
{
    var a: Int32 = 0;
    var b: Int32 = 1;
    var b: Int32 = 2;
    var c: Int32 = 3;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 9, 7, 10),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Duplicate variable name 'b'.",
                .related_information = {},
            },
            {
                .range = create_source_range(8, 9, 8, 10),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Duplicate variable name 'c'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the right hand side type of a variable declaration with type is equal to the type", "[Validation][Variable_declaration_with_type_expression]")
    {
        std::string_view const input = R"(module Test;

function get_value() -> (result: Float32)
{
    return 0.0f32;
}

function run() -> ()
{
    var a: Int32 = 0;
    var b: Int32 = 1.0f32;
    var c: Int32 = get_value();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(11, 20, 11, 26),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Float32' does not match expected type 'Int32'.",
                .related_information = {},
            },
            {
                .range = create_source_range(12, 20, 12, 31),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Float32' does not match expected type 'Int32'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the right hand side type of a variable declaration with type is a value, not a type", "[Validation][Variable_declaration_with_type_expression]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var a: Int32 = Int32;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 20, 5, 25),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'Int32' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the right hand side expression is an instantiate expression when variable type is a struct or union", "[Validation][Variable_declaration_with_type_expression]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
    b: Float32 = 0.0f32;
}

union My_union
{
    a: Int32;
    b: Float32;
}

function run() -> ()
{
    var instance_0: My_struct = {
        a: 0,
        b: 0.0f32
    };
    var instance_1: My_struct = 1.0f32;

    var instance_2: My_union = { b: 0.0f32 };
    var instance_3: My_union = 0;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(21, 33, 21, 39),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Float32' does not match expected type 'My_struct'.",
                .related_information = {},
            },
            {
                .range = create_source_range(24, 32, 24, 33),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Int32' does not match expected type 'My_union'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that a variable name must exist", "[Validation][Variable_expression]")
    {
        std::string_view const input = R"(module Test;

function run(a: Int32) -> ()
{
    var b = 0;
    var c = a + b;
    var d = c + e;
    var e = d + f;
    var f = f;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 17, 7, 18),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'e' does not exist.",
                .related_information = {},
            },
            {
                .range = create_source_range(8, 17, 8, 18),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'f' does not exist.",
                .related_information = {},
            },
            {
                .range = create_source_range(9, 13, 9, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'f' does not exist.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that can assign any pointer to *Void", "[Validation][Void_pointer]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var v0 = 0;
    var p0: *Void = &v0;
    var p1: *Void = v0;
    var p2: *mutable Void = &v0;

    mutable v1 = 0;
    var p3: *mutable void = &v1;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 21, 7, 23),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Int32' does not match expected type '*Void'.",
                .related_information = {},
            },
            {
                .range = create_source_range(8, 29, 8, 32),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type '*Int32' does not match expected type '*mutable Void'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that the expression type of a condition expression is a boolean", "[Validation][While_loop_expression]")
    {
        std::string_view const input = R"(module Test;

function run(value: Int32) -> ()
{
    while value == 0 {
    }

    while value {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(8, 11, 8, 16),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression type 'Int32' does not match expected type 'Bool'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that statements inside while loop are validated", "[Validation][While_loop_expression]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    while value == 0
    {
    }

    while true
    {
        var x = value;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 11, 5, 16),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'value' does not exist.",
                .related_information = {},
            },
            {
                .range = create_source_range(11, 17, 11, 22),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'value' does not exist.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }
    
    
    TEST_CASE("Validates that integer type is valid", "[Validation][Integer]")
    {
        std::string_view const input = R"(module Test;

using My_int = Int31;
using My_uint = Uint65;
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(3, 16, 3, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Type 'Int31' does not exist.",
                .related_information = {},
            },
            {
                .range = create_source_range(4, 17, 4, 23),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Type 'Uint65' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates access to Constant_array", "[Validation][Constant_array]")
    {
        std::string_view const input = R"(module Constant_arrays;

export function run() -> ()
{
    var a: Constant_array::<Int32, 4> = [0, 1, 2, 3];
    a[0] = 1;
    var p0: *Int32 = &a[0];
    var p1: *mutable Int32 = &a[0];

    mutable b: Constant_array::<Int32, 4> = [0, 1, 2, 3];
    b[0] = 1;
    var p2: *Int32 = &b[0];
    var p3: *mutable Int32 = &b[0];
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 5, 6, 13),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot modify non-mutable value.",
                .related_information = {},
            },
            {
                .range = create_source_range(8, 30, 8, 35),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type '*Int32' does not match expected type '*mutable Int32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Constant_array can be implicitly converted to Array_slice", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(module Array_slices;

export function take_int32(integers: Array_slice::<Int32>) -> ()
{
}

export function take_int64(integers: Array_slice::<Int64>) -> ()
{
}

export function run() -> ()
{
    var a: Constant_array::<Int32, 4> = [0, 1, 2, 3];
    
    var b: Array_slice::<Int32> = a;
    take_int32(a);

    var c: Array_slice::<Int64> = a;
    take_int64(a);

    mutable d: Constant_array::<Int32, 4> = [0, 1, 2, 3];

    var e: Array_slice::<mutable Int32> = d;
    var f: Array_slice::<Int32> = d;
    take_int32(d);

    mutable g: Constant_array::<*C_char, 2> = ["Hello"c, "world!"c];

    var h: Array_slice::<*mutable C_char> = g;
    var i: Array_slice::<*C_char> = g;

    mutable c0: Constant_array::<*mutable C_char, 0> = [];

    var a0: Array_slice::<*mutable C_char> = c0;
    var a1: Array_slice::<*C_char> = c0;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(18, 35, 18, 36),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Constant_array::<Int32, 4>' does not match expected type 'Array_slice::<Int64>'.",
                .related_information = {},
            },
            {
                .range = create_source_range(19, 16, 19, 17),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is 'Array_slice::<Int64>' but 'Constant_array::<Int32, 4>' was provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(29, 45, 29, 46),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Constant_array::<*C_char, 2>' does not match expected type 'Array_slice::<*mutable C_char>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a non-mutable Constant_array does not convert to a mutable slice", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(module Array_slices;

struct Holder
{
    values: Constant_array::<Int32, 2> = [0, 0];
}

struct Slice_holder
{
    slice: Array_slice::<mutable Int32> = {};
}

var global_values: Constant_array::<Int32, 2> = [1, 2];

function write(values: Array_slice::<mutable Int32>) -> ()
{
}

function return_slice(holder: *Holder) -> (result: Array_slice::<mutable Int32>)
{
    return holder->values;
}

export function run(holder: *Holder) -> ()
{
    var local: Constant_array::<Int32, 2> = [1, 2];
    write(local);
    write(holder->values);
    var slice: Array_slice::<mutable Int32> = holder->values;
    mutable other: Array_slice::<mutable Int32> = {};
    other = local;
    var instance: Slice_holder = { slice: holder->values };
    write(global_values);
    var get = lambda(h: *Holder) -> Array_slice::<mutable Int32> => h->values;
}
)";

        std::string_view const message = "Cannot create a mutable slice of a non-mutable array. Declare the array 'mutable', or use 'Array_slice::<T>'.";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(21, 12, 21, 26),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            },
            {
                .range = create_source_range(27, 11, 27, 16),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            },
            {
                .range = create_source_range(28, 11, 28, 25),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            },
            {
                .range = create_source_range(29, 47, 29, 61),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            },
            {
                .range = create_source_range(31, 13, 31, 18),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            },
            {
                .range = create_source_range(32, 43, 32, 57),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            },
            {
                .range = create_source_range(33, 11, 33, 24),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            },
            {
                .range = create_source_range(34, 69, 34, 78),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a mutable or temporary Constant_array converts to a mutable slice", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(module Array_slices;

struct Holder
{
    values: Constant_array::<Int32, 2> = [0, 0];
}

mutable global_values: Constant_array::<Int32, 2> = [1, 2];

function write(values: Array_slice::<mutable Int32>) -> ()
{
}

function read(values: Array_slice::<Int32>) -> ()
{
}

function make_array() -> (result: Constant_array::<Int32, 2>)
{
    return [1, 2];
}

function return_slice(holder: *mutable Holder) -> (result: Array_slice::<mutable Int32>)
{
    return holder->values;
}

export function run(holder: *mutable Holder, immutable_holder: *Holder, array_pointer: *mutable Constant_array::<Int32, 2>) -> ()
{
    mutable local: Constant_array::<Int32, 2> = [1, 2];
    write(local);
    write(holder->values);
    var slice: Array_slice::<mutable Int32> = holder->values;
    mutable other: Array_slice::<mutable Int32> = {};
    other = local;
    write(global_values);
    write(*array_pointer);
    write([1, 2]);
    write(make_array());
    var constant: Constant_array::<Int32, 2> = [1, 2];
    read(constant);
    read(immutable_holder->values);
    var read_slice: Array_slice::<Int32> = immutable_holder->values;
    var get = lambda(h: *mutable Holder) -> Array_slice::<mutable Int32> => h->values;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a non-mutable Fixed_capacity_array does not convert to a mutable slice", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

struct Holder
{
    values: Fixed_capacity_array::<Int32, 4> = {};
}

function write(values: Array_slice::<mutable Int32>) -> ()
{
}

function read(values: Array_slice::<Int32>) -> ()
{
}

export function run(holder: *Holder, mutable_holder: *mutable Holder) -> ()
{
    var local: Fixed_capacity_array::<Int32, 4> = {};
    write(local);
    write(holder->values);
    var slice: Array_slice::<mutable Int32> = holder->values;
    read(local);
    mutable mutable_local: Fixed_capacity_array::<Int32, 4> = {};
    write(mutable_local);
    write(mutable_holder->values);
}
)";

        std::string_view const message = "Cannot create a mutable slice of a non-mutable array. Declare the array 'mutable', or use 'Array_slice::<T>'.";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(19, 11, 19, 16),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            },
            {
                .range = create_source_range(20, 11, 20, 25),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            },
            {
                .range = create_source_range(21, 47, 21, 61),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates view on a Constant_array and a Fixed_capacity_array", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(module Array_slices;

struct Holder
{
    values: Constant_array::<Int32, 4> = [0, 0, 0, 0];
    items: Fixed_capacity_array::<Int32, 4> = {};
}

function read(holder: *Holder, copy: Holder, array: *Constant_array::<Int32, 4>, fixed: *Fixed_capacity_array::<Int32, 4>, count: Uint64) -> ()
{
    var local: Constant_array::<Int32, 4> = [1, 2, 3, 4];
    var a: Array_slice::<Int32> = local.view(0u64, 2u64);
    var b: Array_slice::<Int32> = holder->values.view(1u64, count);
    var c: Array_slice::<Int32> = holder->items.view(0u64, 1u64);
    var d: Array_slice::<Int32> = copy.values.view(0u64, 4u64);
    var e: Array_slice::<Int32> = array->view(0u64, 4u64);
    var f: Array_slice::<Int32> = fixed->view(0u64, 1u64);
    var g = local.view(1u64, 3u64);
    var h: Int32 = g[0u64];
    var i: Int32 = local.view(2u64, 4u64)[1u64];
}

function write(holder: *mutable Holder, array: *mutable Constant_array::<Int32, 4>, fixed: *mutable Fixed_capacity_array::<Int32, 4>) -> ()
{
    mutable local: Constant_array::<Int32, 4> = [1, 2, 3, 4];
    var a: Array_slice::<mutable Int32> = local.view(0u64, 2u64);
    a[0u64] = 5;
    var b: Array_slice::<mutable Int32> = holder->values.view(1u64, 2u64);
    var c: Array_slice::<mutable Int32> = holder->items.view(0u64, 1u64);
    var d: Array_slice::<mutable Int32> = array->view(0u64, 4u64);
    var e: Array_slice::<mutable Int32> = fixed->view(0u64, 1u64);
    local.view(2u64, 4u64)[0u64] = 6;
    mutable items: Fixed_capacity_array::<Int32, 4> = {};
    var f: Array_slice::<mutable Int32> = items.view(0u64, 0u64);
    var g: Array_slice::<Int32> = items.view(0u64, 0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the members of an Array_slice and a String_view through a pointer", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(module Array_slices;

using Integers = Array_slice::<Int32>;

function read(values: *Array_slice::<Int32>, integers: *Integers, text: *String_view) -> ()
{
    var a: Uint64 = values->length + integers->length + text->length;
    var b: *Int32 = values->data;
    var c: *C_char = text->data;
    var d: Array_slice::<Int32> = values->view(0u64, 1u64);
    var e: Int32 = integers->view(0u64, 1u64)[0u64];
    var f: String_view = text->view(0u64, 1u64);
}

function write(values: *Array_slice::<mutable Int32>) -> ()
{
    values->view(0u64, 1u64)[0u64] = 1;
    var a: *mutable Int32 = values->data;
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Validates wrong uses of the members of an Array_slice and a String_view through a pointer", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(module Array_slices;

function run(values: *mutable Array_slice::<Int32>, text: *String_view) -> ()
{
    var a = values->size;
    var b = text->size;
    var c = values->view(1u64);
    values->length = 3u64;
}
)";

        auto const create_error = [](iris::Source_range const range, std::pmr::string message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::move(message),
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            create_error(create_source_range(5, 13, 5, 25), "Member 'size' does not exist in the type 'Array_slice::<Int32>'."),
            create_error(create_source_range(6, 13, 6, 23), "Member 'size' does not exist in the type 'String_view'."),
            create_error(create_source_range(7, 13, 7, 31), "Function expects 2 arguments (start and end), but 1 were provided."),
            create_error(create_source_range(8, 5, 8, 26), "Cannot modify non-mutable value."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a view of a non-mutable array is read-only and takes a start and an end", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(module Array_slices;

struct Holder
{
    values: Constant_array::<Int32, 4> = [0, 0, 0, 0];
    items: Fixed_capacity_array::<Int32, 4> = {};
}

function run(holder: *Holder, array: *Constant_array::<Int32, 4>, fixed: *Fixed_capacity_array::<Int32, 4>) -> ()
{
    var local: Constant_array::<Int32, 4> = [1, 2, 3, 4];
    var a: Array_slice::<mutable Int32> = local.view(0u64, 2u64);
    var b: Array_slice::<mutable Int32> = holder->values.view(0u64, 2u64);
    var c: Array_slice::<mutable Int32> = holder->items.view(0u64, 1u64);
    var d: Array_slice::<mutable Int32> = array->view(0u64, 2u64);
    var e: Array_slice::<mutable Int32> = fixed->view(0u64, 1u64);
    local.view(0u64, 2u64)[0u64] = 1;
    var f = local.view();
    var g = holder->items.view(1u64);
    var h = local.size;
    var i = array->size;
}
)";

        auto const create_type_mismatch = [](iris::Source_range const range) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Array_slice::<Int32>' does not match expected type 'Array_slice::<mutable Int32>'.",
                .related_information = {},
            };
        };

        auto const create_error = [](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            create_type_mismatch(create_source_range(12, 43, 12, 65)),
            create_type_mismatch(create_source_range(13, 43, 13, 74)),
            create_type_mismatch(create_source_range(14, 43, 14, 73)),
            create_type_mismatch(create_source_range(15, 43, 15, 66)),
            create_type_mismatch(create_source_range(16, 43, 16, 66)),
            create_error(create_source_range(17, 5, 17, 37), "Cannot modify non-mutable value."),
            create_error(create_source_range(18, 13, 18, 25), "Function expects 2 arguments (start and end), but 0 were provided."),
            create_error(create_source_range(19, 13, 19, 37), "Function expects 2 arguments (start and end), but 1 were provided."),
            create_error(create_source_range(20, 13, 20, 23), "Member 'size' does not exist in the type 'Constant_array::<Int32, 4>'."),
            create_error(create_source_range(21, 13, 21, 24), "Member 'size' does not exist in the type 'Constant_array::<Int32, 4>'."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Array_slice elements are of the correct type", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(module Array_slices;

export function run(integers: Array_slice::<Int32>, mutable_integers: Array_slice::<mutable Int32>) -> ()
{
    var a: Int32 = integers[0];
    var b: Int64 = integers[0];

    var p0: *Int32 = &integers[0];
    var p1: *mutable Int32 = &integers[0];

    var p2: *Int32 = &mutable_integers[0];
    var p3: *mutable Int32 = &mutable_integers[0];
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 20, 6, 31),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Int32' does not match expected type 'Int64'.",
                .related_information = {},
            },
            {
                .range = create_source_range(9, 30, 9, 42),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type '*Int32' does not match expected type '*mutable Int32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that empty Array_slices can be created", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(module Array_slices;

struct My_struct
{
    slice: Array_slice::<Int32> = {};
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Array_slice contains data and size", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(module Array_slices;

export function run(integers: Array_slice::<Int32>, mutable_integers: Array_slice::<mutable Int32>) -> ()
{
    var data: *Int32 = integers.data;
    var length: Uint64 = integers.length;
    var random = integers.random;

    var mutable_data_0: *mutable Int32 = integers.data;
    var mutable_data_1: *mutable Int32 = mutable_integers.data;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 18, 7, 33),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'random' does not exist in the type 'Array_slice::<Int32>'.",
                .related_information = {},
            },
            {
                .range = create_source_range(9, 42, 9, 55),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type '*Int32' does not match expected type '*mutable Int32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that Array_slice with immutable value type cannot be assigned to Array_slice with mutable value type", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Array_slices;

export function run(integers: Array_slice::<Int32>, mutable_integers: Array_slice::<mutable Int32>) -> ()
{
    var a: Array_slice::<Int32> = mutable_integers;
    var b: Array_slice::<mutable Int32> = integers;

    var string_data: **mutable C_char = null;
    var string_array_slice = create_array_slice_from_pointer(string_data, 0u64);
    var string_array_slice_copy: Array_slice::<*C_char> = string_array_slice;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 43, 6, 51),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Array_slice::<Int32>' does not match expected type 'Array_slice::<mutable Int32>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }
    
    TEST_CASE("Validates create_array_slice_from_pointer() usage", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Array_slices;

export function run(data: *Int32, length: Uint64) -> ()
{
    var a: Array_slice::<Int32> = create_array_slice_from_pointer(data, length);
    var b: Array_slice::<Int64> = create_array_slice_from_pointer(data, length);

    var data_int64: *Int64 = null;
    var c: Array_slice::<Int64> = create_array_slice_from_pointer(data_int64, length);

    var incorrect_length = 0i32;
    var d = create_array_slice_from_pointer(data_int64, incorrect_length);

    var incorrect_data = 0i32;
    var e = create_array_slice_from_pointer(incorrect_data, length);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 35, 6, 80),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Array_slice::<Int32>' does not match expected type 'Array_slice::<Int64>'.",
                .related_information = {},
            },
            {
                .range = create_source_range(12, 57, 12, 73),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 1 type is 'Uint64' but 'Int32' was provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(15, 45, 15, 59),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is '*Void' but 'Int32' was provided.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that null cannot be passed to create_array_slice_from_pointer()", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Array_slices;

export function run() -> ()
{
    var f = create_array_slice_from_pointer(null, 0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 45, 5, 49),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot pass 'Null_pointer_type' as first argument to 'create_array_slice_from_pointer'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a call without a result cannot be passed to create_array_slice_from_pointer()", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Array_slices;

function no_result() -> ()
{
}

export function run() -> ()
{
    var f = create_array_slice_from_pointer(no_result(), 0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 45, 9, 56),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot pass 'Void' as first argument to 'create_array_slice_from_pointer'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates accessing a member through an Optional pointer", "[Validation][Optional][Null_safety]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Test;

struct Node
{
    value: Int32 = 0;
    values: *Int32 = null;
    next: Optional::<*mutable Node> = null;
}

using Optional_node = Optional::<*mutable Node>;

function get_value(node: *Node) -> (result: Int32)
{
    return node->value;
}

function use(value: Int32) -> ()
{
}

function get_node() -> (result: Optional::<*mutable Node>)
{
    return null;
}

export function run(node: Optional::<*mutable Node>, alias: Optional_node) -> (result: Bool)
{
    var size = node->value;
    use(size);
    use(size);
    var converted = node->value as Int64;
    node->value = 1;
    var called = node->get_value();
    var aliased = alias->value;
    var chained = get_node()->next->value;
    unsafe
    {
        var slice = create_array_slice_from_pointer(node->values, 1u64);
    }
    return get_node()->value == 0;
}

export function run_checked(node: Optional::<*mutable Node>) -> (result: Int32)
{
    if node.has_value
    {
        node.value->value = 1;
        return node.value->value;
    }
    return 0;
}
)";

        auto const create = [](iris::Source_range const range, std::string_view const member_name) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{std::format("Cannot access member '{}' through 'Optional::<*mutable Node>', which may be null. Test '.has_value' and use '.value->{}'.", member_name, member_name)},
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create(create_source_range(28, 16, 28, 27), "value"),
            create(create_source_range(31, 21, 31, 32), "value"),
            create(create_source_range(32, 5, 32, 16), "value"),
            create(create_source_range(33, 18, 33, 33), "get_value"),
            create(create_source_range(34, 19, 34, 31), "value"),
            create(create_source_range(35, 19, 35, 35), "next"),
            create(create_source_range(38, 53, 38, 65), "values"),
            create(create_source_range(40, 12, 40, 29), "value"),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates dereferencing an Optional pointer", "[Validation][Optional][Null_safety]")
    {
        std::string_view const input = R"(module Test;

using Optional_int = Optional::<*mutable Int32>;

function use(value: Int32) -> ()
{
}

export function run(pointer: Optional::<*Int32>, alias: Optional_int) -> (result: Bool)
{
    var value = *pointer;
    use(value);
    *alias = 1;
    return *pointer == 0;
}

export function run_checked(pointer: Optional::<*Int32>) -> (result: Int32)
{
    if pointer.has_value
    {
        return *pointer.value;
    }
    return 0;
}
)";

        auto const create = [](iris::Source_range const range, std::string_view const type_name) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{std::format("Cannot dereference '{}', which may be null. Test '.has_value' and use '*x.value'.", type_name)},
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create(create_source_range(11, 17, 11, 18), "Optional::<*Int32>"),
            create(create_source_range(13, 5, 13, 6), "Optional::<*mutable Int32>"),
            create(create_source_range(14, 12, 14, 13), "Optional::<*Int32>"),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    static iris::compiler::Diagnostic create_error(iris::Source_range const range, std::string_view const message, std::optional<Diagnostic_code> const code = std::nullopt)
    {
        return iris::compiler::Diagnostic
        {
            .range = range,
            .source = Diagnostic_source::Compiler,
            .severity = Diagnostic_severity::Error,
            .code = code,
            .message = std::pmr::string{message},
            .related_information = {},
        };
    }

    TEST_CASE("Validates the body of a final else", "[Validation][If_expression]")
    {
        std::string_view const input = R"(module Test;

export function f(pick: Bool) -> ()
{
    if pick
    {
    }
    else
    {
        var b: Int32 = true;
        unknown_function(3i32);
    }
}

export function nested(pick: Bool, pointer: *Int32) -> ()
{
    if pick
    {
    }
    else if !pick
    {
    }
    else
    {
        if pick
        {
        }
        else
        {
            var a = offset_pointer(pointer, 1i64);
            unsafe
            {
                var b = offset_pointer(pointer, 1i64);
            }
        }
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(10, 24, 10, 28), "Expression type 'Bool' does not match expected type 'Int32'.", Diagnostic_code::Type_mismatch),
            create_error(create_source_range(11, 9, 11, 25), "Variable 'unknown_function' does not exist."),
            create_error(create_source_range(30, 21, 30, 50), "'offset_pointer' is not bounds-checked. Use an Array_slice and its view() instead, or do it in an unsafe block."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates indexing an Optional pointer", "[Validation][Optional][Null_safety]")
    {
        std::string_view const input = R"(module Test;

using Optional_int = Optional::<*mutable Int32>;

export function run(values: Optional::<*Int32>, alias: Optional_int) -> (result: Int32)
{
    var a = values[1u64];
    unsafe
    {
        var rest = reinterpret_as::<*Int32>(&values[1u64]);
        alias[0u64] = 1;
    }
    return values[1u64];
}

export function run_checked(values: Optional::<*Int32>) -> (result: Int32)
{
    if values.has_value
    {
        unsafe
        {
            return values.value[1u64];
        }
    }
    return 0;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(7, 13, 7, 25), "Cannot index 'Optional::<*Int32>', which may be null. Test '.has_value' and use '.value[...]'."),
            create_error(create_source_range(10, 46, 10, 58), "Cannot index 'Optional::<*Int32>', which may be null. Test '.has_value' and use '.value[...]'."),
            create_error(create_source_range(11, 9, 11, 20), "Cannot index 'Optional::<*mutable Int32>', which may be null. Test '.has_value' and use '.value[...]'."),
            create_error(create_source_range(13, 12, 13, 24), "Cannot index 'Optional::<*Int32>', which may be null. Test '.has_value' and use '.value[...]'."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the body of an instantiated function constructor", "[Validation][Function_constructor]")
    {
        std::string_view const input = R"(module Test;

struct Buffer
{
    host_address: Optional::<*mutable Void> = null;
}

function_constructor mapped_view(T: Type)
{
    return function (buffer: *Buffer, value: T) -> ()
    {
        unsafe
        {
            var address = offset_pointer(buffer->host_address, 4i64);
        }
    };
}

function_constructor never_used(T: Type)
{
    return function (value: T) -> ()
    {
        var a: Int32 = true;
    };
}

export function run(buffer: *Buffer) -> ()
{
    mapped_view::<Int32>(buffer, 1);
    mapped_view(buffer, 2);
    mapped_view(buffer, 2.0f32);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(14, 42, 14, 62), "Cannot offset 'Optional::<*mutable Void>', which may be null. Test '.has_value' and use '.value'."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates nested and recursive instantiated function constructors", "[Validation][Function_constructor]")
    {
        std::string_view const input = R"(module Test;

function_constructor inner(T: Type)
{
    return function (value: T) -> (result: T)
    {
        var a: Int32 = value;
        return value;
    };
}

function_constructor outer(T: Type)
{
    return function (value: T) -> (result: T)
    {
        if false
        {
            return outer::<T>(value);
        }
        return inner::<T>(value);
    };
}

export function run() -> ()
{
    var a = outer::<Int32>(1);
    var b = outer::<Float32>(1.0f32);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(7, 24, 7, 29), "Expression type 'Float32' does not match expected type 'Int32'.", Diagnostic_code::Type_mismatch),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the body of a switch default case", "[Validation][Switch_expression][Null_safety]")
    {
        std::string_view const input = R"(module Test;

struct A
{
    x: Int32 = 0;
}

function f(p: Optional::<*A>, k: Int32) -> (r: Int32)
{
    switch k
    {
        case 1: return p->x;
        default: return p->x;
    }
}

function g(k: Int32) -> ()
{
    switch k
    {
        default:
        {
            var b: Int32 = true;
            unknown_function(3i32);
        }
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(12, 24, 12, 28), "Cannot access member 'x' through 'Optional::<*A>', which may be null. Test '.has_value' and use '.value->x'."),
            create_error(create_source_range(13, 25, 13, 29), "Cannot access member 'x' through 'Optional::<*A>', which may be null. Test '.has_value' and use '.value->x'."),
            create_error(create_source_range(23, 28, 23, 32), "Expression type 'Bool' does not match expected type 'Int32'.", Diagnostic_code::Type_mismatch),
            create_error(create_source_range(24, 13, 24, 29), "Variable 'unknown_function' does not exist."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the elements of an array literal", "[Validation][Constant_array_expression][Null_safety]")
    {
        std::string_view const input = R"(module Test;

struct A
{
    x: Int32 = 0;
}

struct B
{
    v: Constant_array::<Int32, 2> = [0, 0];
}

function take(v: Array_slice::<Int32>) -> (r: Int32)
{
    return v[0];
}

function f(p: Optional::<*A>) -> (r: Int32)
{
    var a = take([p->x, 1]);
    var b: Constant_array::<Int32, 2> = [p->x, 1];
    var c: B = explicit { v: [1, p->x] };
    var d: Constant_array::<Constant_array::<Int32, 1>, 2> = [[0], [p->x]];
    var e: Constant_array::<A, 2> = [{}, { x: p->x }];
    return p->x;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(20, 19, 20, 23), "Cannot access member 'x' through 'Optional::<*A>', which may be null. Test '.has_value' and use '.value->x'."),
            create_error(create_source_range(21, 42, 21, 46), "Cannot access member 'x' through 'Optional::<*A>', which may be null. Test '.has_value' and use '.value->x'."),
            create_error(create_source_range(22, 34, 22, 38), "Cannot access member 'x' through 'Optional::<*A>', which may be null. Test '.has_value' and use '.value->x'."),
            create_error(create_source_range(23, 69, 23, 73), "Cannot access member 'x' through 'Optional::<*A>', which may be null. Test '.has_value' and use '.value->x'."),
            create_error(create_source_range(24, 47, 24, 51), "Cannot access member 'x' through 'Optional::<*A>', which may be null. Test '.has_value' and use '.value->x'."),
            create_error(create_source_range(25, 12, 25, 16), "Cannot access member 'x' through 'Optional::<*A>', which may be null. Test '.has_value' and use '.value->x'."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Allows array literals with elements that take their type from the array", "[Validation][Constant_array_expression]")
    {
        std::string_view const input = R"(module Test;

struct Inner
{
    x: Int32 = 0;
}

struct Outer
{
    inner: Inner = {};
    values: Constant_array::<Inner, 2> = [{ x: 1 }, {}];
}

struct Holder
{
    outers: Constant_array::<Outer, 2> = [{ inner: { x: 1 } }, { values: [{ x: 1 }, { x: 2 }] }];
}

using Outers = Constant_array::<Outer, 1>;

function make(inner: Inner) -> (outer: Outer)
{
    return { inner: inner };
}

function take(outers: Array_slice::<Outer>) -> ()
{
}

function make_array() -> (outers: Constant_array::<Outer, 1>)
{
    return [make({ x: 1 })];
}

function run() -> ()
{
    take([make({ x: 2 }), { inner: { x: 1 } }]);
    mutable a: Constant_array::<Outer, 2> = [make({ x: 1 }), { values: [{}, { x: 3 }] }];
    a = [make({ x: 1 }), {}];
    var b: Outers = [make({ x: 1 })];
    var c: Constant_array::<Constant_array::<Inner, 1>, 1> = [[{ x: 1 }]];
    var d: Holder = { outers: [{ inner: { x: 1 } }, {}] };
    var f: Array_slice::<Int32> = [1, 2, 3];
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Array literals take their element type from where they are", "[Validation][Constant_array_expression]")
    {
        std::string_view const input = R"(module Test;

struct P
{
    x: Int32 = 0;
}

using Ps = Constant_array::<P, 2>;
using Ps_alias = Ps;

function take(v: Array_slice::<P>) -> () {}
function take_array(v: Constant_array::<P, 2>) -> () {}
function take_alias(v: Ps_alias) -> () {}

function_constructor generic(T: Type)
{
    return function (v: Array_slice::<T>) -> () {};
}

function make() -> (p: P)
{
    return { x: 1 };
}

function make_array() -> (ps: Constant_array::<P, 2>)
{
    return [{ x: 1 }, { x: 2 }];
}

function make_alias() -> (ps: Ps)
{
    return [{ x: 1 }, make()];
}

function run() -> ()
{
    take([{ x: 1 }]);
    take_array([{ x: 1 }, { x: 2 }]);
    take_alias([{ x: 1 }, { x: 2 }]);
    generic::<P>([{ x: 1 }, { x: 2 }]);
    mutable a: Ps = [{ x: 1 }, { x: 2 }];
    a = [{ x: 3 }, make()];
    var b: Constant_array::<Ps, 1> = [[{ x: 1 }, { x: 2 }]];
    var c: Soa_array::<P, 2> = [{ x: 1 }, make()];
    var d: Soa_array::<P, 2> = [make(), make()];
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Validates the elements and size of array literals that take their type from where they are", "[Validation][Constant_array_expression]")
    {
        std::string_view const input = R"(module Test;

struct P
{
    x: Int32 = 0;
}

function take(v: Array_slice::<P>) -> () {}
function_constructor generic(T: Type)
{
    return function (v: Array_slice::<T>) -> () {};
}

function run() -> ()
{
    take([{ y: 1 }]);
    take([{ x: true }]);
    mutable a: Constant_array::<P, 2> = [];
    a = [{ x: 1 }];
    var b: Soa_array::<P, 2> = [{ x: 1 }];
    var c: Soa_array::<P, 2> = [1, 2];
    var d = [{ x: 1 }];
    generic([{ x: 1 }]);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(16, 13, 16, 14), "'P.y' does not exist."),
            create_error(create_source_range(17, 16, 17, 20), "Cannot assign value of type 'Bool' to member 'P.x' of type 'Int32'.", Diagnostic_code::Type_mismatch),
            create_error(create_source_range(19, 9, 19, 19), "Expected type is 'Constant_array::<P, 2>' but got 'Constant_array::<P, 1>'."),
            create_error(create_source_range(20, 32, 20, 42), "Expression type 'Constant_array::<P, 1>' does not match expected type 'Soa_array::<P, 2>'.", Diagnostic_code::Type_mismatch),
            create_error(create_source_range(21, 32, 21, 38), "Expression type 'Constant_array::<Int32, 2>' does not match expected type 'Soa_array::<P, 2>'.", Diagnostic_code::Type_mismatch),
            create_error(create_source_range(22, 14, 22, 22), "Could not deduce type to instantiate."),
            create_error(create_source_range(23, 14, 23, 22), "Could not deduce type to instantiate."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Array aliases can be indexed and viewed like the type they name", "[Validation][Access_array_expression]")
    {
        std::string_view const input = R"(module Test;

struct P
{
    x: Int32 = 0;
}

using Ps = Constant_array::<P, 2>;
using Ps_alias = Ps;
using Slice = Array_slice::<P>;
using Fixed = Fixed_capacity_array::<P, 2>;
using Soa = Soa_array::<P, 2>;
using Soa_view = Soa_array_view::<mutable P>;

function make(x: Int32) -> (p: P)
{
    return { x: x };
}

function read(a: Ps_alias, b: Slice, c: Soa_view, d: *Ps, e: *mutable Fixed) -> (sum: Int32)
{
    var whole: Slice = a.view(0u64, 2u64);
    var part = d->view(0u64, 1u64);
    e->push(make(1));
    var count: Uint64 = b.length + c.length + e->length + whole.length;
    return a[0].x + b[0].x + c[0].x + c->x[1] + part[0].x;
}

function write() -> ()
{
    mutable a: Ps_alias = [];
    a[0].x = 1;
    a[1] = { x: 2 };
    mutable b: Fixed = {};
    b.push(make(1));
    b[0].x = 2;
    mutable c: Soa = [];
    c[0] = { x: 3 };
    c->x[1] = 4;
    var view: Soa_view = c.view();
    view->x[0] = 5;
    var length: Uint64 = c.length;
}
)";

        test_validate_module(input, {}, {});
    }

    TEST_CASE("Validates members and mutability through array aliases", "[Validation][Access_array_expression]")
    {
        std::string_view const input = R"(module Test;

using Values = Constant_array::<Int32, 2>;

function run(a: Values) -> ()
{
    a[0] = 1;
    a.size;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(7, 5, 7, 13), "Cannot modify non-mutable value."),
            create_error(create_source_range(8, 5, 8, 11), "Member 'size' does not exist in the type 'Values'."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the elements of an array literal have a common type", "[Validation][Constant_array_expression]")
    {
        std::string_view const input = R"(module Test;

struct P
{
    x: Int32 = 0;
}

function make() -> (p: P)
{
    return {};
}

function nothing() -> () {}
function take(v: Array_slice::<P>) -> () {}

function run() -> ()
{
    var a = [1, true, 2, 3.0f32];
    var b = [1, nothing()];
    var c: Constant_array::<P, 2> = [make(), 3];
    take([make(), 4]);
    var d: Soa_array::<P, 2> = [make(), 5];
}
)";

        auto const create_expected = [](std::uint32_t const line, std::uint32_t const start, std::uint32_t const end, std::string_view const first, std::string_view const other)
        {
            return create_error(create_source_range(line, start, line, end), std::format("Type mismatch between elements of the array. The first element has type '{}' but this one has type '{}'.", first, other), Diagnostic_code::Type_mismatch);
        };

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_expected(18, 17, 21, "Int32", "Bool"),
            create_expected(18, 26, 32, "Int32", "Float32"),
            create_expected(19, 17, 26, "Int32", "Void"),
            create_error(create_source_range(20, 46, 20, 47), "Array element 1 type is 'P' but 'Int32' was provided.", Diagnostic_code::Type_mismatch),
            create_error(create_source_range(21, 19, 21, 20), "Array element 1 type is 'P' but 'Int32' was provided.", Diagnostic_code::Type_mismatch),
            create_error(create_source_range(22, 41, 22, 42), "Array element 1 type is 'P' but 'Int32' was provided.", Diagnostic_code::Type_mismatch),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Reports the element of an array literal that does not fit", "[Validation][C_string][Constant_array_expression]")
    {
        std::string_view const input = R"(module Test;

struct H
{
    e: Constant_array::<C_string, 2> = [".usd"c, null];
}

var g: Constant_array::<C_string, 2> = ["a"c, null];

function takes_names(names: Array_slice::<C_string>) -> () {}
function takes_numbers(numbers: Array_slice::<Int32>) -> () {}
function takes_pointers(pointers: Array_slice::<*Int32>) -> () {}

function run(raw: *C_char, maybe: Optional::<C_string>, pointer: *Int32) -> ()
{
    takes_names(["a"c, raw]);
    takes_names(["a"c, maybe]);
    takes_names(["a"c, null]);
    var h: H = { e: [".usd"c, null] };
    takes_names([raw, "a"c, null]);
    takes_names([raw]);
    takes_numbers([true, 1, 2.0f32]);
    takes_numbers([true, false]);
    takes_pointers([pointer, null]);
}

function make(maybe: Optional::<C_string>) -> (names: Constant_array::<C_string, 2>)
{
    return ["a"c, maybe];
}
)";

        std::string_view const pointer_hint = " A *C_char is not known to be null-terminated. Use a \"...\"c literal, create_c_string_from_array(), or create_c_string_from_pointer() in an unsafe block.";
        std::string_view const null_hint = " C_string cannot be null. Use Optional::<C_string>.";
        std::string_view const optional_hint = " The string may be missing. Test '.has_value' and use '.value'.";

        auto const create_expected = [](std::uint32_t const line, std::uint32_t const start, std::uint32_t const end, std::size_t const index, std::string_view const expected, std::string_view const provided, std::string_view const hint)
        {
            return create_error(create_source_range(line, start, line, end), std::format("Array element {} type is '{}' but '{}' was provided.{}", index, expected, provided, hint), Diagnostic_code::Type_mismatch);
        };

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_expected(5, 50, 54, 1, "C_string", "Null_pointer_type", null_hint),
            create_expected(8, 47, 51, 1, "C_string", "Null_pointer_type", null_hint),
            create_expected(16, 24, 27, 1, "C_string", "*C_char", pointer_hint),
            create_expected(17, 24, 29, 1, "C_string", "Optional::<C_string>", optional_hint),
            create_expected(18, 24, 28, 1, "C_string", "Null_pointer_type", null_hint),
            create_expected(19, 31, 35, 1, "C_string", "Null_pointer_type", null_hint),
            create_expected(20, 18, 21, 0, "C_string", "*C_char", pointer_hint),
            create_expected(20, 29, 33, 2, "C_string", "Null_pointer_type", null_hint),
            create_expected(21, 18, 21, 0, "C_string", "*C_char", pointer_hint),
            create_expected(22, 20, 24, 0, "Int32", "Bool", ""),
            create_expected(22, 29, 35, 2, "Int32", "Float32", ""),
            create_error(create_source_range(23, 19, 23, 32), "Argument 0 type is 'Array_slice::<Int32>' but 'Constant_array::<Bool, 2>' was provided."),
            create_expected(24, 30, 34, 1, "*Int32", "Null_pointer_type", ""),
            create_expected(29, 19, 24, 1, "C_string", "Optional::<C_string>", optional_hint),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Array literals accept elements that meet in a common type", "[Validation][Constant_array_expression]")
    {
        std::string_view const input = R"(module Test;

using Number = Int32;

function run(p: *Int32, q: *mutable Int32, s: C_string, c: *C_char, n: Number) -> ()
{
    var a = [p, null];
    var b = [null, p];
    var d = [p, q];
    var e = [s, c];
    var h = [1, n];
    var j: Constant_array::<Optional::<*Int32>, 2> = [p, null];
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Allows a Soa_array where it keeps its own storage", "[Validation][Soa_array]")
    {
        std::string_view const input = R"(module Test;

struct P
{
    x: Int32 = 0;
}

using Soa = Soa_array::<P, 2>;

struct Holder
{
    points: Soa = [];
}

struct Holders
{
    slice: Array_slice::<Holder> = {};
}

function count(holders: Array_slice::<Holder>) -> (count: Uint64)
{
    return holders.length;
}

function read(view: Soa_array_view::<P>, pointer: *Holder) -> (sum: Int32)
{
    return view[0].x;
}

function run() -> ()
{
    mutable a: Soa = [];
    mutable b: Soa_array::<P, 2> = {};
    var c: Soa = [{ x: 1 }, { x: 2 }];
    var d: Holder = {};
    var e: Holder = { points: [{ x: 1 }, { x: 2 }] };
    var f: Constant_array::<Holder, 2> = [{}, { points: [] }];
    a[0] = c[1];
    a->x[1] = b->x[0];
    var length = a.length;
    var data = a.data;
    var sum = read(a.view(), &d);
    var pointer = &a;
    var holder_count = count(f);
    var slice: Array_slice::<Holder> = f;
    var holders: Holders = { slice: f };
}
)";

        test_validate_module(input, {}, {});
    }

    TEST_CASE("Rejects uses that share or outlive the storage of a Soa_array", "[Validation][Soa_array]")
    {
        std::string_view const input = R"(module Test;

struct P
{
    x: Int32 = 0;
}

using Soa = Soa_array::<P, 2>;

struct Holder
{
    points: Soa = [];
}

function_constructor identity(T: Type)
{
    return function (value: T) -> (result: T)
    {
        return value;
    };
}

function give() -> (points: Soa)
{
    return [{ x: 1 }, { x: 2 }];
}

lambda Read(index: Uint64) -> (x: Int32);
function take(holder: Holder) -> () {}

function write(pointer: *mutable Soa, holder: *mutable Holder) -> ()
{
    *pointer = [{ x: 1 }, { x: 2 }];
    holder->points = [];
    *holder = {};
}

function run() -> ()
{
    mutable a: Soa = [];
    var b = a;
    var c: Soa = a;
    var d: Holder = { points: a };
    var e: Constant_array::<Holder, 2> = [{}, d];
    var f = e[0];
    take({});
    identity::<Holder>(d);
    mutable g: Fixed_capacity_array::<Holder, 2> = {};
    g.push(d);
    var h: Optional::<Holder> = d;
    var i: Read = lambda (index) => a[index].x;
}
)";

        std::string_view const reason = "The elements of a Soa_array are stored on the stack of the function that declares it. Use a pointer or a Soa_array_view instead.";
        auto const create_expected = [&](std::uint32_t const line, std::uint32_t const start, std::uint32_t const end, std::string_view const message)
        {
            return create_error(create_source_range(line, start, line, end), std::format("{} {}", message, reason));
        };

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_expected(23, 29, 32, "Cannot return a 'Soa' by value."),
            create_expected(29, 23, 29, "Cannot pass a 'Holder' by value."),
            create_expected(33, 5, 36, "Cannot assign a 'Soa' by value."),
            create_expected(34, 5, 24, "Cannot assign a 'Soa' by value."),
            create_expected(35, 5, 17, "Cannot assign a 'Holder' by value."),
            create_expected(41, 13, 14, "Cannot copy a 'Soa' by value."),
            create_expected(42, 18, 19, "Cannot copy a 'Soa' by value."),
            create_expected(43, 31, 32, "Cannot copy a 'Soa' by value."),
            create_expected(44, 47, 48, "Cannot copy a 'Holder' by value."),
            create_expected(45, 13, 17, "Cannot copy a 'Holder' by value."),
            create_expected(46, 10, 12, "Cannot pass a 'Holder' by value."),
            create_expected(47, 24, 25, "Cannot pass a 'Holder' by value."),
            create_expected(49, 12, 13, "Cannot pass a 'Holder' by value."),
            create_expected(50, 33, 34, "Cannot copy a 'Holder' by value."),
            create_expected(51, 19, 47, "Cannot capture a 'Soa' by value."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Rejects global variables that hold a Soa_array", "[Validation][Soa_array]")
    {
        std::string_view const input = R"(module Test;

struct P
{
    x: Int32 = 0;
}

using Soa = Soa_array::<P, 2>;

struct Holder
{
    points: Soa = [];
}

mutable a: Soa = [];
var b: Soa_array::<P, 2> = [{ x: 1 }, { x: 2 }];
var c: Holder = {};
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(15, 18, 15, 20), "Global variable 'a' of type 'Soa' holds a Soa_array, which is only supported in local variables."),
            create_error(create_source_range(16, 28, 16, 48), "Global variable 'b' of type 'Soa_array::<P, 2>' holds a Soa_array, which is only supported in local variables."),
            create_error(create_source_range(17, 17, 17, 19), "Global variable 'c' of type 'Holder' holds a Soa_array, which is only supported in local variables."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Type names that start with Int or Uint are only integers when they name one", "[Validation][Integer_type]")
    {
        std::string_view const input = R"(module Test;

struct Int_node
{
    value: Int32 = 0;
}

struct Interval
{
    value: Int32 = 0;
}

struct Uint_box
{
    value: Int32 = 0;
}

function sum(a: Int_node, b: Interval, c: Uint_box) -> (sum: Int32)
{
    return a.value + b.value + c.value;
}

function run(a: Int999) -> ()
{
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(23, 17, 23, 23), "Type 'Int999' does not exist."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates function constructors instantiated inside an array literal", "[Validation][Function_constructor][Constant_array_expression]")
    {
        std::string_view const input = R"(module Test;

function_constructor broken(T: Type)
{
    return function (value: T) -> (result: Int32)
    {
        var a: Int32 = value;
        return a;
    };
}

export function run() -> ()
{
    var a: Constant_array::<Int32, 2> = [0, broken::<Float32>(1.0f32)];
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(7, 24, 7, 29), "Expression type 'Float32' does not match expected type 'Int32'.", Diagnostic_code::Type_mismatch),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Struct and enum reflection accept type aliases and type instances", "[Validation][Reflection][Alias]")
    {
        std::string_view const things = R"(module things;

export struct A
{
    x: Int32 = 0;
}

export enum E
{
    First,
}

export type_constructor Node(T: Type)
{
    return struct
    {
        value: T = {};
    };
}

export using B = A;
export using C = B;
export using Enum_alias = E;
export using Node_of_int = Node::<Int32>;
export using Node_alias = Node_of_int;
)";

        std::string_view const input = R"(module Test;

import things as things;

function_constructor reflect(T: Type)
{
    return function (value: T) -> (count: Uint64)
    {
        var name = @member_name::<T>(0u64);
        var offset = @member_offset::<T>(0u64);
        var member: Int32 = @member_access::<T>(value, 0u64);
        return @member_count::<T>();
    };
}

export function run(b: things.B, c: things.C, node: things.Node_alias, direct: things.Node::<Int32>) -> ()
{
    var v0 = reflect::<things.B>(b);
    var v1 = reflect::<things.C>(c);
    var v2 = reflect::<things.Node_alias>(node);
    var v3 = reflect::<things.Node::<Int32>>(direct);
    var v4 = @enum_count::<things.Enum_alias>();
}
)";

        std::pmr::vector<std::string_view> const dependencies{ things };
        test_validate_module(input, dependencies, {});
    }

    TEST_CASE("Struct and enum reflection reject aliases of other types", "[Validation][Reflection][Alias]")
    {
        std::string_view const input = R"(module Test;

using Number = Int32;

type_constructor Node(T: Type)
{
    return struct
    {
        value: T = {};
    };
}

function run() -> ()
{
    var v0 = @member_count::<Number>();
    var v1 = @enum_count::<Number>();
    var v2 = @enum_count::<Node::<Int32>>();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(15, 14, 15, 39), "@member_count type argument must be a struct, union or tagged union type."),
            create_error(create_source_range(16, 14, 16, 37), "@enum_count type argument must be an enum type."),
            create_error(create_source_range(17, 14, 17, 44), "@enum_count type argument must be an enum type."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates a function constructor instantiated with a type instance of its parameter", "[Validation][Function_constructor]")
    {
        std::string_view const input = R"(module Test;

type_constructor Node(T: Type)
{
    return struct
    {
        value: T = {};
    };
}

function_constructor read(T: Type, U: Type)
{
    return function (node: T) -> (value: U)
    {
        var copy: Int32 = node.value;
        return node.value;
    };
}

function_constructor read_node(T: Type)
{
    return function (node: Node::<T>) -> (value: T)
    {
        return read::<Node::<T>, T>(node);
    };
}

export function run(a: Node::<Int32>, b: Node::<Float32>) -> ()
{
    var v0 = read_node::<Int32>(a);
    var v1 = read_node::<Float32>(b);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(15, 27, 15, 37), "Expression type 'Float32' does not match expected type 'Int32'.", Diagnostic_code::Type_mismatch),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates a function constructor instantiated with a reflection call", "[Validation][Function_constructor][Reflection]")
    {
        std::string_view const input = R"(module Test;

struct Pair
{
    first: Int32 = 0;
    second: Float32 = 0.0f32;
}

type_constructor Node(T: Type)
{
    return struct
    {
        value: T = {};
    };
}

function_constructor size_of_type(T: Type)
{
    return function () -> (size: Uint64)
    {
        return @size_of::<T>();
    };
}

function_constructor to_int(T: Type)
{
    return function (value: T) -> (result: Int32)
    {
        var copy: Int32 = value;
        return copy;
    };
}

function_constructor element_size(T: Type)
{
    return function () -> (size: Uint64)
    {
        return size_of_type::<@element_type::<T>()>();
    };
}

function_constructor members_to_int(T: Type)
{
    return function (pair: T) -> ()
    {
        var a = to_int::<@member_type::<T>(0u64)>(pair.first);
        var b = to_int::<@member_type::<T>(1u64)>(pair.second);
    };
}

function_constructor total_size(T: Type)
{
    return function () -> (size: Uint64)
    {
        mutable size = 0u64;
        compile_time for i in 0u64 to @member_count::<T>()
        {
            size += size_of_type::<@member_type::<T>(i)>();
        }
        return size;
    };
}

export function run(pair: Pair) -> (size: Uint64)
{
    members_to_int::<Pair>(pair);
    var a = element_size::<Array_slice::<Uint64>>();
    var b = element_size::<*Node::<Int32>>();
    var c = size_of_type::<@member_type::<Node::<Int32>>(0u64)>();
    return a + b + c + total_size::<Pair>();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(29, 27, 29, 32), "Expression type 'Float32' does not match expected type 'Int32'.", Diagnostic_code::Type_mismatch),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates an endless instantiation of a function constructor", "[Validation][Function_constructor]")
    {
        std::string_view const input = R"(module Test;

function_constructor grow(T: Type)
{
    return function (value: *T) -> ()
    {
        grow::<*T>(&value);
    };
}

export function run(value: *Int32) -> ()
{
    grow::<Int32>(value);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(3, 22, 9, 2), "Function constructor 'grow' instantiates itself without end."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates an instantiated function constructor of another module", "[Validation][Function_constructor]")
    {
        std::string_view const dependency_0 = R"(module provider;

function helper(value: Int32) -> ()
{
}

export function_constructor use(T: Type)
{
    return function (value: *T) -> ()
    {
        helper(1);
        var a: Int32 = value;
    };
}
)";

        std::pmr::vector<std::string_view> const dependencies = { dependency_0 };

        std::string_view const input = R"(module Test;

import provider as provider;

struct Local
{
    value: Int32 = 0;
}

export function run(value: *Local) -> ()
{
    provider.use::<Local>(value);
    provider.use(value);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_error(create_source_range(12, 24, 12, 29), "Expression type '*Local' does not match expected type 'Int32'.", Diagnostic_code::Type_mismatch),
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Allows a compile_time var in the condition of a compile_time if", "[Validation][If_expression]")
    {
        std::string_view const input = R"(module Test;

export function run() -> ()
{
    compile_time var kind = true;

    compile_time if kind
    {
        return;
    }
}
)";

        test_validate_module(input, {}, {});
    }

    TEST_CASE("Allows parentheses and reflection in the condition of a compile_time if", "[Validation][If_expression]")
    {
        std::string_view const input = R"(module Test;

export function run() -> ()
{
    compile_time var kind = true;

    compile_time if (kind == true) || (@size_of::<Int32>() == 4u64)
    {
        return;
    }
}
)";

        test_validate_module(input, {}, {});
    }

    TEST_CASE("Validates a Soa_array_view of a type instance in an instantiated function constructor", "[Validation][Function_constructor][SoA]")
    {
        std::string_view const input = R"(module Test;

type_constructor Node(T: Type)
{
    return struct
    {
        key: T = {};
        count: Int32 = 0;
    };
}

type_constructor Map(T: Type)
{
    return struct
    {
        slots: Soa_array_view::<mutable Node::<T>> = {};
    };
}

function take_data(data: *mutable Void) -> ()
{
}

function_constructor insert(T: Type)
{
    return function (map: *mutable Map::<T>, key: T) -> (result: Int32)
    {
        var slots = map->slots;
        slots->key[0u64] = key;
        map->slots->count[0u64] = 1;
        take_data(map->slots.data);
        take_data(slots.data);
        var count = map->slots->count[0u64];
        return count;
    };
}

export var insert_int64 = insert::<Int64>;
)";

        test_validate_module(input, {}, {});
    }

    TEST_CASE("Skips compile_time branches of an instantiated function constructor", "[Validation][Function_constructor]")
    {
        std::string_view const input = R"(module Test;

function_constructor describe(T: Type)
{
    return function (value: T) -> ()
    {
        compile_time var kind = @get_type_kind::<T>();

        compile_time if kind == Type_kind.Bool
        {
            var a: Bool = value;
        }
        else if kind == Type_kind.Struct
        {
            compile_time for member_index in 0u64 to @member_count::<T>()
            {
                describe(@get_member::<T>(value, member_index));
            }
        }
        else
        {
            var b: Int32 = value;
        }
    };
}

export function run() -> ()
{
    describe(1);
    describe(true);
    describe(1.0f32);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates Optional member access", "[Validation][Optional]")
    {
        std::string_view const input = R"(module Optional_members;

export function foo(a: Optional::<Int32>, b: Optional::<*mutable Int32>) -> ()
{
    var has_value: Bool = a.has_value;
    var value: Int32 = a.value;
    var pointer_has_value: Bool = b.has_value;
    var pointer_value: *mutable Int32 = b.value;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates Optional unknown member access", "[Validation][Optional]")
    {
        std::string_view const input = R"(module Optional_unknown_member;

export function foo(a: Optional::<Int32>) -> ()
{
    var value = a.data;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 17, 5, 23),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'data' does not exist in the type 'Optional::<Int32>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates Optional zero initialization", "[Validation][Optional]")
    {
        std::string_view const input = R"(module Optional_zero_init;

export struct My_struct
{
    a: Optional::<Int32> = {};
    b: Optional::<*Int32> = {};
}

export function foo() -> ()
{
    var a: Optional::<Int32> = {};
    var b: Optional::<*mutable Int32> = {};
    var c: My_struct = {};
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates create_optional() function signature", "[Validation][Optional]")
    {
        std::string_view const input = R"(module Optional_create;

export function foo() -> ()
{
    var a: Optional::<Int32> = create_optional::<Int32>();
    var b: Optional::<Int32> = create_optional(1);
    var c: Optional::<Uint32> = create_optional(1u32);
    var d: Optional::<*mutable Int32> = create_optional::<*mutable Int32>();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates assigning null to an Optional pointer", "[Validation][Optional]")
    {
        std::string_view const input = R"(module Optional_null;

export struct My_struct
{
    a: Optional::<*Int32> = null;
}

export function take(a: Optional::<*Int32>) -> ()
{
}

export function make() -> (result: Optional::<*mutable Int32>)
{
    return null;
}

export function foo() -> ()
{
    var a: Optional::<*Int32> = null;
    mutable b: Optional::<*mutable Int32> = null;
    b = null;

    take(null);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates assigning a pointer to an Optional pointer", "[Validation][Optional]")
    {
        std::string_view const input = R"(module Optional_from_pointer;

export struct My_struct
{
    a: Optional::<*Int32> = null;
}

export function take(a: Optional::<*Int32>) -> ()
{
}

export function make(p: *Int32) -> (result: Optional::<*Int32>)
{
    return p;
}

export function foo(p: *Int32, q: *mutable Int32) -> ()
{
    var a: Optional::<*Int32> = p;
    mutable b: Optional::<*Int32> = null;
    b = p;

    // A mutable pointer narrows to an immutable one, just like *mutable Int32 -> *Int32.
    var c: Optional::<*Int32> = q;
    var d: Optional::<*mutable Int32> = q;

    var e: My_struct = { a: p };

    take(p);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates assigning an incompatible pointer to an Optional pointer", "[Validation][Optional]")
    {
        std::string_view const input = R"(module Optional_from_wrong_pointer;

export function foo(p: *Int32, q: *Float32) -> ()
{
    var a: Optional::<*mutable Int32> = p;
    var b: Optional::<*Int32> = q;
    var c: Optional::<Int32> = p;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 41, 5, 42),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type '*Int32' does not match expected type 'Optional::<*mutable Int32>'.",
                .related_information = {},
            },
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 33, 6, 34),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type '*Float32' does not match expected type 'Optional::<*Int32>'.",
                .related_information = {},
            },
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 32, 7, 33),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type '*Int32' does not match expected type 'Optional::<Int32>'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Deduces a function constructor's type from slice, array and string view arguments", "[Validation][Function_constructor][Slices]")
    {
        std::string_view const input = R"(module Slice_deduction;

export function_constructor first(element_type: Type)
{
    return function (destination: Array_slice::<mutable element_type>, values: Array_slice::<element_type>) -> (result: element_type)
    {
        destination[0] = values[0];
        return values[0];
    };
}

export function use(destination: Array_slice::<mutable Int32>, values: Array_slice::<Int32>, characters: Array_slice::<mutable C_char>) -> ()
{
    var array: Constant_array::<Int32, 2> = [1, 2];
    var a: Int32 = first(destination, values);
    var b: Int32 = first(destination, array);
    var c: C_char = first(characters, "abc");
}
)";

        test_validate_module(input, {}, {});
    }

    TEST_CASE("Validates Optional in a function constructor", "[Validation][Optional]")
    {
        std::string_view const input = R"(module Optional_generic;

export function_constructor first(value_type: Type)
{
    return function (values: Array_slice::<value_type>) -> (result: Optional::<value_type>)
    {
        if values.length == 0u64
        {
            return create_optional::<value_type>();
        }

        return create_optional(values[0]);
    };
}

export function use(values: Array_slice::<Int32>) -> (result: Int32)
{
    var found = first::<Int32>(values);

    if found.has_value
    {
        return found.value;
    }

    return 0;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates create_stack_array_uninitialized() function signature", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(module Stack_array;

export function foo(length: Uint64) -> ()
{
    var array_0: Array_slice::<mutable Int32> = create_stack_array_uninitialized::<Int32>(length);
    var array_1: Array_slice::<mutable Int32> = create_stack_array_uninitialized::<Int32>(5);
    var array_2: Array_slice::<mutable Int32> = create_stack_array_uninitialized::<Int32>(5, 6);
    var array_3: Array_slice::<mutable Uint32> = create_stack_array_uninitialized::<Int32>(length);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 91, 6, 92),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is 'Uint64' but 'Int32' was provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(7, 49, 7, 96),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 1 arguments, but 2 were provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(8, 50, 8, 99),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Array_slice::<mutable Int32>' does not match expected type 'Array_slice::<mutable Uint32>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates create_stack_array_uninitialized() type parameters", "[Validation][Array_slices]")
    {
        std::string_view const input = R"(module Stack_array;

export function foo(length: Uint64) -> ()
{
    var array_0: Array_slice::<mutable Int32> = create_stack_array_uninitialized::<Int32>(length);
    var array_1 = create_stack_array_uninitialized(length);
    var array_2 = create_stack_array_uninitialized::<Int32, Int64>(length);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 19, 6, 59),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 1 type arguments, but 0 were provided.",
                .related_information = {},
            },
            {
                .range = create_source_range(7, 19, 7, 75),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 1 type arguments, but 2 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates create_soa_array_view_from_pointer() with valid usage", "[Validation][SoA]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

function create_view(data: *Void, length: Uint64) -> (result: Soa_array_view::<Particle>)
{
    return create_soa_array_view_from_pointer::<Particle>(data, length);
}

function create_mutable_view(data: *mutable Void, length: Uint64) -> (result: Soa_array_view::<mutable Particle>)
{
    return create_soa_array_view_from_pointer::<mutable Particle>(data, length);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates create_soa_array_view_from_pointer() is only allowed in unsafe code", "[Validation][SoA][Memory_safety]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

export function run(data: *mutable Void, length: Uint64) -> ()
{
    var a = create_soa_array_view_from_pointer::<Particle>(data, length);
    unsafe
    {
        var b = create_soa_array_view_from_pointer::<mutable Particle>(data, length);
    }
}

function_constructor create_view(T: Type)
{
    return function (data: *mutable Void, length: Uint64) -> (result: Soa_array_view::<T>)
    {
        return create_soa_array_view_from_pointer::<T>(data, length);
    };
}

export var create_particle_view = create_view::<Particle>;
)";

        auto const create = [](iris::Source_range const range) -> iris::compiler::Diagnostic
        {
            return create_error(range, "'create_soa_array_view_from_pointer' trusts its length argument. Create views in an unchecked module or an unsafe block, and pass them to checked code.");
        };

        // Function constructors are only validated once the rest of the module has no errors.
        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create(create_source_range(10, 13, 10, 73)),
        };
        test_validate_module(input, {}, expected_diagnostics);

        std::string valid_function{input};
        std::string const checked_line = "    var a = create_soa_array_view_from_pointer::<Particle>(data, length);\n";
        valid_function.erase(valid_function.find(checked_line), checked_line.size());

        std::pmr::vector<iris::compiler::Diagnostic> const expected_instance_diagnostics =
        {
            create(create_source_range(20, 16, 20, 69)),
        };
        test_validate_module(valid_function, {}, expected_instance_diagnostics);
    }

    TEST_CASE("Validates create_soa_array_view_from_pointer() argument count", "[Validation][SoA]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

function create_view(data: *Void, length: Uint64, extra: Uint64) -> (result: Soa_array_view::<Particle>)
{
    return create_soa_array_view_from_pointer::<Particle>(data, length, extra);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 12, 10, 79),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 2 arguments, but 3 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates create_soa_array_view_from_pointer() type parameter count", "[Validation][SoA]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

function create_view(data: *Void, length: Uint64) -> (result: Soa_array_view::<Particle>)
{
    return create_soa_array_view_from_pointer(data, length);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 12, 10, 60),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 1 type arguments, but 0 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates calculate_soa_array_size_bytes() with valid usage", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

function get_size(capacity: Uint64) -> (result: Uint64)
{
    return calculate_soa_array_size_bytes::<Particle>(capacity);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates calculate_soa_array_size_bytes() argument count", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

function get_size(capacity: Uint64, extra: Uint64) -> (result: Uint64)
{
    return calculate_soa_array_size_bytes::<Particle>(capacity, extra);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 12, 10, 71),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 1 arguments, but 2 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates calculate_soa_array_size_bytes() type parameter count", "[Validation][SoA]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
}

function get_size(capacity: Uint64) -> (result: Uint64)
{
    return calculate_soa_array_size_bytes(capacity);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 12, 10, 52),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 1 type arguments, but 0 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that types with the same unique name from different modules match", "[Validation][Unique_name]")
    {
        std::string_view const module_a = R"(module Module_a;

@unique_name("My_unique_type")
struct My_unique_type
{
}
)";

        std::string_view const module_b = R"(module Module_b;

@unique_name("My_unique_type")
struct My_unique_type
{
}
)";

        std::string_view const input = R"(module Module_c;

import Module_a as module_a;
import Module_b as module_b;

function run(a: module_a.My_unique_type, b: module_b.My_unique_type) -> ()
{
    var v0: module_a.My_unique_type = b;
    var v1: module_b.My_unique_type = a;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        std::pmr::vector<std::string_view> const dependencies = { module_a, module_b };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    // Mirrors an imported C header (Module_b) that redeclares a struct owned by another module (Module_a)
    // and uses it in a callback type, like SDL3.mixer's MIX_TrackMixCallback taking a const SDL_AudioSpec*.
    static constexpr std::string_view g_unique_name_callback_module_a = R"(module Module_a;

@unique_name("My_unique_type")
export struct My_unique_type
{
}
)";

    static constexpr std::string_view g_unique_name_callback_module_b = R"(module Module_b;

@unique_name("My_unique_type")
export struct My_unique_type
{
}

export using Callback = function<(user: *mutable Void, value: *My_unique_type) -> ()>;

export function set_callback(callback: Callback) -> ()
{
}
)";

    TEST_CASE("Validates that a function converts to a callback type whose parameters have the same unique name in another module", "[Validation][Function_pointer_type][Unique_name]")
    {
        std::string_view const input = R"(module Module_c;

import Module_a as module_a;
import Module_b as module_b;

function on_value(user: *mutable Void, value: *module_a.My_unique_type) -> ()
{
}

function run() -> ()
{
    module_b.set_callback(on_value);
    var callback: module_b.Callback = on_value;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        std::pmr::vector<std::string_view> const dependencies = { g_unique_name_callback_module_a, g_unique_name_callback_module_b };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that a function does not convert to a callback type whose pointer parameter differs in mutability", "[Validation][Function_pointer_type][Unique_name]")
    {
        std::string_view const input = R"(module Module_c;

import Module_a as module_a;
import Module_b as module_b;

function on_value(user: *mutable Void, value: *mutable module_a.My_unique_type) -> ()
{
}

function run() -> ()
{
    module_b.set_callback(on_value);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            {
                .range = create_source_range(12, 27, 12, 35),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is 'module_b.Callback' but 'function<(user: *mutable Void, value: *mutable module_a.My_unique_type) -> ()>' was provided.",
                .related_information = {},
            }
        };

        std::pmr::vector<std::string_view> const dependencies = { g_unique_name_callback_module_a, g_unique_name_callback_module_b };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that a function whose parameter is an alias converts to a function pointer of the underlying type", "[Validation][Function_pointer_type]")
    {
        std::string_view const input = R"(module Test;

using My_int32 = Int32;
using My_function = function<(value: Int32) -> (result: Int32)>;

function my_function(value: My_int32) -> (result: My_int32)
{
    return value;
}

function run() -> ()
{
    var value: My_function = my_function;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a function with a different number of parameters does not convert to a function pointer", "[Validation][Function_pointer_type]")
    {
        std::string_view const input = R"(module Test;

using My_function = function<(value: Int32) -> (result: Int32)>;

function my_function(value: Int32, other: Int32) -> (result: Int32)
{
    return value;
}

function run() -> ()
{
    var value: My_function = my_function;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            {
                .range = create_source_range(12, 30, 12, 41),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'function<(value: Int32, other: Int32) -> (result: Int32)>' does not match expected type 'My_function'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that ternary arms that point to types with the same unique name from different modules match", "[Validation][Ternary_condition_expression][Unique_name]")
    {
        std::string_view const input = R"(module Module_c;

import Module_a as module_a;
import Module_b as module_b;

function run(flag: Bool, a: *module_a.My_unique_type, b: *module_b.My_unique_type) -> ()
{
    var value = flag ? a : b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        std::pmr::vector<std::string_view> const dependencies = { g_unique_name_callback_module_a, g_unique_name_callback_module_b };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Validates that @alignment_of parameter is a valid type", "[Validation][Alignment_of]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
}

function run() -> ()
{
    var int32_align = @alignment_of::<Int32>();
    var my_struct_align = @alignment_of::<My_struct>();
    var invalid = @alignment_of::<Foo>();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(12, 35, 12, 38),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Type 'Foo' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @alignment_of has only one type argument", "[Validation][Alignment_of]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var v0 = @alignment_of::<Int32>();
    var v1 = @alignment_of();
    var v2 = @alignment_of::<Int32>(v1);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 14, 6, 29),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@alignment_of requires only 1 type argument.",
                .related_information = {},
            },
            {
                .range = create_source_range(7, 14, 7, 40),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@alignment_of does not have any parameters.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @member_count has only one type argument", "[Validation][Member_count]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
}

function run() -> ()
{
    var v0 = @member_count::<My_struct>();
    var v1 = @member_count();
    var v2 = @member_count::<My_struct, Int32>();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(11, 14, 11, 29),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_count requires only 1 type argument.",
                .related_information = {},
            },
            {
                .range = create_source_range(12, 14, 12, 49),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_count requires only 1 type argument.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @member_count does not have any parameters", "[Validation][Member_count]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
}

function run() -> ()
{
    var v0 = @member_count::<My_struct>();
    var v1 = @member_count::<My_struct>(0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(11, 14, 11, 46),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_count does not have any parameters.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @member_count type argument must be a struct or union", "[Validation][Member_count]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
}

function run() -> ()
{
    var v0 = @member_count::<Int32>();
    var v1 = @member_count::<My_enum>();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 14, 10, 38),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_count type argument must be a struct, union or tagged union type.",
                .related_information = {},
            },
            {
                .range = create_source_range(11, 14, 11, 40),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_count type argument must be a struct, union or tagged union type.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @member_type has only one type argument", "[Validation][Member_type]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
}

function run() -> ()
{
    var v1 = @member_type(0u64);
    var v2 = @member_type::<My_struct, Int32>(0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 14, 10, 32),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_type requires only 1 type argument.",
                .related_information = {},
            },
            {
                .range = create_source_range(11, 14, 11, 52),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_type requires only 1 type argument.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @member_type requires 1 index parameter", "[Validation][Member_type]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
    b: Float32 = 0.0f32;
}

function run() -> ()
{
    var v0 = @member_type::<My_struct>(0u64);
    var v1 = @member_type::<My_struct>();
    var v2 = @member_type::<My_struct>(0u64, 1u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(12, 14, 12, 41),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_type requires 1 index parameter.",
                .related_information = {},
            },
            {
                .range = create_source_range(13, 14, 13, 51),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_type requires 1 index parameter.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @member_type type argument must be a struct or union", "[Validation][Member_type]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
}

function run() -> ()
{
    var v0 = @member_type::<Int32>(0u64);
    var v1 = @member_type::<My_enum>(0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 14, 10, 41),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_type type argument must be a struct, union or tagged union type.",
                .related_information = {},
            },
            {
                .range = create_source_range(11, 14, 11, 43),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_type type argument must be a struct, union or tagged union type.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @type_of does not have type arguments", "[Validation][Type_of]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var v1 = @type_of::<Int32>(0u64);
    var v2 = @type_of::<Int32, Float32>(0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 14, 5, 37),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@type_of does not have any type arguments.",
                .related_information = {},
            },
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 14, 6, 46),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@type_of does not have any type arguments.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @type_of requires exactly one parameter", "[Validation][Type_of]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var v1 = @type_of();
    var v2 = @type_of(0u64, 1u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 14, 5, 24),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@type_of requires 1 parameter.",
                .related_information = {},
            },
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 14, 6, 34),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@type_of requires 1 parameter.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @type_of cannot be used as a runtime expression", "[Validation][Type_of]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var v0 = @type_of(0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 14, 5, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot assign expression 'type_of' to variable 'v0'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @type_of can be used in reinterpret_as", "[Validation][Type_of]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Test;

function foo() -> ()
{
}

function run(pointer: *Void) -> ()
{
    var x = reinterpret_as::<@type_of(foo)>(pointer);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
        };

        test_validate_module(input, {}, expected_diagnostics);
    }


    TEST_CASE("Validates that @member_name has only one type argument", "[Validation][Member_name]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
}

function run() -> ()
{
    var v1 = @member_name(0u64);
    var v2 = @member_name::<My_struct, Int32>(0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 14, 10, 32),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_name requires only 1 type argument.",
                .related_information = {},
            },
            {
                .range = create_source_range(11, 14, 11, 52),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_name requires only 1 type argument.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @member_name requires 1 index parameter", "[Validation][Member_name]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
    b: Float32 = 0.0f32;
}

function run() -> ()
{
    var v0 = @member_name::<My_struct>(0u64);
    var v1 = @member_name::<My_struct>();
    var v2 = @member_name::<My_struct>(0u64, 1u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(12, 14, 12, 41),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_name requires 1 index parameter.",
                .related_information = {},
            },
            {
                .range = create_source_range(13, 14, 13, 51),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_name requires 1 index parameter.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @member_name type argument must be a struct or union", "[Validation][Member_name]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
}

function run() -> ()
{
    var v0 = @member_name::<Int32>(0u64);
    var v1 = @member_name::<My_enum>(0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 14, 10, 41),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_name type argument must be a struct, union or tagged union type.",
                .related_information = {},
            },
            {
                .range = create_source_range(11, 14, 11, 43),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_name type argument must be a struct, union or tagged union type.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @member_offset has only one type argument", "[Validation][Member_offset]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
}

function run() -> ()
{
    var v1 = @member_offset(0u64);
    var v2 = @member_offset::<My_struct, Int32>(0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 14, 10, 34),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_offset requires only 1 type argument.",
                .related_information = {},
            },
            {
                .range = create_source_range(11, 14, 11, 54),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_offset requires only 1 type argument.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @member_offset requires 1 index parameter", "[Validation][Member_offset]")
    {
        std::string_view const input = R"(module Test;

struct My_struct
{
    a: Int32 = 0;
    b: Float32 = 0.0f32;
}

function run() -> ()
{
    var v0 = @member_offset::<My_struct>(0u64);
    var v1 = @member_offset::<My_struct>();
    var v2 = @member_offset::<My_struct>(0u64, 1u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(12, 14, 12, 43),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_offset requires 1 index parameter.",
                .related_information = {},
            },
            {
                .range = create_source_range(13, 14, 13, 53),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_offset requires 1 index parameter.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @member_offset type argument must be a struct or union", "[Validation][Member_offset]")
    {
        std::string_view const input = R"(module Test;

enum My_enum
{
    A,
}

function run() -> ()
{
    var v0 = @member_offset::<Int32>(0u64);
    var v1 = @member_offset::<My_enum>(0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 14, 10, 43),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_offset type argument must be a struct, union or tagged union type.",
                .related_information = {},
            },
            {
                .range = create_source_range(11, 14, 11, 45),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@member_offset type argument must be a struct, union or tagged union type.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @type_name has only one type argument", "[Validation][Type_name]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var v0 = @type_name::<Int32>();
    var v1 = @type_name();
    var v2 = @type_name::<Int32, Float32>();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 14, 6, 26),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@type_name requires only 1 type argument.",
                .related_information = {},
            },
            {
                .range = create_source_range(7, 14, 7, 44),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@type_name requires only 1 type argument.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @type_name does not have any parameters", "[Validation][Type_name]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var v0 = @type_name::<Int32>();
    var v1 = @type_name::<Int32>(0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 14, 6, 39),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@type_name does not have any parameters.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @get_type_kind has only one type argument", "[Validation][Get_type_kind]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var v0 = @get_type_kind::<Int32>();
    var v1 = @get_type_kind();
    var v2 = @get_type_kind::<Int32, Float32>();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 14, 6, 30),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@get_type_kind requires only 1 type argument.",
                .related_information = {},
            },
            {
                .range = create_source_range(7, 14, 7, 48),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@get_type_kind requires only 1 type argument.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that @get_type_kind does not have any parameters", "[Validation][Get_type_kind]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var v0 = @get_type_kind::<Int32>();
    var v1 = @get_type_kind::<Int32>(0u64);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 14, 6, 43),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "@get_type_kind does not have any parameters.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that decimal comparisons work with same type", "[Validation][Decimal]")
    {
        std::string_view const input = R"(module Test;

function run(a: Decimal2, b: Decimal2) -> ()
{
    var eq = a == b;
    var neq = a != b;
    var lt = a < b;
    var gt = a > b;
    var le = a <= b;
    var ge = a >= b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that decimal comparisons with different types are rejected", "[Validation][Decimal]")
    {
        std::string_view const input = R"(module Test;

function run(a: Decimal2, b: Decimal4) -> ()
{
    var eq = a == b;
    var neq = a != b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 14, 5, 20),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Binary expression requires both operands to be of the same type. Left side type 'Decimal2' does not match right hand side type 'Decimal4'.",
                .related_information = {},
            },
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 15, 6, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Binary expression requires both operands to be of the same type. Left side type 'Decimal2' does not match right hand side type 'Decimal4'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a decimal literal does not overflow its 32-bit backing integer", "[Validation][Decimal]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var x: Decimal6 = 707107d6;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 23, 5, 31),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Decimal literal '707107' overflows the 32-bit backing integer of Decimal6 (scaled value 707107000000 is out of range [-2147483648, 2147483647]).",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a decimal literal does not overflow its 64-bit backing integer", "[Validation][Decimal]")
    {
        std::string_view const input = R"(module Test;

function run() -> ()
{
    var x: Decimal7 = 1000000000000d7;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 23, 5, 38),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Decimal literal '1000000000000' overflows the 64-bit backing integer of Decimal7 (scaled value 10000000000000000000 is out of range [-9223372036854775808, 9223372036854775807]).",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda literal with captures", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Comparator(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var offset: Int32 = 10;
    var cmp: Comparator = lambda(a, b) => a - b + offset;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda literal with explicit return type matching body", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

export function main() -> ()
{
    var mapper = lambda(x: Int32) -> Int32 => x * 2;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda call through function parameter", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Comparator(a: Int32, b: Int32) -> (result: Int32);

export function apply(cmp: Comparator, x: Int32, y: Int32) -> (result: Int32)
{
    return cmp(x, y);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda literal with captured non-existent variable", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Comparator(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var cmp: Comparator = lambda(a, b) => a - b + nonexistent;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 51, 7, 62),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'nonexistent' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda literal type mismatch with named lambda type", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Comparator(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var cmp: Comparator = lambda(a: Float32, b: Float32) => a - b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 27, 7, 66),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Lambda parameter 'a' type mismatch: expected 'Int32', but got 'Float32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda literal with no expected type and no explicit types", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

export function main() -> ()
{
    var cmp = lambda(a, b) => a - b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 15, 5, 36),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot infer lambda type — no expected type available.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with explicit return type mismatching body", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

export function main() -> ()
{
    var mapper = lambda(x: Int32) -> Bool => x * 2;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 18, 5, 51),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Type mismatch: expected 'Bool', but got 'Int32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates duplicate lambda declaration names", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Comparator(a: Int32, b: Int32) -> (result: Int32);
lambda Comparator(x: Float32) -> (result: Float32);
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(4, 8, 4, 18),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Duplicate declaration name 'Comparator'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with valid parameter types", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda MultiParam(a: Int32, b: Float32, c: Bool) -> (result: Float32);

export function main() -> ()
{
    var f: MultiParam = lambda(a, b, c) => b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with no parameters", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Counter() -> (result: Int32);

export function main() -> ()
{
    var c: Counter = lambda() => 42;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with single parameter", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Mapper(value: Int32) -> (result: Int32);

export function main() -> ()
{
    var m: Mapper = lambda(x) => x * 2;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with no captures", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var add: Adder = lambda(a, b) => a + b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with block body", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var add: Adder = lambda(a, b) => {
        var result = a + b;
        return result;
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with block body and captures", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var offset: Int32 = 5;
    var add: Adder = lambda(a, b) => {
        var result = a + b + offset;
        return result;
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with void return type", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Printer(value: Int32) -> ();

export function main() -> ()
{
    var print: Printer = lambda(v) => {};
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda assigned to function parameter", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Comparator(a: Int32, b: Int32) -> (result: Bool);

export function sort(cmp: Comparator) -> ()
{
}

export function main() -> ()
{
    sort(lambda(a, b) => a < b);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda as function return type", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Mapper(value: Int32) -> (result: Int32);

export function create_mapper() -> (result: Mapper)
{
    return lambda(x) => x * 2;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda in return statement", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Mapper(value: Int32) -> (result: Int32);

export function get_mapper() -> (result: Mapper)
{
    return lambda(x) => x * 2;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates returning a lambda that captures", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Mapper(value: Int32) -> (result: Int32);

export function make_adder() -> (result: Mapper)
{
    var offset: Int32 = 10;
    return lambda(x) => x + offset;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(8, 12, 8, 35),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Lambda captures 'offset' from the enclosing function and cannot be returned from it.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates returning a lambda that captures several variables", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Mapper(value: Int32) -> (result: Int32);

export function make_adder() -> (result: Mapper)
{
    var offset: Int32 = 10;
    var scale: Int32 = 2;
    return lambda(x) => x * scale + offset;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 12, 9, 43),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Lambda captures 'scale', 'offset' from the enclosing function and cannot be returned from it.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda call through variable", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var add: Adder = lambda(a, b) => a + b;
    var result = add(1, 2);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates multiple lambdas in same function", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32, b: Int32) -> (result: Int32);
lambda Multiplier(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var add: Adder = lambda(a, b) => a + b;
    var mul: Multiplier = lambda(a, b) => a * b;
    var result = add(1, mul(2, 3));
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates nested lambda literals", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Mapper(value: Int32) -> (result: Int32);
lambda Comparator(a: Int32, b: Int32) -> (result: Bool);

export function main() -> ()
{
    var outer: Mapper = lambda(x) => {
        var inner: Comparator = lambda(a, b) => a < b;
        return x;
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with explicit parameter types matching expected type", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Comparator(a: Int32, b: Int32) -> (result: Bool);

export function main() -> ()
{
    var cmp: Comparator = lambda(a: Int32, b: Int32) => a < b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with explicit return type matching body expression", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

export function main() -> ()
{
    var mapper = lambda(x: Int32) -> Int32 => x * 2;
    var result = mapper(5);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with captured variable used in expression", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var multiplier: Int32 = 3;
    var add: Adder = lambda(a, b) => (a + b) * multiplier;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with multiple captured variables", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Transform(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var offset: Int32 = 10;
    var scale: Int32 = 2;
    var t: Transform = lambda(a, b) => (a + offset) * scale - b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with captured non-constant variable", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Counter(start: Int32) -> (result: Int32);

export function main() -> ()
{
    mutable counter: Int32 = 0;
    var c: Counter = lambda(s) => s + counter;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with mismatched explicit parameter type", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var add: Adder = lambda(a: Float32, b: Int32) => a + b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 22, 7, 59),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Lambda parameter 'a' type mismatch: expected 'Int32', but got 'Float32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with mismatched return type in body", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

export function main() -> ()
{
    var mapper = lambda(x: Int32) -> Int32 => x + 1.0f32;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 47, 5, 57),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Binary expression requires both operands to be of the same type. Left side type 'Int32' does not match right hand side type 'Float32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with mismatched parameter count", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var add: Adder = lambda(a) => a + 1;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 22, 7, 40),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Lambda parameter count mismatch: expected 2 parameters, but 1 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with extra parameters compared to expected type", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32) -> (result: Int32);

export function main() -> ()
{
    var add: Adder = lambda(a, b) => a + b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 22, 7, 43),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Lambda parameter count mismatch: expected 1 parameters, but 2 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with correct return type inferred from block body", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

export function main() -> ()
{
    var mapper = lambda(x: Int32) =>{
        return x * 2;
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with no parameters and no return value", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Action() -> ();

export function main() -> ()
{
    var action: Action = lambda() => {};
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with Bool return type", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Predicate(value: Int32) -> (result: Bool);

export function main() -> ()
{
    var pred: Predicate = lambda(v) => v > 0;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with Float64 return type", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Doubler(value: Float64) -> (result: Float64);

export function main() -> ()
{
    var d: Doubler = lambda(v) => v * 2.0f64;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with pointer parameter type", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda PointerSetter(value: *Int32) -> ();

export function main() -> ()
{
    var setter: PointerSetter = lambda(v) => {};
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda call with correct argument count", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var add: Adder = lambda(a, b) => a + b;
    var result = add(1, 2);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda call with wrong argument count", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var add: Adder = lambda(a, b) => a + b;
    var result = add(1);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(8, 18, 8, 24),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Function expects 2 arguments, but 1 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with multiple lambda declarations", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32, b: Int32) -> (result: Int32);
lambda Multiplier(a: Int32, b: Int32) -> (result: Int32);
lambda Divider(a: Int32, b: Int32) -> (result: Int32);

export function main() -> ()
{
    var add: Adder = lambda(a, b) => a + b;
    var mul: Multiplier = lambda(a, b) => a * b;
    var div: Divider = lambda(a, b) => a / b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with different lambda names", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Comparator(a: Int32, b: Int32) -> (result: Bool);
lambda Mapper(value: Int32) -> (result: Int32);
lambda Transformer(value: Int32) -> (result: Int32);

export function main() -> ()
{
    var cmp: Comparator = lambda(a, b) => a < b;
    var map: Mapper = lambda(v) => v * 2;
    var trans: Transformer = lambda(v) => v + 1;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with captured variable in nested scope", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Mapper(value: Int32) -> (result: Int32);

export function main() -> ()
{
    var offset: Int32 = 10;
    var m: Mapper = lambda(v) => {
        var temp = v + offset;
        return temp;
    };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with captured variable from enclosing function", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Action(x: Int32) -> ();

export function create_action() -> (result: Action)
{
    var base: Int32 = 100;
    return lambda(x) => {};
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with Bool parameter types", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda And(a: Bool, b: Bool) -> (result: Bool);

export function main() -> ()
{
    var and_op: And = lambda(a, b) => a && b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with Int64 parameter types", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Sum(a: Int64, b: Int64) -> (result: Int64);

export function main() -> ()
{
    var s: Sum = lambda(a, b) => a + b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that check can be called from a test function", "[Validation][Test]")
    {
        std::string_view const input = R"(module Test;

@test
function test_something() -> ()
{
    check(1i32 == 1i32);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that check can be called from a lambda inside a test function", "[Validation][Test]")
    {
        std::string_view const input = R"(module Test;

lambda Predicate() -> ();

@test
function test_something() -> ()
{
    var predicate: Predicate = lambda () => { check(1i32 == 1i32); };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that check cannot be called from a function that is not a test", "[Validation][Test]")
    {
        std::string_view const input = R"(module Test;

function is_even(value: Int32) -> (even: Bool)
{
    check(value >= 0i32);
    return (value % 2i32) == 0i32;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 5, 5, 25),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "check() can only be called from a function marked with @test.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates lambda with mixed parameter types", "[Validation][Lambda]")
    {
        std::string_view const input = R"(module Test;

lambda Mixed(a: Int32, b: Float64, c: Bool) -> (result: Float64);

export function main() -> ()
{
    var m: Mixed = lambda(a, b, c) => b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates a pipeline with map and filter consumed by a for-each loop", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

function square(value: Int32) -> (result: Int32)
{
    return value * value;
}

export function run(values: Array_slice::<Int32>, weights: Constant_array::<Int32, 3>, threshold: Int32) -> (result: Int32)
{
    pipeline process(input: Int32, weight: Int32)
    {
        map square(input) => squared;
        filter squared > threshold;
        map squared * weight => weighted;
    }

    mutable sum = 0;
    for weighted in process(values, weights)
    {
        if weighted == 0
        {
            continue;
        }

        if weighted > 1000
        {
            break;
        }

        sum += weighted;
    }

    return sum;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a pipeline filter expression is a Bool", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline process(value: Int32)
    {
        filter value + 1;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 16, 7, 25),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline filter expression type 'Int32' does not match expected type 'Bool'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a pipeline map binding does not shadow a parameter", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline process(value: Int32)
    {
        map value + 1 => value;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 9, 7, 32),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline map binding 'value' conflicts with a variable of the same name.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a pipeline parameter does not shadow a local", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline process(values: Int32)
    {
        map values + 1 => next;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 14, 5, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline parameter 'values' conflicts with a variable of the same name.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a pipeline call is consumed by a sink", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline process(value: Int32)
    {
        map value + 1 => next;
    }

    var result = process(values);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 18, 10, 33),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline 'process' is not a value. Consume it with a sink, for example 'for value in process(...) { ... }'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a for-each loop iterates over a pipeline call", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    for value in values
    {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 18, 5, 24),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "For-each loops can only iterate over a pipeline call, for example 'for value in my_pipeline(values)'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a pipeline is declared before it is used", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    for next in process(values)
    {
    }

    pipeline process(value: Int32)
    {
        map value + 1 => next;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 17, 5, 24),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'process' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a pipeline is only visible inside the block that declares it", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, enabled: Bool) -> ()
{
    if enabled
    {
        pipeline process(value: Int32)
        {
            map value + 1 => next;
        }
    }

    for next in process(values)
    {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(13, 17, 13, 24),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'process' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a pipeline stage only reads locals declared before the pipeline", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline process(value: Int32)
    {
        map value + offset => next;
    }

    var offset = 1;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 21, 7, 27),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Variable 'offset' does not exist.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a pipeline with several parameters has a map stage", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline process(value: Int32, weight: Int32)
    {
        filter value > weight;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 14, 5, 21),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline 'process' has several parameters and no map stage, so it has no single output element.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the number of pipeline inputs", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline process(value: Int32, weight: Int32)
    {
        map value * weight => product;
    }

    for product in process(values)
    {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 20, 10, 35),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline 'process' expects 2 input(s) but 1 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that pipeline inputs are arrays", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(value: Int32) -> ()
{
    pipeline process(input: Int32)
    {
        map input + 1 => next;
    }

    for next in process(value)
    {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 25, 10, 30),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline input type 'Int32' is not supported. Expected 'Array_slice::<T>', 'Constant_array::<T, N>', 'Fixed_capacity_array::<T, N>', 'Soa_array_view::<T>' or a range '<begin> to <end>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates module-level pipelines", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

var g_limit: Int32 = 2;

pipeline above(value: Int32)
{
    filter value > g_limit;
}

pipeline broken(value: Int32)
{
    filter value + 1;
}

export pipeline shared(value: Int32)
{
    filter value > 0;
}

export function run(values: Array_slice::<Int32>) -> ()
{
    var a = above(values).count();
}

export function shadow(values: Array_slice::<Int32>, g_limit: Int32) -> ()
{
    var b = above(values).count();
}
)";

        auto const create_error = [](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{ message },
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            create_error(create_source_range(12, 12, 12, 21), "Pipeline filter expression type 'Int32' does not match expected type 'Bool'."),
            create_error(create_source_range(15, 17, 15, 23), "Pipeline 'shared' cannot be exported: declare it without 'export'."),
            create_error(create_source_range(27, 13, 27, 26), "Pipeline 'above' reads 'g_limit', which is hidden here by a variable of the same name."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the key of min_by and max_by", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

struct Target
{
    distance: Float32 = 0.0f32;
}

function distance_of(target: Target) -> (result: Float32)
{
    return target.distance;
}

function wrong(value: Int32) -> (result: Float32)
{
    return 0.0f32;
}

export function run(targets: Array_slice::<Target>) -> ()
{
    pipeline all(target: Target)
    {
    }

    var a = all(targets).min_by(lambda (target) => target.distance);
    var b = all(targets).max_by(distance_of);
    var c = all(targets).min_by(lambda (first, second) => first.distance);
    var d = all(targets).min_by(lambda (target) => target);
    var e = all(targets).max_by(wrong);
    var f = all(targets).min_by();
}
)";

        auto const create_error = [](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{ message },
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            create_error(create_source_range(26, 33, 26, 73), "The lambda of pipeline sink 'min_by' takes 1 parameter, the element, but 2 were provided."),
            create_error(create_source_range(27, 33, 27, 58), "The key of pipeline sink 'min_by' must be a number compared with '<', but it is 'Target'."),
            create_error(create_source_range(28, 33, 28, 38), "Pipeline sink 'max_by' expects a function of type '(Target) -> K', but got 'function<(value: Int32) -> (result: Float32)>'."),
            create_error(create_source_range(29, 13, 29, 34), "Pipeline sink 'min_by' expects 1 argument(s) but 0 were provided."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates mutable pipeline parameters", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

struct Body
{
    mass: Float32 = 0.0f32;
}

export function run(bodies: Array_slice::<mutable Body>, fixed: Array_slice::<Body>, out: Array_slice::<mutable Body>) -> ()
{
    pipeline every(body: mutable Body)
    {
    }

    for body in every(bodies)
    {
        body.mass = 1.0f32;
    }

    for body in every(fixed)
    {
    }

    var a = every.in_place(bodies);
    var b = every(bodies).separate().into(out);

    pipeline reading(body: Body)
    {
    }

    for body in reading(bodies)
    {
        body.mass = 2.0f32;
    }

    pipeline masses(body: Body)
    {
        map body.mass => mass;
    }

    for mass in masses(bodies)
    {
        var total = mass + body.mass;
        var body = 3.0f32;
    }
}
)";

        auto const create_error = [](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{ message },
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            create_error(create_source_range(19, 23, 19, 28), "Pipeline parameter 'body' is mutable, but its input is not."),
            create_error(create_source_range(23, 13, 23, 35), "Pipeline sink 'in_place' cannot be used with mutable parameter 'body'."),
            create_error(create_source_range(24, 13, 24, 47), "Pipeline sink 'separate' cannot be used with mutable parameter 'body'."),
            create_error(create_source_range(32, 9, 32, 27), "Cannot modify non-mutable value."),
            create_error(create_source_range(43, 13, 43, 17), "Duplicate variable name 'body'."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates range inputs", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(count: Uint32, wide: Uint64, scale: Float32, values: Array_slice::<mutable Uint32>) -> ()
{
    pipeline rows(row: Uint32)
    {
        filter row > 1u32;
    }

    var a = rows(0u32 to count).count();
    var b = rows(0u32 to wide).count();
    var c = rows(0.0f32 to scale).count();
    var d = rows(0 to 3).count();
    var e = rows.in_place(0u32 to count);
    var f = rows(0u32 to 4u32).into_fixed();
    var g: Uint32 = 0u32 to count;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(11, 18, 11, 30),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "The bounds of a range must have the same type, but got 'Uint32' and 'Uint64'.",
                .related_information = {},
            },
            iris::compiler::Diagnostic
            {
                .range = create_source_range(12, 18, 12, 33),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "The bounds of a range must be integers, but got 'Float32'.",
                .related_information = {},
            },
            iris::compiler::Diagnostic
            {
                .range = create_source_range(13, 18, 13, 24),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Pipeline input element type 'Int32' does not match type 'Uint32' of parameter 'row'.",
                .related_information = {},
            },
            iris::compiler::Diagnostic
            {
                .range = create_source_range(14, 27, 14, 40),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'in_place' cannot take a range: there is nothing to write back to.",
                .related_information = {},
            },
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 18, 15, 30),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'into_fixed' cannot take a range, whose length is not known at compile time. Use 'into(out)'.",
                .related_information = {},
            },
            iris::compiler::Diagnostic
            {
                .range = create_source_range(16, 21, 16, 34),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "A range can only be a pipeline input, as in 'p(0u32 to count)'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a for-each loop variable does not conflict with a pipeline binding", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline process(input: Int32)
    {
        map input + 1 => next;
    }

    for input in process(values)
    {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 9, 10, 14),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Loop variable 'input' conflicts with a parameter or binding of pipeline 'process'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that pipeline bindings do not conflict with locals declared before the loop", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline process(input: Int32)
    {
        map input + 1 => next;
    }

    var next = 0;
    for value in process(values)
    {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(11, 18, 11, 33),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline 'process' binds 'next', which conflicts with a variable of the same name declared before this loop.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates pipelines declared or consumed inside lambda bodies", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

lambda Action(value: Int32) -> ();
lambda Counter(values: Array_slice::<Int32>) -> (result: Uint64);
lambda Summer(values: Array_slice::<Int32>) -> (result: Int32);

function use(value: Int32) -> ()
{
}

export function run(values: Array_slice::<Int32>) -> ()
{
    var threshold = 2;

    pipeline large(input: Int32)
    {
        filter input > threshold;
    }

    var action: Action = lambda(value) => {
        pipeline process(input: Int32)
        {
            map input + value => next;
        }

        for next in process(values)
        {
            use(next);
        }

        for element in large(values)
        {
            use(element);
        }
    };

    var count_large: Counter = lambda(inputs) => large(inputs).count();

    // The fold lambda is typed by the fold, not by the enclosing lambda's return type.
    var sum_large: Summer = lambda(inputs) => large(inputs).fold(0, lambda (total, value) => total + value);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a lambda parameter does not hide a name that a pipeline reads", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

lambda Counter(threshold: Int32) -> (result: Uint64);

export function run(values: Array_slice::<Int32>) -> ()
{
    var threshold = 2;

    pipeline large(input: Int32)
    {
        filter input > threshold;
    }

    var count_large: Counter = lambda(threshold) => large(values).count();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(14, 53, 14, 66),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline 'large' reads 'threshold', which is hidden here by a variable of the same name.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a returned lambda does not capture through a pipeline it consumes", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

lambda Counter(values: Array_slice::<Int32>) -> (result: Uint64);

export function make_counter() -> (result: Counter)
{
    var threshold = 2;

    pipeline large(input: Int32)
    {
        filter input > threshold;
    }

    return lambda(values) => large(values).count();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(14, 12, 14, 51),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Lambda captures 'threshold' from the enclosing function and cannot be returned from it.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates a separated pipeline", "[Validation][Pipeline][Separate]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, weights: Array_slice::<Int32>, ints: Array_slice::<mutable Int32>, floats: Array_slice::<mutable Float32>, doubles: Array_slice::<mutable Float64>) -> ()
{
    pipeline process(value: Int32)
    {
        map value * 2 => doubled;
        filter doubled > 3;
        map doubled as Float32 => result;
    }
    var with_scratch = process(values).separate(ints).into(floats);

    pipeline same_type(value: Int32)
    {
        filter value > 0;
        map value * 2 => doubled;
        take_while doubled < 100;
    }
    var without_scratch = same_type(values).separate().into(ints);

    pipeline weighted(value: Int32, weight: Int32)
    {
        map value * weight => product;
        filter product > 0;
    }
    var products = weighted(values, weights).separate().into(ints);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that separate is followed by a sink", "[Validation][Pipeline][Separate]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, weights: Array_slice::<Int32>, ints: Array_slice::<mutable Int32>, floats: Array_slice::<mutable Float32>, doubles: Array_slice::<mutable Float64>) -> ()
{
    pipeline process(value: Int32)
    {
        filter value > 0;
    }
    process(values).separate();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 5, 9, 31),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'separate' must be followed by a sink: write 'process(values).separate().into(out)'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that only into supports separate", "[Validation][Pipeline][Separate]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, weights: Array_slice::<Int32>, ints: Array_slice::<mutable Int32>, floats: Array_slice::<mutable Float32>, doubles: Array_slice::<mutable Float64>) -> ()
{
    pipeline process(value: Int32)
    {
        filter value > 0;
    }
    var count = process(values).separate().count();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 17, 9, 51),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Only sink 'into' supports 'separate', but got 'count'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that separate takes at most a scratch buffer", "[Validation][Pipeline][Separate]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, weights: Array_slice::<Int32>, ints: Array_slice::<mutable Int32>, floats: Array_slice::<mutable Float32>, doubles: Array_slice::<mutable Float64>) -> ()
{
    pipeline process(value: Int32)
    {
        filter value > 0;
    }
    var written = process(values).separate(ints, ints).into(ints);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 19, 9, 55),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'separate' takes at most 1 argument, the scratch buffer, but 2 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a separated pipeline has no enumerate stage", "[Validation][Pipeline][Separate]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, weights: Array_slice::<Int32>, ints: Array_slice::<mutable Int32>, floats: Array_slice::<mutable Float32>, doubles: Array_slice::<mutable Float64>) -> ()
{
    pipeline process(value: Int32)
    {
        enumerate => position;
        filter value > 0;
    }
    var written = process(values).separate().into(ints);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(7, 9, 7, 31),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline 'process' cannot be separated because it has an 'enumerate' stage.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a separated pipeline with several inputs starts with a map", "[Validation][Pipeline][Separate]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, weights: Array_slice::<Int32>, ints: Array_slice::<mutable Int32>, floats: Array_slice::<mutable Float32>, doubles: Array_slice::<mutable Float64>) -> ()
{
    pipeline weighted(value: Int32, weight: Int32)
    {
        filter value > weight;
        map value + weight => sum;
    }
    var written = weighted(values, weights).separate().into(ints);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 19, 10, 55),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline 'weighted' cannot be separated: with several inputs, its first stage must be a 'map'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a separated stage only reads the previous element", "[Validation][Pipeline][Separate]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, weights: Array_slice::<Int32>, ints: Array_slice::<mutable Int32>, floats: Array_slice::<mutable Float32>, doubles: Array_slice::<mutable Float64>) -> ()
{
    pipeline process(value: Int32)
    {
        map value * 2 => doubled;
        filter doubled > value;
    }
    var written = process(values).separate().into(ints);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(8, 9, 8, 32),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Stage 2 of pipeline 'process' reads 'value', but a separated stage only sees the element of the stage before it, 'doubled'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a separated pipeline holds at most one scratch element type", "[Validation][Pipeline][Separate]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, weights: Array_slice::<Int32>, ints: Array_slice::<mutable Int32>, floats: Array_slice::<mutable Float32>, doubles: Array_slice::<mutable Float64>) -> ()
{
    pipeline process(value: Int32)
    {
        map value as Float64 => wide;
        map wide as Float32 => narrow;
        map narrow as Int32 => result;
    }
    var written = process(values).separate(doubles).into(ints);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(11, 19, 11, 52),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline 'process' cannot be separated: its stages produce more than one element type other than the output type, and the scratch buffer holds only one.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a separated pipeline gets the scratch buffer it needs", "[Validation][Pipeline][Separate]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, weights: Array_slice::<Int32>, ints: Array_slice::<mutable Int32>, floats: Array_slice::<mutable Float32>, doubles: Array_slice::<mutable Float64>) -> ()
{
    pipeline process(value: Int32)
    {
        map value * 2 => doubled;
        map doubled as Float32 => result;
    }
    var written = process(values).separate().into(floats);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 19, 10, 45),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline 'process' needs a scratch buffer of type 'Array_slice::<mutable Int32>' to be separated: write 'process(values).separate(scratch).into(out)'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a separated pipeline gets no scratch buffer it does not need", "[Validation][Pipeline][Separate]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, weights: Array_slice::<Int32>, ints: Array_slice::<mutable Int32>, floats: Array_slice::<mutable Float32>, doubles: Array_slice::<mutable Float64>) -> ()
{
    pipeline process(value: Int32)
    {
        filter value > 0;
    }
    var written = process(values).separate(ints).into(ints);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 44, 9, 48),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline 'process' does not need a scratch buffer to be separated, since every stage produces 'Int32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the type of the scratch buffer of a separated pipeline", "[Validation][Pipeline][Separate]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, weights: Array_slice::<Int32>, ints: Array_slice::<mutable Int32>, floats: Array_slice::<mutable Float32>, doubles: Array_slice::<mutable Float64>) -> ()
{
    pipeline process(value: Int32)
    {
        map value * 2 => doubled;
        map doubled as Float32 => result;
    }
    var written = process(values).separate(doubles).into(floats);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 44, 10, 51),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "'separate' expects a scratch buffer of type 'Array_slice::<mutable Int32>' but got 'Array_slice::<mutable Float64>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates pipeline value sinks and their result types", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, buffer: Array_slice::<mutable Int32>, read_only: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline is_large(value: Int32)
    {
        map value > 3 => large;
    }

    var count: Uint64 = even(values).count();
    var any_large: Bool = is_large(values).any();
    var all_large: Bool = is_large(values).all();
    var written: Array_slice::<mutable Int32> = even(values).into(buffer);
    if is_large(values).any() && even(values).count() > 1u64
    {
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a pipeline sink name is known", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, buffer: Array_slice::<mutable Int32>, read_only: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline is_large(value: Int32)
    {
        map value > 3 => large;
    }

    var total = even(values).sum();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 17, 15, 35),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Unknown pipeline sink 'sum'. Expected 'count', 'any', 'all', 'first', 'fold', 'into', 'into_fixed' or 'in_place'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates Fixed_capacity_array members, methods and slice conversion", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

function sum(values: Array_slice::<Int32>) -> (result: Int32)
{
    return 0;
}

export function run(input: Constant_array::<Int32, 4>) -> ()
{
    mutable values: Fixed_capacity_array::<Int32, 4> = {};
    values.push(1);
    var last: Int32 = values.pop();
    values[0] = last;
    var first: Int32 = values[0];
    var length: Uint64 = values.length;
    var capacity: Uint64 = values.capacity;
    var total = sum(values);
    values.clear();

    pipeline doubled(value: Int32)
    {
        map value * 2 => twice;
    }

    var result: Fixed_capacity_array::<Int32, 4> = doubled(input).into_fixed();
    var again: Fixed_capacity_array::<Int32, 4> = doubled(result).into_fixed();
    var count = doubled(result).count();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates Fixed_capacity_array methods and members through a pointer", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

function fill(values: *mutable Fixed_capacity_array::<Int32, 4>) -> (result: Uint64)
{
    values->clear();
    values->push(1);
    values->push(2);
    var last: Int32 = values->pop();
    return values->length + values->capacity;
}

function size(values: *Fixed_capacity_array::<Int32, 4>) -> (result: Uint64)
{
    return values->length;
}

export function run() -> ()
{
    mutable values: Fixed_capacity_array::<Int32, 4> = {};
    var filled = fill(&values);
    var length = size(&values);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that push through a pointer needs a mutable pointer", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

function fill(values: *Fixed_capacity_array::<Int32, 4>) -> ()
{
    values->push(1);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 5, 5, 20),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot call 'push' through a pointer that is not mutable. Use a '*mutable Fixed_capacity_array'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the members of a Fixed_capacity_array accessed through a pointer", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

function read(values: *Fixed_capacity_array::<Int32, 4>) -> ()
{
    var data = values->values;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 16, 5, 30),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'values' does not exist in the type 'Fixed_capacity_array::<Int32, 4>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the values of a Fixed_capacity_array are not accessible", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

export function run() -> ()
{
    mutable values: Fixed_capacity_array::<Int32, 4> = {};
    var data = values.values;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 16, 6, 29),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Member 'values' does not exist in the type 'Fixed_capacity_array::<Int32, 4>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the length of a Fixed_capacity_array is read-only", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

export function run() -> ()
{
    mutable values: Fixed_capacity_array::<Int32, 4> = {};
    values.length = 2u64;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 5, 6, 25),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot modify non-mutable value.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that push is called on a mutable Fixed_capacity_array", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

export function run() -> ()
{
    var values: Fixed_capacity_array::<Int32, 4> = {};
    values.push(1);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 5, 6, 19),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot call 'push' on an immutable Fixed_capacity_array.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the type of the value pushed to a Fixed_capacity_array", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

export function run() -> ()
{
    mutable values: Fixed_capacity_array::<Int32, 4> = {};
    values.push(1.0f32);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(6, 17, 6, 23),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is 'Int32' but 'Float32' was provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a Fixed_capacity_array is initialized empty", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

export function run() -> ()
{
    mutable values: Fixed_capacity_array::<Int32, 4> = { length: 2u64 };
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 56, 5, 72),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "A Fixed_capacity_array can only be initialized empty, with '{}'. Use push() to add elements.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the element type when a Fixed_capacity_array converts to a slice", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

function sum(values: Array_slice::<Int64>) -> (result: Int64)
{
    return 0i64;
}

export function run() -> ()
{
    mutable values: Fixed_capacity_array::<Int32, 4> = {};
    var total = sum(values);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(11, 21, 11, 27),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Argument 0 type is 'Array_slice::<Int64>' but 'Fixed_capacity_array::<Int32, 4>' was provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the into_fixed sink needs inputs of static size", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline doubled(value: Int32)
    {
        map value * 2 => twice;
    }

    var result = doubled(values).into_fixed();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 26, 10, 32),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'into_fixed' needs inputs of type 'Constant_array' or 'Fixed_capacity_array', but got 'Array_slice::<Int32>'. Use 'into(out)' for other inputs.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the into_fixed sink needs inputs of the same size", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

export function run(first: Constant_array::<Int32, 4>, second: Constant_array::<Int32, 3>) -> ()
{
    pipeline add(a: Int32, b: Int32)
    {
        map a + b => sum;
    }

    var result = add(first, second).into_fixed();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 29, 10, 35),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'into_fixed' needs inputs of the same size, but got 4 and 3.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the into_fixed sink takes no arguments", "[Validation][Fixed_capacity_array]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Constant_array::<Int32, 4>) -> ()
{
    pipeline doubled(value: Int32)
    {
        map value * 2 => twice;
    }

    var result = doubled(values).into_fixed(values);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(10, 18, 10, 52),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'into_fixed' expects 0 argument(s) but 1 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the fold and first sinks", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline squares(value: Int32)
    {
        map value * value => squared;
    }

    var weight = 3;
    var total: Int32 = even(values).fold(0, lambda (sum, element) => sum + element * weight);
    var product: Int32 = squares(values).fold(1, lambda (accumulator, squared) => accumulator * squared);
    var any_even: Bool = even(values).fold(false, lambda (found, value) => found || value > 2);
    var first_even: Optional::<Int32> = even(values).first();
    var first_square = squares(values).first();
    var has_square: Bool = first_square.has_value;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the fold sink takes an initial value and a lambda", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline squares(value: Int32)
    {
        map value * value => squared;
    }

    var total = even(values).fold(0);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 17, 15, 37),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'fold' expects 2 argument(s) but 1 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the fold sink takes a function", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline squares(value: Int32)
    {
        map value * value => squared;
    }

    var total = even(values).fold(0, values);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 38, 15, 44),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'fold' expects a function of type '(Int32, Int32) -> Int32', but got 'Array_slice::<Int32>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the fold sink with a named function and a lambda value", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

lambda Adder(a: Int32, b: Int32) -> (result: Int32);

function add(total: Int32, value: Int32) -> (result: Int32)
{
    return total + value;
}

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    var offset = 1;
    var add_offset: Adder = lambda (a, b) => a + b + offset;

    var total: Int32 = even(values).fold(0, add);
    var total_with_offset: Int32 = even(values).fold(0, add_offset);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the fold function takes the accumulator and the element and returns the accumulator", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

function is_greater(total: Int32, value: Int32) -> (result: Bool)
{
    return total > value;
}

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    var total = even(values).fold(0, is_greater);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 38, 15, 48),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'fold' expects a function of type '(Int32, Int32) -> Int32', but got 'function<(total: Int32, value: Int32) -> (result: Bool)>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the fold lambda takes an accumulator and an element", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline squares(value: Int32)
    {
        map value * value => squared;
    }

    var total = even(values).fold(0, lambda (sum) => sum);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 38, 15, 57),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "The lambda of pipeline sink 'fold' takes 2 parameters, the accumulator and the element, but 1 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the fold lambda has an expression body", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline squares(value: Int32)
    {
        map value * value => squared;
    }

    var total = even(values).fold(0, lambda (sum, element) => { return sum + element; });
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 38, 15, 88),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "The lambda of pipeline sink 'fold' must have an expression body, for example 'lambda (sum, value) => sum + value'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a fold lambda parameter does not conflict with a variable", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline squares(value: Int32)
    {
        map value * value => squared;
    }

    var total = even(values).fold(0, lambda (values, element) => values + element);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 38, 15, 82),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Parameter 'values' of the 'fold' lambda conflicts with a variable of the same name.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a fold lambda parameter does not conflict with a pipeline binding", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline squares(value: Int32)
    {
        map value * value => squared;
    }

    var total = squares(values).fold(0, lambda (value, element) => value + element);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 41, 15, 83),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Parameter 'value' of the 'fold' lambda conflicts with a binding of pipeline 'squares' of the same name.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the fold lambda produces the type of the initial value", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline squares(value: Int32)
    {
        map value * value => squared;
    }

    var total = even(values).fold(0, lambda (sum, element) => element > 2);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 38, 15, 74),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Type mismatch: expected 'Int32', but got 'Bool'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the first sink takes no arguments", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline squares(value: Int32)
    {
        map value * value => squared;
    }

    var found = even(values).first(1);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 17, 15, 38),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'first' expects 0 argument(s) but 1 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the in_place sink", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, buffer: Array_slice::<mutable Int32>, weights: Array_slice::<mutable Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline is_large(value: Int32)
    {
        map value > 3 => large;
    }

    pipeline weighted(value: Int32, weight: Int32)
    {
        map value * weight => product;
    }

    var kept: Array_slice::<mutable Int32> = even.in_place(buffer);
    var all_kept = even.in_place(weights);
    var length: Uint64 = all_kept.length;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the in_place sink is written on the pipeline itself", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, buffer: Array_slice::<mutable Int32>, weights: Array_slice::<mutable Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline is_large(value: Int32)
    {
        map value > 3 => large;
    }

    pipeline weighted(value: Int32, weight: Int32)
    {
        map value * weight => product;
    }

    var kept = even(buffer).in_place();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(20, 16, 20, 39),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'in_place' takes the inputs itself: write 'even.in_place(values)'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that other sinks need the pipeline inputs", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, buffer: Array_slice::<mutable Int32>, weights: Array_slice::<mutable Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline is_large(value: Int32)
    {
        map value > 3 => large;
    }

    pipeline weighted(value: Int32, weight: Int32)
    {
        map value * weight => product;
    }

    var total = even.count();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(20, 17, 20, 29),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline 'even' needs its inputs before sink 'count': write 'even(values).count(...)'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the in_place sink needs a mutable slice", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, buffer: Array_slice::<mutable Int32>, weights: Array_slice::<mutable Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline is_large(value: Int32)
    {
        map value > 3 => large;
    }

    pipeline weighted(value: Int32, weight: Int32)
    {
        map value * weight => product;
    }

    var kept = even.in_place(values);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(20, 30, 20, 36),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'in_place' overwrites its input, so it expects an 'Array_slice::<mutable T>' but got 'Array_slice::<Int32>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the in_place sink keeps the element type", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, buffer: Array_slice::<mutable Int32>, weights: Array_slice::<mutable Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline is_large(value: Int32)
    {
        map value > 3 => large;
    }

    pipeline weighted(value: Int32, weight: Int32)
    {
        map value * weight => product;
    }

    var kept = is_large.in_place(buffer);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(20, 16, 20, 41),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'in_place' writes the output back into the input, but pipeline 'is_large' turns 'Int32' into 'Bool'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the in_place sink needs a pipeline with one input", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, buffer: Array_slice::<mutable Int32>, weights: Array_slice::<mutable Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline is_large(value: Int32)
    {
        map value > 3 => large;
    }

    pipeline weighted(value: Int32, weight: Int32)
    {
        map value * weight => product;
    }

    var kept = weighted.in_place(buffer, weights);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(20, 16, 20, 50),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'in_place' needs a pipeline with one input, but pipeline 'weighted' has 2.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates a pipeline over a Soa_array_view input", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

struct Particle
{
    x: Float32 = 0.0f32;
    y: Float32 = 0.0f32;
}

export function run(view: Soa_array_view::<Particle>, mutable_view: Soa_array_view::<mutable Particle>, weights: Array_slice::<Float32>) -> ()
{
    pipeline weighted(particle: Particle, weight: Float32)
    {
        filter particle.x > 0.0f32;
        map particle.y * weight => product;
    }

    mutable total = 0.0f32;
    for product in weighted(view, weights)
    {
        total += product;
    }

    var count: Uint64 = weighted(mutable_view, weights).count();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the take_while and enumerate stages", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    pipeline prefix(value: Int32)
    {
        enumerate => position;
        take_while value > 0 && position < 10u64;
        map position * 2u64 => doubled_position;
    }

    var total: Uint64 = prefix(values).fold(0u64, lambda (sum, doubled_position) => sum + doubled_position);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {};

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a take_while expression is a Bool", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    var index = 0u64;

    pipeline prefix(value: Int32)
    {
        take_while value;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 20, 9, 25),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline take_while expression type 'Int32' does not match expected type 'Bool'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that an enumerate binding does not conflict with a variable", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    var index = 0u64;

    pipeline prefix(value: Int32)
    {
        enumerate => index;
    }
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(9, 9, 9, 28),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline enumerate binding 'index' conflicts with a variable of the same name.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the any sink needs a Bool output element", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, buffer: Array_slice::<mutable Int32>, read_only: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline is_large(value: Int32)
    {
        map value > 3 => large;
    }

    var found = even(values).any();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 17, 15, 35),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'any' needs a 'Bool' output element, but pipeline 'even' produces 'Int32'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that the into sink needs a mutable buffer of the output element type", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, buffer: Array_slice::<mutable Int32>, read_only: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline is_large(value: Int32)
    {
        map value > 3 => large;
    }

    var written = even(values).into(read_only);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 37, 15, 46),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'into' expects a buffer of type 'Array_slice::<mutable Int32>' but got 'Array_slice::<Int32>'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the number of pipeline sink arguments", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, buffer: Array_slice::<mutable Int32>, read_only: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline is_large(value: Int32)
    {
        map value > 3 => large;
    }

    var count = even(values).count(buffer);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 17, 15, 43),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline sink 'count' expects 0 argument(s) but 1 were provided.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that a pipeline sink is called", "[Validation][Pipeline]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>, buffer: Array_slice::<mutable Int32>, read_only: Array_slice::<Int32>) -> ()
{
    pipeline even(value: Int32)
    {
        filter value % 2 == 0;
    }

    pipeline is_large(value: Int32)
    {
        map value > 3 => large;
    }

    var count = even(values).count;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics = {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(15, 17, 15, 29),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Pipeline 'even' is not a value. Consume it with a sink, for example 'for value in even(...) { ... }'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    static iris::compiler::Diagnostic create_simd_error(
        iris::Source_range const range,
        std::string_view const message
    )
    {
        return iris::compiler::Diagnostic
        {
            .range = range,
            .source = Diagnostic_source::Compiler,
            .severity = Diagnostic_severity::Error,
            .message = std::pmr::string{ message },
            .related_information = {},
        };
    }

    TEST_CASE("Validates valid Simd code", "[Validation][Simd]")
    {
        std::string_view const input = R"(module Test;

function sum(values: Array_slice::<Float32>, output: Array_slice::<mutable Float32>) -> (result: Float32)
{
    var lanes = @simd_lane_count::<Float32>();
    var explicit_lanes = @simd_lane_count::<Simd::<Int32, 8>>();
    mutable accumulator = simd_splat(0.0f32);
    mutable index = 0u64;
    while index + lanes <= values.length
    {
        accumulator += simd_load(values, index);
        accumulator *= 2.0f32;
        index += lanes;
    }
    var tail = simd_mask_first_n::<Float32>(values.length - index);
    accumulator += simd_load_masked(values, index, tail, simd_splat(0.0f32));
    var scaled = accumulator * 0.5f32 + 1.0f32 * accumulator - -accumulator;
    var positive = scaled > simd_splat(0.0f32);
    var negative = !positive & (scaled != scaled);
    var any = simd_any(positive | negative);
    var all = simd_all(positive ^ negative);
    var chosen = simd_select(positive, scaled, simd_abs(scaled));
    var limited = simd_fma(simd_min(chosen, scaled), simd_max(chosen, scaled), simd_sqrt(chosen));
    simd_store(output, 0u64, limited);
    simd_store_masked(output, 0u64, limited, tail);
    simd_store_aligned(output, 0u64, simd_load_aligned(values, 0u64));
    var first_lane = limited[0];
    var fixed = simd_splat::<Int32, 4>(3);
    var shifted = (fixed << 1) % simd_splat::<Int32, 4>(2) & ~fixed;
    var total = simd_reduce_add(fixed) + simd_reduce_min(fixed) + simd_reduce_max(fixed);
    var zero: Simd::<Float64> = {};
    return simd_reduce_add(limited) + first_lane;
}
)";

        test_validate_module(input, {}, {});
    }

    TEST_CASE("Validates Simd lane types and lane counts", "[Validation][Simd]")
    {
        std::string_view const input = R"(module Test;

function f(a: Simd::<Bool>, b: Simd::<Float32, 3>, c: Simd_mask::<Int32, 128>) -> ()
{
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_simd_error(create_source_range(3, 22, 3, 26), "Simd lanes must be integers or floating point numbers, but got 'Bool'."),
            create_simd_error(create_source_range(3, 32, 3, 50), "Simd lane count must be a power of two between 1 and 64, but got 3."),
            create_simd_error(create_source_range(3, 55, 3, 78), "Simd_mask lane count must be a power of two between 1 and 64, but got 128."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that native and explicit Simd widths are different types", "[Validation][Simd]")
    {
        std::string_view const input = R"(module Test;

function f(a: Simd::<Float32>, b: Simd::<Float32, 4>) -> ()
{
    var c = a + b;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 13, 5, 18),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Binary expression requires both operands to be of the same type. Left side type 'Simd::<Float32>' does not match right hand side type 'Simd::<Float32, 4>'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates Simd binary operations", "[Validation][Simd]")
    {
        std::string_view const input = R"(module Test;

function f(a: Simd::<Float32>, m: Simd_mask::<Float32>) -> ()
{
    var b = m && m;
    var c = a % a;
    var d = a + 1;
    var e = m + m;
    var f = m & true;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_simd_error(create_source_range(5, 13, 5, 19), "Binary operation '&&' cannot be applied to Simd or Simd_mask values. Use '&' or '|' to combine masks lane by lane."),
            create_simd_error(create_source_range(6, 13, 6, 18), "Binary operation '%' can only be applied to Simd values with integer lanes."),
            create_simd_error(create_source_range(7, 13, 7, 18), "Binary operation '+' between 'Simd::<Float32>' and 'Int32' requires the scalar to have the lane type 'Float32'."),
            create_simd_error(create_source_range(8, 13, 8, 18), "Binary operation '+' cannot be applied to Simd_mask values. Masks support '&', '|', '^', '==' and '!='."),
            create_simd_error(create_source_range(9, 13, 9, 21), "Binary operation '&' cannot combine a Simd_mask with a scalar."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates Simd builtin calls", "[Validation][Simd]")
    {
        std::string_view const input = R"(module Test;

function f(values: Array_slice::<Float32>, integers: Simd::<Int32>) -> ()
{
    var a = simd_mask_first_n(4u64);
    var b = simd_sqrt(integers);
    var c = simd_load::<Float32, 3>(values, 0u64);
    var d = simd_reduce_add(values);
    var e = simd_select(integers, integers, integers);
    var f = simd_load(values, 0);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_simd_error(create_source_range(5, 13, 5, 36), "Cannot deduce the lane type of 'simd_mask_first_n'. Write it as a type argument, as in simd_mask_first_n::<Float32>(...)."),
            create_simd_error(create_source_range(6, 13, 6, 32), "'simd_sqrt' requires floating point lanes."),
            create_simd_error(create_source_range(7, 13, 7, 50), "'simd_load': Simd lane count must be a power of two between 1 and 64, but got 3."),
            create_simd_error(create_source_range(8, 13, 8, 36), "'simd_reduce_add' expects a Simd value as argument 1."),
            create_simd_error(create_source_range(9, 25, 9, 33), "Argument 'mask' of 'simd_select' expects type 'Simd_mask::<Int32>' but got 'Simd::<Int32>'."),
            create_simd_error(create_source_range(10, 31, 10, 32), "Argument 'offset' of 'simd_load' expects type 'Uint64' but got 'Int32'."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates Simd unary operations and lane count queries", "[Validation][Simd]")
    {
        std::string_view const input = R"(module Test;

function f(a: Simd::<Float32>, b: Simd::<Uint32>) -> ()
{
    var c = !a;
    var d = ~a;
    var e = -b;
    var g = @simd_lane_count::<Bool>();
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create_simd_error(create_source_range(5, 13, 5, 15), "Unary operation '!' can only be applied to Simd_mask values. Use '~' to flip the bits of integer lanes."),
            create_simd_error(create_source_range(6, 13, 6, 15), "Unary operation '~' can only be applied to Simd values with integer lanes and to Simd_mask values."),
            create_simd_error(create_source_range(7, 13, 7, 15), "Unary operation '-' can only be applied to Simd values with signed integer or floating point lanes."),
            create_simd_error(create_source_range(8, 13, 8, 39), "@simd_lane_count expects a lane type (an integer or floating point type) or a Simd type, but got 'Bool'."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates the memory safety level of a module", "[Validation][Memory_safety]")
    {
        std::string_view const input = R"(@memory_safety("bogus")
module Test;
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(1, 1, 1, 24),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Invalid memory safety level 'bogus'. Expected 'checked', 'warn' or 'unchecked'.",
                .related_information = {},
            }
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Accepts valid memory safety levels and unsafe blocks", "[Validation][Memory_safety]")
    {
        for (std::string_view const level : { "checked", "warn", "unchecked" })
        {
            std::string const input = std::format(R"(@memory_safety("{}")
module Test;

function f() -> (result: Int32)
{{
    var a = 1;
    unsafe
    {{
        var b = a;
        unsafe
        {{
            var c = b;
        }}
    }}
    return a;
}}
)", level);

            test_validate_module(input, {}, {});
        }
    }

    static std::string create_spatial_safety_input(std::string_view const level)
    {
        return std::format(R"(@memory_safety("{}")
module Test;

export function run(pointer: *Int32, characters: *C_char, name: C_string) -> ()
{{
    var a = pointer[0];
    var b = offset_pointer(pointer, 1i64);
    var c = create_array_slice_from_pointer(pointer, 1u64);
    var d = create_string_view_from_pointer(characters, 1u64);
    var e = reinterpret_as::<*Int32>(64u64);
    var f = reinterpret_as::<Uint32>(1.0f32);
    var g: Array_slice::<Int32> = {{ data: pointer, length: 1u64 }};
    var h: Array_slice::<Int32> = {{}};
    var i = create_string_view_from_c_string(characters);
    var l = create_string_view_from_c_string(name);
    unsafe
    {{
        var j = pointer[0];
        var k = offset_pointer(pointer, 1i64);
    }}
}}
)", level);
    }

    static std::pmr::vector<iris::compiler::Diagnostic> create_spatial_safety_diagnostics(Diagnostic_severity const severity)
    {
        auto const create = [&](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = severity,
                .message = std::pmr::string{message},
                .related_information = {},
            };
        };

        return
        {
            create(create_source_range(6, 13, 6, 23), "Indexing a pointer is not bounds-checked. Index an Array_slice or a String_view instead, or do it in an unsafe block."),
            create(create_source_range(7, 13, 7, 42), "'offset_pointer' is not bounds-checked. Use an Array_slice and its view() instead, or do it in an unsafe block."),
            create(create_source_range(8, 13, 8, 59), "'create_array_slice_from_pointer' trusts its length argument. Create slices and views in an unchecked module or an unsafe block, and pass them to checked code."),
            create(create_source_range(9, 13, 9, 62), "'create_string_view_from_pointer' trusts its length argument. Create slices and views in an unchecked module or an unsafe block, and pass them to checked code."),
            create(create_source_range(10, 13, 10, 44), "'reinterpret_as' from a value that is not a pointer creates an address that no bounds check knows about. Do it in an unsafe block."),
            create(create_source_range(12, 35, 12, 66), "Setting the data and length of a slice or view trusts the length. Create it from an array or with view() instead, or do it in an unsafe block."),
            create(create_source_range(14, 13, 14, 57), "'create_string_view_from_c_string' of a *C_char trusts that it is null-terminated. Pass a C_string, or do it in an unsafe block."),
        };
    }

    // One violation of every null safety rule. Lines are numbered from the @memory_safety attribute.
    static std::string create_null_safety_input(std::string_view const level)
    {
        return std::format(R"(@memory_safety("{}")
module Test;

struct Node
{{
    next: *Node = null;
    value: Int32 = 0;
}}

mutable global: *Int32 = null;

function take(pointer: *Int32) -> ()
{{
}}

function make() -> (result: *Int32)
{{
    return null;
}}

export function run(pointer: *Int32) -> ()
{{
    var a: *Int32 = null;
    mutable b = pointer;
    b = null;
    take(null);
    var c: Node = {{ next: null }};
    var d = pointer == null;
    var e = null != pointer;
    var f: *Int32 = {{}};
    var g: Node = zero_initialized {{}};
    var h: Node = uninitialized {{}};
    var i: Constant_array::<*Int32, 2> = {{}};
    var j: Constant_array::<*Int32, 2> = [];
    var k: Constant_array::<*Int32, 2> = [null, null];
    var l = lambda() -> *Int32 => null;
}}
)", level);
    }

    static std::pmr::vector<iris::compiler::Diagnostic> create_null_safety_diagnostics(Diagnostic_severity const severity)
    {
        auto const create = [&](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = severity,
                .message = std::pmr::string{message},
                .related_information = {},
            };
        };

        std::string_view const null_message = "A pointer cannot be null. Use Optional::<*T> for a pointer that may be null, or do it in an unsafe block.";

        return
        {
            create(create_source_range(6, 19, 6, 23), null_message),
            create(create_source_range(10, 26, 10, 30), null_message),
            create(create_source_range(18, 12, 18, 16), null_message),
            create(create_source_range(23, 21, 23, 25), null_message),
            create(create_source_range(25, 9, 25, 13), null_message),
            create(create_source_range(26, 10, 26, 14), null_message),
            create(create_source_range(27, 27, 27, 31), null_message),
            create(create_source_range(28, 13, 28, 28), "A pointer is never null, so this comparison is always false. Use Optional::<*T> for a pointer that may be null."),
            create(create_source_range(29, 13, 29, 28), "A pointer is never null, so this comparison is always true. Use Optional::<*T> for a pointer that may be null."),
            create(create_source_range(30, 21, 30, 23), "'{}' makes a pointer null. Give it a value, use Optional::<*T>, or do it in an unsafe block."),
            create(create_source_range(31, 19, 31, 38), "'zero_initialized' makes a pointer null. Give it a value, use Optional::<*T>, or do it in an unsafe block."),
            create(create_source_range(32, 19, 32, 35), "'uninitialized' leaves a pointer with an unknown address or length. Give it a value, or do it in an unsafe block."),
            create(create_source_range(33, 42, 33, 44), "'{}' makes a pointer null. Give it a value, use Optional::<*T>, or do it in an unsafe block."),
            create(create_source_range(34, 42, 34, 44), "'[]' fills the array with null pointers. Give every element a value, use Optional::<*T> elements, or do it in an unsafe block."),
            create(create_source_range(35, 42, 35, 54), null_message),
            create(create_source_range(36, 35, 36, 39), null_message),
        };
    }

    TEST_CASE("Null safety rules are errors in a checked module", "[Validation][Memory_safety][Null_safety]")
    {
        test_validate_module(create_null_safety_input("checked"), {}, create_null_safety_diagnostics(Diagnostic_severity::Error));
    }

    TEST_CASE("Null safety rules are warnings in a warn module", "[Validation][Memory_safety][Null_safety]")
    {
        test_validate_module(create_null_safety_input("warn"), {}, create_null_safety_diagnostics(Diagnostic_severity::Warning));
    }

    TEST_CASE("Null safety rules are off in an unchecked module", "[Validation][Memory_safety][Null_safety]")
    {
        test_validate_and_compile(create_null_safety_input("unchecked"));
    }

    TEST_CASE("Null safety rules are off in an unsafe block", "[Validation][Memory_safety][Null_safety]")
    {
        std::string_view const input = R"(module Test;

function take(pointer: *Int32) -> ()
{
}

export function run(pointer: *Int32) -> ()
{
    unsafe
    {
        mutable a: *Int32 = null;
        a = null;
        take(null);
        var b = pointer == null;
    }
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Optional pointers, function pointers and counted types may be null", "[Validation][Memory_safety][Null_safety]")
    {
        std::string_view const input = R"(module Test;

struct Holder
{
    pointer: Optional::<*Int32> = null;
    callback: function<() -> ()> = null;
    slice: Array_slice::<Int32> = {};
    text: String_view = {};
}

export function run(optional: Optional::<*Int32>, holder: *mutable Holder) -> (result: Bool)
{
    var a: Holder = zero_initialized {};
    var b: Constant_array::<Optional::<*Int32>, 2> = {};
    var c: Constant_array::<Holder, 2> = [];
    holder->pointer = null;
    holder->callback = null;
    var d = holder->callback == null;
    var e = null == optional;
    return optional != null;
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Defaults that fill an array with null pointers are reported", "[Validation][Memory_safety][Null_safety]")
    {
        std::string_view const input = R"(module Test;

struct Holder
{
    a: Constant_array::<*Int32, 2> = {};
    b: Constant_array::<*Int32, 2> = [];
    c: Constant_array::<Optional::<*Int32>, 2> = [];
}

mutable global: Constant_array::<*Int32, 2> = [];

export function run() -> ()
{
    var a: Holder = { a: [] };
}
)";

        auto const create = [](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            };
        };

        std::string_view const array_message = "'[]' fills the array with null pointers. Give every element a value, use Optional::<*T> elements, or do it in an unsafe block.";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create(create_source_range(5, 38, 5, 40), "'{}' makes a pointer null. Give it a value, use Optional::<*T>, or do it in an unsafe block."),
            create(create_source_range(6, 38, 6, 40), array_message),
            create(create_source_range(10, 47, 10, 49), array_message),
            create(create_source_range(14, 26, 14, 28), array_message),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Optional pointers convert to Optional pointers as their pointers do", "[Validation][Optional][Null_safety]")
    {
        std::string_view const input = R"(module Test;

function take_pointer(value: Optional::<*Int32>) -> ()
{
}

function take_characters(value: Optional::<*C_char>) -> ()
{
}

export function run(pointer: Optional::<*mutable Int32>, text: Optional::<C_string>) -> ()
{
    take_pointer(pointer);
    take_characters(text);
    take_characters("text"c);
    var a: Optional::<*Int32> = pointer;
}
)";

        test_validate_and_compile(input);
    }

    TEST_CASE("Optional pointers do not convert to pointers", "[Validation][Optional][Null_safety]")
    {
        std::string_view const input = R"(module Test;

function take_pointer(value: *Int32) -> ()
{
}

function take_characters(value: *C_char) -> ()
{
}

function take_mutable(value: Optional::<*mutable Int32>) -> ()
{
}

function take_string(value: Optional::<C_string>) -> ()
{
}

export function run(pointer: Optional::<*Int32>, text: Optional::<C_string>, characters: Optional::<*C_char>) -> ()
{
    take_pointer(pointer);
    take_characters(text);
    take_mutable(pointer);
    take_string(characters);
}
)";

        auto const create = [](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create(create_source_range(21, 18, 21, 25), "Argument 0 type is '*Int32' but 'Optional::<*Int32>' was provided."),
            create(create_source_range(22, 21, 22, 25), "Argument 0 type is '*C_char' but 'Optional::<C_string>' was provided."),
            create(create_source_range(23, 18, 23, 25), "Argument 0 type is 'Optional::<*mutable Int32>' but 'Optional::<*Int32>' was provided."),
            create(create_source_range(24, 17, 24, 27), "Argument 0 type is 'Optional::<C_string>' but 'Optional::<*C_char>' was provided."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("A ternary or a list with a null or an Optional pointer is Optional", "[Validation][Optional][Null_safety]")
    {
        std::string_view const input = R"(module Test;

export function run(condition: Bool, pointer: *Int32, writable: *mutable Int32, optional: Optional::<*Int32>, text: Optional::<C_string>) -> ()
{
    var a: Optional::<*Int32> = condition ? pointer : null;
    var b: Optional::<*mutable Int32> = condition ? null : writable;
    var c: Optional::<*Int32> = condition ? optional : writable;
    var d: Optional::<C_string> = condition ? "text"c : null;
    var e: Optional::<C_string> = condition ? text : "text"c;
    var f: Constant_array::<Optional::<*Int32>, 3> = [pointer, null, optional];
    var g: Constant_array::<Optional::<*Int32>, 2> = [pointer, pointer];
    var h: *Int32 = condition ? pointer : null;
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            {
                .range = create_source_range(12, 21, 12, 47),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .code = Diagnostic_code::Type_mismatch,
                .message = "Expression type 'Optional::<*Int32>' does not match expected type '*Int32'.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Instantiating a struct of another module whose pointer defaults to null is reported", "[Validation][Memory_safety][Null_safety]")
    {
        std::string_view const dependency = R"(@memory_safety("unchecked")
module Dependency;

export struct Node
{
    next: *Int32 = null;
}
)";

        std::string_view const input = R"(module Test;

import Dependency as dependency;

export function run(pointer: *Int32) -> ()
{
    var a: dependency.Node = { next: pointer };
    var b: dependency.Node = {};
}
)";

        std::pmr::vector<std::string_view> const dependencies = { dependency };

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            {
                .range = create_source_range(8, 30, 8, 32),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "The pointer 'Node.next' defaults to null. Give it a value, or do it in an unsafe block.",
                .related_information = {},
            },
        };

        test_validate_module(input, dependencies, expected_diagnostics);
    }

    TEST_CASE("Spatial safety rules are errors in a checked module", "[Validation][Memory_safety][Spatial_safety]")
    {
        test_validate_module(create_spatial_safety_input("checked"), {}, create_spatial_safety_diagnostics(Diagnostic_severity::Error));
    }

    TEST_CASE("Spatial safety rules are warnings in a warn module", "[Validation][Memory_safety][Spatial_safety]")
    {
        test_validate_module(create_spatial_safety_input("warn"), {}, create_spatial_safety_diagnostics(Diagnostic_severity::Warning));
    }

    TEST_CASE("Spatial safety rules are off in an unchecked module", "[Validation][Memory_safety][Spatial_safety]")
    {
        test_validate_module(create_spatial_safety_input("unchecked"), {}, {});
    }

    TEST_CASE("reinterpret_as is unchecked only when it creates an address or changes a slice", "[Validation][Memory_safety][Spatial_safety]")
    {
        std::string_view const input = R"(module Test;

struct Holder
{
    pointer: Optional::<*Int32> = null;
}

export function run(pointer: *Int32, bytes: Array_slice::<Uint8>, address: Uint64, symbol: *Void) -> ()
{
    var a = reinterpret_as::<*Uint32>(pointer);
    var b = reinterpret_as::<*mutable Void>(pointer);
    var c = reinterpret_as::<Uint64>(pointer);
    var d = reinterpret_as::<function<() -> (value: Int32)>>(symbol);
    var e = reinterpret_as::<Uint32>(1.0f32);
    var f = reinterpret_as::<*Int32>(address);
    var g = reinterpret_as::<Array_slice::<Uint32>>(bytes);
    var h = reinterpret_as::<Holder>(pointer);
}
)";

        auto const create = [](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create(create_source_range(15, 13, 15, 46), "'reinterpret_as' from a value that is not a pointer creates an address that no bounds check knows about. Do it in an unsafe block."),
            create(create_source_range(16, 13, 16, 59), "'reinterpret_as' to or from a slice, a view or a type that contains a pointer can change a length or an address. Do it in an unsafe block."),
            create(create_source_range(17, 13, 17, 46), "'reinterpret_as' to or from a slice, a view or a type that contains a pointer can change a length or an address. Do it in an unsafe block."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Spatial safety rules allow indexing slices, arrays and string views", "[Validation][Memory_safety][Spatial_safety]")
    {
        std::string_view const input = R"(module Test;

export function run(slice: Array_slice::<Int32>, text: String_view) -> ()
{
    var array: Constant_array::<Int32, 2> = [1, 2];
    var a = slice[0];
    var b = array[1];
    var c = text[0u64];
    var d = slice.view(0u64, 1u64);
    var e: *Int32 = slice.data;
    var f: *Int32 = &array[0];
}
)";

        test_validate_module(input, {}, {});
    }

    TEST_CASE("The data and length of a slice or string view cannot be assigned", "[Validation][Memory_safety][Spatial_safety]")
    {
        std::string_view const input = R"(@memory_safety("unchecked") module Test;

export function run(pointer: *Int32) -> ()
{
    mutable slice: Array_slice::<Int32> = {};
    slice.length = 4u64;
    slice.data = pointer;
    mutable text: String_view = "abc";
    text.length = 4u64;
}
)";

        // Slice and view members are never mutable, so this holds at every memory safety level.
        auto const create = [](iris::Source_range const range) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Cannot modify non-mutable value.",
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create(create_source_range(6, 5, 6, 24)),
            create(create_source_range(7, 5, 7, 25)),
            create(create_source_range(9, 5, 9, 23)),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Gets the effective memory safety level", "[Validation][Memory_safety]")
    {
        iris::Module core_module = {};
        core_module.name = "Test";

        Declaration_database declaration_database = create_declaration_database();
        Scope scope = {};

        CHECK(get_effective_memory_safety_level(core_module, scope, declaration_database) == Memory_safety_level::Checked);

        declaration_database.default_memory_safety_levels[std::pmr::string{"Test"}] = Memory_safety_level::Warn;
        CHECK(get_effective_memory_safety_level(core_module, scope, declaration_database) == Memory_safety_level::Warn);

        core_module.memory_safety = std::pmr::string{"checked"};
        CHECK(get_effective_memory_safety_level(core_module, scope, declaration_database) == Memory_safety_level::Checked);

        core_module.memory_safety = std::pmr::string{"unchecked"};
        CHECK(get_effective_memory_safety_level(core_module, scope, declaration_database) == Memory_safety_level::Unchecked);

        core_module.memory_safety = std::pmr::string{"checked"};
        scope.is_unsafe = true;
        CHECK(get_effective_memory_safety_level(core_module, scope, declaration_database) == Memory_safety_level::Unchecked);
    }

    TEST_CASE("Reports memory safety violations according to the effective level", "[Validation][Memory_safety]")
    {
        iris::Module core_module = {};
        core_module.name = "Test";

        Declaration_database const declaration_database = create_declaration_database();
        Scope scope = {};
        iris::Source_range const range = create_source_range(3, 5, 3, 10);

        {
            core_module.memory_safety = std::pmr::string{"checked"};
            std::optional<Diagnostic> const diagnostic = create_memory_safety_diagnostic(core_module, scope, declaration_database, range, "Violation.");
            REQUIRE(diagnostic.has_value());
            CHECK(diagnostic->severity == Diagnostic_severity::Error);
            CHECK(diagnostic->range == range);
            CHECK(diagnostic->message == "Violation.");
        }

        {
            core_module.memory_safety = std::pmr::string{"warn"};
            std::optional<Diagnostic> const diagnostic = create_memory_safety_diagnostic(core_module, scope, declaration_database, range, "Violation.");
            REQUIRE(diagnostic.has_value());
            CHECK(diagnostic->severity == Diagnostic_severity::Warning);
        }

        {
            core_module.memory_safety = std::pmr::string{"unchecked"};
            CHECK(!create_memory_safety_diagnostic(core_module, scope, declaration_database, range, "Violation.").has_value());
        }

        {
            core_module.memory_safety = std::pmr::string{"checked"};
            scope.is_unsafe = true;
            CHECK(!create_memory_safety_diagnostic(core_module, scope, declaration_database, range, "Violation.").has_value());
        }
    }

    TEST_CASE("Unsafe blocks apply to nested blocks and lambdas", "[Validation][Memory_safety]")
    {
        std::string_view const input = R"(module Test;

lambda Action() -> ();

function f() -> ()
{
    var outside = 1;
    unsafe
    {
        var inside = 2;
        {
            var nested = 3;
        }
        var action: Action = lambda() => {
            var in_lambda = 4;
        };
    }
    var after = 5;
}
)";

        std::optional<iris::Module> core_module = iris::parser::parse_and_convert_to_module(input, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        Declaration_database declaration_database = create_declaration_database();
        add_declarations(declaration_database, core_module.value());

        iris::Function_definition const& definition = core_module->definitions.function_definitions[0];
        iris::Function_declaration const& declaration = core_module->export_declarations.function_declarations.empty()
            ? core_module->internal_declarations.function_declarations[0]
            : core_module->export_declarations.function_declarations[0];

        std::pmr::unordered_map<std::pmr::string, Memory_safety_level> levels;

        Scope scope = {};
        visit_statements_using_scope_including_lambda_bodies(
            core_module->name,
            &declaration,
            scope,
            definition.statements,
            declaration_database,
            [&](iris::Statement const& statement, Scope const& statement_scope) -> void
            {
                if (statement.expressions.empty())
                    return;

                iris::Expression const& expression = statement.expressions[0];
                std::optional<std::string_view> name;
                if (std::holds_alternative<iris::Variable_declaration_expression>(expression.data))
                    name = std::get<iris::Variable_declaration_expression>(expression.data).name;
                else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
                    name = std::get<iris::Variable_declaration_with_type_expression>(expression.data).name;

                if (name.has_value())
                    levels[std::pmr::string{name.value()}] = get_effective_memory_safety_level(core_module.value(), statement_scope, declaration_database);
            }
        );

        CHECK(levels.at("outside") == Memory_safety_level::Checked);
        CHECK(levels.at("inside") == Memory_safety_level::Unchecked);
        CHECK(levels.at("nested") == Memory_safety_level::Unchecked);
        CHECK(levels.at("action") == Memory_safety_level::Unchecked);
        CHECK(levels.at("in_lambda") == Memory_safety_level::Unchecked);
        CHECK(levels.at("after") == Memory_safety_level::Checked);
    }

    TEST_CASE("Validates reinterpret_slice type arguments, element types and mutability", "[Validation][Reinterpret_slice]")
    {
        std::string_view const input = R"(module Test;

struct Holder
{
    pointer: Optional::<*Int32> = null;
}

struct With_slice
{
    values: Array_slice::<Uint8> = {};
}

enum Color
{
    red = 0,
    green = 1,
}

export function run(values: Array_slice::<Int32>, holders: Array_slice::<Holder>, text: String_view, number: Int32) -> ()
{
    var a = reinterpret_slice::<Uint8, Uint16>(values);
    var b = reinterpret_slice::<Uint8>(number);
    var c = reinterpret_slice::<Uint8>(holders);
    var d = reinterpret_slice::<With_slice>(values);
    var e = reinterpret_slice::<Bool>(values);
    var f = reinterpret_slice::<Color>(values);
    var g = reinterpret_slice::<mutable Uint8>(values);
    var h = reinterpret_slice::<mutable Uint8>(text);
    var array: Constant_array::<Int32, 2> = [1, 2];
    var i = reinterpret_slice::<mutable Uint8>(array);
    var j = reinterpret_slice::<Uint8>();
}
)";

        auto const create = [](iris::Source_range const range, std::string_view const message) -> iris::compiler::Diagnostic
        {
            return iris::compiler::Diagnostic
            {
                .range = range,
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = std::pmr::string{message},
                .related_information = {},
            };
        };

        std::pmr::vector<iris::compiler::Diagnostic> const expected_diagnostics =
        {
            create(create_source_range(21, 13, 21, 55), "Function expects 1 type arguments, but 2 were provided."),
            create(create_source_range(22, 13, 22, 47), "'reinterpret_slice' expects an Array_slice, String_view, Constant_array or Fixed_capacity_array, but got 'Int32'."),
            create(create_source_range(23, 13, 23, 48), "'reinterpret_slice' needs plain-data element types: 'Holder' contains a pointer, a slice or a view."),
            create(create_source_range(24, 13, 24, 52), "'reinterpret_slice' needs plain-data element types: 'With_slice' contains a pointer, a slice or a view."),
            create(create_source_range(25, 13, 25, 46), "'reinterpret_slice' cannot produce 'Bool' elements: not every bit pattern is a valid value of that type."),
            create(create_source_range(26, 13, 26, 47), "'reinterpret_slice' cannot produce 'Color' elements: not every bit pattern is a valid value of that type."),
            create(create_source_range(27, 13, 27, 55), "Cannot reinterpret a non-mutable source as a mutable slice. Use 'reinterpret_slice::<U>'."),
            create(create_source_range(28, 13, 28, 53), "Cannot reinterpret a non-mutable source as a mutable slice. Use 'reinterpret_slice::<U>'."),
            create(create_source_range(30, 13, 30, 54), "Cannot reinterpret a non-mutable source as a mutable slice. Use 'reinterpret_slice::<U>'."),
            create(create_source_range(31, 13, 31, 41), "Function expects 1 arguments, but 0 were provided."),
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("Validates that reinterpret_slice has one type argument", "[Validation][Reinterpret_slice]")
    {
        std::string_view const input = R"(module Test;

export function run(values: Array_slice::<Int32>) -> ()
{
    var bytes = reinterpret_slice(values);
}
)";

        std::pmr::vector<iris::compiler::Diagnostic> expected_diagnostics =
        {
            iris::compiler::Diagnostic
            {
                .range = create_source_range(5, 17, 5, 42),
                .source = Diagnostic_source::Compiler,
                .severity = Diagnostic_severity::Error,
                .message = "Expression does not evaluate to a callable expression.",
                .related_information = {},
            },
        };

        test_validate_module(input, {}, expected_diagnostics);
    }

    TEST_CASE("reinterpret_slice of plain data is allowed in a checked module", "[Validation][Reinterpret_slice][Memory_safety][Spatial_safety]")
    {
        std::string_view const input = R"(module Test;

struct Vector3
{
    x: Float32 = 0.0f32;
    y: Float32 = 0.0f32;
    z: Float32 = 0.0f32;
}

export function run(positions: Array_slice::<Float32>, heights: Array_slice::<Decimal7>, text: String_view, flags: Array_slice::<Bool>, words: Array_slice::<mutable Uint32>, vectors: Array_slice::<Vector3>, lanes: Array_slice::<Simd::<Float32, 4>>) -> ()
{
    var position_bytes = reinterpret_slice::<Uint8>(positions);
    var raw = reinterpret_slice::<Int64>(heights);
    var ratios: Constant_array::<Float32, 2> = [1.0f32, 2.0f32];
    var ratio_bytes = reinterpret_slice::<Uint8>(ratios);
    var text_bytes = reinterpret_slice::<Uint8>(text);
    var flag_bytes = reinterpret_slice::<Uint8>(flags);
    var word_bytes = reinterpret_slice::<mutable Uint8>(words);
    var floats = reinterpret_slice::<Float32>(vectors);
    var lane_values = reinterpret_slice::<Float32>(lanes);
    mutable storage: Constant_array::<Uint32, 2> = [1u32, 2u32];
    var storage_bytes = reinterpret_slice::<mutable Uint8>(storage);
    var typed: Array_slice::<mutable Uint8> = word_bytes;
    var read_only: Array_slice::<Uint8> = position_bytes;
}
)";

        test_validate_module(input, {}, {});
    }
}
