#include <iosfwd>

import iris.common;
import iris.common.filesystem;
import iris.core;
import iris.core.declarations;
import iris.core.expressions;
import iris.core.formatter;
import iris.core.types;
import iris.c_header_converter;
import iris.c_header_exporter;
import iris.c_macro_parser;
import iris.json_serializer.operators;
import iris.parser.convertor;

using iris::json::operators::operator<<;

#include <catch2/catch_test_macros.hpp>

import std;

namespace iris::c
{
    constexpr char const* g_vulkan_headers_location = VULKAN_HEADERS_LOCATION;

    std::filesystem::path find_c_header_path(
        std::string_view const filename,
        std::span<std::filesystem::path const> const header_search_directories
    )
    {
        {
            std::filesystem::path const file_path = filename;
            if (file_path.is_absolute())
                return file_path;
        }

        for (std::filesystem::path const& search_path : header_search_directories)
        {
            for (const std::filesystem::directory_entry& entry : std::filesystem::recursive_directory_iterator{ search_path })
            {
                if (entry.path().filename() == filename)
                {
                    return entry.path();
                }
            }
        }

        REQUIRE(false);
        return "";
    }

    iris::Alias_type_declaration const& find_alias_type_declaration(iris::Module const& header_module, std::string_view const name)
    {
        std::span<iris::Alias_type_declaration const> const declarations = header_module.export_declarations.alias_type_declarations;
        auto const location = std::find_if(declarations.begin(), declarations.end(), [name](iris::Alias_type_declaration const& value) -> bool { return value.name == name; });
        REQUIRE(location != declarations.end());
        return *location;
    }

    iris::Enum_declaration const& find_enum_declaration(iris::Module const& header_module, std::string_view const name)
    {
        std::span<iris::Enum_declaration const> const declarations = header_module.export_declarations.enum_declarations;
        auto const location = std::find_if(declarations.begin(), declarations.end(), [name](iris::Enum_declaration const& value) -> bool { return value.name == name; });
        REQUIRE(location != declarations.end());
        return *location;
    }

    iris::Function_declaration const& find_function_declaration(iris::Module const& header_module, std::string_view const name)
    {
        std::span<iris::Function_declaration const> const function_declarations = header_module.export_declarations.function_declarations;
        auto const location = std::find_if(function_declarations.begin(), function_declarations.end(), [name](iris::Function_declaration const& function_declaration) -> bool { return function_declaration.name == name; });
        REQUIRE(location != function_declarations.end());
        return *location;
    }

    iris::Global_variable_declaration const& find_global_variable_declaration(iris::Module const& header_module, std::string_view const name)
    {
        std::span<iris::Global_variable_declaration const> const global_variable_declarations = header_module.export_declarations.global_variable_declarations;
        auto const location = std::find_if(global_variable_declarations.begin(), global_variable_declarations.end(), [name](iris::Global_variable_declaration const& global_variable_declaration) -> bool { return global_variable_declaration.name == name; });
        REQUIRE(location != global_variable_declarations.end());
        return *location;
    }

    iris::Struct_declaration const& find_struct_declaration(iris::Module const& header_module, std::string_view const name)
    {
        std::span<iris::Struct_declaration const> const struct_declarations = header_module.export_declarations.struct_declarations;
        auto const location = std::find_if(struct_declarations.begin(), struct_declarations.end(), [name](iris::Struct_declaration const& struct_declaration) -> bool { return struct_declaration.name == name; });
        REQUIRE(location != struct_declarations.end());
        return *location;
    }

    iris::Union_declaration const& find_union_declaration(iris::Module const& header_module, std::string_view const name)
    {
        std::span<iris::Union_declaration const> const union_declarations = header_module.export_declarations.union_declarations;
        auto const location = std::find_if(union_declarations.begin(), union_declarations.end(), [name](iris::Union_declaration const& union_declaration) -> bool { return union_declaration.name == name; });
        REQUIRE(location != union_declarations.end());
        return *location;
    }

    void check_enum_constant_value(iris::Enum_declaration const& actual, std::size_t const value_index, std::string_view const value_expected_data)
    {
        auto const& expression_data = actual.values[value_index].value.value().expressions[0].data;

        REQUIRE(std::holds_alternative<iris::Constant_expression>(expression_data));
        Constant_expression const& expression = std::get<iris::Constant_expression>(expression_data);

        iris::Integer_type const int32_type
        {
            .number_of_bits = 32,
            .is_signed = true
        };

        CHECK(expression == iris::Constant_expression{ .type = {.data = int32_type}, .data = std::pmr::string{value_expected_data} });
    }

    static iris::Statement create_cast_constant_statement(
        std::string_view const data,
        iris::Type_reference source_type,
        iris::Type_reference destination_type
    )
    {
        return
        {
            .expressions = {
                iris::Expression
                {
                    .data = iris::Cast_expression
                    {
                        .source = { .expression_index = 1 },
                        .destination_type = destination_type,
                        .cast_type = Cast_type::Numeric
                    }
                },
                iris::Expression
                {
                    .data = iris::Constant_expression
                    {
                        .type = source_type,
                        .data = std::pmr::string{data}
                    }
                }
            }
        };
    }

    iris::Module const& import_vulkan_header_module(
        bool const use_prefixes = false
    )
    {
        static std::optional<iris::Module> header_module_optional = std::nullopt;
        static std::optional<iris::Module> header_module_use_prefixes_optional = std::nullopt;
        if (!use_prefixes && header_module_optional.has_value())
            return header_module_optional.value();
        if (use_prefixes && header_module_use_prefixes_optional.has_value())
            return header_module_use_prefixes_optional.value();

        std::filesystem::path const vulkan_headers_path = g_vulkan_headers_location;
        std::filesystem::path const vulkan_header_path = vulkan_headers_path / "vulkan" / "vulkan.h";

        std::pmr::vector<std::filesystem::path> const default_header_search_directories = iris::common::get_default_header_search_directories();
        
        std::pmr::vector<std::filesystem::path> include_directories;
        include_directories.reserve(1 + default_header_search_directories.size());
        include_directories.insert(include_directories.end(), default_header_search_directories.begin(), default_header_search_directories.end());
        include_directories.push_back(vulkan_headers_path);

        std::array<std::pmr::string, 3> const prefixes_array = { "vk", "Vk", "VK_" };
        iris::c::Options const options = {
            .include_directories = include_directories,
            .public_prefixes = use_prefixes ? std::span<std::pmr::string const>{prefixes_array} : std::span<std::pmr::string const>{},
            .remove_prefixes = use_prefixes ? std::span<std::pmr::string const>{prefixes_array} : std::span<std::pmr::string const>{},
            .allow_errors = false,
        };

        if (!use_prefixes)
            header_module_optional = iris::c::import_header("vulkan", vulkan_header_path, options);
        else
            header_module_use_prefixes_optional = iris::c::import_header("vulkan", vulkan_header_path, options);

        std::optional<iris::Module> const& actual_header_module_optional = use_prefixes ? header_module_use_prefixes_optional : header_module_optional;
        REQUIRE(actual_header_module_optional.has_value());
        iris::Module const& header_module = actual_header_module_optional.value();

        CHECK(header_module.source_file_path == vulkan_header_path);
    
        return header_module;
    }
    

    TEST_CASE("Import stdio.h C header creates 'puts' function declaration")
    {
        std::pmr::vector<std::filesystem::path> const header_search_directories = 
            iris::common::get_default_header_search_directories();

        std::filesystem::path const stdio_header_path = find_c_header_path("stdio.h", header_search_directories);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.stdio", stdio_header_path, {.include_directories = header_search_directories});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == stdio_header_path);

        iris::Function_declaration const& actual = iris::c::find_function_declaration(header_module, "puts");

        CHECK(actual.name == "puts");

        REQUIRE(actual.unique_name.has_value());
        CHECK(actual.unique_name.value() == "puts");

        {
            iris::Type_reference const c_char_type_reference{ .data = iris::Fundamental_type::C_char };
            iris::Type_reference const c_char_const_pointer_type_reference{ .data = iris::Pointer_type{.element_type = {c_char_type_reference}, .is_mutable = false } };
            CHECK(actual.type.input_parameter_types == std::pmr::vector<iris::Type_reference>{iris::create_optional_type_reference({c_char_const_pointer_type_reference})});
        }

        {
            iris::Type_reference const expected_return_type{ .data = iris::Fundamental_type::C_int };

            REQUIRE(actual.type.output_parameter_types.size() == 1);
            CHECK(actual.type.output_parameter_types[0] == expected_return_type);
        }

        REQUIRE(actual.input_parameter_names.size() == 1);
        CHECK(!actual.input_parameter_names[0].empty());
        REQUIRE(actual.output_parameter_names.size() == 1);
        CHECK(!actual.output_parameter_names[0].empty());
        CHECK(actual.linkage == Linkage::External);
        CHECK(actual.lifetime_checking == Lifetime_checking::Trusted);
    }

    TEST_CASE("Import stdio.h C header imports stream macros as parsed global variable macros")
    {
        std::pmr::vector<std::filesystem::path> const header_search_directories =
            iris::common::get_default_header_search_directories();

        std::filesystem::path const stdio_header_path = find_c_header_path("stdio.h", header_search_directories);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.stdio", stdio_header_path, {.include_directories = header_search_directories});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        auto const check_stream_macro = [&](std::string_view const macro_name)
        {
            iris::Global_variable_declaration const& declaration = iris::c::find_global_variable_declaration(header_module, macro_name);
            CHECK(declaration.global_type == iris::Global_variable_type::Macro);
            CHECK(!declaration.initial_value.expressions.empty());
            CHECK(declaration.initial_value != iris::create_statement({ iris::create_null_pointer_expression() }));
            CHECK(!std::holds_alternative<iris::Null_pointer_expression>(declaration.initial_value.expressions[0].data));
        };

        check_stream_macro("stdin");
        check_stream_macro("stdout");
        check_stream_macro("stderr");
    }

    TEST_CASE("Import time.h C header creates 'time_t' typedef")
    {
        std::pmr::vector<std::filesystem::path> const header_search_directories = 
            iris::common::get_default_header_search_directories();

        std::filesystem::path const time_header_path = find_c_header_path("time.h", header_search_directories);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.time", time_header_path, {.include_directories = header_search_directories});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == time_header_path);

        iris::Alias_type_declaration const& actual = iris::c::find_alias_type_declaration(header_module, "time_t");

        CHECK(actual.name == "time_t");

        REQUIRE(actual.unique_name.has_value());
        CHECK(actual.unique_name.value() == "time_t");

        CHECK(!actual.type.empty());
    }

    TEST_CASE("Import vulkan.h C header creates 'VkPhysicalDeviceType' enum")
    {
        iris::Module const& header_module = import_vulkan_header_module();

        iris::Enum_declaration const& actual = iris::c::find_enum_declaration(header_module, "VkPhysicalDeviceType");

        CHECK(actual.name == "VkPhysicalDeviceType");
        REQUIRE(actual.unique_name.has_value());
        CHECK(actual.unique_name.value() == "VkPhysicalDeviceType");

        REQUIRE(actual.values.size() >= 5);

        CHECK(actual.values[0].name == "Other");
        check_enum_constant_value(actual, 0, "0");

        CHECK(actual.values[1].name == "Integrated_gpu");
        check_enum_constant_value(actual, 1, "1");

        CHECK(actual.values[2].name == "Discrete_gpu");
        check_enum_constant_value(actual, 2, "2");

        CHECK(actual.values[3].name == "Virtual_gpu");
        check_enum_constant_value(actual, 3, "3");

        CHECK(actual.values[4].name == "Cpu");
        check_enum_constant_value(actual, 4, "4");
    }

    TEST_CASE("Import vulkan.h C header creates 'VkResult' enum")
    {
        iris::Module const& header_module = import_vulkan_header_module();

        iris::Enum_declaration const& actual = iris::c::find_enum_declaration(header_module, "VkResult");

        CHECK(actual.name == "VkResult");
        REQUIRE(actual.unique_name.has_value());
        CHECK(actual.unique_name.value() == "VkResult");

        REQUIRE(actual.values.size() >= 19);

        CHECK(actual.values[0].name == "Success");
        check_enum_constant_value(actual, 0, "0");

        CHECK(actual.values[6].name == "Error_out_of_host_memory");
        check_enum_constant_value(actual, 6, "-1");
    }

    TEST_CASE("Import vulkan.h C header creates 'VkCommandPoolCreateInfo' struct")
    {
        iris::Module const& header_module = import_vulkan_header_module();

        iris::Struct_declaration const& actual = iris::c::find_struct_declaration(header_module, "VkCommandPoolCreateInfo");

        CHECK(actual.name == "VkCommandPoolCreateInfo");

        REQUIRE(actual.unique_name.has_value());
        CHECK(actual.unique_name.value() == "VkCommandPoolCreateInfo");

        CHECK(actual.is_packed == false);
        CHECK(actual.is_literal == false);

        REQUIRE(actual.member_types.size() == 4);
        REQUIRE(actual.member_names.size() == 4);
        REQUIRE(actual.member_bit_fields.size() == 4);

        {
            CHECK(actual.member_names[0] == "sType");
            CHECK(actual.member_types[0] == iris::create_custom_type_reference("vulkan", "VkStructureType"));
            CHECK(actual.member_bit_fields[0].has_value() == false);
        }

        {
            CHECK(actual.member_names[1] == "pNext");
            CHECK(actual.member_types[1] == iris::create_optional_type_reference({iris::create_pointer_type_type_reference({}, false)}));
            CHECK(actual.member_bit_fields[1].has_value() == false);
        }

        {
            CHECK(actual.member_names[2] == "flags");
            CHECK(actual.member_types[2] == iris::create_custom_type_reference("vulkan", "VkCommandPoolCreateFlags"));
            CHECK(actual.member_bit_fields[2].has_value() == false);
        }

        {
            CHECK(actual.member_names[3] == "queueFamilyIndex");
            CHECK(actual.member_types[3] == iris::create_integer_type_type_reference(32, false));
            CHECK(actual.member_bit_fields[3].has_value() == false);
        }
    }

    TEST_CASE("Import vulkan.h C header creates 'VkExtent2D' struct")
    {
        iris::Module const& header_module = import_vulkan_header_module();

        iris::Struct_declaration const& actual = iris::c::find_struct_declaration(header_module, "VkExtent2D");

        CHECK(actual.name == "VkExtent2D");

        REQUIRE(actual.unique_name.has_value());
        CHECK(actual.unique_name.value() == "VkExtent2D");

        REQUIRE(actual.member_types.size() == 2);
        REQUIRE(actual.member_names.size() == 2);
        REQUIRE(actual.member_bit_fields.size() == 2);
        REQUIRE(actual.member_default_values.size() == 2);

        iris::Type_reference const uint32_type
        {
            .data = iris::Integer_type
            {
                .number_of_bits = 32,
                .is_signed = false
            }
        };

        iris::Statement const expected_default_value =
        {
            .expressions = {
                iris::Expression
                {
                    .data = iris::Constant_expression
                    {
                        .type = uint32_type,
                        .data = "0"
                    }
                }
            }
        };

        {
            CHECK(actual.member_names[0] == "width");
            CHECK(actual.member_types[0] == uint32_type);
            CHECK(actual.member_bit_fields[0].has_value() == false);
            CHECK(actual.member_default_values[0] == expected_default_value);
        }

        {
            CHECK(actual.member_names[1] == "height");
            CHECK(actual.member_types[1] == uint32_type);
            CHECK(actual.member_bit_fields[0].has_value() == false);
            CHECK(actual.member_default_values[1] == expected_default_value);
        }
    }

    TEST_CASE("Import vulkan.h C header creates 'VkRect2D' struct")
    {
        iris::Module const& header_module = import_vulkan_header_module();

        iris::Struct_declaration const& actual = iris::c::find_struct_declaration(header_module, "VkRect2D");

        CHECK(actual.name == "VkRect2D");

        REQUIRE(actual.unique_name.has_value());
        CHECK(actual.unique_name.value() == "VkRect2D");

        REQUIRE(actual.member_types.size() == 2);
        REQUIRE(actual.member_names.size() == 2);
        REQUIRE(actual.member_bit_fields.size() == 2);
        REQUIRE(actual.member_default_values.size() == 2);

        {
            CHECK(actual.member_names[0] == "offset");

            iris::Custom_type_reference const expected_type =
            {
                .module_reference = {
                    .name = "vulkan"
                },
                .name = "VkOffset2D"
            };

            CHECK(actual.member_types[0] == iris::Type_reference{ .data = expected_type });
            CHECK(actual.member_bit_fields[0].has_value() == false);

            iris::Statement const expected_default_value =
            {
                .expressions = {
                    iris::Expression
                    {
                        .data = iris::Instantiate_expression
                        {
                            .type = Instantiate_expression_type::Default,
                            .members = {}
                        }
                    }
                }
            };

            CHECK(actual.member_default_values[0] == expected_default_value);
        }

        {
            CHECK(actual.member_names[1] == "extent");

            iris::Custom_type_reference const expected_type =
            {
                .module_reference = {
                    .name = "vulkan"
                },
                .name = "VkExtent2D"
            };

            CHECK(actual.member_types[1] == iris::Type_reference{ .data = expected_type });
            CHECK(actual.member_bit_fields[1].has_value() == false);

            iris::Statement const expected_default_value =
            {
                .expressions = {
                    iris::Expression
                    {
                        .data = iris::Instantiate_expression
                        {
                            .type = Instantiate_expression_type::Default,
                            .members = {}
                        }
                    }
                }
            };

            CHECK(actual.member_default_values[1] == expected_default_value);
        }
    }

    TEST_CASE("Import vulkan.h C header creates 'VkClearAttachment' struct")
    {
        iris::Module const& header_module = import_vulkan_header_module();

        iris::Struct_declaration const& actual = iris::c::find_struct_declaration(header_module, "VkClearAttachment");

        CHECK(actual.name == "VkClearAttachment");

        REQUIRE(actual.unique_name.has_value());
        CHECK(actual.unique_name.value() == "VkClearAttachment");

        REQUIRE(actual.member_types.size() == 3);
        REQUIRE(actual.member_names.size() == 3);
        REQUIRE(actual.member_bit_fields.size() == 3);
        REQUIRE(actual.member_default_values.size() == 3);

        iris::Type_reference const uint32_type
        {
            .data = iris::Integer_type
            {
                .number_of_bits = 32,
                .is_signed = false
            }
        };

        {
            CHECK(actual.member_names[0] == "aspectMask");

            iris::Custom_type_reference const expected_type =
            {
                .module_reference = {
                    .name = "vulkan"
                },
                .name = "VkImageAspectFlags"
            };

            CHECK(actual.member_types[0] == iris::Type_reference{ .data = expected_type });
            CHECK(actual.member_bit_fields[0].has_value() == false);

            iris::Statement const expected_default_value =
            {
                .expressions = {
                    iris::Expression
                    {
                        .data = iris::Cast_expression
                        {
                            .source = { .expression_index = 1 },
                            .destination_type = actual.member_types[0],
                            .cast_type = Cast_type::Numeric
                        }
                    },
                    iris::Expression
                    {
                        .data = iris::Constant_expression
                        {
                            .type = uint32_type,
                            .data = "0"
                        }
                    }
                }
            };

            CHECK(actual.member_default_values[0] == create_cast_constant_statement("0", uint32_type, actual.member_types[0]));
        }

        {
            CHECK(actual.member_names[1] == "colorAttachment");
            CHECK(actual.member_types[1] == uint32_type);
            CHECK(actual.member_bit_fields[1].has_value() == false);

            iris::Statement const expected_default_value =
            {
                .expressions = {
                    iris::Expression
                    {
                        .data = iris::Constant_expression
                        {
                            .type = uint32_type,
                            .data = "0"
                        }
                    }
                }
            };

            CHECK(actual.member_default_values[1] == expected_default_value);
        }

        {
            CHECK(actual.member_names[2] == "clearValue");

            iris::Custom_type_reference const expected_type =
            {
                .module_reference = {
                    .name = "vulkan"
                },
                .name = "VkClearValue"
            };

            CHECK(actual.member_types[2] == iris::Type_reference{ .data = expected_type });
            CHECK(actual.member_bit_fields[2].has_value() == false);

            Type_reference const float32_type = iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float32);

            iris::Expression const color_array_value = iris::Expression
            {
                .data = iris::Constant_array_expression
                {
                    .array_data =
                    {
                        iris::create_statement({iris::create_constant_expression(float32_type, "0.0")}),
                        iris::create_statement({iris::create_constant_expression(float32_type, "0.0")}),
                        iris::create_statement({iris::create_constant_expression(float32_type, "0.0")}),
                        iris::create_statement({iris::create_constant_expression(float32_type, "0.0")}),
                    }
                }
            };

            iris::Statement const expected_default_value =
            {
                .expressions = {
                    iris::Expression
                    {
                        .data = iris::Instantiate_expression
                        {
                            .type = Instantiate_expression_type::Default,
                            .members = {
                                Instantiate_member_value_pair
                                {
                                    .member_name = "color",
                                    .value = {.expression_index = 1}
                                }
                            }
                        }
                    },
                    {
                        .data = iris::Instantiate_expression
                        {
                            .type = Instantiate_expression_type::Default,
                            .members = {
                                Instantiate_member_value_pair
                                {
                                    .member_name = "float32",
                                    .value = {.expression_index = 2}
                                }
                            }
                        }
                    },
                    {
                        .data = iris::Constant_array_expression
                        {
                            .array_data =
                            {
                                iris::create_statement({iris::create_constant_expression(float32_type, "0.0")}),
                                iris::create_statement({iris::create_constant_expression(float32_type, "0.0")}),
                                iris::create_statement({iris::create_constant_expression(float32_type, "0.0")}),
                                iris::create_statement({iris::create_constant_expression(float32_type, "0.0")}),
                            }
                        }
                    }
                }
            };

            CHECK(actual.member_default_values[2] == expected_default_value);
        }
    }

    TEST_CASE("Import vulkan.h C header creates 'VkBufferCreateInfo' struct")
    {
        iris::Module const& header_module = import_vulkan_header_module();

        iris::Struct_declaration const& actual = iris::c::find_struct_declaration(header_module, "VkBufferCreateInfo");

        CHECK(actual.name == "VkBufferCreateInfo");

        REQUIRE(actual.unique_name.has_value());
        CHECK(actual.unique_name.value() == "VkBufferCreateInfo");

        REQUIRE(actual.member_types.size() == 8);
        REQUIRE(actual.member_names.size() == 8);
        REQUIRE(actual.member_bit_fields.size() == 8);
        REQUIRE(actual.member_default_values.size() == 8);

        iris::Type_reference const uint32_type
        {
            .data = iris::Integer_type
            {
                .number_of_bits = 32,
                .is_signed = false
            }
        };

        iris::Type_reference const uint64_type
        {
            .data = iris::Integer_type
            {
                .number_of_bits = 64,
                .is_signed = false
            }
        };

        CHECK(actual.member_names[0] == "sType");
        CHECK(actual.member_types[0] == create_custom_type_reference("vulkan", "VkStructureType"));
        CHECK(actual.member_bit_fields[0].has_value() == false);
        CHECK(actual.member_default_values[0] == iris::create_statement(iris::create_enum_value_expressions("VkStructureType", "Application_info")));

        CHECK(actual.member_names[1] == "pNext");
        CHECK(actual.member_types[1] == iris::create_optional_type_reference({iris::create_pointer_type_type_reference({}, false)}));
        CHECK(actual.member_bit_fields[1].has_value() == false);
        CHECK(actual.member_default_values[1] == iris::create_statement({ iris::create_null_pointer_expression() }));

        CHECK(actual.member_names[2] == "flags");
        CHECK(actual.member_types[2] == create_custom_type_reference("vulkan", "VkBufferCreateFlags"));
        CHECK(actual.member_bit_fields[2].has_value() == false);
        CHECK(actual.member_default_values[2] == create_cast_constant_statement("0", uint32_type, actual.member_types[2]));

        CHECK(actual.member_names[3] == "size");
        CHECK(actual.member_types[3] == create_custom_type_reference("vulkan", "VkDeviceSize"));
        CHECK(actual.member_bit_fields[3].has_value() == false);
        CHECK(actual.member_default_values[3] == create_cast_constant_statement("0", uint64_type, actual.member_types[3]));

        CHECK(actual.member_names[4] == "usage");
        CHECK(actual.member_types[4] == create_custom_type_reference("vulkan", "VkBufferUsageFlags"));
        CHECK(actual.member_bit_fields[4].has_value() == false);
        CHECK(actual.member_default_values[4] == create_cast_constant_statement("0", uint32_type, actual.member_types[4]));

        CHECK(actual.member_names[5] == "sharingMode");
        CHECK(actual.member_types[5] == create_custom_type_reference("vulkan", "VkSharingMode"));
        CHECK(actual.member_bit_fields[5].has_value() == false);
        CHECK(actual.member_default_values[5] == iris::create_statement(iris::create_enum_value_expressions("VkSharingMode", "Exclusive")));

        CHECK(actual.member_names[6] == "queueFamilyIndexCount");
        CHECK(actual.member_types[6] == uint32_type);
        CHECK(actual.member_bit_fields[6].has_value() == false);
        CHECK(actual.member_default_values[6] == iris::create_statement({ iris::create_constant_expression(uint32_type, "0") }));

        CHECK(actual.member_names[7] == "pQueueFamilyIndices");
        CHECK(actual.member_types[7] == iris::create_optional_type_reference({iris::create_pointer_type_type_reference({ iris::create_integer_type_type_reference(32, false) }, false)}));
        CHECK(actual.member_bit_fields[7].has_value() == false);
        CHECK(actual.member_default_values[7] == iris::create_statement({ iris::create_null_pointer_expression() }));
    }

    TEST_CASE("Import vulkan.h C header has correct macro types")
    {
        iris::Module const& header_module = import_vulkan_header_module();
        iris::Global_variable_declaration const& actual = iris::c::find_global_variable_declaration(header_module, "VK_API_VERSION_1_0");

        CHECK(actual.name == "VK_API_VERSION_1_0");

        REQUIRE(actual.unique_name.has_value());
        CHECK(actual.unique_name.value() == "VK_API_VERSION_1_0");

        iris::Type_reference const uint32_type
        {
            .data = iris::Integer_type
            {
                .number_of_bits = 32,
                .is_signed = false
            }
        };

        REQUIRE(actual.type.has_value());
        CHECK(actual.type.value() == uint32_type);
        
        CHECK(actual.global_type == iris::Global_variable_type::Macro);
    }

    TEST_CASE("Import vulkan.h C header creates 'VkClearColorValue' union")
    {
        iris::Module const& header_module = import_vulkan_header_module();

        iris::Union_declaration const& actual = iris::c::find_union_declaration(header_module, "VkClearColorValue");

        CHECK(actual.name == "VkClearColorValue");

        REQUIRE(actual.unique_name.has_value());
        CHECK(actual.unique_name.value() == "VkClearColorValue");

        REQUIRE(actual.member_types.size() == 3);
        REQUIRE(actual.member_names.size() == 3);

        {
            CHECK(actual.member_names[0] == "float32");

            iris::Constant_array_type const expected_type =
            {
                .value_type = {
                     iris::Type_reference
                    {
                        .data = iris::Fundamental_type::Float32
                    }
                },
                .size = 4
            };

            CHECK(actual.member_types[0] == iris::Type_reference{ .data = expected_type });
        }

        {
            CHECK(actual.member_names[1] == "int32");

            iris::Constant_array_type const expected_type =
            {
                .value_type = {
                    iris::Type_reference
                    {
                        .data = iris::Integer_type
                        {
                            .number_of_bits = 32,
                            .is_signed = true
                        }
                    }
                },
                .size = 4
            };

            CHECK(actual.member_types[1] == iris::Type_reference{ .data = expected_type });
        }

        {
            CHECK(actual.member_names[2] == "uint32");

            iris::Constant_array_type const expected_type =
            {
                .value_type = {
                    iris::Type_reference
                    {
                        .data = iris::Integer_type
                        {
                            .number_of_bits = 32,
                            .is_signed = false
                        }
                    }
                },
                .size = 4
            };

            CHECK(actual.member_types[2] == iris::Type_reference{ .data = expected_type });
        }
    }

    TEST_CASE("Import vulkan.h C header creates 'VkSampleCountFlagBits' with members that don't start with a number")
    {
        iris::Module const& header_module = import_vulkan_header_module(true);

        iris::Enum_declaration const& actual = iris::c::find_enum_declaration(header_module, "SampleCountFlagBits");

        CHECK(actual.name == "SampleCountFlagBits");

        REQUIRE(actual.unique_name.has_value());
        CHECK(actual.unique_name.value() == "VkSampleCountFlagBits");

        REQUIRE(actual.values.size() >= 7);

        CHECK(actual.values[0].name == "k1_bit");
        CHECK(actual.values[1].name == "k2_bit");
        CHECK(actual.values[2].name == "k4_bit");
        CHECK(actual.values[3].name == "k8_bit");
        CHECK(actual.values[4].name == "k16_bit");
        CHECK(actual.values[5].name == "k32_bit");
        CHECK(actual.values[6].name == "k64_bit");
    }

    TEST_CASE("Handles anonymous declarations inside structs")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "anonymous_declarations_inside_structs";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct My_data
{
    int type;
    union
    {
        int x;
        double y;
        float z;
    };
    struct
    {
        int v1;
        int v2;
    };
    union
    {
        int a;
        double b;
        float c;
    } member_1;
    struct
    {
        int v1;
        int v2;
    } member_2;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.My_data", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        {
            iris::Struct_declaration const& declaration = header_module.export_declarations.struct_declarations[0];
            CHECK(declaration.name == "My_data");

            CHECK(declaration.member_names[0] == "type");
            CHECK(declaration.member_types[0] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));
            CHECK(declaration.member_bit_fields[0].has_value() == false);

            CHECK(declaration.member_names[1] == "anonymous_0");
            CHECK(declaration.member_types[1] == iris::create_custom_type_reference("c.My_data", "_c_My_data_Anonymous_1"));
            CHECK(declaration.member_bit_fields[1].has_value() == false);

            CHECK(declaration.member_names[2] == "anonymous_1");
            CHECK(declaration.member_types[2] == iris::create_custom_type_reference("c.My_data", "_c_My_data_Anonymous_2"));
            CHECK(declaration.member_bit_fields[2].has_value() == false);

            CHECK(declaration.member_names[3] == "member_1");
            CHECK(declaration.member_types[3] == iris::create_custom_type_reference("c.My_data", "_c_My_data_Anonymous_3"));
            CHECK(declaration.member_bit_fields[3].has_value() == false);

            CHECK(declaration.member_names[4] == "member_2");
            CHECK(declaration.member_types[4] == iris::create_custom_type_reference("c.My_data", "_c_My_data_Anonymous_4"));
            CHECK(declaration.member_bit_fields[4].has_value() == false);
        }

        {
            iris::Union_declaration const& declaration = header_module.internal_declarations.union_declarations[0];
            CHECK(declaration.name == "_c_My_data_Anonymous_1");

            CHECK(declaration.member_names[0] == "x");
            CHECK(declaration.member_types[0] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));

            CHECK(declaration.member_names[1] == "y");
            CHECK(declaration.member_types[1] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float64));

            CHECK(declaration.member_names[2] == "z");
            CHECK(declaration.member_types[2] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float32));
        }

        {
            iris::Struct_declaration const& declaration = header_module.internal_declarations.struct_declarations[0];
            CHECK(declaration.name == "_c_My_data_Anonymous_2");

            CHECK(declaration.member_names[0] == "v1");
            CHECK(declaration.member_types[0] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));
            CHECK(declaration.member_bit_fields[0].has_value() == false);

            CHECK(declaration.member_names[1] == "v2");
            CHECK(declaration.member_types[1] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));
            CHECK(declaration.member_bit_fields[1].has_value() == false);
        }

        {
            iris::Union_declaration const& declaration = header_module.internal_declarations.union_declarations[1];
            CHECK(declaration.name == "_c_My_data_Anonymous_3");

            CHECK(declaration.member_names[0] == "a");
            CHECK(declaration.member_types[0] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));

            CHECK(declaration.member_names[1] == "b");
            CHECK(declaration.member_types[1] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float64));

            CHECK(declaration.member_names[2] == "c");
            CHECK(declaration.member_types[2] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float32));
        }

        {
            iris::Struct_declaration const& declaration = header_module.internal_declarations.struct_declarations[1];
            CHECK(declaration.name == "_c_My_data_Anonymous_4");

            CHECK(declaration.member_names[0] == "v1");
            CHECK(declaration.member_types[0] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));
            CHECK(declaration.member_bit_fields[0].has_value() == false);

            CHECK(declaration.member_names[1] == "v2");
            CHECK(declaration.member_types[1] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));
            CHECK(declaration.member_bit_fields[1].has_value() == false);
        }
    }

    TEST_CASE("Handles anonymous declarations inside unions")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "anonymous_declarations_inside_unions";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
union My_data
{
    int type;
    union
    {
        int x;
        double y;
        float z;
    };
    struct
    {
        int v1;
        int v2;
    };
    union
    {
        int a;
        double b;
        float c;
    } member_1;
    struct
    {
        int v1;
        int v2;
    } member_2;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.My_data", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        {
            iris::Union_declaration const& declaration = header_module.export_declarations.union_declarations[0];
            CHECK(declaration.name == "My_data");

            CHECK(declaration.member_names[0] == "type");
            CHECK(declaration.member_types[0] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));

            CHECK(declaration.member_names[1] == "anonymous_0");
            CHECK(declaration.member_types[1] == iris::create_custom_type_reference("c.My_data", "_c_My_data_Anonymous_1"));

            CHECK(declaration.member_names[2] == "anonymous_1");
            CHECK(declaration.member_types[2] == iris::create_custom_type_reference("c.My_data", "_c_My_data_Anonymous_2"));

            CHECK(declaration.member_names[3] == "member_1");
            CHECK(declaration.member_types[3] == iris::create_custom_type_reference("c.My_data", "_c_My_data_Anonymous_3"));

            CHECK(declaration.member_names[4] == "member_2");
            CHECK(declaration.member_types[4] == iris::create_custom_type_reference("c.My_data", "_c_My_data_Anonymous_4"));
        }

        {
            iris::Union_declaration const& declaration = header_module.internal_declarations.union_declarations[0];
            CHECK(declaration.name == "_c_My_data_Anonymous_1");

            CHECK(declaration.member_names[0] == "x");
            CHECK(declaration.member_types[0] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));

            CHECK(declaration.member_names[1] == "y");
            CHECK(declaration.member_types[1] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float64));

            CHECK(declaration.member_names[2] == "z");
            CHECK(declaration.member_types[2] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float32));
        }

        {
            iris::Struct_declaration const& declaration = header_module.internal_declarations.struct_declarations[0];
            CHECK(declaration.name == "_c_My_data_Anonymous_2");

            CHECK(declaration.member_names[0] == "v1");
            CHECK(declaration.member_types[0] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));
            CHECK(declaration.member_bit_fields[0].has_value() == false);

            CHECK(declaration.member_names[1] == "v2");
            CHECK(declaration.member_types[1] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));
            CHECK(declaration.member_bit_fields[1].has_value() == false);
        }

        {
            iris::Union_declaration const& declaration = header_module.internal_declarations.union_declarations[1];
            CHECK(declaration.name == "_c_My_data_Anonymous_3");

            CHECK(declaration.member_names[0] == "a");
            CHECK(declaration.member_types[0] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));

            CHECK(declaration.member_names[1] == "b");
            CHECK(declaration.member_types[1] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float64));

            CHECK(declaration.member_names[2] == "c");
            CHECK(declaration.member_types[2] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float32));
        }

        {
            iris::Struct_declaration const& declaration = header_module.internal_declarations.struct_declarations[1];
            CHECK(declaration.name == "_c_My_data_Anonymous_4");

            CHECK(declaration.member_names[0] == "v1");
            CHECK(declaration.member_types[0] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));
            CHECK(declaration.member_bit_fields[0].has_value() == false);

            CHECK(declaration.member_names[1] == "v2");
            CHECK(declaration.member_types[1] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));
            CHECK(declaration.member_bit_fields[1].has_value() == false);
        }
    }

    TEST_CASE("Handles nested anonymous declarations")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "nested_anonymous_declarations";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct My_data
{
    union
    {
        struct
        {
            int x;
            double y;
        };
        float z;
    };
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.My_data", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        REQUIRE(header_module.internal_declarations.struct_declarations.size() == 1);
        REQUIRE(header_module.internal_declarations.union_declarations.size() == 1);

        {
            iris::Struct_declaration const& declaration = header_module.internal_declarations.struct_declarations[0];
            CHECK(declaration.name == "_c_My_data_Anonymous_2");
        }

        {
            iris::Union_declaration const& declaration = header_module.internal_declarations.union_declarations[0];
            CHECK(declaration.name == "_c_My_data_Anonymous_1");
        }
    }

    
    TEST_CASE("Global variables are imported correctly")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "global_constants";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
#define FLOAT(c) c ## f
#define MY_FLOAT FLOAT(3.5);

const auto my_global_0 = MY_FLOAT;
float my_global_1 = 0.0f;

typedef int Sint32;
Sint32 my_global_2 = 0;
)";

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.My_data", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        {
            iris::Global_variable_declaration const& declaration = header_module.export_declarations.global_variable_declarations[0];
            CHECK(declaration.name == "my_global_0");
            CHECK(declaration.name == declaration.unique_name.value());
            CHECK(declaration.global_type == iris::Global_variable_type::Constant);
            
            CHECK(declaration.type == iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float32));
            REQUIRE(declaration.type.has_value());
            CHECK(declaration.initial_value == iris::create_statement({ iris::create_constant_expression(*declaration.type, "3.500000") }));

            CHECK(*declaration.source_location == iris::create_source_range_location(header_file_path, 5, 12, 5, 13));
        }

        {
            iris::Global_variable_declaration const& declaration = header_module.export_declarations.global_variable_declarations[1];
            CHECK(declaration.name == "my_global_1");
            CHECK(declaration.name == declaration.unique_name.value());
            CHECK(declaration.global_type == iris::Global_variable_type::Mutable);
            
            CHECK(declaration.type == iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float32));
            REQUIRE(declaration.type.has_value());
            CHECK(declaration.initial_value == iris::create_statement({ iris::create_constant_expression(*declaration.type, "0.000000") }));

            CHECK(*declaration.source_location == iris::create_source_range_location(header_file_path, 6, 7, 6, 8));
        }

        {
            iris::Global_variable_declaration const& declaration = header_module.export_declarations.global_variable_declarations[2];
            CHECK(declaration.name == "my_global_2");
            CHECK(declaration.name == declaration.unique_name.value());
            CHECK(declaration.global_type == iris::Global_variable_type::Mutable);
            
            CHECK(declaration.type == create_custom_type_reference("c.My_data", "Sint32"));
            REQUIRE(declaration.type.has_value());
            CHECK(declaration.initial_value == iris::create_statement({ iris::create_constant_expression(iris::create_custom_type_reference("c.My_data", "Sint32"), "0") }));

            CHECK(*declaration.source_location == iris::create_source_range_location(header_file_path, 9, 8, 9, 9));
        }
    }

    TEST_CASE("Struct and function/global with the same name do not collide")
    {
        std::filesystem::path const root_directory_path =
            std::filesystem::temp_directory_path() / "c_header_importer" / "name_collision";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct foo
{
    int x;
};

void foo(void);

struct qux
{
    int y;
};

int qux;

struct bar
{
    struct foo a;
    struct qux b;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "foo.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional =
            iris::c::import_header("c.foo", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        // The type keeps its original name.
        iris::Struct_declaration const& foo_struct = iris::c::find_struct_declaration(header_module, "foo");
        CHECK(foo_struct.name == "foo");
        CHECK(foo_struct.member_names[0] == "x");

        iris::Struct_declaration const& qux_struct = iris::c::find_struct_declaration(header_module, "qux");
        CHECK(qux_struct.name == "qux");

        // The colliding function is renamed with the _function suffix.
        iris::Function_declaration const& foo_function =
            iris::c::find_function_declaration(header_module, "foo_function");
        CHECK(foo_function.unique_name.value() == "foo_function");

        // The colliding global variable is renamed with the _global suffix.
        iris::Global_variable_declaration const& qux_global =
            iris::c::find_global_variable_declaration(header_module, "qux_global");
        CHECK(qux_global.unique_name.value() == "qux_global");

        // The references to `struct foo` / `struct qux` resolve to the structs, so bar's member
        // default values are generated correctly (this is the path that throws today).
        iris::Struct_declaration const& bar_struct = iris::c::find_struct_declaration(header_module, "bar");
        CHECK(bar_struct.member_types[0] == iris::create_custom_type_reference("c.foo", "foo"));
        CHECK(bar_struct.member_types[1] == iris::create_custom_type_reference("c.foo", "qux"));
        CHECK(bar_struct.member_default_values[0] ==
            iris::create_statement({ iris::create_instantiate_expression(iris::Instantiate_expression_type::Default, {}) }));
        CHECK(bar_struct.member_default_values[1] ==
            iris::create_statement({ iris::create_instantiate_expression(iris::Instantiate_expression_type::Default, {}) }));
    }

    TEST_CASE("Macro parser extracts continuation text with CRLF line endings")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "macro_parser_continuation";
        std::filesystem::create_directories(root_directory_path);

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        {
            std::ofstream file{header_file_path, std::ios::binary};
            REQUIRE(file.good());

            file << "#define MY_UINT64 (unsigned long long) \\\r\n";
            file << "    20ULL\r\n";
        }

        std::optional<std::pmr::string> const replacement_text = iris::c::get_macro_replacement_text(
            "MY_UINT64",
            iris::create_source_range_location(header_file_path, 1, 9, 1, 10)
        );
        REQUIRE(replacement_text.has_value());

        std::optional<iris::Statement> const parsed_statement = iris::c::parse_macro_replacement_text_to_statement(*replacement_text);
        REQUIRE(parsed_statement.has_value());

        iris::Type_reference const c_int_type = iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int);
        CHECK(*parsed_statement == iris::create_statement({ iris::create_constant_expression(c_int_type, "20") }));
    }

    TEST_CASE("Macro parser returns nullopt for empty replacement text")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "macro_parser_empty_replacement";
        std::filesystem::create_directories(root_directory_path);

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        iris::common::write_to_file(header_file_path, "#define MY_EMPTY\n");

        std::optional<std::pmr::string> const replacement_text = iris::c::get_macro_replacement_text(
            "MY_EMPTY",
            iris::create_source_range_location(header_file_path, 1, 9, 1, 10)
        );

        CHECK(!replacement_text.has_value());
    }

    TEST_CASE("C_string typedefs are imported as C_string and Optional::<C_string>")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "c_string";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
typedef char const* C_string;
typedef char const* Optional_C_string;

C_string get_name(C_string prefix, Optional_C_string suffix);
char const* get_characters(void);
)";

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.My_data", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        // The typedefs map to the builtin types instead of becoming aliases.
        CHECK(header_module.export_declarations.alias_type_declarations.empty());

        REQUIRE(header_module.export_declarations.function_declarations.size() == 2);

        {
            iris::Function_declaration const& declaration = header_module.export_declarations.function_declarations[0];
            CHECK(declaration.name == "get_name");
            REQUIRE(declaration.type.input_parameter_types.size() == 2);
            CHECK(declaration.type.input_parameter_types[0] == iris::create_c_string_type_reference());
            CHECK(declaration.type.input_parameter_types[1] == iris::create_optional_type_reference({ iris::create_c_string_type_reference() }));
            REQUIRE(declaration.type.output_parameter_types.size() == 1);
            CHECK(declaration.type.output_parameter_types[0] == iris::create_c_string_type_reference());
        }

        {
            // A plain char const* does not say that it is null-terminated.
            iris::Function_declaration const& declaration = header_module.export_declarations.function_declarations[1];
            CHECK(declaration.name == "get_characters");
            REQUIRE(declaration.type.output_parameter_types.size() == 1);
            CHECK(declaration.type.output_parameter_types[0] == iris::create_optional_type_reference({ iris::create_c_char_pointer_type_reference(false) }));
        }
    }

    TEST_CASE("Macros constants are imported as global variable macros")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "macro_constants";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
#define MY_INT 10
#define NOT_CONSTANT struct
#define MY_FLOAT 3.5f
#define MY_DOUBLE 3.5
#define MY_STRING "a string"

#define A_UINT64(c) c ## ULL
#define MY_UINT64 A_UINT64(20)

)";

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.My_data", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        {
            iris::Global_variable_declaration const& declaration = header_module.export_declarations.global_variable_declarations[0];
            CHECK(declaration.name == "MY_INT");
            CHECK(declaration.name == declaration.unique_name.value());
            CHECK(declaration.global_type == iris::Global_variable_type::Macro);
            
            REQUIRE(declaration.type.has_value());
            CHECK(*declaration.type == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));
            CHECK(declaration.initial_value == iris::create_statement({ iris::create_constant_expression(*declaration.type, "10") }));

            CHECK(*declaration.source_location == iris::create_source_range_location(header_file_path, 2, 9, 2, 10));
        }

        {
            iris::Global_variable_declaration const& declaration = header_module.export_declarations.global_variable_declarations[1];
            CHECK(declaration.name == "MY_FLOAT");
            CHECK(declaration.name == declaration.unique_name.value());
            CHECK(declaration.global_type == iris::Global_variable_type::Macro);
            
            REQUIRE(declaration.type.has_value());
            CHECK(*declaration.type == iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float32));
            CHECK(declaration.initial_value == iris::create_statement({ iris::create_constant_expression(*declaration.type, "3.500000") }));

            CHECK(*declaration.source_location == iris::create_source_range_location(header_file_path, 4, 9, 4, 10));
        }

        {
            iris::Global_variable_declaration const& declaration = header_module.export_declarations.global_variable_declarations[2];
            CHECK(declaration.name == "MY_DOUBLE");
            CHECK(declaration.name == declaration.unique_name.value());
            CHECK(declaration.global_type == iris::Global_variable_type::Macro);
            
            REQUIRE(declaration.type.has_value());
            CHECK(*declaration.type == iris::create_fundamental_type_type_reference(iris::Fundamental_type::Float64));
            CHECK(declaration.initial_value == iris::create_statement({ iris::create_constant_expression(*declaration.type, "3.500000") }));

            CHECK(*declaration.source_location == iris::create_source_range_location(header_file_path, 5, 9, 5, 10));
        }

        {
            iris::Global_variable_declaration const& declaration = header_module.export_declarations.global_variable_declarations[3];
            CHECK(declaration.name == "MY_STRING");
            CHECK(declaration.name == declaration.unique_name.value());
            CHECK(declaration.global_type == iris::Global_variable_type::Macro);
            
            REQUIRE(declaration.type.has_value());
            // A string literal is null-terminated.
            CHECK(*declaration.type == iris::create_c_string_type_reference());
            CHECK(declaration.initial_value == iris::create_statement({ iris::create_constant_expression(*declaration.type, "a string") }));

            CHECK(*declaration.source_location == iris::create_source_range_location(header_file_path, 6, 9, 6, 10));
        }

        {
            iris::Global_variable_declaration const& declaration = header_module.export_declarations.global_variable_declarations[4];
            CHECK(declaration.name == "MY_UINT64");
            CHECK(declaration.name == declaration.unique_name.value());
            CHECK(declaration.global_type == iris::Global_variable_type::Macro);
            
            REQUIRE(declaration.type.has_value());
            CHECK(*declaration.type == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_ulonglong));
            CHECK(declaration.initial_value == iris::create_statement({ iris::create_constant_expression(*declaration.type, "20") }));

            CHECK(*declaration.source_location == iris::create_source_range_location(header_file_path, 9, 9, 9, 10));
        }
    }

    TEST_CASE("Static global constants are imported as global variable macros")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "static_constants";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
static const int MY_VAR = 1;
const int my_global = 2;
)";

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.My_data", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        {
            iris::Global_variable_declaration const& declaration = header_module.export_declarations.global_variable_declarations[0];
            CHECK(declaration.name == "MY_VAR");
            CHECK(declaration.name == declaration.unique_name.value());
            CHECK(declaration.global_type == iris::Global_variable_type::Macro);
            
            REQUIRE(declaration.type.has_value());
            CHECK(*declaration.type == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));
            CHECK(declaration.initial_value == iris::create_statement({ iris::create_constant_expression(*declaration.type, "1") }));

            CHECK(*declaration.source_location == iris::create_source_range_location(header_file_path, 2, 18, 2, 19));
        }

        {
            iris::Global_variable_declaration const& declaration = header_module.export_declarations.global_variable_declarations[1];
            CHECK(declaration.name == "my_global");
            CHECK(declaration.name == declaration.unique_name.value());
            CHECK(declaration.global_type == iris::Global_variable_type::Constant);
            
            REQUIRE(declaration.type.has_value());
            CHECK(*declaration.type == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int));
            CHECK(declaration.initial_value == iris::create_statement({ iris::create_constant_expression(*declaration.type, "2") }));

            CHECK(*declaration.source_location == iris::create_source_range_location(header_file_path, 3, 11, 3, 12));
        }
    }

    TEST_CASE("Function comments are imported")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "function comments";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
/**
 * Adds the two given values and returns
 * the result.
 *
 * \param first the first parameter.
 * \param second the second parameter.
 * \return the result of adding the first
 * and second parameters.
 *
 * Another line.
 *
 * Another comment.
 */
int add(int first, int second)
{
    return first + second;
}
)";

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.comments", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        {
            iris::Function_declaration const& declaration = header_module.export_declarations.function_declarations[0];
            CHECK(declaration.name == "add");
            CHECK(declaration.name == declaration.unique_name.value());
            
            CHECK(declaration.comment.has_value());
            if (declaration.comment.has_value())
            {
                std::pmr::string const expected_comment = R"(Adds the two given values and returns the result.

Another line.

Another comment.

@input_parameter first: the first parameter.
@input_parameter second: the second parameter.
@output_parameter result: the result of adding the first and second parameters.
)";

                CHECK(*declaration.comment == expected_comment);
            }
        }
    }

    TEST_CASE("Declarations that match public prefix will be made public, otherwise they are made private")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "public_prefix";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct PRE_Vector2i
{
    int x;
    int y;
};

struct MyVector2i
{
    int x;
    int y;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "vector2i.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::array<std::pmr::string, 1> const public_prefixes
        {
            "PRE_",
        };
        iris::c::Options const options
        {
            .public_prefixes = public_prefixes,
        };
        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.vector2i", header_file_path, options);
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        REQUIRE(header_module.export_declarations.struct_declarations.size() == 1);
        {
            iris::Struct_declaration const& declaration = header_module.export_declarations.struct_declarations[0];
            CHECK(declaration.name == "PRE_Vector2i");
        }

        REQUIRE(header_module.internal_declarations.struct_declarations.size() == 1);
        {
            iris::Struct_declaration const& declaration = header_module.internal_declarations.struct_declarations[0];
            CHECK(declaration.name == "MyVector2i");
        }
    }

    TEST_CASE("If a declaration name matches a remove prefix, then the prefix is removed")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "remove_prefix";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct PRE_Vector2i
{
    int x;
    int y;
};

struct MyNestedVector
{
    PRE_Vector2i a;
    PRE_Vector2i b;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "vector2i.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::array<std::pmr::string, 1> const remove_prefixes
        {
            "PRE_",
        };
        iris::c::Options const options
        {
            .remove_prefixes = remove_prefixes,
        };
        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.vector2i", header_file_path, options);
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        REQUIRE(header_module.export_declarations.struct_declarations.size() == 2);
        
        {
            iris::Struct_declaration const& declaration = header_module.export_declarations.struct_declarations[0];
            CHECK(declaration.name == "Vector2i");
            CHECK(*declaration.unique_name == "PRE_Vector2i");
        }

        {
            iris::Struct_declaration const& declaration = header_module.export_declarations.struct_declarations[1];
            CHECK(declaration.name == "MyNestedVector");
            CHECK(*declaration.unique_name == "MyNestedVector");

            CHECK(declaration.member_types[0] == create_custom_type_reference("c.vector2i", "Vector2i"));
            CHECK(declaration.member_bit_fields[0].has_value() == false);
            CHECK(declaration.member_types[1] == create_custom_type_reference("c.vector2i", "Vector2i"));
            CHECK(declaration.member_bit_fields[1].has_value() == false);
        }
    }

    TEST_CASE("Imports function pointer types")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "function_pointer_type";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
typedef int(*function_pointer_type)(int a, int b);
)";

        std::filesystem::path const header_file_path = root_directory_path / "function_pointer_type.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.function_pointer_type", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        {
            iris::Alias_type_declaration const& declaration = header_module.export_declarations.alias_type_declarations[0];
            CHECK(declaration.name == "function_pointer_type");

            REQUIRE(declaration.type.size() == 1);

            iris::Type_reference const c_int_type = iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int);

            iris::Function_type const expected_function_type
            {
                .input_parameter_types = {c_int_type, c_int_type},
                .output_parameter_types = {c_int_type},
                .is_variadic = false,
            };
            
            iris::Type_reference const expected_function_pointer_type = iris::create_function_type_type_reference(
                expected_function_type,
                {"a", "b"},
                {"result"}
            );

            CHECK(declaration.type[0] == expected_function_pointer_type);
        }
    }

    TEST_CASE("Imports array parameters as pointers to their first element")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "array_parameters";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
int edit_color(char const* label, float color[3], int flags);
void set_constants(float const constants[4]);
typedef struct Holder { float values[3]; } Holder;
)";

        std::filesystem::path const header_file_path = root_directory_path / "array_parameters.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.array_parameters", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        iris::Type_reference const float_type{ .data = iris::Fundamental_type::Float32 };

        {
            iris::Function_declaration const& actual = iris::c::find_function_declaration(header_module, "edit_color");
            REQUIRE(actual.type.input_parameter_types.size() == 3);
            iris::Type_reference const expected{ .data = iris::Pointer_type{ .element_type = {float_type}, .is_mutable = true } };
            CHECK(actual.type.input_parameter_types[1] == expected);
        }

        {
            iris::Function_declaration const& actual = iris::c::find_function_declaration(header_module, "set_constants");
            REQUIRE(actual.type.input_parameter_types.size() == 1);
            iris::Type_reference const expected{ .data = iris::Pointer_type{ .element_type = {float_type}, .is_mutable = false } };
            CHECK(actual.type.input_parameter_types[0] == expected);
        }

        {
            iris::Struct_declaration const& actual = header_module.export_declarations.struct_declarations[0];
            REQUIRE(actual.member_types.size() == 1);
            CHECK(std::holds_alternative<iris::Constant_array_type>(actual.member_types[0].data));
        }
    }

    TEST_CASE("Handles bit fields")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "bit_fields";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct My_data
{
    unsigned int a : 24;
    unsigned int b : 8;
    unsigned int c : 1;
    unsigned int d : 20;
    unsigned int e : 11;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.My_data", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        {
            iris::Struct_declaration const& declaration = header_module.export_declarations.struct_declarations[0];
            CHECK(declaration.name == "My_data");

            REQUIRE(declaration.member_names.size() == 5);
            REQUIRE(declaration.member_types.size() == 5);
            REQUIRE(declaration.member_bit_fields.size() == 5);

            CHECK(declaration.member_names[0] == "a");
            CHECK(declaration.member_types[0] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_uint));
            CHECK(declaration.member_bit_fields[0] == 24);

            CHECK(declaration.member_names[1] == "b");
            CHECK(declaration.member_types[1] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_uint));
            CHECK(declaration.member_bit_fields[1] == 8);

            CHECK(declaration.member_names[2] == "c");
            CHECK(declaration.member_types[2] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_uint));
            CHECK(declaration.member_bit_fields[2] == 1);

            CHECK(declaration.member_names[3] == "d");
            CHECK(declaration.member_types[3] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_uint));
            CHECK(declaration.member_bit_fields[3] == 20);

            CHECK(declaration.member_names[4] == "e");
            CHECK(declaration.member_types[4] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_uint));
            CHECK(declaration.member_bit_fields[4] == 11);
        }
    }


    TEST_CASE("Handles opaque handles")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "opaque_handles";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
typedef struct My_opaque_type_t* My_opaque_type;

typedef struct My_non_opaque_type {
} My_non_opaque_type;

typedef const My_non_opaque_type* My_non_opaque_type_alias;

#define DEFINE_HANDLE(object) typedef struct object##_t* object;
DEFINE_HANDLE(My_macro_type)
)";

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.My_data", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        CHECK(header_module.export_declarations.struct_declarations.size() == 1);
        CHECK(header_module.internal_declarations.struct_declarations.empty());

        REQUIRE(header_module.export_declarations.alias_type_declarations.size() == 3);

        REQUIRE(header_module.export_declarations.forward_declarations.size() == 2);

        {
            iris::Alias_type_declaration const& declaration = header_module.export_declarations.alias_type_declarations[0];
            CHECK(declaration.name == "My_opaque_type");

            REQUIRE(declaration.type.size() == 1);
            CHECK(declaration.type[0] == iris::create_optional_type_reference({iris::create_pointer_type_type_reference({iris::create_custom_type_reference("c.My_data", "My_opaque_type_t")}, true)}));

            CHECK(declaration.source_location == iris::create_source_range_location(header_file_path, 2, 34, 2, 35));
        }

        {
            iris::Alias_type_declaration const& declaration = header_module.export_declarations.alias_type_declarations[1];
            CHECK(declaration.name == "My_non_opaque_type_alias");

            REQUIRE(declaration.type.size() == 1);
            CHECK(declaration.type[0] == iris::create_optional_type_reference({iris::create_pointer_type_type_reference({iris::create_custom_type_reference("c.My_data", "My_non_opaque_type")}, false)}));

            CHECK(declaration.source_location == iris::create_source_range_location(header_file_path, 7, 35, 7, 36));
        }

        {
            iris::Alias_type_declaration const& declaration = header_module.export_declarations.alias_type_declarations[2];
            CHECK(declaration.name == "My_macro_type");

            REQUIRE(declaration.type.size() == 1);
            CHECK(declaration.type[0] == iris::create_optional_type_reference({iris::create_pointer_type_type_reference({iris::create_custom_type_reference("c.My_data", "My_macro_type_t")}, true)}));

            CHECK(declaration.source_location == iris::create_source_range_location(header_file_path, 10, 1, 10, 2));
        }

        {
            iris::Forward_declaration const& declaration = header_module.export_declarations.forward_declarations[0];
            CHECK(declaration.name == "My_opaque_type_t");
            CHECK(declaration.unique_name == "My_opaque_type_t");

            CHECK(declaration.source_location == iris::create_source_range_location(header_file_path, 2, 16, 2, 17));
        }

        {
            iris::Forward_declaration const& declaration = header_module.export_declarations.forward_declarations[1];
            CHECK(declaration.name == "My_macro_type_t");
            CHECK(declaration.unique_name == "My_macro_type_t");

            CHECK(declaration.source_location == iris::create_source_range_location(header_file_path, 10, 1, 10, 2));
        }
    }

    TEST_CASE("Do not add redundant forward declarations")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "redundant_forward_declarations";
        std::filesystem::create_directories(root_directory_path);
                
        
        std::string const dependency_content = R"(
typedef struct My_struct My_type;

struct My_struct {
    int a;
};
)";

        std::filesystem::path const dependency_file_path = root_directory_path / "Dependency.h";
        iris::common::write_to_file(dependency_file_path, dependency_content);

        std::string const header_content = R"(
#include "Dependency.h"

struct My_struct create_my_struct();
)";

        std::filesystem::path const header_file_path = root_directory_path / "My_data.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.My_data", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        REQUIRE(header_module.export_declarations.alias_type_declarations.size() == 1);
        REQUIRE(header_module.export_declarations.forward_declarations.size() == 0);
        REQUIRE(header_module.export_declarations.struct_declarations.size() == 1);
    }


    TEST_CASE("Include debug information of function declarations")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "debug_information_functions";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct Vector2i
{
    int x;
    int y;
};

Vector2i add(Vector2i lhs, Vector2i rhs);
)";

        std::filesystem::path const header_file_path = root_directory_path / "vector2i.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.vector2i", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        {
            iris::Function_declaration const& declaration = header_module.export_declarations.function_declarations[0];
            CHECK(declaration.name == "add");

            CHECK(declaration.source_location == iris::create_source_range_location(header_file_path, 8, 10, 8, 11));

            std::pmr::vector<iris::Source_position> expected_input_parameter_source_positions
            {
                {.line = 8, .column = 23},
                {.line = 8, .column = 37},
            };

            CHECK(declaration.input_parameter_source_positions == expected_input_parameter_source_positions);

            std::pmr::vector<iris::Source_position> expected_output_parameter_source_positions
            {
                {.line = 8, .column = 1},
            };

            CHECK(declaration.output_parameter_source_positions == expected_output_parameter_source_positions);
        }
    }

    TEST_CASE("Include debug information of structs")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "debug_information_structs";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct Vector2i
{
    int x;
    int y;
};

Vector2i add(Vector2i lhs, Vector2i rhs);
)";

        std::filesystem::path const header_file_path = root_directory_path / "vector2i.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.vector2i", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        {
            iris::Struct_declaration const& declaration = header_module.export_declarations.struct_declarations[0];
            CHECK(declaration.name == "Vector2i");

            CHECK(declaration.source_location == iris::create_source_range_location(header_file_path, 2, 8, 2, 9));

            std::pmr::vector<iris::Source_position> expected_member_source_positions
            {
                {.line = 4, .column = 9},
                {.line = 5, .column = 9},
            };

            CHECK(declaration.member_source_positions == expected_member_source_positions);
        }
    }

    TEST_CASE("Include debug information of unions")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "debug_information_unions";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
union Value
{
    int a;
    float b; 
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "value.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.value", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        {
            iris::Union_declaration const& declaration = header_module.export_declarations.union_declarations[0];
            CHECK(declaration.name == "Value");

            CHECK(declaration.source_location == iris::create_source_range_location(header_file_path, 2, 7, 2, 8));

            std::pmr::vector<iris::Source_position> expected_member_source_positions
            {
                {.line = 4, .column = 9},
                {.line = 5, .column = 11},
            };

            CHECK(declaration.member_source_positions == expected_member_source_positions);
        }
    }

    TEST_CASE("Include debug information of structs and unions with anonymous members")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "debug_information_anonymous_members";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct Storage_pair
{
    unsigned int key;
    union
    {
        int val_i;
        float val_f;
    };
};

union Storage_value
{
    int type;
    struct
    {
        int v1;
        int v2;
    };
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "storage.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.storage", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        {
            iris::Struct_declaration const& declaration = header_module.export_declarations.struct_declarations[0];
            CHECK(declaration.name == "Storage_pair");

            // Anonymous members also push a member name, so they must push a source
            // position as well: a shorter positions vector is read out of range when
            // debug information is generated for the struct.
            REQUIRE(declaration.member_source_positions.has_value());
            CHECK(declaration.member_source_positions.value().size() == declaration.member_names.size());

            std::pmr::vector<iris::Source_position> const expected_member_source_positions
            {
                {.line = 4, .column = 18},
                {.line = 5, .column = 5},
            };

            CHECK(declaration.member_source_positions == expected_member_source_positions);
        }

        {
            iris::Union_declaration const& declaration = header_module.export_declarations.union_declarations[0];
            CHECK(declaration.name == "Storage_value");

            REQUIRE(declaration.member_source_positions.has_value());
            CHECK(declaration.member_source_positions.value().size() == declaration.member_names.size());

            std::pmr::vector<iris::Source_position> const expected_member_source_positions
            {
                {.line = 14, .column = 9},
                {.line = 15, .column = 5},
            };

            CHECK(declaration.member_source_positions == expected_member_source_positions);
        }
    }

    TEST_CASE("Include debug information of enums")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "debug_information_enums";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
enum My_enum
{
    A = 0,
    B,
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "my_enum.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.my_enum", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        {
            iris::Enum_declaration const& declaration = header_module.export_declarations.enum_declarations[0];
            CHECK(declaration.name == "My_enum");

            CHECK(declaration.source_location == iris::create_source_range_location(header_file_path, 2, 6, 2, 7));
        }
    }

    TEST_CASE("Include debug information of alias")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "debug_information_alias";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
typedef int My_int;
typedef My_int My_alias;
)";

        std::filesystem::path const header_file_path = root_directory_path / "alias.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.alias", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        {
            iris::Alias_type_declaration const& declaration = header_module.export_declarations.alias_type_declarations[0];
            CHECK(declaration.name == "My_int");

            CHECK(declaration.source_location == iris::create_source_range_location(header_file_path, 2, 13, 2, 14));
        }

        {
            iris::Alias_type_declaration const& declaration = header_module.export_declarations.alias_type_declarations[1];
            CHECK(declaration.name == "My_alias");

            CHECK(declaration.source_location == iris::create_source_range_location(header_file_path, 3, 16, 3, 17));
        }
    }

    TEST_CASE("Pointer members are imported as Optional", "[C_header_importer][Optional]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "optional_enabled";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct Node
{
    struct Node* parent;
    int value;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "node.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.node", header_file_path, {});
        REQUIRE(header_module_optional.has_value());

        iris::Struct_declaration const& actual = iris::c::find_struct_declaration(header_module_optional.value(), "Node");

        REQUIRE(actual.member_names.size() == 2);
        CHECK(actual.member_names[0] == "parent");
        CHECK(iris::is_optional_type_reference(actual.member_types[0]));
        CHECK(iris::is_optional_represented_as_pointer(actual.member_types[0]));

        // A non-pointer member is untouched.
        CHECK(actual.member_names[1] == "value");
        CHECK(!iris::is_optional_type_reference(actual.member_types[1]));
    }

    TEST_CASE("raw_pointer_members opts a member out of Optional", "[C_header_importer][Optional]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "optional_raw_pointer";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
/** IRIS_META v=1 module=c.node name=Node kind=struct raw_pointer_members=next */
struct Node
{
    struct Node* parent;
    struct Node* next;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "node.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.node", header_file_path, {});
        REQUIRE(header_module_optional.has_value());

        iris::Struct_declaration const& actual = iris::c::find_struct_declaration(header_module_optional.value(), "Node");

        REQUIRE(actual.member_names.size() == 2);

        // Unannotated: becomes Optional::<*Node>.
        CHECK(actual.member_names[0] == "parent");
        CHECK(iris::is_optional_type_reference(actual.member_types[0]));

        // Annotated: stays a plain *Node.
        CHECK(actual.member_names[1] == "next");
        CHECK(!iris::is_optional_type_reference(actual.member_types[1]));
        CHECK(iris::is_pointer(actual.member_types[1]));
    }

    TEST_CASE("counted_by and sized_by record the member that counts a pointer member", "[C_header_importer][Counted_by]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "counted_by";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
#include <stddef.h>

struct Buffer
{
    size_t count;
    int* values __attribute__((counted_by(count)));
    size_t size;
    unsigned char* bytes __attribute__((sized_by(size)));
    int* words __attribute__((sized_by(size)));
    int* unannotated;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "buffer.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.buffer", header_file_path, {});
        REQUIRE(header_module_optional.has_value());

        iris::Struct_declaration const& actual = iris::c::find_struct_declaration(header_module_optional.value(), "Buffer");

        REQUIRE(actual.member_names.size() == 6);
        REQUIRE(actual.member_counted_by.size() == 6);

        CHECK(!actual.member_counted_by[0].has_value());

        // A counted member keeps its plain pointer.
        CHECK(actual.member_names[1] == "values");
        CHECK(actual.member_counted_by[1] == std::optional<std::pmr::string>{"count"});
        CHECK(iris::is_pointer(actual.member_types[1]));

        // sized_by counts bytes, which is an element count only for a pointer to bytes.
        CHECK(actual.member_names[3] == "bytes");
        CHECK(actual.member_counted_by[3] == std::optional<std::pmr::string>{"size"});
        CHECK(actual.member_names[4] == "words");
        CHECK(!actual.member_counted_by[4].has_value());
        CHECK(iris::is_optional_type_reference(actual.member_types[4]));

        CHECK(!actual.member_counted_by[5].has_value());
        CHECK(iris::is_optional_type_reference(actual.member_types[5]));
    }

    TEST_CASE("A struct without counted members has no member_counted_by", "[C_header_importer][Counted_by]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "not_counted";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct Pair
{
    int* first;
    int count;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "pair.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.pair", header_file_path, {});
        REQUIRE(header_module_optional.has_value());

        iris::Struct_declaration const& actual = iris::c::find_struct_declaration(header_module_optional.value(), "Pair");
        CHECK(actual.member_counted_by.empty());
    }

    static iris::Module import_header_text(std::string_view const directory_name, std::string_view const header_content)
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / directory_name;
        std::filesystem::create_directories(root_directory_path);

        std::filesystem::path const header_file_path = root_directory_path / "header.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> header_module = iris::c::import_header("c.header", header_file_path, {});
        REQUIRE(header_module.has_value());
        return std::move(header_module.value());
    }

    TEST_CASE("Pointer parameters and results are imported as Optional unless they are _Nonnull", "[C_header_importer][Optional]")
    {
        iris::Module const header_module = import_header_text("nullability_functions", R"(
struct Node;

struct Node* find(struct Node const* plain, struct Node* _Nonnull nonnull, struct Node* _Nullable nullable, int** nested, int values[4]);
void* _Nonnull allocate(void);
)");

        iris::Type_reference const int_type = iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_int);
        iris::Type_reference const node_type = iris::create_custom_type_reference("c.header", "Node");
        auto const create_optional = [](iris::Type_reference const& type) { return iris::create_optional_type_reference(std::pmr::vector<iris::Type_reference>{ type }); };

        iris::Function_declaration const& find = iris::c::find_function_declaration(header_module, "find");
        REQUIRE(find.type.input_parameter_types.size() == 5);
        CHECK(find.type.input_parameter_types[0] == create_optional(iris::create_pointer_type_type_reference({ node_type }, false)));
        CHECK(find.type.input_parameter_types[1] == iris::create_pointer_type_type_reference({ node_type }, true));
        CHECK(find.type.input_parameter_types[2] == create_optional(iris::create_pointer_type_type_reference({ node_type }, true)));
        CHECK(find.type.input_parameter_types[3] == create_optional(iris::create_pointer_type_type_reference({ create_optional(iris::create_pointer_type_type_reference({ int_type }, true)) }, true)));
        // A parameter that is declared as an array needs an array.
        CHECK(find.type.input_parameter_types[4] == iris::create_pointer_type_type_reference({ int_type }, true));

        REQUIRE(find.type.output_parameter_types.size() == 1);
        CHECK(find.type.output_parameter_types[0] == create_optional(iris::create_pointer_type_type_reference({ node_type }, true)));

        iris::Function_declaration const& allocate = iris::c::find_function_declaration(header_module, "allocate");
        REQUIRE(allocate.type.output_parameter_types.size() == 1);
        CHECK(allocate.type.output_parameter_types[0] == iris::create_pointer_type_type_reference({}, true));
    }

    TEST_CASE("Nullability of struct members and pointer typedefs is imported", "[C_header_importer][Optional]")
    {
        iris::Module const header_module = import_header_text("nullability_members", R"(
typedef struct Device_impl* Device;

struct Window
{
    struct Window* _Nonnull owner;
    struct Window* _Nullable next;
    Device device;
    Device _Nonnull main_device;
    void (* _Nonnull callback)(int);
};
)");

        iris::Struct_declaration const& window = iris::c::find_struct_declaration(header_module, "Window");
        REQUIRE(window.member_types.size() == 5);
        CHECK(iris::is_pointer(window.member_types[0]));
        CHECK(iris::is_optional_represented_as_pointer(window.member_types[1]));
        CHECK(window.member_types[2] == iris::create_custom_type_reference("c.header", "Device"));
        CHECK(iris::is_pointer(window.member_types[3]));
        // Function pointers stay nullable.
        CHECK(std::holds_alternative<iris::Function_pointer_type>(window.member_types[4].data));

        REQUIRE(header_module.export_declarations.alias_type_declarations.size() == 1);
        CHECK(iris::is_optional_represented_as_pointer(header_module.export_declarations.alias_type_declarations[0].type[0]));
    }

    // `iris` writes the nullability of a pointer into the headers it generates, and reads it back.
    TEST_CASE("Pointers keep their nullability when an exported header is imported", "[C_header_importer][Optional]")
    {
        std::string_view const source = R"(module my_module;

export struct Node
{
    parent: Optional::<*Node> = null;
    next: *mutable Node = null;
    name: Optional::<C_string> = null;
}

export function find(root: *Node, start: Optional::<*mutable Node>, name: C_string) -> (result: Optional::<*Node>);
export function get_root() -> (result: *mutable Node);
)";

        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(source, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        iris::Declaration_database declaration_database = iris::create_declaration_database();
        iris::add_declarations(declaration_database, core_module.value());

        Exported_c_header const exported_c_header = export_module_as_c_header(core_module.value(), declaration_database, {}, "build/include", {}, {});

        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "nullability_round_trip";
        std::filesystem::create_directories(root_directory_path);
        std::filesystem::path const header_file_path = root_directory_path / "my_module.h";
        iris::common::write_to_file(header_file_path, exported_c_header.content);

        std::pmr::vector<std::filesystem::path> include_directories = iris::common::get_default_header_search_directories();
        include_directories.push_back(iris::common::get_builtin_include_directory());

        iris::c::Options const options
        {
            .include_directories = include_directories,
            .allow_errors = false,
        };

        std::optional<iris::Module> const header_module = iris::c::import_header("my_module", header_file_path, options);
        REQUIRE(header_module.has_value());

        for (iris::Struct_declaration const& expected : core_module->export_declarations.struct_declarations)
            CHECK(iris::c::find_struct_declaration(header_module.value(), expected.name).member_types == expected.member_types);

        for (iris::Function_declaration const& expected : core_module->export_declarations.function_declarations)
        {
            CAPTURE(expected.name);
            iris::Function_declaration const& actual = iris::c::find_function_declaration(header_module.value(), expected.name);
            CHECK(actual.type.input_parameter_types == expected.type.input_parameter_types);
            CHECK(actual.type.output_parameter_types == expected.type.output_parameter_types);
        }
    }

    TEST_CASE("IRIS_META recovers original module and declaration names")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "iris_meta_recovery";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
/** IRIS_META v=1 module=maia.runtime.scene name=Camera kind=struct */
struct maia_runtime_scene_Camera
{
    int id;
};

/** IRIS_META v=1 module=maia.runtime.scene name=create_camera kind=function */
struct maia_runtime_scene_Camera maia_runtime_scene_create_camera(void);
)";

        std::filesystem::path const header_file_path = root_directory_path / "scene.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("maia.runtime.usd.importer", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        iris::Struct_declaration const& camera = iris::c::find_struct_declaration(header_module, "Camera");
        CHECK(camera.name == "Camera");

        iris::Function_declaration const& create_camera = iris::c::find_function_declaration(header_module, "create_camera");
        CHECK(create_camera.unique_name == "maia_runtime_scene_create_camera");
        REQUIRE(create_camera.type.output_parameter_types.size() == 1);
        CHECK(create_camera.type.output_parameter_types[0] == iris::create_custom_type_reference("maia.runtime.scene", "Camera"));
    }

    iris::Lambda_declaration const& find_lambda_declaration(iris::Module const& header_module, std::string_view const name)
    {
        std::span<iris::Lambda_declaration const> const declarations = header_module.internal_declarations.lambda_declarations;
        auto const location = std::find_if(declarations.begin(), declarations.end(), [name](iris::Lambda_declaration const& value) -> bool { return value.name == name; });
        REQUIRE(location != declarations.end());
        return *location;
    }

    // Exports `source` to a C header, together with the module it imports, and imports the header back.
    static iris::Module export_and_import(
        std::string_view const directory_name,
        std::string_view const source,
        std::string_view const imported_source
    )
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / directory_name;
        std::filesystem::create_directories(root_directory_path);

        std::optional<iris::Module> const imported_module = iris::parser::parse_and_convert_to_module(imported_source, std::nullopt, {}, {});
        REQUIRE(imported_module.has_value());
        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(source, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        iris::Declaration_database declaration_database = iris::create_declaration_database();
        iris::add_declarations(declaration_database, imported_module.value());
        iris::add_declarations(declaration_database, core_module.value());

        std::filesystem::path const imported_header_path = root_directory_path / "imported.h";
        Exported_c_header const imported_header = export_module_as_c_header(imported_module.value(), declaration_database, {}, root_directory_path, {}, {});
        iris::common::write_to_file(imported_header_path, imported_header.content);

        std::filesystem::path const header_path = root_directory_path / "exported.h";
        Exported_c_header const header = export_module_as_c_header(core_module.value(), declaration_database, { { imported_module->name, imported_header_path } }, root_directory_path, {}, {});
        iris::common::write_to_file(header_path, header.content);

        std::pmr::vector<std::filesystem::path> include_directories = iris::common::get_default_header_search_directories();
        include_directories.push_back(iris::common::get_builtin_include_directory());
        include_directories.push_back(root_directory_path);

        iris::c::Options const options
        {
            .include_directories = include_directories,
            .allow_errors = false,
        };

        CAPTURE(header.content);
        std::optional<iris::Module> header_module = iris::c::import_header(core_module->name, header_path, options);
        REQUIRE(header_module.has_value());
        return std::move(header_module.value());
    }

    static iris::Tagged_union_declaration const& find_imported_tagged_union(iris::Module const& core_module, std::string_view const name)
    {
        for (iris::Module_declarations const* const declarations : { &core_module.export_declarations, &core_module.internal_declarations })
        {
            for (iris::Tagged_union_declaration const& declaration : declarations->tagged_union_declarations)
            {
                if (declaration.name == name)
                    return declaration;
            }
        }

        FAIL("The header has no tagged union '" << name << "'.");
        throw std::runtime_error{"unreachable"};
    }

    static std::optional<iris::Module> import_through_wrapper_header(std::string_view directory_name, std::string_view header_content, std::string_view wrapper_prefix);

    static constexpr std::string_view g_geometry_source = R"(module my_library.geometry;

export struct Box
{
    width: Float32 = 0.0f32;
    count: Optional::<Int32> = {};
}
)";

    TEST_CASE("Enums and unions keep their names when an exported header is imported", "[C_header_importer][Enum]")
    {
        iris::Module const header_module = export_and_import("enum_round_trip", R"(module my_library.shapes;

import my_library.geometry as geometry;

export enum Kind
{
    Circle = 1,
    Box,
    lower_case = Circle + 9,
    Kind_Circle = -3,
}

export union Payload
{
    radius: Float32;
    box: geometry.Box;
}

export struct Holder
{
    kind: Kind = Kind.Circle;
    payload: Payload = {};
    count: Optional::<Int32> = {};
}

export function get_kind(holder: *Holder) -> (kind: Kind);
)", g_geometry_source);

        iris::Enum_declaration const& kind = iris::c::find_enum_declaration(header_module, "Kind");

        std::array<std::pair<std::string_view, std::string_view>, 4> const expected_values
        {{
            { "Circle", "1" },
            { "Box", "2" },
            { "lower_case", "10" },
            { "Kind_Circle", "-3" },
        }};

        REQUIRE(kind.values.size() == expected_values.size());
        for (std::size_t index = 0; index < expected_values.size(); ++index)
        {
            CHECK(kind.values[index].name == expected_values[index].first);
            REQUIRE(kind.values[index].value.has_value());
            CHECK(std::get<iris::Constant_expression>(kind.values[index].value->expressions[0].data).data == expected_values[index].second);
        }

        iris::Union_declaration const& payload = iris::c::find_union_declaration(header_module, "Payload");
        REQUIRE(payload.member_types.size() == 2);
        CHECK(payload.member_types[1] == iris::create_custom_type_reference("my_library.geometry", "Box"));

        iris::Struct_declaration const& holder = iris::c::find_struct_declaration(header_module, "Holder");
        REQUIRE(holder.member_types.size() == 3);
        CHECK(holder.member_types[0] == iris::create_custom_type_reference("my_library.shapes", "Kind"));
        CHECK(holder.member_types[1] == iris::create_custom_type_reference("my_library.shapes", "Payload"));

        iris::Function_declaration const& get_kind = iris::c::find_function_declaration(header_module, "get_kind");
        REQUIRE(get_kind.type.output_parameter_types.size() == 1);
        CHECK(get_kind.type.output_parameter_types[0] == iris::create_custom_type_reference("my_library.shapes", "Kind"));
    }

    TEST_CASE("Tagged unions stay the same when an exported header is imported", "[C_header_importer][Tagged_union]")
    {
        std::string_view const source = R"(module my_library.shapes;

import my_library.geometry as geometry;

export enum Command_kind
{
    Quit = 4,
    Open_file = -1,
}

export tagged_union Shape
{
    none;
    circle: Float32;
    box: geometry.Box;
}

export tagged_union Value
{
    pointer: *Int32;
    maybe_pointer: Optional::<*mutable Shape>;
    maybe: Optional::<Int32>;
    text: C_string;
    slice: Array_slice::<Int32>;
    mutable_slice: Array_slice::<mutable Int32>;
    array: Constant_array::<Float32, 3>;
    fixed: Fixed_capacity_array::<Int32, 4>;
    shape: Shape;
    kind: Command_kind;
    flag: Bool;
    byte: Byte;
    small: Uint8;
    big: Uint64;
    half: Float16;
    precise: Float64;
    character: C_char;
    c_integer: C_int;
    owner: *owned Int32;
    owned_slice: Array_slice::<owned Shape>;
    vector: Simd::<Float32, 4>;
}

export tagged_union Command: Command_kind
{
    Quit;
    Open_file: C_string;
}

@unique_name("My_shape")
export tagged_union Renamed
{
    a: Int32;
    b;
}

export struct Holder
{
    shape: Shape = {};
}

export function get_shape(command: Command, value: *Value) -> (shape: Shape);
)";

        iris::Module const header_module = export_and_import("tagged_union_round_trip", source, g_geometry_source);

        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(source, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        for (iris::Tagged_union_declaration const& expected : core_module->export_declarations.tagged_union_declarations)
        {
            CAPTURE(expected.name);
            iris::Tagged_union_declaration const& actual = find_imported_tagged_union(header_module, expected.name);
            CHECK(actual.tag_type == expected.tag_type);
            CHECK(actual.is_tag_generated == expected.is_tag_generated);
            CHECK(actual.member_names == expected.member_names);
            CHECK(actual.member_types == expected.member_types);
        }

        // The tag that Iris generated is an enum of the header.
        iris::Enum_declaration const& tag = iris::c::find_enum_declaration(header_module, "Shape_tag");
        REQUIRE(tag.values.size() == 3);
        CHECK(tag.values[1].name == "circle");

        iris::Struct_declaration const& holder = iris::c::find_struct_declaration(header_module, "Holder");
        REQUIRE(holder.member_types.size() == 1);
        CHECK(holder.member_types[0] == iris::create_custom_type_reference("my_library.shapes", "Shape"));

        iris::Function_declaration const& get_shape = iris::c::find_function_declaration(header_module, "get_shape");
        CHECK(get_shape.type.input_parameter_types == core_module->export_declarations.function_declarations[0].type.input_parameter_types);
        CHECK(get_shape.type.output_parameter_types == core_module->export_declarations.function_declarations[0].type.output_parameter_types);
    }

    TEST_CASE("Aliases of generic tagged unions are imported as tagged unions", "[C_header_importer][Tagged_union]")
    {
        std::string_view const source = R"(module my_library.shapes;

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

export using A_result = Result::<Pair::<Point>, *Point>;
export using Point_pair = Pair::<Point>;
export using Z_result = Result::<Point, Int32>;
export using Nested_result = Result::<Z_result, Array_slice::<Z_result>>;

export struct Point
{
    x: Float32 = 0.0f32;
}

export function get_result(result: *Z_result) -> (result: A_result);
)";

        iris::Module const header_module = export_and_import("generic_tagged_union_round_trip", source, g_geometry_source);

        auto const create_type = [](std::string_view const name) -> iris::Type_reference { return iris::create_custom_type_reference("my_library.shapes", name); };

        iris::Tagged_union_declaration const& a_result = find_imported_tagged_union(header_module, "A_result");
        CHECK(a_result.tag_type == create_type("Result_kind"));
        CHECK(!a_result.is_tag_generated);
        CHECK(a_result.member_names == std::pmr::vector<std::pmr::string>{ "value", "error", "pending" });
        REQUIRE(a_result.member_types.size() == 3);
        CHECK(a_result.member_types[0] == create_type("Point_pair"));
        CHECK(a_result.member_types[1] == iris::create_pointer_type_type_reference({ create_type("Point") }, false));
        CHECK(!a_result.member_types[2].has_value());

        iris::Tagged_union_declaration const& nested_result = find_imported_tagged_union(header_module, "Nested_result");
        REQUIRE(nested_result.member_types.size() == 3);
        CHECK(nested_result.member_types[0] == create_type("Z_result"));

        iris::Function_declaration const& get_result = iris::c::find_function_declaration(header_module, "get_result");
        REQUIRE(get_result.type.output_parameter_types.size() == 1);
        CHECK(get_result.type.output_parameter_types[0] == create_type("A_result"));
    }

    TEST_CASE("Aliases of generic unions are imported as unions", "[C_header_importer][Union]")
    {
        // B_either uses C_either before its alias, by value and in a slice.
        std::string_view const source = R"(module my_library.shapes;

export type_constructor Either(First: Type, Second: Type)
{
    return union
    {
        first: First;
        second: Second;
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

export using A_either = Either::<Int32, *Point>;
export using B_either = Either::<C_either, Array_slice::<C_either>>;
export using C_either = Either::<Point, Pair::<Int16>>;
export using Int_pair = Pair::<Int16>;

export struct Point
{
    x: Float32 = 0.0f32;
    either: Optional::<*C_either> = null;
}

export struct Holder
{
    either: Either::<Int32, *Point> = { first: 1 };
}

export function get_either(either: *B_either, other: A_either) -> (result: C_either);
)";

        iris::Module const header_module = export_and_import("generic_union_round_trip", source, g_geometry_source);

        auto const create_type = [](std::string_view const name) -> iris::Type_reference { return iris::create_custom_type_reference("my_library.shapes", name); };

        iris::Union_declaration const& a_either = iris::c::find_union_declaration(header_module, "A_either");
        CHECK(a_either.member_names == std::pmr::vector<std::pmr::string>{ "first", "second" });
        REQUIRE(a_either.member_types.size() == 2);
        CHECK(a_either.member_types[0] == iris::create_integer_type_type_reference(32, true));
        CHECK(a_either.member_types[1] == iris::create_pointer_type_type_reference({ create_type("Point") }, false));

        iris::Union_declaration const& b_either = iris::c::find_union_declaration(header_module, "B_either");
        REQUIRE(b_either.member_types.size() == 2);
        CHECK(b_either.member_types[0] == create_type("C_either"));
        CHECK(b_either.member_types[1] == iris::create_array_slice_type_reference({ create_type("C_either") }, false));

        iris::Union_declaration const& c_either = iris::c::find_union_declaration(header_module, "C_either");
        REQUIRE(c_either.member_types.size() == 2);
        CHECK(c_either.member_types[1] == create_type("Int_pair"));

        iris::Struct_declaration const& holder = iris::c::find_struct_declaration(header_module, "Holder");
        REQUIRE(holder.member_types.size() == 1);
        CHECK(holder.member_types[0] == create_type("A_either"));

        iris::Function_declaration const& get_either = iris::c::find_function_declaration(header_module, "get_either");
        REQUIRE(get_either.type.input_parameter_types.size() == 2);
        CHECK(get_either.type.input_parameter_types[1] == create_type("A_either"));
        REQUIRE(get_either.type.output_parameter_types.size() == 1);
        CHECK(get_either.type.output_parameter_types[0] == create_type("C_either"));
    }

    static std::string create_tagged_union_header(std::string_view const comment, std::string_view const enum_values, std::string_view const members)
    {
        return std::format(R"(
#include <stdint.h>

/** IRIS_META v=1 module=c.wrapper name=Shape_tag kind=enum */
typedef enum c_wrapper_Shape_tag
{{
    {}
}} c_wrapper_Shape_tag;

{}
struct c_wrapper_Shape
{{
    {}
}};
)", enum_values, comment, members);
    }

    static constexpr std::string_view g_shape_comment = "/** IRIS_META v=1 module=c.wrapper name=Shape kind=tagged_union data=Shape_tag { none; circle: Float32; size: Int32; } */";
    static constexpr std::string_view g_shape_values = "c_wrapper_Shape_tag_none = 0, c_wrapper_Shape_tag_circle = 1, c_wrapper_Shape_tag_size = 2,";
    static constexpr std::string_view g_shape_members = "c_wrapper_Shape_tag tag; union { float circle; int size; } value;";

    TEST_CASE("A struct like a tagged union without its comment stays a struct", "[C_header_importer][Tagged_union]")
    {
        std::optional<iris::Module> const with_comment = import_through_wrapper_header("tagged_union_comment", create_tagged_union_header(g_shape_comment, g_shape_values, g_shape_members), "");
        REQUIRE(with_comment.has_value());
        CHECK(find_imported_tagged_union(with_comment.value(), "Shape").member_names.size() == 3);

        std::optional<iris::Module> const without_comment = import_through_wrapper_header("tagged_union_no_comment", create_tagged_union_header("", g_shape_values, g_shape_members), "");
        REQUIRE(without_comment.has_value());
        CHECK(without_comment->export_declarations.tagged_union_declarations.empty());
        CHECK(without_comment->internal_declarations.tagged_union_declarations.empty());
        CHECK(iris::c::find_struct_declaration(without_comment.value(), "c_wrapper_Shape").member_types.size() == 2);
    }

    TEST_CASE("A tagged union that was edited in its header is an error", "[C_header_importer][Tagged_union]")
    {
        struct Edited_header
        {
            std::string_view comment = g_shape_comment;
            std::string_view enum_values = g_shape_values;
            std::string_view members = g_shape_members;
            std::string_view difference;
        };

        std::array<Edited_header, 10> const headers
        {{
            { .comment = "/** IRIS_META v=1 module=c.wrapper name=Shape kind=tagged_union */", .difference = "the comment is not valid" },
            { .comment = "/** IRIS_META v=1 module=c.wrapper name=Shape kind=tagged_union data=Shape_tag */", .difference = "the comment is not valid" },
            { .comment = "/** IRIS_META v=1 module=c.wrapper name=Shape kind=tagged_union data=Shape_tag { none; circle: Float64; size: Int32; } */", .difference = "the type of 'circle' is not the same" },
            { .enum_values = "c_wrapper_Shape_tag_none = 0, c_wrapper_Shape_tag_circle = 1,", .difference = "the enum 'c_wrapper_Shape_tag' has 2 values instead of 3" },
            { .enum_values = "c_wrapper_Shape_tag_none = 0, c_wrapper_Shape_tag_circle = 1, c_wrapper_Shape_tag_box = 2,", .difference = "the comment has no member for the value 'c_wrapper_Shape_tag_box'" },
            { .members = "c_wrapper_Shape_tag tag; int extra; union { float circle; int size; } value;", .difference = "it needs the members 'tag' and 'value'" },
            { .members = "int tag; union { float circle; int size; } value;", .difference = "'tag' is not an enum" },
            { .members = "c_wrapper_Shape_tag tag; union { float circle; int64_t size; } value;", .difference = "the type of 'size' is not the same" },
            { .members = "c_wrapper_Shape_tag tag; union { int size; float circle; } value;", .difference = "member 1 of 'value' is not 'circle'" },
            { .members = "c_wrapper_Shape_tag tag; union { float circle; int size; int more; } value;", .difference = "'value' has 3 members instead of 2" },
        }};

        for (Edited_header const& header : headers)
        {
            CAPTURE(header.difference);
            std::string message;
            try
            {
                import_through_wrapper_header("tagged_union_edited", create_tagged_union_header(header.comment, header.enum_values, header.members), "");
            }
            catch (std::exception const& error)
            {
                message = error.what();
            }

            CAPTURE(message);
            CHECK(message.contains(std::format("The struct 'c_wrapper_Shape' does not match the tagged union 'c.wrapper.Shape' in its IRIS_META comment: {}.", header.difference)));
        }
    }

    TEST_CASE("Vectors are imported as Simd", "[C_header_importer][Simd]")
    {
        std::string_view const source = R"(module my_library.shapes;

export struct Particle
{
    position: Simd::<Float32, 4> = {};
    cells: Simd::<Int32, 8> = {};
}

export function move_right(position: Simd::<Float32, 4>) -> (result: Simd::<Float32, 4>);
)";

        iris::Module const header_module = export_and_import("simd_round_trip", source, g_geometry_source);

        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(source, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        CHECK(iris::c::find_struct_declaration(header_module, "Particle").member_types == core_module->export_declarations.struct_declarations[0].member_types);

        iris::Function_type const& expected = core_module->export_declarations.function_declarations[0].type;
        iris::Function_type const& actual = iris::c::find_function_declaration(header_module, "move_right").type;
        CHECK(actual.input_parameter_types == expected.input_parameter_types);
        CHECK(actual.output_parameter_types == expected.output_parameter_types);
    }

    // The import fails if clang has an error or a warning, so this also checks that the header is valid C.
    TEST_CASE("Exported headers with slices, arrays and recursive types are valid", "[C_header_importer][Array_slice]")
    {
        iris::Module const header_module = export_and_import("slices_round_trip", R"(module my_library.shapes;

import my_library.geometry as geometry;

export enum Kind
{
    Circle,
}

export struct Node
{
    children: Array_slice::<Node> = {};
    later: Array_slice::<Later> = {};
    maybe_later: Array_slice::<Optional::<Later>> = {};
    pair: Array_slice::<*Later> = {};
}

export struct Later
{
    half: Float16 = 0.0f16;
    grid: Constant_array::<Constant_array::<Int32, 2>, 3> = {};
    names: Constant_array::<Optional::<*Int32>, 2> = {};
}

export function take_1(a: Array_slice::<Float16>, b: Array_slice::<Float32>, c: Array_slice::<Float64>, d: Array_slice::<Bool>, e: Array_slice::<Byte>) -> ();
export function take_2(a: Array_slice::<C_bool>, b: Array_slice::<C_char>, c: Array_slice::<C_int>, d: Array_slice::<C_string>, e: Array_slice::<String_view>, f: Array_slice::<Decimal2>) -> ();
export function take_3(a: Array_slice::<*Int32>, b: Array_slice::<*mutable Node>, c: Array_slice::<Array_slice::<Int32>>, d: Array_slice::<Optional::<Int32>>, e: Array_slice::<Constant_array::<Int32, 2>>) -> ();
export function take_4(a: Array_slice::<Kind>, b: Array_slice::<Node>, c: Array_slice::<geometry.Box>, d: Array_slice::<Optional::<*Node>>, e: Array_slice::<Fixed_capacity_array::<Node, 2>>) -> (result: Array_slice::<Uint8>);
)", g_geometry_source);

        for (std::string_view const name : { "take_1", "take_2", "take_3", "take_4" })
            iris::c::find_function_declaration(header_module, name);

        iris::Struct_declaration const& later = iris::c::find_struct_declaration(header_module, "Later");
        REQUIRE(later.member_types.size() == 3);
        iris::Constant_array_type const& grid = std::get<iris::Constant_array_type>(later.member_types[1].data);
        CHECK(grid.size == 3);
        CHECK(std::get<iris::Constant_array_type>(grid.value_type[0].data).size == 2);
    }

    TEST_CASE("Aliases keep their names when an exported header is imported", "[C_header_importer][Alias]")
    {
        iris::Module const header_module = export_and_import("alias_round_trip", R"(module my_library.shapes;

import my_library.geometry as geometry;

export using Id = Uint32;
export using Numbers = Constant_array::<Int32, 4>;
export using Box_pointer = *geometry.Box;
export using Callback = function<(id: Id, node: *Node) -> (result: Id)>;

export struct Node
{
    id: Id = 0u32;
    numbers: Numbers = {};
}

export function get_id(node: *Node, callback: Callback) -> (id: Id);
)", g_geometry_source);

        auto const find_alias = [&](std::string_view const name) -> iris::Alias_type_declaration const&
        {
            std::pmr::vector<iris::Alias_type_declaration> const& declarations = header_module.export_declarations.alias_type_declarations;
            auto const location = std::ranges::find_if(declarations, [&](iris::Alias_type_declaration const& declaration) -> bool { return declaration.name == name; });
            CAPTURE(name);
            REQUIRE(location != declarations.end());
            return *location;
        };

        iris::Type_reference const id_type = iris::create_custom_type_reference("my_library.shapes", "Id");
        CHECK(find_alias("Id").type[0] == iris::create_integer_type_type_reference(32, false));
        CHECK(std::get<iris::Constant_array_type>(find_alias("Numbers").type[0].data).size == 4);
        CHECK(std::get<iris::Pointer_type>(find_alias("Box_pointer").type[0].data).element_type[0] == iris::create_custom_type_reference("my_library.geometry", "Box"));
        CHECK(std::get<iris::Function_pointer_type>(find_alias("Callback").type[0].data).type.input_parameter_types[0] == id_type);

        iris::Struct_declaration const& node = iris::c::find_struct_declaration(header_module, "Node");
        CHECK(node.member_types[0] == id_type);
        CHECK(node.member_types[1] == iris::create_custom_type_reference("my_library.shapes", "Numbers"));

        iris::Function_declaration const& get_id = iris::c::find_function_declaration(header_module, "get_id");
        CHECK(get_id.type.input_parameter_types[1] == iris::create_custom_type_reference("my_library.shapes", "Callback"));
        CHECK(get_id.type.output_parameter_types[0] == id_type);
    }

    TEST_CASE("Exported functions can use the aliases of a C header", "[C_header_importer][Alias]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "c_aliases";
        std::filesystem::create_directories(root_directory_path);
        std::filesystem::path const header_path = root_directory_path / "library.h";
        iris::common::write_to_file(header_path, "typedef __builtin_va_list My_list;\ntypedef void Nothing;\ntypedef unsigned int Flags;\n");

        std::optional<iris::Module> const library_module = iris::c::import_header("c.library", header_path, {});
        REQUIRE(library_module.has_value());

        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(R"(module app;

import c.library as library;

export using Flags = library.Flags;

export function f(list: *library.My_list, nothing: *library.Nothing, flags: Flags) -> ();
)", std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        iris::Declaration_database declaration_database = iris::create_declaration_database();
        iris::add_declarations(declaration_database, library_module.value());
        iris::add_declarations(declaration_database, core_module.value());

        Exported_c_header const header = export_module_as_c_header(core_module.value(), declaration_database, { { "c.library", header_path } }, root_directory_path, {}, {});
        CAPTURE(header.content);
        CHECK(header.content.contains("typedef Flags app_Flags;\n"));
        CHECK(header.content.contains("app_f(My_list const* IRIS_NONNULL list, Nothing const* IRIS_NONNULL nothing, app_Flags flags);"));
    }

    TEST_CASE("Slices, optionals and arrays keep their types when an exported header is imported", "[C_header_importer][Array_slice][Optional]")
    {
        std::string_view const source = R"(module my_library.shapes;

import my_library.geometry as geometry;

export using Boxes = Array_slice::<mutable geometry.Box>;
export using Id = Uint32;
export using Visit = function<(items: Array_slice::<mutable Int32>, count: Optional::<Int32>) -> (result: Array_slice::<Id>)>;

export enum Kind
{
    Circle,
}

export struct Node
{
    children: Array_slice::<Node> = {};
    later: Array_slice::<mutable Later> = {};
    maybe_later: Optional::<*Optional::<Later>> = {};
    next: *mutable Later = null;
    owned_items: Array_slice::<owned Int32> = {};
    rows: Array_slice::<Array_slice::<mutable Int32>> = {};
    kinds: Array_slice::<Kind> = {};
    kind: Optional::<Kind> = {};
    grid: Constant_array::<Optional::<Int32>, 3> = {};
    boxes: Boxes = {};
}

export struct Later
{
    nodes: Fixed_capacity_array::<Int32, 4> = {};
    pointers: Fixed_capacity_array::<Optional::<*Node>, 2> = {};
    names: Array_slice::<C_string> = {};
    name: Optional::<C_string> = {};
}

export union Payload
{
    items: Array_slice::<mutable Float32>;
    count: Optional::<Float32>;
}

export function f_1(a: Array_slice::<Float32>, b: Array_slice::<mutable Float32>, c: Array_slice::<*Node>, d: Array_slice::<*mutable Node>, e: Array_slice::<Constant_array::<Int32, 2>>) -> (result: Array_slice::<mutable Node>);
export function f_2(a: Optional::<Node>, b: Fixed_capacity_array::<geometry.Box, 2>, c: Array_slice::<Id>, d: Visit, e: *Array_slice::<mutable Kind>) -> (result: Optional::<Array_slice::<mutable Int32>>);
)";

        iris::Module const header_module = export_and_import("builtin_types_round_trip", source, g_geometry_source);
        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(source, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        auto const check_types = [&](std::string_view const name, std::span<iris::Type_reference const> const types, std::span<iris::Type_reference const> const expected_types) -> void
        {
            CAPTURE(name);
            REQUIRE(!types.empty());
            REQUIRE(types.size() == expected_types.size());
            for (std::size_t index = 0; index < types.size(); ++index)
            {
                CAPTURE(index);
                std::string const type = std::string{iris::format_type_reference({}, types[index], {}, {})};
                std::string const expected_type = std::string{iris::format_type_reference({}, expected_types[index], {}, {})};
                CHECK(type == expected_type);
                CHECK(types[index] == expected_types[index]);
            }
        };

        for (iris::Struct_declaration const& declaration : core_module->export_declarations.struct_declarations)
            check_types(declaration.name, iris::c::find_struct_declaration(header_module, declaration.name).member_types, declaration.member_types);

        for (iris::Union_declaration const& declaration : core_module->export_declarations.union_declarations)
            check_types(declaration.name, iris::c::find_union_declaration(header_module, declaration.name).member_types, declaration.member_types);

        for (iris::Function_declaration const& declaration : core_module->export_declarations.function_declarations)
        {
            iris::Function_type const& type = iris::c::find_function_declaration(header_module, declaration.name).type;
            check_types(declaration.name, type.input_parameter_types, declaration.type.input_parameter_types);
            check_types(declaration.name, type.output_parameter_types, declaration.type.output_parameter_types);
        }

        for (iris::Alias_type_declaration const& declaration : core_module->export_declarations.alias_type_declarations)
        {
            std::pmr::vector<iris::Alias_type_declaration> const& aliases = header_module.export_declarations.alias_type_declarations;
            auto const location = std::ranges::find_if(aliases, [&](iris::Alias_type_declaration const& alias) -> bool { return alias.name == declaration.name; });
            REQUIRE(location != aliases.end());
            check_types(declaration.name, location->type, declaration.type);
        }

        // Only the definition of Later is left.
        for (iris::Forward_declaration const& declaration : header_module.export_declarations.forward_declarations)
            CHECK(!declaration.name.contains("Later"));
    }

    TEST_CASE("Handwritten declarations keep the structs of slices and optionals", "[C_header_importer][Array_slice][Optional]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "handwritten_slices";
        std::filesystem::create_directories(root_directory_path);
        std::filesystem::path const header_path = root_directory_path / "library.h";
        iris::common::write_to_file(header_path, R"(
struct Array_slice_Float32 { float* data; unsigned long long size; };
struct Optional_Float32 { float value; _Bool has_value; };

void handwritten(struct Array_slice_Float32 a, struct Optional_Float32 b);

/** IRIS_META v=1 module=c.library name=from_iris kind=function mutable_slices=a */
void from_iris(struct Array_slice_Float32 a, struct Optional_Float32 b);
)");

        std::optional<iris::Module> const header_module = iris::c::import_header("c.library", header_path, {});
        REQUIRE(header_module.has_value());

        iris::Function_type const& handwritten = iris::c::find_function_declaration(header_module.value(), "handwritten").type;
        CHECK(handwritten.input_parameter_types[0] == iris::create_custom_type_reference("c.library", "Array_slice_Float32"));
        CHECK(handwritten.input_parameter_types[1] == iris::create_custom_type_reference("c.library", "Optional_Float32"));

        iris::Function_type const& from_iris = iris::c::find_function_declaration(header_module.value(), "from_iris").type;
        iris::Array_slice_type const& slice = std::get<iris::Array_slice_type>(from_iris.input_parameter_types[0].data);
        CHECK(slice.is_mutable);
        CHECK(!slice.is_owned);
        CHECK(std::holds_alternative<iris::Optional_type>(from_iris.input_parameter_types[1].data));
    }

    TEST_CASE("Lambdas keep their types when an exported header is imported", "[C_header_importer][Lambda]")
    {
        std::string_view const source = R"(module my_library.shapes;

import my_library.geometry as geometry;

export enum Kind
{
    Circle,
}

export lambda Measure(
    box: geometry.Box,
    boxes: *mutable geometry.Box,
    values: Constant_array::<Float32, 2>,
    points: Fixed_capacity_array::<Int32, 4>,
    node: Optional::<*geometry.Box>,
    slice: Array_slice::<mutable Int32>
) -> (kind: Kind);
)";

        iris::Module const header_module = export_and_import("lambda_round_trip", source, g_geometry_source);

        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(source, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());
        iris::Lambda_declaration const& expected = core_module->export_declarations.lambda_declarations[0];

        auto const& all_lambdas = header_module.export_declarations.lambda_declarations.empty() ? header_module.internal_declarations.lambda_declarations : header_module.export_declarations.lambda_declarations;
        auto const actual = std::find_if(all_lambdas.begin(), all_lambdas.end(), [](iris::Lambda_declaration const& value) -> bool { return value.name == "Measure"; });
        REQUIRE(actual != all_lambdas.end());

        CHECK(actual->input_parameter_names == expected.input_parameter_names);
        CHECK(actual->input_parameter_types == expected.input_parameter_types);
        CHECK(actual->output_parameter_names == expected.output_parameter_names);
        CHECK(actual->output_parameter_types == expected.output_parameter_types);
    }

    TEST_CASE("Import C header with IRIS_META lambda comment creates Lambda_declaration", "[C_header_importer][Lambda]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "lambda_import_with_metadata";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
/** IRIS_META v=1 module=c.comparator name=Comparator kind=lambda data=(a: Int32, b: Int32) -> (result: Int32) */
struct my_namespace_Comparator
{
    int32_t (*function_pointer)(int32_t a, int32_t b, void* user_data);
    void* user_data;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "comparator.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.comparator", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        // Verify the Lambda_declaration was created in internal declarations
        iris::Lambda_declaration const& lambda = iris::c::find_lambda_declaration(header_module, "Comparator");

        CHECK(lambda.name == "Comparator");
        REQUIRE(lambda.unique_name.has_value());
        CHECK(lambda.unique_name.value() == "Comparator");

        // Verify input parameter types
        REQUIRE(lambda.input_parameter_types.size() == 2);
        CHECK(lambda.input_parameter_types[0] == iris::create_integer_type_type_reference(32, true));
        CHECK(lambda.input_parameter_types[1] == iris::create_integer_type_type_reference(32, true));

        // Verify output parameter types
        REQUIRE(lambda.output_parameter_types.size() == 1);
        CHECK(lambda.output_parameter_types[0] == iris::create_integer_type_type_reference(32, true));

        // Verify input parameter names
        REQUIRE(lambda.input_parameter_names.size() == 2);
        CHECK(lambda.input_parameter_names[0] == "a");
        CHECK(lambda.input_parameter_names[1] == "b");

        // Verify output parameter names
        REQUIRE(lambda.output_parameter_names.size() == 1);
        CHECK(lambda.output_parameter_names[0] == "result");
    }

    TEST_CASE("Import C header with IRIS_META lambda comment - lambda with no parameters", "[C_header_importer][Lambda]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "lambda_import_no_params";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
/** IRIS_META v=1 module=c.callback name=Callback kind=lambda data=() -> () */
struct my_namespace_Callback
{
    void (*function_pointer)(void* user_data);
    void* user_data;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "callback.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.callback", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        iris::Lambda_declaration const& lambda = iris::c::find_lambda_declaration(header_module, "Callback");

        CHECK(lambda.name == "Callback");

        // Verify no input parameters
        CHECK(lambda.input_parameter_types.empty());
        CHECK(lambda.input_parameter_names.empty());

        // Verify no output parameters
        CHECK(lambda.output_parameter_types.empty());
        CHECK(lambda.output_parameter_names.empty());
    }

    TEST_CASE("Import C header with IRIS_META lambda comment - multiple lambdas", "[C_header_importer][Lambda]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "lambda_import_multiple";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
/** IRIS_META v=1 module=c.comparator name=Comparator kind=lambda data=(a: Int32, b: Int32) -> (result: Int32) */
struct my_namespace_Comparator
{
    int32_t (*function_pointer)(int32_t a, int32_t b, void* user_data);
    void* user_data;
};

/** IRIS_META v=1 module=c.predicate name=Predicate kind=lambda data=(value: Float32) -> (result: Bool) */
struct my_namespace_Predicate
{
    bool (*function_pointer)(float value, void* user_data);
    void* user_data;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "lambdas.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.lambdas", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        // Verify both lambdas were created
        REQUIRE(header_module.internal_declarations.lambda_declarations.size() == 2);

        iris::Lambda_declaration const& comparator = iris::c::find_lambda_declaration(header_module, "Comparator");
        CHECK(comparator.name == "Comparator");
        CHECK(comparator.input_parameter_types.size() == 2);
        CHECK(comparator.output_parameter_types.size() == 1);

        iris::Lambda_declaration const& predicate = iris::c::find_lambda_declaration(header_module, "Predicate");
        CHECK(predicate.name == "Predicate");
        CHECK(predicate.input_parameter_types.size() == 1);
        CHECK(predicate.output_parameter_types.size() == 1);
    }

    static std::optional<iris::Module> import_through_wrapper_header(std::string_view const directory_name, std::string_view const header_content, std::string_view const wrapper_prefix)
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / directory_name;
        std::filesystem::create_directories(root_directory_path);
        iris::common::write_to_file(root_directory_path / "included.h", header_content);

        std::filesystem::path const wrapper_file_path = root_directory_path / "wrapper.h";
        iris::common::write_to_file(wrapper_file_path, std::format("{}#include \"included.h\"\n", wrapper_prefix));

        std::pmr::vector<std::filesystem::path> include_directories = iris::common::get_default_header_search_directories();
        include_directories.push_back(iris::common::get_builtin_include_directory());

        iris::c::Options const options
        {
            .include_directories = include_directories,
            .allow_errors = false,
        };

        return iris::c::import_header("c.wrapper", wrapper_file_path, options);
    }

    // clang only warns about pointers without nullability in headers that another one includes.
    TEST_CASE("A header that annotates only some pointers is imported through another header", "[C_header_importer][Optional]")
    {
        std::optional<iris::Module> const header_module = import_through_wrapper_header("nullability_mixed", R"(
struct Allocator
{
    void* _Nonnull allocator;
    void* plain;
    void (*run)(void* _Nonnull data);
};
)", "");
        REQUIRE(header_module.has_value());

        iris::Struct_declaration const& allocator = iris::c::find_struct_declaration(header_module.value(), "Allocator");
        REQUIRE(allocator.member_types.size() == 3);
        CHECK(iris::is_pointer(allocator.member_types[0]));
        CHECK(iris::is_optional_represented_as_pointer(allocator.member_types[1]));
        CHECK(std::holds_alternative<iris::Function_pointer_type>(allocator.member_types[2].data));
    }

    TEST_CASE("An exported header annotates every pointer", "[C_header_importer][Optional]")
    {
        std::string_view const source = R"(module my_module;

export struct Allocator
{
    allocator: *mutable Void = null;
    parent: Optional::<*Allocator> = null;
    allocate: function<(data: *mutable Void, size: Uint64) -> (memory: *mutable Void)> = null;
    release: function<(memory: *mutable Void) -> ()> = null;
    sizes: Array_slice::<Uint64> = {};
}

export lambda Comparator(a: *Int32, b: *Int32) -> (result: Int32);

export function_constructor make(Value_type: Type)
{
    return function(value: Value_type) -> ()
    {
    };
}

export var instance = make::<Float32>;

export function find(allocator: *Allocator, values: Any_type) -> (result: Optional::<*Allocator>);
)";

        std::optional<iris::Module> const core_module = iris::parser::parse_and_convert_to_module(source, std::nullopt, {}, {});
        REQUIRE(core_module.has_value());

        iris::Declaration_database declaration_database = iris::create_declaration_database();
        iris::add_declarations(declaration_database, core_module.value());

        Exported_c_header const exported_c_header = export_module_as_c_header(core_module.value(), declaration_database, {}, "build/include", {}, {});
        CAPTURE(exported_c_header.content);

        // The importer turns the warning off, so turn it on again to find pointers without nullability.
        std::optional<iris::Module> const header_module = import_through_wrapper_header(
            "nullability_exported",
            exported_c_header.content,
            "#pragma clang diagnostic warning \"-Wnullability-completeness\"\n"
        );
        REQUIRE(header_module.has_value());

        iris::Struct_declaration const& allocator = iris::c::find_struct_declaration(header_module.value(), "Allocator");
        REQUIRE(allocator.member_types.size() == 5);
        CHECK(iris::is_pointer(allocator.member_types[0]));
        CHECK(iris::is_optional_represented_as_pointer(allocator.member_types[1]));
        CHECK(std::holds_alternative<iris::Function_pointer_type>(allocator.member_types[2].data));
        CHECK(std::holds_alternative<iris::Function_pointer_type>(allocator.member_types[3].data));

        iris::Struct_declaration const& slice = iris::c::find_struct_declaration(header_module.value(), "Array_slice_my_module_Allocator");
        REQUIRE(slice.member_types.size() == 2);
        CHECK(iris::is_optional_represented_as_pointer(slice.member_types[0]));

        iris::Lambda_declaration const& lambda = iris::c::find_lambda_declaration(header_module.value(), "Comparator");
        CHECK(lambda.input_parameter_types.size() == 2);
        CHECK(lambda.output_parameter_types.size() == 1);
    }

    TEST_CASE("Import C header without IRIS_META lambda comment treats struct as regular struct", "[C_header_importer][Lambda]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "lambda_import_no_metadata";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct Comparator
{
    int32_t (*function_pointer)(int32_t a, int32_t b, void* user_data);
    void* user_data;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "comparator.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.comparator", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        // Verify no Lambda_declaration was created
        CHECK(header_module.internal_declarations.lambda_declarations.empty());

        // Verify the struct was imported as a regular struct
        iris::Struct_declaration const& struct_decl = iris::c::find_struct_declaration(header_module, "Comparator");
        CHECK(struct_decl.name == "Comparator");
        CHECK(struct_decl.member_names.size() == 2);
        CHECK(struct_decl.member_names[0] == "function_pointer");
        CHECK(struct_decl.member_names[1] == "user_data");
    }

    TEST_CASE("Import C header with lambda-like struct but no IRIS_META lambda comment does not create Lambda_declaration", "[C_header_importer][Lambda]")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "lambda_import_no_metadata_2";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
struct my_namespace_Comparator
{
    int32_t (*function_pointer)(int32_t a, int32_t b, void* user_data);
    void* user_data;
};
)";

        std::filesystem::path const header_file_path = root_directory_path / "comparator.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module_optional = iris::c::import_header("c.comparator", header_file_path, {});
        REQUIRE(header_module_optional.has_value());
        iris::Module const& header_module = header_module_optional.value();

        CHECK(header_module.source_file_path == header_file_path);

        // Verify no Lambda_declaration was created despite the struct matching the lambda pattern
        CHECK(header_module.internal_declarations.lambda_declarations.empty());

        // Verify struct is imported as regular struct
        REQUIRE(header_module.export_declarations.struct_declarations.size() == 1);
        CHECK(header_module.export_declarations.struct_declarations[0].name == "my_namespace_Comparator");
    }

    TEST_CASE("Imports lifetimebound as a dependency of the result")
    {
        std::filesystem::path const root_directory_path = std::filesystem::temp_directory_path() / "c_header_importer" / "lifetimebound";
        std::filesystem::create_directories(root_directory_path);

        std::string const header_content = R"(
#define LIFETIMEBOUND __attribute__((lifetimebound))

int* pick(int* a LIFETIMEBOUND, int* b, int* __attribute__((lifetimebound)));
int* trusted(int* a, int* b __attribute__((annotate("other"))));
)";

        std::filesystem::path const header_file_path = root_directory_path / "lifetimebound.h";
        iris::common::write_to_file(header_file_path, header_content);

        std::optional<iris::Module> const header_module = iris::c::import_header("c.lifetimebound", header_file_path, {});
        REQUIRE(header_module.has_value());
        REQUIRE(header_module->export_declarations.function_declarations.size() == 2);

        iris::Function_declaration const& pick = header_module->export_declarations.function_declarations[0];
        REQUIRE(pick.dependencies.size() == 1);
        CHECK(pick.dependencies[0].output_parameter_name == "result");
        CHECK(!pick.dependencies[0].is_independent);
        CHECK(pick.dependencies[0].inputs == std::pmr::vector<iris::Function_dependency_input>{ { .parameter_name = "a" }, { .parameter_name = "parameter_2" } });

        CHECK(header_module->export_declarations.function_declarations[1].dependencies.empty());
    }
}
