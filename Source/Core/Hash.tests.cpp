#include <xxhash.h>

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

import std;
import iris.common.filesystem_common;
import iris.core;
import iris.core.hash;
import iris.core.types;
import iris.parser.parser;
import iris.parser.convertor;

namespace
{
    // Minimal scope guard: runs the given action when the enclosing scope exits.
    template<typename Action_t>
    struct Scope_exit
    {
        Action_t action;
        ~Scope_exit() { action(); }
    };

    // Helper: Create a Lambda_type with given input and output types
    static iris::Lambda_type create_lambda_type(
        std::pmr::vector<iris::Type_reference> input_types,
        std::pmr::vector<iris::Type_reference> output_types
    )
    {
        return iris::Lambda_type{
            .input_parameter_types = std::move(input_types),
            .output_parameter_types = std::move(output_types),
        };
    }

    // Helper: Create a Lambda_declaration with given parameters
    static iris::Lambda_declaration create_lambda_declaration(
        std::string_view name,
        std::pmr::vector<iris::Type_reference> input_types,
        std::pmr::vector<iris::Type_reference> output_types,
        std::pmr::vector<std::pmr::string> input_names = {},
        std::pmr::vector<std::pmr::string> output_names = {}
    )
    {
        if (input_names.empty())
        {
            for (std::size_t i = 0; i < input_types.size(); ++i)
                input_names.push_back(std::pmr::string{ "param" + std::to_string(i) });
        }
        if (output_names.empty())
        {
            for (std::size_t i = 0; i < output_types.size(); ++i)
                output_names.push_back(std::pmr::string{ "result" + std::to_string(i) });
        }

        return iris::Lambda_declaration{
            .name = std::pmr::string{ name },
            .unique_name = std::nullopt,
            .input_parameter_types = std::move(input_types),
            .output_parameter_types = std::move(output_types),
            .input_parameter_names = std::move(input_names),
            .output_parameter_names = std::move(output_names),
        };
    }

    // Helper: Create a fundamental type reference
    static iris::Type_reference create_fundamental_type(iris::Fundamental_type type)
    {
        return iris::Type_reference{
            .data = type,
        };
    }

    // Helper: Create a custom type reference
    static iris::Type_reference create_custom_type(
        std::string_view module_name,
        std::string_view type_name
    )
    {
        return iris::Type_reference{
            .data = iris::Custom_type_reference{
                .module_reference = iris::Module_reference{
                    .name = std::pmr::string{ module_name },
                },
                .name = std::pmr::string{ type_name },
            },
        };
    }

    // Helper: Create an xxhash state
    static XXH64_state_t* create_hash_state()
    {
        XXH64_state_t* const state = XXH64_createState();
        REQUIRE(state != nullptr);
        CHECK(XXH64_reset(state, 0) == XXH_OK);
        return state;
    }
}

TEST_CASE("Hashes Lambda_type with single input and output type", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    auto const input_type = iris::create_integer_type_type_reference(32, true);
    auto const output_type = create_fundamental_type(iris::Fundamental_type::Bool);

    auto const lambda_type = create_lambda_type(
        std::pmr::vector<iris::Type_reference>{ std::move(input_type) },
        std::pmr::vector<iris::Type_reference>{ std::move(output_type) }
    );

    XXH64_hash_t const hash = iris::hash_lambda_type(state, lambda_type);
    CHECK(hash != 0);
}

TEST_CASE("Hashes Lambda_type with multiple input and output types", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    std::pmr::vector<iris::Type_reference> input_types{
        iris::create_integer_type_type_reference(32, true),
        create_fundamental_type(iris::Fundamental_type::Float64),
        create_fundamental_type(iris::Fundamental_type::Bool),
    };

    std::pmr::vector<iris::Type_reference> output_types{
        iris::create_integer_type_type_reference(32, true),
        create_fundamental_type(iris::Fundamental_type::Float64),
    };

    auto const lambda_type = create_lambda_type(std::move(input_types), std::move(output_types));

    XXH64_hash_t const hash = iris::hash_lambda_type(state, lambda_type);
    CHECK(hash != 0);
}

TEST_CASE("Hashes Lambda_type with no parameters", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    auto const lambda_type = create_lambda_type({}, {});

    XXH64_hash_t const hash = iris::hash_lambda_type(state, lambda_type);
    CHECK(hash != 0);
}

TEST_CASE("Hashes Lambda_type with custom type references", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    std::pmr::vector<iris::Type_reference> input_types{
        create_custom_type("my.module", "MyType"),
        iris::create_integer_type_type_reference(32, true),
    };

    std::pmr::vector<iris::Type_reference> output_types{
        create_custom_type("other.module", "OtherType"),
    };

    auto const lambda_type = create_lambda_type(std::move(input_types), std::move(output_types));

    XXH64_hash_t const hash = iris::hash_lambda_type(state, lambda_type);
    CHECK(hash != 0);
}

TEST_CASE("Different Lambda_type produce different hashes", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    auto const lambda_type_a = create_lambda_type(
        std::pmr::vector<iris::Type_reference>{ iris::create_integer_type_type_reference(32, true) },
        std::pmr::vector<iris::Type_reference>{ create_fundamental_type(iris::Fundamental_type::Bool) }
    );

    auto const lambda_type_b = create_lambda_type(
        std::pmr::vector<iris::Type_reference>{ create_fundamental_type(iris::Fundamental_type::Float64) },
        std::pmr::vector<iris::Type_reference>{ create_fundamental_type(iris::Fundamental_type::Bool) }
    );

    XXH64_hash_t const hash_a = iris::hash_lambda_type(state, lambda_type_a);
    XXH64_hash_t const hash_b = iris::hash_lambda_type(state, lambda_type_b);

    CHECK(hash_a != hash_b);
}

TEST_CASE("Same Lambda_type produces same hash (deterministic)", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    auto const input_type = iris::create_integer_type_type_reference(32, true);
    auto const output_type = create_fundamental_type(iris::Fundamental_type::Bool);

    auto const lambda_type = create_lambda_type(
        std::pmr::vector<iris::Type_reference>{ std::move(input_type) },
        std::pmr::vector<iris::Type_reference>{ std::move(output_type) }
    );

    XXH64_hash_t const hash1 = iris::hash_lambda_type(state, lambda_type);

    // Reset state and hash again
    CHECK(XXH64_reset(state, 0) == XXH_OK);

    auto const input_type2 = iris::create_integer_type_type_reference(32, true);
    auto const output_type2 = create_fundamental_type(iris::Fundamental_type::Bool);

    auto const lambda_type2 = create_lambda_type(
        std::pmr::vector<iris::Type_reference>{ std::move(input_type2) },
        std::pmr::vector<iris::Type_reference>{ std::move(output_type2) }
    );

    XXH64_hash_t const hash2 = iris::hash_lambda_type(state, lambda_type2);

    CHECK(hash1 == hash2);
}

TEST_CASE("Hashes Lambda_declaration with name and types", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    std::pmr::vector<iris::Type_reference> input_types{
        iris::create_integer_type_type_reference(32, true),
        iris::create_integer_type_type_reference(32, true),
    };

    std::pmr::vector<iris::Type_reference> output_types{
        iris::create_integer_type_type_reference(32, true),
    };

    std::pmr::vector<std::pmr::string> input_names{
        std::pmr::string{ "a" },
        std::pmr::string{ "b" },
    };

    std::pmr::vector<std::pmr::string> output_names{
        std::pmr::string{ "result" },
    };

    auto const lambda_decl = create_lambda_declaration(
        "Comparator",
        std::move(input_types),
        std::move(output_types),
        std::move(input_names),
        std::move(output_names)
    );

    XXH64_hash_t const hash = iris::hash_lambda_declaration(state, lambda_decl);
    CHECK(hash != 0);
}

TEST_CASE("Hashes Lambda_declaration with no parameters", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    auto const lambda_decl = create_lambda_declaration("Action", {}, {});

    XXH64_hash_t const hash = iris::hash_lambda_declaration(state, lambda_decl);
    CHECK(hash != 0);
}

TEST_CASE("Hashes Lambda_declaration with custom type references", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    std::pmr::vector<iris::Type_reference> input_types{
        create_custom_type("my.module", "MyType"),
    };

    std::pmr::vector<iris::Type_reference> output_types{
        create_custom_type("other.module", "OtherType"),
        create_custom_type("other.module", "AnotherType"),
    };

    auto const lambda_decl = create_lambda_declaration(
        "Transformer",
        std::move(input_types),
        std::move(output_types)
    );

    XXH64_hash_t const hash = iris::hash_lambda_declaration(state, lambda_decl);
    CHECK(hash != 0);
}

TEST_CASE("Different Lambda_declarations produce different hashes", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    auto const lambda_decl_a = create_lambda_declaration("Comparator",
        std::pmr::vector<iris::Type_reference>{ iris::create_integer_type_type_reference(32, true) },
        std::pmr::vector<iris::Type_reference>{ iris::create_integer_type_type_reference(32, true) }
    );

    auto const lambda_decl_b = create_lambda_declaration("Mapper",
        std::pmr::vector<iris::Type_reference>{ iris::create_integer_type_type_reference(32, true) },
        std::pmr::vector<iris::Type_reference>{ iris::create_integer_type_type_reference(32, true) }
    );

    XXH64_hash_t const hash_a = iris::hash_lambda_declaration(state, lambda_decl_a);
    XXH64_hash_t const hash_b = iris::hash_lambda_declaration(state, lambda_decl_b);

    CHECK(hash_a != hash_b);
}

TEST_CASE("Same Lambda_declaration produces same hash (deterministic)", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    auto const lambda_decl = create_lambda_declaration(
        "Comparator",
        std::pmr::vector<iris::Type_reference>{ iris::create_integer_type_type_reference(32, true) },
        std::pmr::vector<iris::Type_reference>{ iris::create_integer_type_type_reference(32, true) }
    );

    XXH64_hash_t const hash1 = iris::hash_lambda_declaration(state, lambda_decl);

    // Reset state and hash again
    CHECK(XXH64_reset(state, 0) == XXH_OK);

    auto const lambda_decl2 = create_lambda_declaration(
        "Comparator",
        std::pmr::vector<iris::Type_reference>{ iris::create_integer_type_type_reference(32, true) },
        std::pmr::vector<iris::Type_reference>{ iris::create_integer_type_type_reference(32, true) }
    );

    XXH64_hash_t const hash2 = iris::hash_lambda_declaration(state, lambda_decl2);

    CHECK(hash1 == hash2);
}

TEST_CASE("Lambda_declaration with unique_name produces different hash", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    auto const input_type = iris::create_integer_type_type_reference(32, true);
    auto const output_type = iris::create_integer_type_type_reference(32, true);

    auto const lambda_decl_a = iris::Lambda_declaration{
        .name = std::pmr::string{ "Comparator" },
        .unique_name = std::nullopt,
        .input_parameter_types = std::pmr::vector<iris::Type_reference>{ std::move(input_type) },
        .output_parameter_types = std::pmr::vector<iris::Type_reference>{ std::move(output_type) },
    };

    auto const input_type2 = iris::create_integer_type_type_reference(32, true);
    auto const output_type2 = iris::create_integer_type_type_reference(32, true);

    auto const lambda_decl_b = iris::Lambda_declaration{
        .name = std::pmr::string{ "Comparator" },
        .unique_name = std::pmr::string{ "Comparator_001" },
        .input_parameter_types = std::pmr::vector<iris::Type_reference>{ std::move(input_type2) },
        .output_parameter_types = std::pmr::vector<iris::Type_reference>{ std::move(output_type2) },
    };

    XXH64_hash_t const hash_a = iris::hash_lambda_declaration(state, lambda_decl_a);
    XXH64_hash_t const hash_b = iris::hash_lambda_declaration(state, lambda_decl_b);

    CHECK(hash_a != hash_b);
}

TEST_CASE("Hashes Lambda_declaration with multiple output parameters", "[Core][Hash]")
{
    XXH64_state_t* const state = create_hash_state();
    Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

    std::pmr::vector<iris::Type_reference> input_types{
        create_fundamental_type(iris::Fundamental_type::Float64),
    };

    std::pmr::vector<iris::Type_reference> output_types{
        create_fundamental_type(iris::Fundamental_type::Float64),
        create_fundamental_type(iris::Fundamental_type::Float64),
        create_fundamental_type(iris::Fundamental_type::Float64),
    };

    std::pmr::vector<std::pmr::string> output_names{
        std::pmr::string{ "new_x" },
        std::pmr::string{ "new_y" },
        std::pmr::string{ "new_z" },
    };

    auto const lambda_decl = create_lambda_declaration(
        "Transform3D",
        std::move(input_types),
        std::move(output_types),
        {},
        std::move(output_names)
    );

    XXH64_hash_t const hash = iris::hash_lambda_declaration(state, lambda_decl);
    CHECK(hash != 0);
}

namespace
{
    // The hash of one type reference on its own: a lambda type that takes it and returns nothing.
    static XXH64_hash_t hash_of_type(iris::Type_reference type_reference)
    {
        XXH64_state_t* const state = create_hash_state();
        Scope_exit const scope_exit_guard{[&]() { XXH64_freeState(state); }};

        auto const lambda_type = create_lambda_type(
            std::pmr::vector<iris::Type_reference>{ std::move(type_reference) },
            {}
        );

        return iris::hash_lambda_type(state, lambda_type);
    }

    static iris::Type_reference pointer_to(iris::Type_reference element_type)
    {
        return iris::create_pointer_type_type_reference(
            std::pmr::vector<iris::Type_reference>{ std::move(element_type) },
            false
        );
    }

    static iris::Type_reference slice_of(iris::Type_reference element_type)
    {
        return iris::create_array_slice_type_reference(
            std::pmr::vector<iris::Type_reference>{ std::move(element_type) },
            false
        );
    }
}

TEST_CASE("Types of different kinds do not hash alike", "[Core][Hash]")
{
    // A function constructor is instantiated once per hash of its type arguments, so two types
    // that hash alike share one instantiation: create_array::<Uint8> allocated and indexed as if
    // its element were a *C_char.
    CHECK(hash_of_type(pointer_to(create_fundamental_type(iris::Fundamental_type::C_char)))
        != hash_of_type(iris::create_integer_type_type_reference(8, false)));

    CHECK(hash_of_type(pointer_to(iris::create_integer_type_type_reference(32, false)))
        != hash_of_type(slice_of(iris::create_integer_type_type_reference(32, false))));

    CHECK(hash_of_type(iris::create_decimal_type_reference(6))
        != hash_of_type(create_fundamental_type(iris::Fundamental_type::Any_type)));

    CHECK(hash_of_type(pointer_to(create_fundamental_type(iris::Fundamental_type::Bool)))
        != hash_of_type(create_fundamental_type(iris::Fundamental_type::Bool)));

    // A C_string has the bits of a *C_char, but it is a different type.
    CHECK(hash_of_type(iris::create_c_string_type_reference())
        != hash_of_type(pointer_to(create_fundamental_type(iris::Fundamental_type::C_char))));

    CHECK(hash_of_type(iris::create_c_string_type_reference())
        != hash_of_type(create_fundamental_type(iris::Fundamental_type::String_view)));
}

TEST_CASE("The same type still hashes the same after the kind tag", "[Core][Hash]")
{
    CHECK(hash_of_type(pointer_to(create_fundamental_type(iris::Fundamental_type::C_char)))
        == hash_of_type(pointer_to(create_fundamental_type(iris::Fundamental_type::C_char))));

    CHECK(hash_of_type(iris::create_integer_type_type_reference(8, false))
        != hash_of_type(iris::create_integer_type_type_reference(8, true)));
}

namespace
{
    static iris::Type_reference instance_of(std::string_view const name, iris::Type_reference argument)
    {
        iris::Statement statement;
        statement.expressions.push_back(iris::Expression{ .data = iris::Type_expression{ .type = std::move(argument) } });

        iris::Type_instance type_instance;
        type_instance.type_constructor = std::get<iris::Custom_type_reference>(create_custom_type("my_module", name).data);
        type_instance.arguments.push_back(std::move(statement));
        return iris::Type_reference{ .data = std::move(type_instance) };
    }
}

TEST_CASE("Hashes type instances by constructor and arguments", "[Core][Hash]")
{
    iris::Type_reference const int32 = iris::create_integer_type_type_reference(32, true);
    iris::Type_reference const uint32 = iris::create_integer_type_type_reference(32, false);

    CHECK(hash_of_type(instance_of("Node", int32)) == hash_of_type(instance_of("Node", int32)));
    CHECK(hash_of_type(instance_of("Node", int32)) != hash_of_type(instance_of("Node", uint32)));
    CHECK(hash_of_type(instance_of("Node", int32)) != hash_of_type(instance_of("List", int32)));
    CHECK(hash_of_type(instance_of("Node", instance_of("Node", int32))) != hash_of_type(instance_of("Node", int32)));
}

TEST_CASE("Hashes every other kind of type reference", "[Core][Hash]")
{
    iris::Type_reference const int32 = iris::create_integer_type_type_reference(32, true);
    iris::Type_reference const uint32 = iris::create_integer_type_type_reference(32, false);

    auto const view_of = [](iris::Type_reference element_type, bool const is_mutable) -> iris::Type_reference
    {
        return iris::Type_reference{ .data = iris::Soa_array_view_type{ .value_type = { std::move(element_type) }, .is_mutable = is_mutable } };
    };
    CHECK(hash_of_type(view_of(int32, false)) == hash_of_type(view_of(int32, false)));
    CHECK(hash_of_type(view_of(int32, false)) != hash_of_type(view_of(int32, true)));
    CHECK(hash_of_type(view_of(int32, false)) != hash_of_type(view_of(uint32, false)));

    auto const parameter = [](std::string_view const name) -> iris::Type_reference
    {
        return iris::Type_reference{ .data = iris::Parameter_type{ .name = std::pmr::string{ name } } };
    };
    CHECK(hash_of_type(parameter("T")) == hash_of_type(parameter("T")));
    CHECK(hash_of_type(parameter("T")) != hash_of_type(parameter("U")));

    auto const lambda = [](std::pmr::vector<iris::Type_reference> inputs, std::pmr::vector<iris::Type_reference> outputs) -> iris::Type_reference
    {
        return iris::Type_reference{ .data = create_lambda_type(std::move(inputs), std::move(outputs)) };
    };
    CHECK(hash_of_type(lambda({ int32 }, {})) == hash_of_type(lambda({ int32 }, {})));
    CHECK(hash_of_type(lambda({ int32 }, {})) != hash_of_type(lambda({}, { int32 })));

    CHECK(hash_of_type(iris::Type_reference{ .data = iris::Null_pointer_type{} }) != hash_of_type(int32));
}
