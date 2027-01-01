module;

#include <charconv>

module iris.core;

import std;

import iris.common;

namespace iris
{
    std::optional<Memory_safety_level> parse_memory_safety_level(std::string_view const value)
    {
        if (value == "checked")
            return Memory_safety_level::Checked;
        if (value == "warn")
            return Memory_safety_level::Warn;
        if (value == "unchecked")
            return Memory_safety_level::Unchecked;
        return std::nullopt;
    }

    std::string_view memory_safety_level_to_string(Memory_safety_level const value)
    {
        switch (value)
        {
            case Memory_safety_level::Checked:
                return "checked";
            case Memory_safety_level::Warn:
                return "warn";
            case Memory_safety_level::Unchecked:
                return "unchecked";
        }

        return "checked";
    }

    // Comparison operator for sorting Source_range_location objects
    bool operator<(Source_range_location const& lhs, Source_range_location const& rhs) noexcept
    {
        // First, compare by file path
        if (lhs.file_path != rhs.file_path)
            return lhs.file_path < rhs.file_path;

        // If file paths are equal, compare by start line
        if (lhs.range.start.line != rhs.range.start.line)
            return lhs.range.start.line < rhs.range.start.line;

        // If start lines are equal, compare by start column
        return lhs.range.start.column < rhs.range.start.column;
    }

    Source_range create_source_range(
        std::uint32_t const start_line,
        std::uint32_t const start_column,
        std::uint32_t const end_line,
        std::uint32_t const end_column
    )
    {
        return Source_range
        {
            .start = { start_line, start_column },
            .end = { end_line, end_column }
        };
    }

    std::optional<iris::Source_range> create_sub_source_range(
        std::optional<iris::Source_range> const& source_range,
        std::uint32_t const start_index,
        std::uint32_t const count
    )
    {
        if (!source_range.has_value())
            return std::nullopt;

        iris::Source_range const& original_source_range = source_range.value();

        return iris::Source_range
        {
            .start = {
                .line = original_source_range.start.line,
                .column = original_source_range.start.column + start_index
            },
            .end = {
                .line = original_source_range.start.line,
                .column = original_source_range.start.column + start_index + count
            }
        };
    }

    Source_range_location create_source_range_location(
        std::optional<std::filesystem::path> const& file_path,
        std::uint32_t const start_line,
        std::uint32_t const start_column,
        std::uint32_t const end_line,
        std::uint32_t const end_column
    )
    {
        return Source_range_location
        {
            .file_path = file_path.has_value() && !file_path->empty() ? file_path : std::optional<std::filesystem::path>{std::nullopt},
            .range = create_source_range(start_line, start_column, end_line, end_column),
        };
    }

    bool range_contains_position(
        iris::Source_range const& range,
        iris::Source_position const& position
    )
    {
        if (position.line < range.start.line || (position.line == range.start.line && position.column < range.start.column))
            return false;

        if (position.line > range.end.line || (position.line == range.end.line && position.column >= range.end.column))
            return false;

        return true;
    }

    bool range_contains_position_inclusive(
        iris::Source_range const& range,
        iris::Source_position const& position
    )
    {
        if (position.line < range.start.line || (position.line == range.start.line && position.column < range.start.column))
            return false;

        if (position.line > range.end.line || (position.line == range.end.line && position.column > range.end.column))
            return false;

        return true;
    }

    
    bool is_bit_shift_binary_operation(iris::Binary_operation const operation)
    {
        switch (operation)
        {
            case iris::Binary_operation::Bit_shift_left:
            case iris::Binary_operation::Bit_shift_right:
                return true;
            default:
                return false;
        }
    }
    
    bool is_bitwise_binary_operation(iris::Binary_operation const operation)
    {
        switch (operation)
        {
            case iris::Binary_operation::Bitwise_and:
            case iris::Binary_operation::Bitwise_or:
            case iris::Binary_operation::Bitwise_xor:
                return true;
            default:
                return false;
        }
    }

    bool is_equality_binary_operation(iris::Binary_operation const operation)
    {
        switch (operation)
        {
            case iris::Binary_operation::Equal:
            case iris::Binary_operation::Not_equal:
                return true;
            default:
                return false;
        }
    }

    bool is_comparison_binary_operation(iris::Binary_operation const operation)
    {
        switch (operation)
        {
            case iris::Binary_operation::Less_than:
            case iris::Binary_operation::Less_than_or_equal_to:
            case iris::Binary_operation::Greater_than:
            case iris::Binary_operation::Greater_than_or_equal_to:
                return true;
            default:
                return false;
        }
    }

    bool is_logical_binary_operation(iris::Binary_operation const operation)
    {
        switch (operation)
        {
            case iris::Binary_operation::Logical_and:
            case iris::Binary_operation::Logical_or:
                return true;
            default:
                return false;
        }
    }

    
    bool is_numeric_binary_operation(iris::Binary_operation const operation)
    {
        switch (operation)
        {
            case iris::Binary_operation::Add:
            case iris::Binary_operation::Subtract:
            case iris::Binary_operation::Multiply:
            case iris::Binary_operation::Divide:
            case iris::Binary_operation::Modulus:
                return true;
            default:
                return false;
        }
    }

    iris::Module const& find_module(
        iris::Module const& core_module,
        std::pmr::unordered_map<std::pmr::string, iris::Module> const& core_module_dependencies,
        std::string_view const name
    )
    {
        if (core_module.name == name)
            return core_module;

        auto const location = core_module_dependencies.find(name.data());
        if (location != core_module_dependencies.end())
            return location->second;

        iris::common::print_message_and_exit(std::format("Could not find module '{}'", name));
        std::unreachable();
    }

    std::string_view find_module_name(
        iris::Module const& core_module,
        iris::Module_reference const& module_reference
    )
    {
        return module_reference.name;
    }

    Custom_type_reference const* find_declaration_type_reference(
        Type_reference const& type_reference
    )
    {
        if (std::holds_alternative<Custom_type_reference>(type_reference.data))
        {
            Custom_type_reference const& custom_type_reference = std::get<Custom_type_reference>(type_reference.data);
            return &custom_type_reference;
        }
        else if (std::holds_alternative<Type_instance>(type_reference.data))
        {
            Type_instance const& type_instance = std::get<Type_instance>(type_reference.data);
            return &type_instance.type_constructor;
        }

        return nullptr;
    }

    template<typename T>
    concept Has_name = requires(T a)
    {
        { a.name } -> std::convertible_to<std::pmr::string>;
    };

    template<Has_name Type>
    Type const* get_value(
        std::string_view const name,
        std::span<Type const> const values
    )
    {
        auto const location = std::find_if(values.begin(), values.end(), [name](Type const& value) { return value.name == name; });
        return location != values.end() ? *location : nullptr;
    }

    template<Has_name Type>
    std::optional<Type const*> get_value(
        std::string_view const name,
        std::pmr::vector<Type> const& span_0,
        std::pmr::vector<Type> const& span_1,
        std::pmr::deque<Type> const& span_2
    )
    {
        auto const find_declaration = [name](Type const& declaration) -> bool { return declaration.name == name; };

        {
            auto const location = std::find_if(span_0.begin(), span_0.end(), find_declaration);
            if (location != span_0.end())
                return &(*location);
        }

        {
            auto const location = std::find_if(span_1.begin(), span_1.end(), find_declaration);
            if (location != span_1.end())
                return &(*location);
        }

        {
            auto const location = std::find_if(span_2.begin(), span_2.end(), find_declaration);
            if (location != span_2.end())
                return &(*location);
        }

        return std::nullopt;
    }

    std::optional<Alias_type_declaration const*> find_alias_type_declaration(iris::Module const& module, std::string_view const name)
    {
        return get_value(name, module.export_declarations.alias_type_declarations, module.internal_declarations.alias_type_declarations, {});
    }

    std::optional<Enum_declaration const*> find_enum_declaration(iris::Module const& module, std::string_view const name)
    {
        return get_value(name, module.export_declarations.enum_declarations, module.internal_declarations.enum_declarations, {});
    }

    std::optional<Forward_declaration const*> find_forward_declaration(iris::Module const& module, std::string_view const name)
    {
        return get_value(name, module.export_declarations.forward_declarations, module.internal_declarations.forward_declarations, {});
    }

    std::optional<Global_variable_declaration const*> find_global_variable_declaration(iris::Module const& module, std::string_view name)
    {
        return get_value(name, module.export_declarations.global_variable_declarations, module.internal_declarations.global_variable_declarations, {});
    }

    std::optional<Function_declaration const*> find_function_declaration(iris::Module const& module, std::string_view const name)
    {
        return get_value(name, module.export_declarations.function_declarations, module.internal_declarations.function_declarations, module.instanced_declarations.function_declarations);
    }

    std::optional<Function_definition const*> find_function_definition(Module const& module, std::string_view name)
    {
        return get_value(name, {}, {}, module.definitions.function_definitions);
    }

    std::optional<Lambda_declaration const*> find_lambda_declaration(iris::Module const& module, std::string_view const name)
    {
        return get_value(name, module.export_declarations.lambda_declarations, module.internal_declarations.lambda_declarations, {});
    }

    std::optional<Struct_declaration const*> find_struct_declaration(iris::Module const& module, std::string_view const name)
    {
        return get_value(name, module.export_declarations.struct_declarations, module.internal_declarations.struct_declarations, module.instanced_declarations.struct_declarations);
    }

    std::optional<Union_declaration const*> find_union_declaration(iris::Module const& module, std::string_view const name)
    {
        return get_value(name, module.export_declarations.union_declarations, module.internal_declarations.union_declarations, module.instanced_declarations.union_declarations);
    }

    std::optional<Tagged_union_declaration const*> find_tagged_union_declaration(iris::Module const& module, std::string_view const name)
    {
        return get_value(name, module.export_declarations.tagged_union_declarations, module.internal_declarations.tagged_union_declarations, module.instanced_declarations.tagged_union_declarations);
    }

    void add_import_usage(
        iris::Module_dependencies& dependencies,
        std::string_view const module_name,
        std::string_view const usage
    )
    {
        if (module_name.empty())
            return;

        auto const location = std::find_if(
            dependencies.alias_imports.begin(),
            dependencies.alias_imports.end(),
            [&](Import_module_with_alias const& import_alias) -> bool { return import_alias.module_name == module_name; }
        );
        if (location != dependencies.alias_imports.end())
        {
            Import_module_with_alias& import_alias = *location;

            auto const usage_location = std::find(
                import_alias.usages.begin(),
                import_alias.usages.end(),
                usage
            );
            if (usage_location == import_alias.usages.end())
                import_alias.usages.push_back(std::pmr::string{ usage });
        }
        else
        {
            std::pmr::string alias = std::pmr::string{module_name};
            std::replace(alias.begin(), alias.end(), '.', '_');

            dependencies.alias_imports.push_back({
                .module_name = std::pmr::string{module_name},
                .alias = std::move(alias),
                .usages = { std::pmr::string{usage} },
            });
        }
    }

    void add_import_usage_with_alias(
        iris::Module_dependencies& dependencies,
        std::string_view const alias,
        std::string_view const usage
    )
    {
        iris::Import_module_with_alias* import_module = iris::find_import_module_with_alias(dependencies, alias);
        if (import_module != nullptr)
        {
            auto const location = std::find_if(
                import_module->usages.begin(),
                import_module->usages.end(),
                [&](std::pmr::string const& current_usage) -> bool { return current_usage == usage; }
            );
            if (location == import_module->usages.end())
                import_module->usages.push_back(std::pmr::string{usage});
        }
    }

    static constexpr std::string_view g_module_name_alias_prefix = "module:";

    std::pmr::string create_module_name_alias(std::string_view const module_name)
    {
        std::pmr::string alias{ g_module_name_alias_prefix };
        alias += module_name;
        return alias;
    }

    static bool is_alias_of_import(Import_module_with_alias const& import_module, std::string_view const alias_name)
    {
        if (alias_name.starts_with(g_module_name_alias_prefix))
            return import_module.module_name == alias_name.substr(g_module_name_alias_prefix.size());

        return import_module.alias == alias_name;
    }

    std::optional<std::string_view> find_module_name_using_import_alias(
        iris::Module_dependencies const& dependencies,
        std::string_view const alias_name
    )
    {
        if (alias_name.starts_with(g_module_name_alias_prefix))
            return alias_name.substr(g_module_name_alias_prefix.size());

        Import_module_with_alias const* const import_module = find_import_module_with_alias(dependencies, alias_name);
        if (import_module == nullptr)
            return std::nullopt;

        return std::string_view{ import_module->module_name };
    }

    Import_module_with_alias const* find_import_module_with_alias(
        iris::Module_dependencies const& dependencies,
        std::string_view const alias_name
    )
    {
        auto const location = std::find_if(
            dependencies.alias_imports.begin(),
            dependencies.alias_imports.end(),
            [&](Import_module_with_alias const& import_module) -> bool { return is_alias_of_import(import_module, alias_name); }
        );
        if (location == dependencies.alias_imports.end())
            return nullptr;

        return &(*location);
    }

    Import_module_with_alias* find_import_module_with_alias(
        iris::Module_dependencies& dependencies,
        std::string_view const alias_name
    )
    {
        auto const location = std::find_if(
            dependencies.alias_imports.begin(),
            dependencies.alias_imports.end(),
            [&](Import_module_with_alias const& import_module) -> bool { return is_alias_of_import(import_module, alias_name); }
        );
        if (location == dependencies.alias_imports.end())
            return nullptr;

        return &(*location);
    }

    Import_module_with_alias const* find_import_module_with_module_name(
        iris::Module_dependencies const& dependencies,
        std::string_view const module_name
    )
    {
        auto const location = std::find_if(
            dependencies.alias_imports.begin(),
            dependencies.alias_imports.end(),
            [&](Import_module_with_alias const& import_alias) -> bool { return import_alias.module_name == module_name; }
        );
        if (location == dependencies.alias_imports.end())
            return nullptr;

        return &(*location);
    }

    iris::Expression_index copy_expressions_to_new_statement(
        iris::Statement& destination_statement,
        iris::Statement const& source_statement,
        iris::Expression_index const source_expression_index
    )
    {
        iris::Expression current_expression = source_statement.expressions[source_expression_index.expression_index];
        
        std::uint64_t const destination_expression_index = destination_statement.expressions.size();
        destination_statement.expressions.push_back({});

        if (std::holds_alternative<iris::Access_expression>(current_expression.data))
        {
            Access_expression& data = std::get<Access_expression>(current_expression.data);
            data.expression = copy_expressions_to_new_statement(destination_statement, source_statement, data.expression);
        }
        else if (std::holds_alternative<iris::Access_array_expression>(current_expression.data))
        {
            Access_array_expression& data = std::get<Access_array_expression>(current_expression.data);
            data.expression = copy_expressions_to_new_statement(destination_statement, source_statement, data.expression);
            data.index = copy_expressions_to_new_statement(destination_statement, source_statement, data.index);
        }
        else if (std::holds_alternative<iris::Assert_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Assignment_expression>(current_expression.data))
        {
            Assignment_expression& data = std::get<Assignment_expression>(current_expression.data);
            data.left_hand_side = copy_expressions_to_new_statement(destination_statement, source_statement, data.left_hand_side);
            data.right_hand_side = copy_expressions_to_new_statement(destination_statement, source_statement, data.right_hand_side);
        }
        else if (std::holds_alternative<iris::Binary_expression>(current_expression.data))
        {
            Binary_expression& data = std::get<Binary_expression>(current_expression.data);
            data.left_hand_side = copy_expressions_to_new_statement(destination_statement, source_statement, data.left_hand_side);
            data.right_hand_side = copy_expressions_to_new_statement(destination_statement, source_statement, data.right_hand_side);
        }
        else if (std::holds_alternative<iris::Block_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Break_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Call_expression>(current_expression.data))
        {
            Call_expression& data = std::get<Call_expression>(current_expression.data);
            data.expression = copy_expressions_to_new_statement(destination_statement, source_statement, data.expression);
            for (iris::Expression_index& expression_index : data.arguments)
                expression_index = copy_expressions_to_new_statement(destination_statement, source_statement, expression_index);
        }
        else if (std::holds_alternative<iris::Cast_expression>(current_expression.data))
        {
            Cast_expression& data = std::get<Cast_expression>(current_expression.data);
            data.source = copy_expressions_to_new_statement(destination_statement, source_statement, data.source);
        }
        else if (std::holds_alternative<iris::Comment_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Compile_time_expression>(current_expression.data))
        {
            Compile_time_expression& data = std::get<Compile_time_expression>(current_expression.data);
            data.expression = copy_expressions_to_new_statement(destination_statement, source_statement, data.expression);
        }
        else if (std::holds_alternative<iris::Constant_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Constant_array_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Continue_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Defer_expression>(current_expression.data))
        {
            Defer_expression& data = std::get<Defer_expression>(current_expression.data);
            data.expression_to_defer = copy_expressions_to_new_statement(destination_statement, source_statement, data.expression_to_defer);
        }
        else if (std::holds_alternative<iris::Dereference_and_access_expression>(current_expression.data))
        {
            Dereference_and_access_expression& data = std::get<Dereference_and_access_expression>(current_expression.data);
            data.expression = copy_expressions_to_new_statement(destination_statement, source_statement, data.expression);
        }
        else if (std::holds_alternative<iris::For_each_expression>(current_expression.data))
        {
            For_each_expression& data = std::get<For_each_expression>(current_expression.data);
            data.range_expression = copy_expressions_to_new_statement(destination_statement, source_statement, data.range_expression);
        }
        else if (std::holds_alternative<iris::For_loop_expression>(current_expression.data))
        {
            For_loop_expression& data = std::get<For_loop_expression>(current_expression.data);
            data.range_begin = copy_expressions_to_new_statement(destination_statement, source_statement, data.range_begin);
            if (data.step_by.has_value())
                data.step_by = copy_expressions_to_new_statement(destination_statement, source_statement, data.step_by.value());
        }
        else if (std::holds_alternative<iris::Function_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Instance_call_expression>(current_expression.data))
        {
            Instance_call_expression& data = std::get<Instance_call_expression>(current_expression.data);
            data.left_hand_side = copy_expressions_to_new_statement(destination_statement, source_statement, data.left_hand_side);
        }
        else if (std::holds_alternative<iris::If_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Instantiate_expression>(current_expression.data))
        {
            Instantiate_expression& data = std::get<Instantiate_expression>(current_expression.data);
            for (iris::Instantiate_member_value_pair& member : data.members)
                member.value = copy_expressions_to_new_statement(destination_statement, source_statement, member.value);
        }
        else if (std::holds_alternative<iris::Invalid_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Null_pointer_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Parenthesis_expression>(current_expression.data))
        {
            Parenthesis_expression& data = std::get<Parenthesis_expression>(current_expression.data);
            data.expression = copy_expressions_to_new_statement(destination_statement, source_statement, data.expression);
        }
        else if (std::holds_alternative<iris::Pipeline_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Range_expression>(current_expression.data))
        {
            Range_expression& data = std::get<Range_expression>(current_expression.data);
            data.begin = copy_expressions_to_new_statement(destination_statement, source_statement, data.begin);
            data.end = copy_expressions_to_new_statement(destination_statement, source_statement, data.end);
        }
        else if (std::holds_alternative<iris::Lambda_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Statement_block_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Reflection_expression>(current_expression.data))
        {
            Reflection_expression& data = std::get<Reflection_expression>(current_expression.data);
            for (iris::Expression_index& expression_index : data.arguments)
                expression_index = copy_expressions_to_new_statement(destination_statement, source_statement, expression_index);
        }
        else if (std::holds_alternative<iris::Return_expression>(current_expression.data))
        {
            Return_expression& data = std::get<Return_expression>(current_expression.data);
            if (data.expression.has_value())
                data.expression = copy_expressions_to_new_statement(destination_statement, source_statement, data.expression.value());
        }
        else if (std::holds_alternative<iris::Struct_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Switch_expression>(current_expression.data))
        {
            Switch_expression& data = std::get<Switch_expression>(current_expression.data);
            data.value = copy_expressions_to_new_statement(destination_statement, source_statement, data.value);
            for (iris::Switch_case_expression_pair& pair : data.cases)
            {
                if (pair.case_value.has_value())
                    pair.case_value = copy_expressions_to_new_statement(destination_statement, source_statement, pair.case_value.value());
            }
        }
        else if (std::holds_alternative<iris::Ternary_condition_expression>(current_expression.data))
        {
            Ternary_condition_expression& data = std::get<Ternary_condition_expression>(current_expression.data);
            data.condition = copy_expressions_to_new_statement(destination_statement, source_statement, data.condition);
        }
        else if (std::holds_alternative<iris::Type_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Unary_expression>(current_expression.data))
        {
            Unary_expression& data = std::get<Unary_expression>(current_expression.data);
            data.expression = copy_expressions_to_new_statement(destination_statement, source_statement, data.expression);
        }
        else if (std::holds_alternative<iris::Union_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Tagged_union_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::Variable_declaration_expression>(current_expression.data))
        {
            Variable_declaration_expression& data = std::get<Variable_declaration_expression>(current_expression.data);
            data.right_hand_side = copy_expressions_to_new_statement(destination_statement, source_statement, data.right_hand_side);
        }
        else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(current_expression.data))
        {
            Variable_declaration_with_type_expression& data = std::get<Variable_declaration_with_type_expression>(current_expression.data);
            data.type = copy_expressions_to_new_statement(destination_statement, source_statement, data.type);
            data.right_hand_side = copy_expressions_to_new_statement(destination_statement, source_statement, data.right_hand_side);
        }
        else if (std::holds_alternative<iris::Variable_expression>(current_expression.data))
        {
        }
        else if (std::holds_alternative<iris::While_loop_expression>(current_expression.data))
        {
        }
        else
        {
            throw std::runtime_error{"copy_expressions_to_new_statement: Not implemented!"};
        }
        
        destination_statement.expressions[destination_expression_index] = std::move(current_expression);

        return iris::Expression_index{.expression_index = destination_expression_index};
    }

    std::optional<Type_reference> get_variable_declaration_with_type_expression_type(
        Statement const& statement,
        Variable_declaration_with_type_expression const& expression
    )
    {
        if (expression.type.expression_index >= statement.expressions.size())
            return std::nullopt;

        iris::Expression const& type_expression = statement.expressions[expression.type.expression_index];
        if (!std::holds_alternative<iris::Type_expression>(type_expression.data))
            return std::nullopt;

        return std::get<iris::Type_expression>(type_expression.data).type;
    }

    bool is_builtin_module_type(
        std::string_view const name
    )
    {
        return name == "Type_kind";
    }

    bool is_simd_builtin_function_name(
        std::string_view const name
    )
    {
        return name == "simd_splat" ||
               name == "simd_load" ||
               name == "simd_load_aligned" ||
               name == "simd_load_masked" ||
               name == "simd_store" ||
               name == "simd_store_aligned" ||
               name == "simd_store_masked" ||
               name == "simd_select" ||
               name == "simd_any" ||
               name == "simd_all" ||
               name == "simd_mask_first_n" ||
               name == "simd_reduce_add" ||
               name == "simd_reduce_min" ||
               name == "simd_reduce_max" ||
               name == "simd_min" ||
               name == "simd_max" ||
               name == "simd_abs" ||
               name == "simd_sqrt" ||
               name == "simd_fma";
    }

    bool is_builtin_function_name(
        std::string_view const name
    )
    {
        return is_simd_builtin_function_name(name) ||
               name == "check" ||
               name == "create_array_slice_from_pointer" ||
               name == "create_string_view_from_c_string" ||
               name == "create_string_view_from_pointer" ||
               name == "create_string_view_from_array" ||
               name == "create_c_string_from_array" ||
               name == "create_c_string_from_pointer" ||
               name == "create_c_string_from_suffix" ||
               name == "create_optional" ||
               name == "create_stack_array_uninitialized" ||
               name == "offset_pointer" ||
               name == "reinterpret_as" ||
               name == "reinterpret_slice" ||
               name == "create_soa_array_view_from_pointer" ||
               name == "calculate_soa_array_size_bytes";
    }

    bool is_expression_address_of(
        iris::Expression const& expression
    )
    {
        if (std::holds_alternative<iris::Unary_expression>(expression.data))
        {
            iris::Unary_expression const& unary_expression = std::get<iris::Unary_expression>(expression.data);
            return unary_expression.operation == Unary_operation::Address_of;
        }

        return false;
    }

    bool is_offset_pointer(
        iris::Statement const& statement,
        iris::Expression const& expression
    )
    {
        if (std::holds_alternative<iris::Call_expression>(expression.data))
        {
            iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);

            iris::Expression const& left_call_expression = statement.expressions[call_expression.expression.expression_index];
            if (std::holds_alternative<iris::Variable_expression>(left_call_expression.data))
            {
                iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(left_call_expression.data);
                return variable_expression.name == "offset_pointer";
            }
        }

        return false;
    }

    bool is_create_c_string_address(
        iris::Statement const& statement,
        iris::Expression const& expression
    )
    {
        if (std::holds_alternative<iris::Call_expression>(expression.data))
        {
            iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);

            iris::Expression const& left_call_expression = statement.expressions[call_expression.expression.expression_index];
            if (std::holds_alternative<iris::Variable_expression>(left_call_expression.data))
            {
                iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(left_call_expression.data);
                return variable_expression.name == "create_c_string_from_array" || variable_expression.name == "create_c_string_from_suffix";
            }
        }

        return false;
    }

    bool is_add_scope_expression(iris::Expression const& expression)
    {
        return std::holds_alternative<iris::Block_expression>(expression.data)
            || std::holds_alternative<iris::For_each_expression>(expression.data)
            || std::holds_alternative<iris::For_loop_expression>(expression.data)
            || std::holds_alternative<iris::If_expression>(expression.data)
            || std::holds_alternative<iris::Pipeline_expression>(expression.data)
            || std::holds_alternative<iris::Switch_expression>(expression.data)
            || std::holds_alternative<iris::While_loop_expression>(expression.data);
    }

    std::optional<Source_position> get_statement_source_position(
        iris::Statement const& statement
    )
    {
        for (iris::Expression const& expression : statement.expressions)
        {
            if (expression.source_range.has_value())
                return expression.source_range->start;
        }

        return std::nullopt;
    }
}