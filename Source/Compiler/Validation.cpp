module iris.compiler.validation;

import std;

import iris.compiler.analysis;
import iris.compiler.diagnostic;
import iris.compiler.lifetime_analysis;
import iris.core;
import iris.core.declarations;
import iris.core.formatter;
import iris.core.lifetimes;
import iris.core.types;

namespace iris::compiler
{
    std::optional<Declaration> find_declaration_to_instantiate(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type_to_instantiate,
        std::pmr::vector<iris::Declaration_instance_storage>& temporary_storage
    );

    std::optional<std::string_view> find_type_unique_name(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type
    )
    {
        if (std::holds_alternative<iris::Custom_type_reference>(type.data))
        {
            std::optional<Declaration> const declaration_optional = find_declaration(declaration_database, type);
            if (declaration_optional.has_value())
            {
                Declaration const& declaration = declaration_optional.value();

                if (std::holds_alternative<Alias_type_declaration const*>(declaration.data))
                {
                    Alias_type_declaration const& value = *std::get<Alias_type_declaration const*>(declaration.data);
                    return value.unique_name;
                }
                else if (std::holds_alternative<Enum_declaration const*>(declaration.data))
                {
                    Enum_declaration const& value = *std::get<Enum_declaration const*>(declaration.data);
                    return value.unique_name;
                }
                else if (std::holds_alternative<Forward_declaration const*>(declaration.data))
                {
                    Forward_declaration const& value = *std::get<Forward_declaration const*>(declaration.data);
                    return value.unique_name;
                }
                else if (std::holds_alternative<Function_declaration const*>(declaration.data))
                {
                    Function_declaration const& value = *std::get<Function_declaration const*>(declaration.data);
                    return value.unique_name;
                }
                else if (std::holds_alternative<Global_variable_declaration const*>(declaration.data))
                {
                    Global_variable_declaration const& value = *std::get<Global_variable_declaration const*>(declaration.data);
                    return value.unique_name;
                }
                else if (std::holds_alternative<Struct_declaration const*>(declaration.data))
                {
                    Struct_declaration const& value = *std::get<Struct_declaration const*>(declaration.data);
                    return value.unique_name;
                }
                else if (std::holds_alternative<Union_declaration const*>(declaration.data))
                {
                    Union_declaration const& value = *std::get<Union_declaration const*>(declaration.data);
                    return value.unique_name;
                }
                else if (std::holds_alternative<Tagged_union_declaration const*>(declaration.data))
                {
                    Tagged_union_declaration const& value = *std::get<Tagged_union_declaration const*>(declaration.data);
                    return value.unique_name;
                }
            }
        }

        return std::nullopt;
    }

    bool are_compatible_types(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& first,
        std::optional<iris::Type_reference> const& second
    );

    // Signatures match when they have the same shape and each parameter type is compatible.
    // Parameter names are not part of Function_type, so they are ignored.
    static bool are_compatible_function_types(
        Declaration_database const& declaration_database,
        iris::Function_type const& first,
        iris::Function_type const& second
    )
    {
        if (first.is_variadic != second.is_variadic)
            return false;
        if (first.input_parameter_types.size() != second.input_parameter_types.size())
            return false;
        if (first.output_parameter_types.size() != second.output_parameter_types.size())
            return false;

        for (std::size_t index = 0; index < first.input_parameter_types.size(); ++index)
        {
            if (!are_compatible_types(declaration_database, first.input_parameter_types[index], second.input_parameter_types[index]))
                return false;
        }

        for (std::size_t index = 0; index < first.output_parameter_types.size(); ++index)
        {
            if (!are_compatible_types(declaration_database, first.output_parameter_types[index], second.output_parameter_types[index]))
                return false;
        }

        return true;
    }

    bool are_compatible_types(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& first,
        std::optional<iris::Type_reference> const& second
    )
    {
        if (!first.has_value() || !second.has_value())
            return false;

        // A lambda literal has an anonymous Lambda_type, while the place it is assigned to
        // usually names a lambda declaration. Compare the signatures rather than the spelling.
        {
            std::optional<iris::Lambda_type> const first_lambda_type = resolve_lambda_type(declaration_database, first);
            std::optional<iris::Lambda_type> const second_lambda_type = resolve_lambda_type(declaration_database, second);
            if (first_lambda_type.has_value() && second_lambda_type.has_value())
                return first_lambda_type.value() == second_lambda_type.value();
        }

        std::optional<iris::Type_reference> const first_underlying_type = get_underlying_type(declaration_database, first.value());
        if (!first_underlying_type.has_value())
            return false;

        std::optional<iris::Type_reference> const second_underlying_type = get_underlying_type(declaration_database, second.value());
        if (!second_underlying_type.has_value())
            return false;

        {
            std::optional<std::string_view> const first_unique_name = find_type_unique_name(declaration_database, first_underlying_type.value());
            if (first_unique_name.has_value())
            {
                std::optional<std::string_view> const second_unique_name = find_type_unique_name(declaration_database, second_underlying_type.value());
                if (second_unique_name.has_value())
                {
                    return first_unique_name.value() == second_unique_name.value();
                }
            }
        }
        
        // Optional::<*T> is represented as a bare pointer, so `null` is one of its values.
        if (is_optional_represented_as_pointer(first_underlying_type.value()) && is_null_pointer_type(second_underlying_type.value()))
            return true;

        if (is_null_pointer_type(first_underlying_type.value()) && is_optional_represented_as_pointer(second_underlying_type.value()))
            return true;

        if (is_pointer(first_underlying_type.value()) && is_null_pointer_type(second_underlying_type.value()))
            return true;

        if (is_null_pointer_type(first_underlying_type.value()) && is_pointer(second_underlying_type.value()))
            return true;

        if (is_function_pointer(first_underlying_type.value()) && is_null_pointer_type(second_underlying_type.value()))
            return true;

        if (is_null_pointer_type(first_underlying_type.value()) && is_function_pointer(second_underlying_type.value()))
            return true;

        if (is_function_pointer(first_underlying_type.value()) && is_function_pointer(second_underlying_type.value()))
        {
            iris::Function_pointer_type const& first_pointer_type = std::get<iris::Function_pointer_type>(first_underlying_type->data);
            iris::Function_pointer_type const& second_pointer_type = std::get<iris::Function_pointer_type>(second_underlying_type->data);
            return are_compatible_function_types(declaration_database, first_pointer_type.type, second_pointer_type.type);
        }

        // Pointees are compared through their aliases and unique names, so *module_a.T and
        // *module_b.T agree when both declarations share a unique name (e.g. a struct that an
        // imported C header redeclares).
        if (std::holds_alternative<iris::Pointer_type>(first_underlying_type->data) && std::holds_alternative<iris::Pointer_type>(second_underlying_type->data))
        {
            iris::Pointer_type const& first_pointer = std::get<iris::Pointer_type>(first_underlying_type->data);
            iris::Pointer_type const& second_pointer = std::get<iris::Pointer_type>(second_underlying_type->data);
            if (first_pointer.is_mutable != second_pointer.is_mutable)
                return false;
            if (first_pointer.element_type.empty() || second_pointer.element_type.empty())
                return first_pointer.element_type.empty() && second_pointer.element_type.empty();
            return are_compatible_types(declaration_database, first_pointer.element_type[0], second_pointer.element_type[0]);
        }

        // Elements are compared through their aliases, so Constant_array::<Seconds, N> and
        // Constant_array::<Decimal7, N> agree when Seconds is an alias of Decimal7.
        if (std::holds_alternative<iris::Constant_array_type>(first_underlying_type->data) && std::holds_alternative<iris::Constant_array_type>(second_underlying_type->data))
        {
            iris::Constant_array_type const& first_array_type = std::get<iris::Constant_array_type>(first_underlying_type->data);
            iris::Constant_array_type const& second_array_type = std::get<iris::Constant_array_type>(second_underlying_type->data);
            if (first_array_type.size != second_array_type.size)
                return false;
            if (first_array_type.value_type.empty() || second_array_type.value_type.empty())
                return first_array_type.value_type.empty() && second_array_type.value_type.empty();
            return are_compatible_types(declaration_database, first_array_type.value_type[0], second_array_type.value_type[0]);
        }

        return first_underlying_type == second_underlying_type;
    }

    // Two pointers to the same type, either of which may be mutable: the arms of a ternary condition
    // meet as the non-mutable pointer.
    bool are_pointers_differing_in_mutability(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& first,
        std::optional<iris::Type_reference> const& second
    )
    {
        if (!first.has_value() || !second.has_value())
            return false;

        std::optional<iris::Type_reference> const first_underlying_type = get_underlying_type(declaration_database, first.value());
        std::optional<iris::Type_reference> const second_underlying_type = get_underlying_type(declaration_database, second.value());
        if (!first_underlying_type.has_value() || !second_underlying_type.has_value())
            return false;

        if (!std::holds_alternative<iris::Pointer_type>(first_underlying_type->data) || !std::holds_alternative<iris::Pointer_type>(second_underlying_type->data))
            return false;

        iris::Pointer_type const& first_pointer = std::get<iris::Pointer_type>(first_underlying_type->data);
        iris::Pointer_type const& second_pointer = std::get<iris::Pointer_type>(second_underlying_type->data);
        return first_pointer.element_type == second_pointer.element_type;
    }

    static bool is_underlying_c_string(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type
    )
    {
        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, type);
        return underlying_type.has_value() && iris::is_c_string_type_reference(underlying_type.value());
    }

    // Whether a C_string element would become a different type in the destination. Through a pointer
    // or a mutable slice, that would let code store an unterminated *C_char where a C_string is read.
    static bool is_c_string_element_conversion(
        Declaration_database const& declaration_database,
        iris::Type_reference const& destination_element_type,
        iris::Type_reference const& source_element_type
    )
    {
        return is_underlying_c_string(declaration_database, source_element_type) && !is_underlying_c_string(declaration_database, destination_element_type);
    }

    // Explains why a value cannot become a C_string, or nothing when the destination is not one.
    static std::string_view get_c_string_conversion_hint(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& destination,
        std::optional<iris::Type_reference> const& source
    )
    {
        if (!destination.has_value() || !source.has_value())
            return {};

        std::optional<iris::Type_reference> destination_type = get_underlying_type(declaration_database, destination.value());
        std::optional<iris::Type_reference> const source_type = get_underlying_type(declaration_database, source.value());
        if (!destination_type.has_value() || !source_type.has_value())
            return {};

        bool const is_optional = iris::is_optional_type_reference(destination_type.value());
        if (is_optional)
            destination_type = get_optional_value_type(destination_type.value());

        if (!destination_type.has_value() || !iris::is_c_string_type_reference(destination_type.value()))
            return {};

        if (!is_optional && is_null_pointer_type(source_type.value()))
            return "C_string cannot be null. Use Optional::<C_string>.";

        if (!is_optional && iris::is_optional_type_reference(source_type.value()))
        {
            std::optional<iris::Type_reference> const source_value_type = get_optional_value_type(source_type.value());
            if (source_value_type.has_value() && is_underlying_c_string(declaration_database, source_value_type.value()))
                return "The string may be missing. Test '.has_value' and use '.value'.";
        }

        if (is_pointer(source_type.value()))
            return "A *C_char is not known to be null-terminated. Use a \"...\"c literal, create_c_string_from_array(), or create_c_string_from_pointer() in an unsafe block.";

        return {};
    }

    static std::size_t skip_parentheses(
        iris::Statement const& statement,
        std::size_t expression_index
    )
    {
        while (std::holds_alternative<iris::Parenthesis_expression>(statement.expressions[expression_index].data))
            expression_index = std::get<iris::Parenthesis_expression>(statement.expressions[expression_index].data).expression.expression_index;

        return expression_index;
    }

    // A variable, or members read from one, such as `state.buffer` or `state->buffer`.
    static bool is_variable_or_member_chain(
        iris::Statement const& statement,
        std::size_t expression_index
    )
    {
        while (true)
        {
            expression_index = skip_parentheses(statement, expression_index);
            iris::Expression const& expression = statement.expressions[expression_index];

            if (std::holds_alternative<iris::Variable_expression>(expression.data))
                return true;
            else if (std::holds_alternative<iris::Access_expression>(expression.data))
                expression_index = std::get<iris::Access_expression>(expression.data).expression.expression_index;
            else if (std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
                expression_index = std::get<iris::Dereference_and_access_expression>(expression.data).expression.expression_index;
            else
                return false;
        }
    }

    // The array or slice of C_char that `&buffer[0]` and `buffer.data` point to the start of, which
    // create_c_string_from_array accepts. Empty for any other expression.
    static std::pmr::string find_c_string_buffer_name(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        iris::Statement const& statement,
        std::span<std::optional<Type_info> const> const expression_types,
        std::size_t const source_index,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        iris::Expression const& source = statement.expressions[skip_parentheses(statement, source_index)];
        std::optional<std::size_t> buffer_index;

        if (std::holds_alternative<iris::Unary_expression>(source.data))
        {
            iris::Unary_expression const& unary_expression = std::get<iris::Unary_expression>(source.data);
            if (unary_expression.operation != iris::Unary_operation::Address_of)
                return {};

            iris::Expression const& element = statement.expressions[skip_parentheses(statement, unary_expression.expression.expression_index)];
            if (!std::holds_alternative<iris::Access_array_expression>(element.data))
                return {};

            iris::Access_array_expression const& access_expression = std::get<iris::Access_array_expression>(element.data);
            iris::Expression const& index = statement.expressions[skip_parentheses(statement, access_expression.index.expression_index)];
            if (!std::holds_alternative<iris::Constant_expression>(index.data) || std::get<iris::Constant_expression>(index.data).data != "0")
                return {};

            buffer_index = access_expression.expression.expression_index;
        }
        else if (std::holds_alternative<iris::Access_expression>(source.data))
        {
            iris::Access_expression const& access_expression = std::get<iris::Access_expression>(source.data);
            if (access_expression.member_name != "data")
                return {};

            buffer_index = access_expression.expression.expression_index;
        }

        if (!buffer_index.has_value() || !is_variable_or_member_chain(statement, buffer_index.value()))
            return {};

        buffer_index = skip_parentheses(statement, buffer_index.value());
        if (buffer_index.value() >= expression_types.size() || !expression_types[buffer_index.value()].has_value())
            return {};

        std::optional<iris::Type_reference> const buffer_type = get_underlying_type(declaration_database, expression_types[buffer_index.value()]->type);
        if (!buffer_type.has_value())
            return {};

        bool const is_array_or_slice =
            std::holds_alternative<iris::Constant_array_type>(buffer_type->data) ||
            std::holds_alternative<iris::Array_slice_type>(buffer_type->data);
        if (!is_array_or_slice)
            return {};

        std::optional<iris::Type_reference> const element_type = get_array_literal_element_type(declaration_database, buffer_type);
        std::optional<iris::Type_reference> const underlying_element_type = element_type.has_value() ? get_underlying_type(declaration_database, element_type.value()) : std::nullopt;
        if (underlying_element_type != iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_char))
            return {};

        return iris::format_expression(core_module, statement, statement.expressions[buffer_index.value()], 0, false, temporaries_allocator, temporaries_allocator);
    }

    static std::pmr::string find_c_string_buffer_name(
        Validate_expression_parameters const& parameters,
        std::size_t const source_index
    )
    {
        return find_c_string_buffer_name(
            parameters.core_module,
            parameters.declaration_database,
            parameters.statement,
            parameters.expression_types,
            source_index,
            parameters.temporaries_allocator
        );
    }

    // `buffer_name` is the buffer that the source points to, when find_c_string_buffer_name finds one.
    static std::string add_c_string_conversion_hint(
        std::string message,
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& destination,
        std::optional<iris::Type_reference> const& source,
        std::string_view const buffer_name = {}
    )
    {
        std::string_view const hint = get_c_string_conversion_hint(declaration_database, destination, source);
        if (!hint.empty() && !buffer_name.empty())
            message += std::format(" Use create_c_string_from_array({}).", buffer_name);
        else if (!hint.empty())
        {
            message += ' ';
            message += hint;
        }
        return message;
    }

    bool can_assign_type(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& destination,
        std::optional<iris::Type_reference> const& source
    );

    // A C_string and a pointer to characters, which meet as a read-only *C_char.
    static bool are_c_string_and_c_char_pointer(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& first,
        std::optional<iris::Type_reference> const& second
    )
    {
        if (!first.has_value() || !second.has_value())
            return false;

        std::optional<iris::Type_reference> const first_underlying_type = get_underlying_type(declaration_database, first.value());
        std::optional<iris::Type_reference> const second_underlying_type = get_underlying_type(declaration_database, second.value());
        if (!first_underlying_type.has_value() || !second_underlying_type.has_value())
            return false;

        bool const is_first_c_string = iris::is_c_string_type_reference(first_underlying_type.value());
        bool const is_second_c_string = iris::is_c_string_type_reference(second_underlying_type.value());
        if (is_first_c_string == is_second_c_string)
            return false;

        return iris::is_c_string(is_first_c_string ? second_underlying_type.value() : first_underlying_type.value());
    }

    // A C_string compared with null. A C_string is never null, even in unsafe code, because the
    // builtins that create one from a pointer return an Optional::<C_string>.
    static bool is_c_string_null_comparison(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& first,
        std::optional<iris::Type_reference> const& second
    )
    {
        if (!first.has_value() || !second.has_value())
            return false;

        std::optional<iris::Type_reference> const first_underlying_type = get_underlying_type(declaration_database, first.value());
        std::optional<iris::Type_reference> const second_underlying_type = get_underlying_type(declaration_database, second.value());
        if (!first_underlying_type.has_value() || !second_underlying_type.has_value())
            return false;

        return
            (iris::is_c_string_type_reference(first_underlying_type.value()) && is_null_pointer_type(second_underlying_type.value())) ||
            (is_null_pointer_type(first_underlying_type.value()) && iris::is_c_string_type_reference(second_underlying_type.value()));
    }

    // A C_string converts to *C_char and to Optional::<C_string> wherever a value is stored, even
    // where the types must otherwise be compatible.
    static bool is_c_string_conversion(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& destination,
        std::optional<iris::Type_reference> const& source
    )
    {
        return source.has_value() && is_underlying_c_string(declaration_database, source.value()) && can_assign_type(declaration_database, destination, source);
    }

    // A pointer, or a value that already is an Optional pointer, converts to an Optional pointer
    // wherever a value is stored, even where the types must otherwise be compatible.
    static bool is_optional_pointer_conversion(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& destination,
        std::optional<iris::Type_reference> const& source
    )
    {
        std::optional<iris::Type_reference> const underlying_destination_type = destination.has_value() ? get_underlying_type(declaration_database, destination.value()) : std::nullopt;
        return underlying_destination_type.has_value() && is_optional_represented_as_pointer(underlying_destination_type.value()) && can_assign_type(declaration_database, destination, source);
    }

    static constexpr std::string_view g_null_pointer_message = "A pointer cannot be null. Use Optional::<*T> for a pointer that may be null, or do it in an unsafe block.";

    // Whether the member is a pointer whose elements another member counts (C counted_by). It may be
    // null when the count is zero, and indexing it is checked against the count.
    static bool is_counted_member(iris::Struct_declaration const& declaration, std::size_t const member_index)
    {
        return member_index < declaration.member_counted_by.size() && declaration.member_counted_by[member_index].has_value();
    }

    // Whether storing the source would put a null in a *T, directly or as an element of an array.
    // Function pointers are nullable, and so is an Optional::<*T>.
    static bool converts_null_to_pointer(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& destination,
        std::optional<iris::Type_reference> const& source
    )
    {
        if (!destination.has_value() || !source.has_value())
            return false;

        std::optional<iris::Type_reference> const destination_type = get_underlying_type(declaration_database, destination.value());
        std::optional<iris::Type_reference> const source_type = get_underlying_type(declaration_database, source.value());
        if (!destination_type.has_value() || !source_type.has_value())
            return false;

        if (is_null_pointer_type(source_type.value()))
            return is_pointer(destination_type.value());

        if (!std::holds_alternative<iris::Constant_array_type>(source_type->data))
            return false;

        iris::Constant_array_type const& source_array_type = std::get<iris::Constant_array_type>(source_type->data);
        if (source_array_type.value_type.empty())
            return false;

        if (std::holds_alternative<iris::Constant_array_type>(destination_type->data))
        {
            iris::Constant_array_type const& destination_array_type = std::get<iris::Constant_array_type>(destination_type->data);
            return !destination_array_type.value_type.empty() && converts_null_to_pointer(declaration_database, destination_array_type.value_type[0], source_array_type.value_type[0]);
        }

        if (std::holds_alternative<iris::Array_slice_type>(destination_type->data))
        {
            iris::Array_slice_type const& destination_slice_type = std::get<iris::Array_slice_type>(destination_type->data);
            return !destination_slice_type.element_type.empty() && converts_null_to_pointer(declaration_database, destination_slice_type.element_type[0], source_array_type.value_type[0]);
        }

        return false;
    }

    static bool fills_array_with_null(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& destination,
        iris::Expression const& source
    );

    // Reports a null stored in a *T, either written as null or by an empty array literal.
    static std::optional<iris::compiler::Diagnostic> validate_null_conversion(
        iris::Module const& core_module,
        Scope const& scope,
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& destination,
        std::optional<iris::Type_reference> const& source,
        iris::Expression const& source_expression
    )
    {
        if (converts_null_to_pointer(declaration_database, destination, source))
            return create_memory_safety_diagnostic(core_module, scope, declaration_database, source_expression.source_range, g_null_pointer_message);

        if (fills_array_with_null(declaration_database, destination, source_expression))
            return create_memory_safety_diagnostic(core_module, scope, declaration_database, source_expression.source_range, "'[]' fills the array with null pointers. Give every element a value, use Optional::<*T> elements, or do it in an unsafe block.");

        return std::nullopt;
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_null_safety(
        Validate_expression_parameters const& parameters
    );

    static std::pmr::vector<iris::compiler::Diagnostic> validate_array_literal_element_types(
        iris::Module const& core_module,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& element_type,
        iris::Constant_array_expression const& expression,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    // Finds the elements that don't fit when the initial value of a global or the default of a
    // struct member is an array literal. Empty when the whole value is the one to report.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_array_literal_element_types_of_declared_value(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& declared_type,
        iris::Statement const& value,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        if (value.expressions.empty() || !std::holds_alternative<iris::Constant_array_expression>(value.expressions[0].data))
            return std::pmr::vector<iris::compiler::Diagnostic>{temporaries_allocator};

        return validate_array_literal_element_types(
            core_module,
            nullptr,
            {},
            declaration_database,
            get_array_literal_element_type(declaration_database, declared_type),
            std::get<iris::Constant_array_expression>(value.expressions[0].data),
            temporaries_allocator
        );
    }

    // The null safety rules for the initial value of a global or the default of a struct member,
    // which are not validated as part of a function body.
    static bool contains_soa_array(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type,
        std::uint32_t const depth
    );

    static std::pmr::vector<iris::compiler::Diagnostic> validate_soa_array_function_type(
        iris::Module const& core_module,
        iris::Function_type const& function_type,
        std::optional<iris::Source_range> const& source_range,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    static std::pmr::vector<iris::compiler::Diagnostic> validate_null_safety_of_declared_value(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& declared_type,
        iris::Statement const& value,
        std::span<std::optional<Type_info> const> const expression_types,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};
        if (value.expressions.empty())
            return diagnostics;

        Scope const scope = {};

        std::optional<iris::compiler::Diagnostic> conversion_diagnostic = validate_null_conversion(
            core_module,
            scope,
            declaration_database,
            declared_type,
            get_expression_type_from_type_info(expression_types, 0),
            value.expressions[0]
        );
        if (conversion_diagnostic.has_value())
            diagnostics.push_back(std::move(conversion_diagnostic.value()));

        for (std::size_t expression_index = 0; expression_index < value.expressions.size(); ++expression_index)
        {
            Validate_expression_parameters const parameters
            {
                .core_module = core_module,
                .function_declaration = nullptr,
                .scope = scope,
                .statement = value,
                .expected_statement_type = declared_type,
                .expression_types = expression_types,
                .expression_index = expression_index,
                .declaration_database = declaration_database,
                .temporaries_allocator = temporaries_allocator,
            };

            std::pmr::vector<iris::compiler::Diagnostic> expression_diagnostics = validate_null_safety(parameters);
            diagnostics.insert(diagnostics.end(), std::make_move_iterator(expression_diagnostics.begin()), std::make_move_iterator(expression_diagnostics.end()));
        }

        return diagnostics;
    }

    // Whether a pointer to the source can be used as a pointer to the destination without turning a borrowed
    // pointer into an owned one, or the other way around, in the memory that both point to.
    static bool has_same_ownership(
        Declaration_database const& declaration_database,
        iris::Type_reference const& destination,
        iris::Type_reference const& source
    )
    {
        auto const is_pointer_or_view = [](iris::Type_reference const& type) -> bool
        {
            return std::holds_alternative<iris::Pointer_type>(type.data) || std::holds_alternative<iris::Array_slice_type>(type.data) || std::holds_alternative<iris::Soa_array_view_type>(type.data) || std::holds_alternative<iris::Optional_type>(type.data);
        };

        std::optional<iris::Type_reference> const destination_type = get_underlying_type(declaration_database, destination);
        std::optional<iris::Type_reference> const source_type = get_underlying_type(declaration_database, source);
        if (!destination_type.has_value() || !source_type.has_value() || !is_pointer_or_view(destination_type.value()) || !is_pointer_or_view(source_type.value()))
            return true;

        return is_owned_type(declaration_database, destination_type.value()) == is_owned_type(declaration_database, source_type.value());
    }

    bool can_assign_type(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& destination,
        std::optional<iris::Type_reference> const& source
    )
    {
        if (!destination.has_value() || !source.has_value())
            return false;

        // A lambda literal has an anonymous Lambda_type, while the destination usually names
        // a lambda declaration. Compare the signatures rather than the spelling.
        {
            std::optional<iris::Lambda_type> const destination_lambda_type = resolve_lambda_type(declaration_database, destination);
            std::optional<iris::Lambda_type> const source_lambda_type = resolve_lambda_type(declaration_database, source);
            if (destination_lambda_type.has_value() && source_lambda_type.has_value())
                return destination_lambda_type.value() == source_lambda_type.value();
        }

        std::optional<iris::Type_reference> const destination_underlying_type = get_underlying_type(declaration_database, destination.value());
        if (!destination_underlying_type.has_value())
            return false;
        iris::Type_reference const& destination_type = destination_underlying_type.value();

        std::optional<iris::Type_reference> const source_underlying_type = get_underlying_type(declaration_database, source.value());
        if (!source_underlying_type.has_value())
            return false;
        iris::Type_reference const& source_type = source_underlying_type.value();

        {
            std::optional<std::string_view> const destination_unique_name = find_type_unique_name(declaration_database, destination_type);
            if (destination_unique_name.has_value())
            {
                std::optional<std::string_view> const source_unique_name = find_type_unique_name(declaration_database, source_type);
                if (source_unique_name.has_value())
                {
                    return destination_unique_name.value() == source_unique_name.value();
                }
            }
        }

        // Optional::<*T> is represented as a bare pointer, so `null` is the empty value and any
        // pointer that could be assigned to *T is the present one.
        if (is_optional_represented_as_pointer(destination_type))
        {
            if (is_null_pointer_type(source_type))
                return true;

            if (is_pointer(source_type) || iris::is_c_string_type_reference(source_type))
                return can_assign_type(declaration_database, get_optional_value_type(destination_type), source_type);

            // Null stays null, and the pointer converts as it would on its own.
            if (is_optional_represented_as_pointer(source_type))
                return can_assign_type(declaration_database, get_optional_value_type(destination_type), get_optional_value_type(source_type));
        }

        if (is_pointer(destination_type))
        {
            if (is_null_pointer_type(source_type))
                return true;

            // A C_string is a read-only *C_char that is known to be null-terminated.
            if (iris::is_c_string_type_reference(source_type))
            {
                iris::Pointer_type const& destination_pointer_type = std::get<iris::Pointer_type>(destination_type.data);
                if (destination_pointer_type.is_mutable || destination_pointer_type.element_type.empty())
                    return false;

                std::optional<iris::Type_reference> const element_type = get_underlying_type(declaration_database, destination_pointer_type.element_type[0]);
                return element_type.has_value() && element_type.value() == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_char);
            }

            if (!is_pointer(source_type))
                return false;

            iris::Pointer_type const& destination_pointer_type = std::get<iris::Pointer_type>(destination_type.data);
            iris::Pointer_type const& source_pointer_type = std::get<iris::Pointer_type>(source_type.data);

            if (destination_pointer_type.is_mutable && !source_pointer_type.is_mutable)
                return false;

            // An owned pointer converts to a borrowed one, but not the other way around.
            if (destination_pointer_type.is_owned && !source_pointer_type.is_owned)
                return false;

            if (destination_pointer_type.element_type.empty())
                return true;

            if (source_pointer_type.element_type.empty())
                return false;

            if (!has_same_ownership(declaration_database, destination_pointer_type.element_type[0], source_pointer_type.element_type[0]))
                return false;

            if (is_c_string_element_conversion(declaration_database, destination_pointer_type.element_type[0], source_pointer_type.element_type[0]))
                return false;

            return can_assign_type(declaration_database, destination_pointer_type.element_type[0], source_pointer_type.element_type[0]);
        }

        if (is_function_pointer(destination_type) && is_null_pointer_type(source_type))
            return true;

        if (std::holds_alternative<iris::Array_slice_type>(destination_type.data))
        {
            iris::Array_slice_type const& destination_array_slice_type = std::get<iris::Array_slice_type>(destination_type.data);

            // Only another owned slice can become an owned slice. The memory of an array is not allocated.
            if (destination_array_slice_type.is_owned && !(std::holds_alternative<iris::Array_slice_type>(source_type.data) && std::get<iris::Array_slice_type>(source_type.data).is_owned))
                return false;

            if (std::holds_alternative<iris::Array_slice_type>(source_type.data))
            {
                iris::Array_slice_type const& source_array_slice_type = std::get<iris::Array_slice_type>(source_type.data);

                if (destination_array_slice_type.is_mutable && !source_array_slice_type.is_mutable)
                    return false;

                if (destination_array_slice_type.element_type.empty() && source_array_slice_type.element_type.empty())
                    return true;

                if (destination_array_slice_type.element_type.empty() || source_array_slice_type.element_type.empty())
                    return false;

                if (!has_same_ownership(declaration_database, destination_array_slice_type.element_type[0], source_array_slice_type.element_type[0]))
                    return false;

                if (destination_array_slice_type.is_mutable && is_c_string_element_conversion(declaration_database, destination_array_slice_type.element_type[0], source_array_slice_type.element_type[0]))
                    return false;

                return can_assign_type(declaration_database, destination_array_slice_type.element_type[0], source_array_slice_type.element_type[0]);
            }
            else if (std::holds_alternative<iris::Constant_array_type>(source_type.data))
            {
                iris::Constant_array_type const& constant_array_type = std::get<iris::Constant_array_type>(source_type.data);

                if (destination_array_slice_type.element_type.empty() && constant_array_type.value_type.empty())
                    return true;

                if (destination_array_slice_type.element_type.empty() || constant_array_type.value_type.empty())
                    return false;

                if (!has_same_ownership(declaration_database, destination_array_slice_type.element_type[0], constant_array_type.value_type[0]))
                    return false;

                if (destination_array_slice_type.is_mutable && is_c_string_element_conversion(declaration_database, destination_array_slice_type.element_type[0], constant_array_type.value_type[0]))
                    return false;

                return can_assign_type(declaration_database, destination_array_slice_type.element_type[0], constant_array_type.value_type[0]);
            }
            else if (std::holds_alternative<iris::Fixed_capacity_array_type>(source_type.data))
            {
                iris::Fixed_capacity_array_type const& fixed_capacity_array_type = std::get<iris::Fixed_capacity_array_type>(source_type.data);

                if (destination_array_slice_type.element_type.empty() || fixed_capacity_array_type.value_type.empty())
                    return false;

                if (!has_same_ownership(declaration_database, destination_array_slice_type.element_type[0], fixed_capacity_array_type.value_type[0]))
                    return false;

                if (destination_array_slice_type.is_mutable && is_c_string_element_conversion(declaration_database, destination_array_slice_type.element_type[0], fixed_capacity_array_type.value_type[0]))
                    return false;

                return can_assign_type(declaration_database, destination_array_slice_type.element_type[0], fixed_capacity_array_type.value_type[0]);
            }
            else if (iris::is_string_view_type_reference(source_type))
            {
                // A String_view has the layout of an Array_slice::<C_char>, and its characters are read-only.
                return !destination_array_slice_type.is_mutable && destination_array_slice_type.element_type.size() == 1 && destination_array_slice_type.element_type[0] == iris::create_fundamental_type_type_reference(iris::Fundamental_type::C_char);
            }
        }

        if (std::holds_alternative<iris::Constant_array_type>(destination_type.data) && std::holds_alternative<iris::Constant_array_type>(source_type.data))
        {
            iris::Constant_array_type const& destination_array_type = std::get<iris::Constant_array_type>(destination_type.data);
            iris::Constant_array_type const& source_array_type = std::get<iris::Constant_array_type>(source_type.data);
            if (destination_array_type.size != source_array_type.size)
                return false;
            if (destination_array_type.value_type.empty() || source_array_type.value_type.empty())
                return destination_array_type.value_type.empty() && source_array_type.value_type.empty();
            return are_compatible_types(declaration_database, destination_array_type.value_type[0], source_array_type.value_type[0]);
        }

        if (std::holds_alternative<iris::Soa_array_view_type>(destination_type.data))
        {
            iris::Soa_array_view_type const& destination_soa_array_view_type = std::get<iris::Soa_array_view_type>(destination_type.data);

            if (!std::holds_alternative<iris::Soa_array_view_type>(source_type.data))
                return false;

            iris::Soa_array_view_type const& source_soa_array_view_type = std::get<iris::Soa_array_view_type>(source_type.data);

            if (destination_soa_array_view_type.is_mutable && !source_soa_array_view_type.is_mutable)
                return false;

            if (destination_soa_array_view_type.is_owned && !source_soa_array_view_type.is_owned)
                return false;

            if (destination_soa_array_view_type.value_type.empty() && source_soa_array_view_type.value_type.empty())
                return true;

            if (destination_soa_array_view_type.value_type.empty() || source_soa_array_view_type.value_type.empty())
                return false;

            return can_assign_type(
                declaration_database,
                destination_soa_array_view_type.value_type[0],
                source_soa_array_view_type.value_type[0]
            );
        }

        if (is_any_type(destination_type))
            return true;

        return are_compatible_types(declaration_database, destination, source);
    }

    // A temporary array (a literal or a value produced by a call) is visible to nobody else, so it
    // may back a mutable slice even though its expression is not mutable.
    static bool is_temporary_array_expression(
        iris::Statement const& statement,
        iris::Expression_index const expression_index
    )
    {
        if (expression_index.expression_index >= statement.expressions.size())
            return false;

        iris::Expression const& expression = statement.expressions[expression_index.expression_index];

        if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
            return is_temporary_array_expression(statement, std::get<iris::Parenthesis_expression>(expression.data).expression);

        return
            std::holds_alternative<iris::Constant_array_expression>(expression.data) ||
            std::holds_alternative<iris::Call_expression>(expression.data) ||
            std::holds_alternative<iris::Instance_call_expression>(expression.data) ||
            std::holds_alternative<iris::Instantiate_expression>(expression.data);
    }

    // An array that cannot be modified through the source expression must not convert to a slice
    // that can modify its elements.
    static std::optional<iris::compiler::Diagnostic> validate_array_to_slice_mutability(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        iris::Statement const& statement,
        std::optional<iris::Type_reference> const& destination_type,
        iris::Expression_index const source,
        std::optional<Type_info> const& source_type_info,
        std::optional<iris::Source_range> const& source_range
    )
    {
        if (!destination_type.has_value() || !source_type_info.has_value() || source_type_info->is_mutable)
            return std::nullopt;

        std::optional<iris::Type_reference> const underlying_destination_type = get_underlying_type(declaration_database, destination_type.value());
        if (!underlying_destination_type.has_value() || !std::holds_alternative<iris::Array_slice_type>(underlying_destination_type->data))
            return std::nullopt;

        if (!std::get<iris::Array_slice_type>(underlying_destination_type->data).is_mutable)
            return std::nullopt;

        std::optional<iris::Type_reference> const underlying_source_type = get_underlying_type(declaration_database, source_type_info->type);
        if (!underlying_source_type.has_value())
            return std::nullopt;

        bool const is_array =
            std::holds_alternative<iris::Constant_array_type>(underlying_source_type->data) ||
            std::holds_alternative<iris::Fixed_capacity_array_type>(underlying_source_type->data);
        if (!is_array)
            return std::nullopt;

        if (is_temporary_array_expression(statement, source))
            return std::nullopt;

        return create_error_diagnostic(
            core_module.source_file_path,
            source_range,
            "Cannot create a mutable slice of a non-mutable array. Declare the array 'mutable', or use 'Array_slice::<T>'."
        );
    }

    static std::optional<iris::compiler::Diagnostic> validate_array_to_slice_mutability(
        Validate_expression_parameters const& parameters,
        std::optional<iris::Type_reference> const& destination_type,
        iris::Expression_index const source,
        std::optional<iris::Source_range> const& source_range
    )
    {
        if (source.expression_index >= parameters.expression_types.size())
            return std::nullopt;

        return validate_array_to_slice_mutability(
            parameters.core_module,
            parameters.declaration_database,
            parameters.statement,
            destination_type,
            source,
            parameters.expression_types[source.expression_index],
            source_range
        );
    }

    std::array<std::string_view, 15> get_reserved_keywords()
    {
        return
        {
            "Byte",
            "Int8",
            "Int16",
            "Int32",
            "Int64",
            "Uint8",
            "Uint16",
            "Uint32",
            "Uint64",
            "Float16",
            "Float32",
            "Float64",
            "true",
            "false",
            "pipeline",
        };
    }

    Memory_safety_level get_effective_memory_safety_level(
        iris::Module const& core_module,
        Scope const& scope,
        Declaration_database const& declaration_database
    )
    {
        if (scope.is_unsafe)
            return Memory_safety_level::Unchecked;

        if (core_module.memory_safety.has_value())
        {
            std::optional<Memory_safety_level> const level = iris::parse_memory_safety_level(core_module.memory_safety.value());
            if (level.has_value())
                return level.value();
        }

        auto const location = declaration_database.default_memory_safety_levels.find(core_module.name);
        if (location != declaration_database.default_memory_safety_levels.end())
            return location->second;

        return Memory_safety_level::Checked;
    }

    std::optional<iris::compiler::Diagnostic> create_memory_safety_diagnostic(
        iris::Module const& core_module,
        Scope const& scope,
        Declaration_database const& declaration_database,
        std::optional<iris::Source_range> const& source_range,
        std::string_view const message
    )
    {
        switch (get_effective_memory_safety_level(core_module, scope, declaration_database))
        {
            case Memory_safety_level::Checked:
                return create_error_diagnostic(core_module.source_file_path, source_range, message);
            case Memory_safety_level::Warn:
                return create_warning_diagnostic(core_module.source_file_path, source_range, message);
            case Memory_safety_level::Unchecked:
                return std::nullopt;
        }

        return std::nullopt;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_module(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        // TODO validate module name

        if (core_module.memory_safety.has_value() && !iris::parse_memory_safety_level(core_module.memory_safety.value()).has_value())
        {
            return
            {
                create_error_diagnostic(
                    core_module.source_file_path,
                    core_module.memory_safety_source_range,
                    std::format(
                        "Invalid memory safety level '{}'. Expected 'checked', 'warn' or 'unchecked'.",
                        core_module.memory_safety.value()
                    )
                )
            };
        }

        {
            std::pmr::vector<iris::compiler::Diagnostic> const diagnostics = validate_imports(
                core_module,
                declaration_database,
                temporaries_allocator
            );
            if (!diagnostics.empty())
                return diagnostics;
        }

        {
            std::pmr::vector<iris::compiler::Diagnostic> const diagnostics = validate_type_references(
                core_module,
                declaration_database,
                temporaries_allocator
            );
            if (!diagnostics.empty())
                return diagnostics;
        }

        {
            std::pmr::vector<iris::compiler::Diagnostic> const diagnostics = validate_declarations(
                core_module,
                declaration_database,
                temporaries_allocator
            );
            if (!diagnostics.empty())
                return diagnostics;
        }

        return {};
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_type_instance(
        iris::Module const& core_module,
        iris::Type_reference const& type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    );

    struct Function_instance_request
    {
        Instance_call_key key;
        std::size_t depth;
    };

    static void add_function_instance_requests(
        std::pmr::vector<Function_instance_request>& requests,
        std::string_view const module_name,
        Scope const& scope,
        iris::Statement const& statement,
        std::size_t const depth,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        for (iris::Expression const& expression : statement.expressions)
        {
            if (std::holds_alternative<iris::Instance_call_expression>(expression.data))
            {
                iris::Instance_call_expression const& instance_call_expression = std::get<iris::Instance_call_expression>(expression.data);
                iris::Expression const& callee = statement.expressions[instance_call_expression.left_hand_side.expression_index];

                // Null for the builtin functions that take type arguments.
                if (get_function_constructor(declaration_database, module_name, callee, statement) == nullptr)
                    continue;

                // Code generation instantiates it once the arguments are known.
                std::optional<std::pmr::vector<iris::Statement>> arguments = resolve_instance_call_arguments(declaration_database, instance_call_expression.arguments);
                if (!arguments.has_value())
                    continue;

                Instance_call_key key = create_instance_call_key(declaration_database, module_name, instance_call_expression, statement);
                key.arguments = std::move(arguments.value());
                requests.push_back({ .key = std::move(key), .depth = depth });
            }
            else if (std::holds_alternative<iris::Constant_array_expression>(expression.data))
            {
                for (iris::Statement const& element : std::get<iris::Constant_array_expression>(expression.data).array_data)
                    add_function_instance_requests(requests, module_name, scope, element, depth, declaration_database, temporaries_allocator);
            }
            else if (std::holds_alternative<iris::Call_expression>(expression.data))
            {
                std::optional<Deduced_instance_call> const deduced_instance_call = deduce_instance_call_arguments(
                    declaration_database,
                    module_name,
                    scope,
                    statement,
                    std::get<iris::Call_expression>(expression.data),
                    temporaries_allocator
                );
                if (!deduced_instance_call.has_value())
                    continue;

                Instance_call_key key
                {
                    .module_name = deduced_instance_call->custom_type_reference.module_reference.name,
                    .function_constructor_name = deduced_instance_call->custom_type_reference.name,
                    .arguments = deduced_instance_call->arguments
                };
                requests.push_back({ .key = std::move(key), .depth = depth });
            }
        }
    }

    static void add_function_instance_requests(
        std::pmr::vector<Function_instance_request>& requests,
        iris::Module const& core_module,
        iris::Function_declaration const& declaration,
        iris::Function_definition const& definition,
        std::size_t const depth,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        Scope scope
        {
            .variables{temporaries_allocator}
        };
        add_parameters_to_scope(
            scope,
            declaration.input_parameter_names,
            declaration.type.input_parameter_types,
            declaration.input_parameter_source_positions
        );
        add_module_pipelines_to_scope(scope, core_module);

        visit_statements_using_scope_including_lambda_bodies(
            core_module.name,
            &declaration,
            scope,
            definition.statements,
            declaration_database,
            [&](iris::Statement const& statement, Scope const& statement_scope) -> void
            {
                add_function_instance_requests(requests, core_module.name, statement_scope, statement, depth, declaration_database, temporaries_allocator);
            }
        );
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_instantiated_functions(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        // An instance that instantiates itself with a larger type every time never finishes.
        constexpr std::size_t maximum_depth = 64;

        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};
        std::pmr::vector<Function_instance_request> requests{temporaries_allocator};

        for (Module_declarations const* const declarations : { &core_module.export_declarations, &core_module.internal_declarations })
        {
            for (iris::Global_variable_declaration const& declaration : declarations->global_variable_declarations)
                add_function_instance_requests(requests, core_module.name, Scope{}, declaration.initial_value, 0, declaration_database, temporaries_allocator);

            for (iris::Function_declaration const& declaration : declarations->function_declarations)
            {
                std::optional<Function_definition const*> const definition = find_function_definition(core_module, declaration.name);
                if (definition.has_value())
                    add_function_instance_requests(requests, core_module, declaration, *definition.value(), 0, declaration_database, temporaries_allocator);
            }
        }

        std::unordered_set<std::string> visited;

        while (!requests.empty())
        {
            Function_instance_request const request = std::move(requests.back());
            requests.pop_back();

            if (!visited.insert(mangle_instance_call_name(request.key)).second)
                continue;

            iris::Module const* const constructor_module = find_module(declaration_database, request.key.module_name);
            Function_constructor const* const function_constructor = get_function_constructor(declaration_database, request.key.module_name, request.key.function_constructor_name);
            if (constructor_module == nullptr || function_constructor == nullptr || function_constructor->parameters.size() != request.key.arguments.size())
                continue;

            if (request.depth > maximum_depth)
            {
                diagnostics.push_back(
                    create_error_diagnostic(
                        constructor_module->source_file_path,
                        function_constructor->source_location.has_value() ? std::optional<iris::Source_range>{ function_constructor->source_location->range } : std::nullopt,
                        std::format("Function constructor '{}' instantiates itself without end.", function_constructor->name)
                    )
                );
                break;
            }

            Function_expression const instance = create_instance_call_expression_value(*function_constructor, request.key.arguments, request.key);

            std::pmr::vector<iris::compiler::Diagnostic> const instance_diagnostics = validate_function(
                *constructor_module,
                instance.declaration,
                &instance.definition,
                declaration_database,
                temporaries_allocator,
                true
            );
            diagnostics.insert(diagnostics.end(), instance_diagnostics.begin(), instance_diagnostics.end());

            // The types that the module writes are checked with its declarations, before the type arguments are known.
            auto const process_type_reference = [&](iris::Type_reference const& type) -> bool
            {
                if (std::holds_alternative<iris::Type_instance>(type.data))
                {
                    std::pmr::vector<iris::compiler::Diagnostic> const type_diagnostics = validate_type_instance(*constructor_module, type, declaration_database, temporaries_allocator);
                    diagnostics.insert(diagnostics.end(), type_diagnostics.begin(), type_diagnostics.end());
                }
                return false;
            };
            iris::visit_type_references_recursively(instance.declaration, process_type_reference);
            iris::visit_type_references_recursively(instance.definition, process_type_reference);

            add_function_instance_requests(requests, *constructor_module, instance.declaration, instance.definition, request.depth + 1, declaration_database, temporaries_allocator);
        }

        sort_diagnostics(diagnostics);
        remove_duplicate_diagnostics(diagnostics);
        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_module_and_instances(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics = validate_module(
            core_module,
            declaration_database,
            temporaries_allocator
        );

        bool const contains_errors = std::any_of(
            diagnostics.begin(),
            diagnostics.end(),
            [](iris::compiler::Diagnostic const& diagnostic) -> bool { return diagnostic.severity == iris::compiler::Diagnostic_severity::Error; }
        );
        if (contains_errors)
            return diagnostics;

        std::pmr::vector<iris::compiler::Diagnostic> const instance_diagnostics = validate_instantiated_functions(
            core_module,
            declaration_database,
            temporaries_allocator
        );
        diagnostics.insert(diagnostics.end(), instance_diagnostics.begin(), instance_diagnostics.end());

        return diagnostics;
    }

    static bool is_builtin_import(
        std::string_view const module_name
    )
    {
        return module_name == "iris.builtin" || module_name == "iris.json";
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_imports(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        std::pmr::unordered_set<std::string_view> all_names{temporaries_allocator};

        for (Import_module_with_alias const& import_module : core_module.dependencies.alias_imports)
        {
            if (all_names.contains(import_module.alias))
            {
                diagnostics.push_back(
                    create_error_diagnostic(
                        core_module.source_file_path,
                        create_sub_source_range(
                            import_module.source_range,
                            11 + import_module.module_name.size(),
                            import_module.alias.size()
                        ),
                        std::format("Duplicate import alias '{}'.", import_module.alias)
                    )
                );
            }
            else
            {
                all_names.insert(import_module.alias);
            }

            if (is_builtin_import(import_module.module_name))
                continue;

            auto const location = declaration_database.map.find(import_module.module_name);
            if (location == declaration_database.map.end())
            {
                diagnostics.push_back(
                    create_error_diagnostic(
                        core_module.source_file_path,
                        create_sub_source_range(
                            import_module.source_range,
                            7,
                            import_module.module_name.size()
                        ),
                        std::format("Cannot find module '{}'.", import_module.module_name)
                    )
                );
            }
        }

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_type_references(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        auto const process_type_reference = [&](
            std::string_view const declaration_name,
            iris::Type_reference const& type
        ) -> bool
        {
            std::pmr::vector<iris::compiler::Diagnostic> const current_diagnostics = validate_type_reference(
                core_module,
                type,
                declaration_database,
                temporaries_allocator
            );

            if (!current_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), current_diagnostics.begin(), current_diagnostics.end());

            return false;
        };

        visit_type_references_recursively_with_declaration_name(core_module, process_type_reference);

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_soa_array_type(
        iris::Module const& core_module,
        iris::Type_reference const& type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        (void)temporaries_allocator;

        iris::Soa_array_type const& soa_array_type = std::get<iris::Soa_array_type>(type.data);
        if (soa_array_type.value_type.empty())
            return {};

        iris::Type_reference const& element_type = soa_array_type.value_type.front();

        if (!is_custom_type_reference(element_type))
        {
            return
            {
                create_error_diagnostic_with_code(
                    core_module.source_file_path,
                    element_type.source_range.has_value() ? element_type.source_range : type.source_range,
                    "Soa_array element type must be a struct type.",
                    Diagnostic_code::Soa_element_type_not_a_struct,
                    {}
                )
            };
        }

        std::optional<Declaration> const declaration = find_declaration(
            declaration_database,
            element_type
        );

        if (!declaration.has_value())
            return {};

        if (!std::holds_alternative<Struct_declaration const*>(declaration.value().data))
        {
            return
            {
                create_error_diagnostic_with_code(
                    core_module.source_file_path,
                    element_type.source_range.has_value() ? element_type.source_range : type.source_range,
                    "Soa_array element type must be a struct type.",
                    Diagnostic_code::Soa_element_type_not_a_struct,
                    {}
                )
            };
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_soa_array_view_type(
        iris::Module const& core_module,
        iris::Type_reference const& type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        (void)temporaries_allocator;

        iris::Soa_array_view_type const& soa_array_view_type = std::get<iris::Soa_array_view_type>(type.data);
        if (soa_array_view_type.value_type.empty())
            return {};

        iris::Type_reference const& element_type = soa_array_view_type.value_type.front();

        if (!is_custom_type_reference(element_type))
        {
            return
            {
                create_error_diagnostic_with_code(
                    core_module.source_file_path,
                    element_type.source_range.has_value() ? element_type.source_range : type.source_range,
                    "Soa_array_view element type must be a struct type.",
                    Diagnostic_code::Soa_element_type_not_a_struct,
                    {}
                )
            };
        }

        std::optional<Declaration> const declaration = find_declaration(
            declaration_database,
            element_type
        );

        if (!declaration.has_value())
            return {};

        if (!std::holds_alternative<Struct_declaration const*>(declaration.value().data))
        {
            return
            {
                create_error_diagnostic_with_code(
                    core_module.source_file_path,
                    element_type.source_range.has_value() ? element_type.source_range : type.source_range,
                    "Soa_array_view element type must be a struct type.",
                    Diagnostic_code::Soa_element_type_not_a_struct,
                    {}
                )
            };
        }

        return {};
    }

    struct Owning_union_member
    {
        iris::Type_instance type_instance;
        std::pmr::string member_name;
    };

    // Looks for an instance of a type constructor that returns a union, where a type argument makes a member own memory.
    // It can be the type itself, or an instance that its members use.
    static std::optional<Owning_union_member> find_owning_union_member(
        Declaration_database const& declaration_database,
        iris::Type_instance const& type_instance,
        std::pmr::unordered_set<std::pmr::string>& visited,
        std::uint32_t const depth
    )
    {
        // An instance that uses itself with a larger type every time never finishes.
        if (depth > 16)
            return std::nullopt;

        if (!visited.insert(mangle_type_instance_name(type_instance)).second)
            return std::nullopt;

        // What a type constructor owns without its type arguments is reported where it is declared.
        bool const has_owned_argument = std::any_of(type_instance.arguments.begin(), type_instance.arguments.end(), [&](iris::Statement const& argument) -> bool
        {
            return std::any_of(argument.expressions.begin(), argument.expressions.end(), [&](iris::Expression const& expression) -> bool
            {
                return std::holds_alternative<iris::Type_expression>(expression.data) && is_owned_type(declaration_database, std::get<iris::Type_expression>(expression.data).type);
            });
        });
        if (!has_owned_argument)
            return std::nullopt;

        iris::Custom_type_reference const& type_constructor = type_instance.type_constructor;
        std::optional<Declaration> const declaration = find_declaration(declaration_database, type_constructor.module_reference.name, type_constructor.name);
        if (!declaration.has_value() || !std::holds_alternative<iris::Type_constructor const*>(declaration->data))
            return std::nullopt;
        if (std::get<iris::Type_constructor const*>(declaration->data)->parameters.size() != type_instance.arguments.size())
            return std::nullopt;

        Declaration_instance_storage const storage = instantiate_type_instance(declaration_database, type_instance);

        std::optional<Owning_union_member> output;
        auto const process_members = [&](std::span<iris::Type_reference const> const member_types) -> void
        {
            for (iris::Type_reference const& member_type : member_types)
            {
                iris::visit_type_references_recursively(member_type, [&](iris::Type_reference const& nested_type) -> bool
                {
                    if (!output.has_value() && std::holds_alternative<iris::Type_instance>(nested_type.data))
                        output = find_owning_union_member(declaration_database, std::get<iris::Type_instance>(nested_type.data), visited, depth + 1);
                    return output.has_value();
                });
            }
        };

        if (std::holds_alternative<iris::Struct_declaration>(storage.data))
        {
            process_members(std::get<iris::Struct_declaration>(storage.data).member_types);
        }
        else if (std::holds_alternative<iris::Tagged_union_declaration>(storage.data))
        {
            process_members(get_data_member_types(std::get<iris::Tagged_union_declaration>(storage.data)));
        }
        else if (std::holds_alternative<iris::Union_declaration>(storage.data))
        {
            iris::Union_declaration const& union_declaration = std::get<iris::Union_declaration>(storage.data);
            for (std::size_t member_index = 0; member_index < union_declaration.member_types.size(); ++member_index)
            {
                if (is_owned_type(declaration_database, union_declaration.member_types[member_index]))
                    return Owning_union_member{ .type_instance = type_instance, .member_name = union_declaration.member_names[member_index] };
            }

            process_members(union_declaration.member_types);
        }

        return output;
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_type_instance(
        iris::Module const& core_module,
        iris::Type_reference const& type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::unordered_set<std::pmr::string> visited{temporaries_allocator};
        std::optional<Owning_union_member> const owning_member = find_owning_union_member(declaration_database, std::get<iris::Type_instance>(type.data), visited, 0);
        if (!owning_member.has_value())
            return {};

        // In `Box::<Either::<*owned Int32, Int32>>`, the argument is a type of its own, which is reported there.
        bool const is_in_arguments = iris::visit_type_references_recursively(type, [&](iris::Type_reference const& nested_type) -> bool
        {
            return &nested_type != &type && std::holds_alternative<iris::Type_instance>(nested_type.data) && std::get<iris::Type_instance>(nested_type.data) == owning_member->type_instance;
        });
        if (is_in_arguments)
            return {};

        // Nothing says which member of a union is the active one, so nothing can say who owns the memory.
        std::optional<iris::compiler::Diagnostic> diagnostic = create_memory_safety_diagnostic(
            core_module,
            Scope{},
            declaration_database,
            type.source_range,
            std::format(
                "The union member '{}' of '{}' cannot own memory. Use a type argument without 'owned'.",
                owning_member->member_name,
                iris::format_type_reference(core_module.dependencies, iris::Type_reference{ .data = owning_member->type_instance }, temporaries_allocator, temporaries_allocator)
            )
        );
        if (!diagnostic.has_value())
            return {};

        return { std::move(diagnostic.value()) };
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_type_reference(
        iris::Module const& core_module,
        iris::Type_reference const& type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        if (std::holds_alternative<iris::Type_instance>(type.data))
        {
            return validate_type_instance(
                core_module,
                type,
                declaration_database,
                temporaries_allocator
            );
        }

        if (is_custom_type_reference(type))
        {   
            return validate_custom_type_reference(
                core_module,
                type,
                declaration_database,
                temporaries_allocator
            );
        }
        else if (std::holds_alternative<iris::Integer_type>(type.data))
        {
            return validate_integer_type(
                core_module,
                type,
                declaration_database,
                temporaries_allocator
            );
        }
        else if (std::holds_alternative<iris::Soa_array_type>(type.data))
        {
            return validate_soa_array_type(
                core_module,
                type,
                declaration_database,
                temporaries_allocator
            );
        }
        else if (std::holds_alternative<iris::Soa_array_view_type>(type.data))
        {
            return validate_soa_array_view_type(
                core_module,
                type,
                declaration_database,
                temporaries_allocator
            );
        }
        else if (is_simd_type_reference(type) || is_simd_mask_type_reference(type))
        {
            return validate_simd_type(
                core_module,
                type,
                declaration_database,
                temporaries_allocator
            );
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_simd_type(
        iris::Module const& core_module,
        iris::Type_reference const& type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::string_view const type_name = is_simd_mask_type_reference(type) ? "Simd_mask" : "Simd";

        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        std::optional<iris::Type_reference> const element_type = get_simd_element_type(type);
        if (element_type.has_value() && !std::holds_alternative<iris::Parameter_type>(element_type->data))
        {
            std::optional<iris::Type_reference> const underlying_element_type = get_underlying_type(declaration_database, element_type.value());
            if (underlying_element_type.has_value() && !is_valid_simd_element_type(underlying_element_type.value()))
            {
                std::pmr::string const element_type_name = iris::format_type_reference(core_module.dependencies, element_type.value(), temporaries_allocator, temporaries_allocator);

                diagnostics.push_back(
                    create_error_diagnostic(
                        core_module.source_file_path,
                        element_type->source_range.has_value() ? element_type->source_range : type.source_range,
                        std::format("{} lanes must be integers or floating point numbers, but got '{}'.", type_name, element_type_name)
                    )
                );
            }
        }

        std::optional<std::uint64_t> const lane_count = get_simd_lane_count(type);
        if (lane_count.has_value() && !is_valid_simd_lane_count(lane_count.value()))
        {
            diagnostics.push_back(
                create_error_diagnostic(
                    core_module.source_file_path,
                    type.source_range,
                    std::format("{} lane count must be a power of two between 1 and 64, but got {}.", type_name, lane_count.value())
                )
            );
        }

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_custom_type_reference(
        iris::Module const& core_module,
        iris::Type_reference const& type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::optional<Declaration> const declaration = find_declaration(
            declaration_database,
            type
        );

        if (!declaration.has_value())
        {
            std::pmr::string const type_name = iris::format_type_reference(core_module.dependencies, type, temporaries_allocator, temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    core_module.source_file_path,
                    type.source_range,
                    std::format("Type '{}' does not exist.", type_name)
                )
            };
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_integer_type(
        iris::Module const& core_module,
        iris::Type_reference const& type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        iris::Integer_type const& integer_type = std::get<iris::Integer_type>(type.data);

        if (integer_type.number_of_bits != 8 && integer_type.number_of_bits != 16 && integer_type.number_of_bits != 32 && integer_type.number_of_bits != 64)
        {
            std::pmr::string const type_name = iris::format_type_reference(core_module.dependencies, type, temporaries_allocator, temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    core_module.source_file_path,
                    type.source_range,
                    std::format("Type '{}' does not exist.", type_name)
                )
            };
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_declarations(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        std::pmr::unordered_set<std::string_view> all_names{temporaries_allocator};

        std::array<std::string_view, 15> const reserved_keywords = get_reserved_keywords();

        auto const process_declaration_name = [&](
            std::string_view const name,
            std::optional<Source_range_location> const& source_location
        ) -> void
        {
            if (all_names.contains(name))
            {
                diagnostics.push_back(
                    create_error_diagnostic(
                        core_module.source_file_path,
                        create_source_range_from_source_location(source_location, name.size()),
                        std::format("Duplicate declaration name '{}'.", name)
                    )
                );
            }
            else
            {
                all_names.insert(name);
            }

            auto const location = std::find(reserved_keywords.begin(), reserved_keywords.end(), name);
            if (location != reserved_keywords.end())
            {
                diagnostics.push_back(
                    create_error_diagnostic(
                        core_module.source_file_path,
                        create_source_range_from_source_location(source_location, name.size()),
                        std::format("Invalid declaration name '{}' which is a reserved keyword.", name)
                    )
                );
            }
        };

        auto const process_alias_declaration = [&](Alias_type_declaration const& declaration) -> void
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::pmr::vector<iris::compiler::Diagnostic> declaration_diagnostics = validate_alias_type_declaration(
                core_module,
                declaration,
                declaration_database,
                temporaries_allocator
            );

            if (!declaration_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
        };

        for (Alias_type_declaration const& declaration : core_module.export_declarations.alias_type_declarations)
        {
            process_alias_declaration(declaration);
        }

        for (Alias_type_declaration const& declaration : core_module.internal_declarations.alias_type_declarations)
        {
            process_alias_declaration(declaration);
        }

        for (Enum_declaration const& declaration : core_module.export_declarations.enum_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::pmr::vector<iris::compiler::Diagnostic> declaration_diagnostics = validate_enum_declaration(
                core_module,
                declaration,
                declaration_database,
                temporaries_allocator
            );
            
            if (!declaration_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
        }

        for (Enum_declaration const& declaration : core_module.internal_declarations.enum_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::pmr::vector<iris::compiler::Diagnostic> const declaration_diagnostics = validate_enum_declaration(
                core_module,
                declaration,
                declaration_database,
                temporaries_allocator
            );
            
            if (!declaration_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
        }

        for (Global_variable_declaration const& declaration : core_module.export_declarations.global_variable_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::pmr::vector<iris::compiler::Diagnostic> const declaration_diagnostics = validate_global_variable_declaration(
                core_module,
                declaration,
                declaration_database,
                temporaries_allocator
            );
            
            if (!declaration_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
        }

        for (Global_variable_declaration const& declaration : core_module.internal_declarations.global_variable_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::pmr::vector<iris::compiler::Diagnostic> const declaration_diagnostics = validate_global_variable_declaration(
                core_module,
                declaration,
                declaration_database,
                temporaries_allocator
            );
            
            if (!declaration_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
        }

        for (Lambda_declaration const& declaration : core_module.export_declarations.lambda_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);
        }

        for (Lambda_declaration const& declaration : core_module.internal_declarations.lambda_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);
        }

        for (Struct_declaration const& declaration : core_module.export_declarations.struct_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::pmr::vector<iris::compiler::Diagnostic> const declaration_diagnostics = validate_struct_declaration(
                core_module,
                declaration,
                declaration_database,
                temporaries_allocator
            );

            if (!declaration_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
        }

        for (Struct_declaration const& declaration : core_module.internal_declarations.struct_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::pmr::vector<iris::compiler::Diagnostic> const declaration_diagnostics = validate_struct_declaration(
                core_module,
                declaration,
                declaration_database,
                temporaries_allocator
            );

            if (!declaration_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
        }

        for (Union_declaration const& declaration : core_module.export_declarations.union_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::pmr::vector<iris::compiler::Diagnostic> const declaration_diagnostics = validate_union_declaration(
                core_module,
                declaration,
                declaration_database,
                temporaries_allocator
            );

            if (!declaration_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
        }

        for (Tagged_union_declaration const& declaration : core_module.export_declarations.tagged_union_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::pmr::vector<iris::compiler::Diagnostic> const declaration_diagnostics = validate_tagged_union_declaration(
                core_module,
                declaration,
                declaration_database,
                temporaries_allocator
            );

            if (!declaration_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
        }

        for (Union_declaration const& declaration : core_module.internal_declarations.union_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::pmr::vector<iris::compiler::Diagnostic> const declaration_diagnostics = validate_union_declaration(
                core_module,
                declaration,
                declaration_database,
                temporaries_allocator
            );

            if (!declaration_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
        }

        for (Tagged_union_declaration const& declaration : core_module.internal_declarations.tagged_union_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::pmr::vector<iris::compiler::Diagnostic> const declaration_diagnostics = validate_tagged_union_declaration(
                core_module,
                declaration,
                declaration_database,
                temporaries_allocator
            );

            if (!declaration_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
        }

        for (Function_declaration const& declaration : core_module.export_declarations.function_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::optional<Function_definition const*> const definition = find_function_definition(core_module, declaration.name);

            std::pmr::vector<iris::compiler::Diagnostic> const function_diagnostics = validate_function(
                core_module,
                declaration,
                definition.has_value() ? definition.value() : nullptr,
                declaration_database,
                temporaries_allocator
            );

            if (!function_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), function_diagnostics.begin(), function_diagnostics.end());
        }

        for (Function_declaration const& declaration : core_module.internal_declarations.function_declarations)
        {
            process_declaration_name(declaration.name, declaration.source_location);

            std::optional<Function_definition const*> const definition = find_function_definition(core_module, declaration.name);

            std::pmr::vector<iris::compiler::Diagnostic> const function_diagnostics = validate_function(
                core_module,
                declaration,
                definition.has_value() ? definition.value() : nullptr,
                declaration_database,
                temporaries_allocator
            );

            if (!function_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), function_diagnostics.begin(), function_diagnostics.end());
        }

        // An exported pipeline would expand in other modules, where the names its stages read do not
        // resolve to what they mean here.
        for (Pipeline_expression const& declaration : core_module.export_declarations.pipeline_declarations)
        {
            std::optional<iris::Source_range> const name_range =
                declaration.name_source_position.has_value() ?
                std::optional<iris::Source_range>{ iris::Source_range{ .start = declaration.name_source_position.value(), .end = { .line = declaration.name_source_position->line, .column = declaration.name_source_position->column + static_cast<std::uint32_t>(declaration.name.size()) } } } :
                std::nullopt;

            diagnostics.push_back(
                create_error_diagnostic(
                    core_module.source_file_path,
                    name_range,
                    std::format("Pipeline '{}' cannot be exported: declare it without 'export'.", declaration.name)
                )
            );
        }

        // A module-level pipeline is validated once, with only module-level names in scope.
        for (Pipeline_expression const& declaration : core_module.internal_declarations.pipeline_declarations)
        {
            iris::Statement statement;
            statement.expressions.push_back(iris::Expression{ .data = declaration });

            std::pmr::vector<iris::compiler::Diagnostic> const pipeline_diagnostics = validate_statements(
                core_module,
                nullptr,
                Scope{},
                std::span<iris::Statement const>{ &statement, 1 },
                declaration_database,
                temporaries_allocator
            );

            diagnostics.insert(diagnostics.end(), pipeline_diagnostics.begin(), pipeline_diagnostics.end());
        }

        for (Function_constructor const& declaration : core_module.export_declarations.function_constructors)
        {
            process_declaration_name(declaration.name, declaration.source_location);
        }

        for (Function_constructor const& declaration : core_module.internal_declarations.function_constructors)
        {
            process_declaration_name(declaration.name, declaration.source_location);
        }

        auto const process_type_constructor = [&](Type_constructor const& declaration) -> void
        {
            process_declaration_name(declaration.name, declaration.source_location);

            Union_declaration const* const union_declaration = find_union_of_type_constructor(declaration);
            if (union_declaration != nullptr)
            {
                Union_declaration named_union = *union_declaration;
                named_union.name = declaration.name;
                named_union.source_location = declaration.source_location;

                std::pmr::vector<iris::compiler::Diagnostic> const declaration_diagnostics = validate_union_declaration(
                    core_module,
                    named_union,
                    declaration_database,
                    temporaries_allocator
                );
                diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
                return;
            }

            Tagged_union_declaration const* const tagged_union = find_tagged_union_of_type_constructor(declaration);
            if (tagged_union == nullptr)
                return;

            Tagged_union_declaration named_tagged_union = *tagged_union;
            named_tagged_union.name = declaration.name;
            named_tagged_union.source_location = declaration.source_location;

            std::pmr::vector<iris::compiler::Diagnostic> const declaration_diagnostics = validate_tagged_union_declaration(
                core_module,
                named_tagged_union,
                declaration_database,
                temporaries_allocator
            );
            diagnostics.insert(diagnostics.end(), declaration_diagnostics.begin(), declaration_diagnostics.end());
        };

        for (Type_constructor const& declaration : core_module.export_declarations.type_constructors)
            process_type_constructor(declaration);

        for (Type_constructor const& declaration : core_module.internal_declarations.type_constructors)
            process_type_constructor(declaration);

        sort_diagnostics(diagnostics);
        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_alias_type_declaration(
        iris::Module const& core_module,
        iris::Alias_type_declaration const& declaration,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        if (declaration.type.empty())
            return diagnostics;

        // Walk the chain by hand so that the alias the cycle closes on can be named.
        std::pmr::vector<Alias_type_declaration const*> visited{temporaries_allocator};
        visited.push_back(&declaration);

        std::optional<Type_reference> current = declaration.type[0];

        while (current.has_value() && std::holds_alternative<Custom_type_reference>(current->data))
        {
            Custom_type_reference const& custom_type = std::get<Custom_type_reference>(current->data);

            std::optional<Declaration> const next_declaration = find_declaration(
                declaration_database,
                custom_type.module_reference.name,
                custom_type.name
            );

            if (!next_declaration.has_value())
                break;

            if (!std::holds_alternative<Alias_type_declaration const*>(next_declaration->data))
                break;

            Alias_type_declaration const* const next_alias = std::get<Alias_type_declaration const*>(next_declaration->data);

            auto const location = std::find(visited.begin(), visited.end(), next_alias);
            if (location != visited.end())
            {
                diagnostics.push_back(
                    create_error_diagnostic(
                        core_module.source_file_path,
                        create_source_range_from_source_location(declaration.source_location, declaration.name.size()),
                        std::format("Alias '{}' is defined in terms of itself.", declaration.name)
                    )
                );
                break;
            }

            visited.push_back(next_alias);

            if (next_alias->type.empty())
                break;

            current = next_alias->type[0];
        }

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_enum_declaration(
        iris::Module const& core_module,
        iris::Enum_declaration const& declaration,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        std::pmr::unordered_set<std::string_view> all_names{temporaries_allocator};

        Scope scope;

        Type_reference const int32_type = create_integer_type_type_reference(32, true);

        for (Enum_value const& value : declaration.values)
        {
            if (all_names.contains(value.name))
            {
                diagnostics.push_back(
                    create_error_diagnostic(
                        core_module.source_file_path,
                        create_source_range_from_source_location(value.source_location, value.name.size()),
                        std::format("Duplicate enum value name '{}.{}'.", declaration.name, value.name)
                    )
                );
            }
            else
            {
                all_names.insert(value.name);
            }

            if (value.value.has_value())
            {
                iris::Statement const& statement = value.value.value();

                std::pmr::vector<std::optional<Type_info>> const expression_types = calculate_expression_type_infos_of_statement(
                    core_module.name,
                    nullptr,
                    scope,
                    statement,
                    std::nullopt,
                    declaration_database,
                    temporaries_allocator
                );

                bool const is_compile_time = is_computable_at_compile_time(
                    core_module,
                    scope,
                    statement,
                    expression_types,
                    declaration_database
                );

                if (!is_compile_time)
                {
                    diagnostics.push_back(
                        create_error_diagnostic(
                            core_module.source_file_path,
                            get_statement_source_range(statement),
                            std::format("The value of '{}.{}' must be computable at compile-time.", declaration.name, value.name)
                        )
                    );
                    continue;
                }

                std::optional<Type_reference> const type = get_expression_type(
                    core_module.name,
                    nullptr,
                    scope,
                    statement,
                    std::nullopt,
                    declaration_database
                );
                
                if (!type.has_value() || type.value() != int32_type)
                {
                    diagnostics.push_back(
                        create_error_diagnostic(
                            core_module.source_file_path,
                            get_statement_source_range(statement),
                            std::format("Enum value '{}.{}' must be a Int32 type.", declaration.name, value.name)
                        )
                    );
                }
            }

            scope.variables.push_back(
                create_variable(value.name, int32_type, false, true, value.source_location.has_value() ? std::optional<iris::Source_position>{iris::Source_position{value.source_location->line, value.source_location->column}} : std::optional<iris::Source_position>{std::nullopt})
            );
        }

        std::pmr::vector<std::int32_t> const numbers = evaluate_leading_enum_values(declaration_database, core_module.name, declaration, temporaries_allocator);
        if (diagnostics.empty() && numbers.size() < declaration.values.size())
        {
            Enum_value const& value = declaration.values[numbers.size()];
            diagnostics.push_back(
                create_error_diagnostic(
                    core_module.source_file_path,
                    get_statement_source_range(value.value.value()),
                    std::format("The compiler cannot calculate the value of '{}.{}'. Use integers, characters, 'true' or 'false', other enum values and global constants, with operators and casts between them.", declaration.name, value.name)
                )
            );
        }

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_global_variable_declaration(
        iris::Module const& core_module,
        iris::Global_variable_declaration const& declaration,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<std::optional<Type_info>> const expression_types = calculate_expression_type_infos_of_statement(
            core_module.name,
            nullptr,
            {},
            declaration.initial_value,
            declaration.type,
            declaration_database,
            temporaries_allocator
        );

        std::optional<iris::Type_reference> const variable_type = declaration.type.has_value() ? declaration.type : get_expression_type_from_type_info(expression_types, 0);
        if (variable_type.has_value() && contains_soa_array(declaration_database, variable_type.value(), 0))
        {
            return
            {
                create_error_diagnostic(
                    core_module.source_file_path,
                    get_statement_source_range(declaration.initial_value),
                    std::format(
                        "Global variable '{}' of type '{}' holds a Soa_array, which is only supported in local variables.",
                        declaration.name,
                        iris::format_type_reference(core_module.dependencies, variable_type, temporaries_allocator, temporaries_allocator)
                    )
                )
            };
        }

        bool const is_compile_time = is_computable_at_compile_time(
            core_module,
            {},
            declaration.initial_value,
            expression_types,
            declaration_database
        );

        if (!is_compile_time)
        {
            return
            {
                create_error_diagnostic(
                    core_module.source_file_path,
                    get_statement_source_range(declaration.initial_value),
                    std::format("The value of '{}' must be computable at compile-time.", declaration.name)
                )
            };
        }

        if (declaration.type.has_value())
        {
            std::optional<iris::Type_reference> const& type_reference = get_expression_type_from_type_info(expression_types, 0);

            if (!are_compatible_types(declaration_database, declaration.type, type_reference) && !is_c_string_conversion(declaration_database, declaration.type, type_reference) && !is_optional_pointer_conversion(declaration_database, declaration.type, type_reference))
            {
                std::pmr::vector<iris::compiler::Diagnostic> element_diagnostics = validate_array_literal_element_types_of_declared_value(core_module, declaration_database, declaration.type, declaration.initial_value, temporaries_allocator);
                if (!element_diagnostics.empty())
                    return element_diagnostics;

                std::pmr::string const provided_type_name = iris::format_type_reference(core_module.dependencies, type_reference, temporaries_allocator, temporaries_allocator);
                std::pmr::string const expected_type_name = iris::format_type_reference(core_module.dependencies, declaration.type, temporaries_allocator, temporaries_allocator);

                return
                {
                    create_error_diagnostic_with_code(
                        core_module.source_file_path,
                        get_statement_source_range(declaration.initial_value),
                        add_c_string_conversion_hint(std::format("Expression type '{}' does not match expected type '{}'.", provided_type_name, expected_type_name), declaration_database, declaration.type, type_reference),
                        Diagnostic_code::Type_mismatch,
                        create_diagnostic_mismatch_type_data(type_reference, declaration.type)
                    )
                };
            }

        }

        return validate_null_safety_of_declared_value(core_module, declaration_database, declaration.type, declaration.initial_value, expression_types, temporaries_allocator);
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_struct_declaration(
        iris::Module const& core_module,
        iris::Struct_declaration const& declaration,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        std::pmr::unordered_set<std::string_view> all_names{temporaries_allocator};

        for (std::size_t member_index = 0; member_index < declaration.member_names.size(); ++member_index)
        {
            std::string_view const member_name = declaration.member_names[member_index];

            std::optional<Source_position> const member_source_position =
                declaration.member_source_positions.has_value() ?
                declaration.member_source_positions.value()[member_index] :
                std::optional<Source_position>{std::nullopt};

            if (all_names.contains(member_name))
            {
                diagnostics.push_back(
                    create_error_diagnostic(
                        core_module.source_file_path,
                        create_source_range_from_source_position(member_source_position, member_name.size()),
                        std::format("Duplicate struct member name '{}.{}'.", declaration.name, member_name)
                    )
                );
            }
            else
            {
                all_names.insert(member_name);
            }

            iris::Type_reference const& member_type = declaration.member_types[member_index];
            iris::Statement const& member_default_value = declaration.member_default_values[member_index];

            std::pmr::vector<std::optional<Type_info>> const expression_types = calculate_expression_type_infos_of_statement(
                core_module.name,
                nullptr,
                {},
                member_default_value,
                member_type,
                declaration_database,
                temporaries_allocator
            );

            bool const is_compile_time = is_computable_at_compile_time(
                core_module,
                {},
                member_default_value,
                expression_types,
                declaration_database
            );

            if (!is_compile_time)
            {
                diagnostics.push_back(
                    create_error_diagnostic(
                        core_module.source_file_path,
                        get_statement_source_range(member_default_value),
                        std::format("The value of '{}.{}' must be computable at compile-time.", declaration.name, member_name)
                    )
                );
                continue;
            }

            std::optional<Type_reference> const& default_value_type = get_expression_type_from_type_info(expression_types, 0);

            if (!are_compatible_types(declaration_database, default_value_type, member_type) && !is_c_string_conversion(declaration_database, member_type, default_value_type) && !is_optional_pointer_conversion(declaration_database, member_type, default_value_type))
            {
                std::pmr::vector<iris::compiler::Diagnostic> element_diagnostics = validate_array_literal_element_types_of_declared_value(core_module, declaration_database, member_type, member_default_value, temporaries_allocator);
                if (!element_diagnostics.empty())
                {
                    diagnostics.insert(diagnostics.end(), std::make_move_iterator(element_diagnostics.begin()), std::make_move_iterator(element_diagnostics.end()));
                    continue;
                }

                std::pmr::string const provided_type_name = iris::format_type_reference(core_module.dependencies, default_value_type, temporaries_allocator, temporaries_allocator);
                std::pmr::string const expected_type_name = iris::format_type_reference(core_module.dependencies, member_type, temporaries_allocator, temporaries_allocator);

                diagnostics.push_back(
                    create_error_diagnostic_with_code(
                        core_module.source_file_path,
                        get_statement_source_range(member_default_value),
                        add_c_string_conversion_hint(
                            std::format(
                                "Expression type '{}' does not match expected type '{}'.",
                                provided_type_name,
                                expected_type_name
                            ),
                            declaration_database,
                            member_type,
                            default_value_type
                        ),
                        Diagnostic_code::Type_mismatch,
                        create_diagnostic_mismatch_type_data(default_value_type, member_type)
                    )
                );
            }
            else if (!is_counted_member(declaration, member_index))
            {
                std::pmr::vector<iris::compiler::Diagnostic> null_diagnostics = validate_null_safety_of_declared_value(core_module, declaration_database, member_type, member_default_value, expression_types, temporaries_allocator);
                diagnostics.insert(diagnostics.end(), std::make_move_iterator(null_diagnostics.begin()), std::make_move_iterator(null_diagnostics.end()));
            }
        }

        return diagnostics;
    }

    static std::string format_enum_values(
        std::string_view const enum_name,
        std::span<std::string_view const> const values
    )
    {
        // Enums of C libraries can have hundreds of values.
        constexpr std::size_t maximum_listed_count = 5;
        std::size_t const listed_count = values.size() > maximum_listed_count + 1 ? maximum_listed_count : values.size();
        std::size_t const remaining_count = values.size() - listed_count;

        std::string output;
        for (std::size_t index = 0; index < listed_count; ++index)
        {
            if (index > 0)
                output += (index + 1 == listed_count && remaining_count == 0) ? " and " : ", ";
            output += std::format("'{}.{}'", enum_name, values[index]);
        }
        if (remaining_count > 0)
            output += std::format(" and {} more", remaining_count);

        return output;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_tagged_union_declaration(
        iris::Module const& core_module,
        iris::Tagged_union_declaration const& declaration,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        std::optional<Source_range> const name_range = create_source_range_from_source_location(declaration.source_location, declaration.name.size());

        auto const report = [&](std::optional<Source_range> const& range, std::string message) -> void
        {
            diagnostics.push_back(create_error_diagnostic(core_module.source_file_path, range, std::move(message)));
        };

        std::pmr::unordered_set<std::string_view> all_names{temporaries_allocator};

        for (std::size_t member_index = 0; member_index < declaration.member_names.size(); ++member_index)
        {
            std::string_view const member_name = declaration.member_names[member_index];

            std::optional<Source_position> const member_source_position =
                declaration.member_source_positions.has_value() ?
                declaration.member_source_positions.value()[member_index] :
                std::optional<Source_position>{std::nullopt};
            std::optional<Source_range> const member_range = create_source_range_from_source_position(member_source_position, member_name.size());

            // The enum that is generated has the same names, so it reports them.
            if (!all_names.insert(member_name).second && !declaration.is_tag_generated)
                report(member_range, std::format("Duplicate tagged union member name '{}.{}'.", declaration.name, member_name));

            if (member_name == "tag")
                report(member_range, std::format("The tagged union '{}' cannot have a member named 'tag', because '.tag' reads which member is active.", declaration.name));
        }

        if (get_data_member_types(declaration).empty())
            report(name_range, std::format("The tagged union '{}' needs a member that has a type. Use an enum if no member carries data.", declaration.name));

        if (declaration.is_tag_generated)
            return diagnostics;

        std::optional<Source_range> const tag_range = declaration.tag_type.source_range.has_value() ? declaration.tag_type.source_range : name_range;

        std::optional<Declaration> const tag_declaration = find_underlying_declaration(declaration_database, declaration.tag_type);
        if (!tag_declaration.has_value() || !std::holds_alternative<Enum_declaration const*>(tag_declaration->data))
        {
            // A type that does not exist is reported where all types are checked.
            if (tag_declaration.has_value() || !std::holds_alternative<Custom_type_reference>(declaration.tag_type.data))
                report(tag_range, std::format("The tag of the tagged union '{}' must be an enum.", declaration.name));
            return diagnostics;
        }

        Enum_declaration const& enum_declaration = *std::get<Enum_declaration const*>(tag_declaration->data);
        std::pmr::string const enum_name = iris::format_type_reference(core_module.dependencies, declaration.tag_type, temporaries_allocator, temporaries_allocator);

        std::pmr::vector<std::string_view> missing_members{temporaries_allocator};
        for (Enum_value const& value : enum_declaration.values)
        {
            if (!all_names.contains(value.name))
                missing_members.push_back(value.name);
        }
        if (!missing_members.empty())
            report(name_range, std::format("The tagged union '{}' has no member for {}.", declaration.name, format_enum_values(enum_name, missing_members)));

        for (std::size_t member_index = 0; member_index < declaration.member_names.size(); ++member_index)
        {
            std::string_view const member_name = declaration.member_names[member_index];
            bool const has_value = std::any_of(enum_declaration.values.begin(), enum_declaration.values.end(), [&](Enum_value const& value) -> bool { return value.name == member_name; });
            if (has_value)
                continue;

            std::optional<Source_range> const member_range =
                declaration.member_source_positions.has_value() ?
                create_source_range_from_source_position(declaration.member_source_positions.value()[member_index], member_name.size()) :
                name_range;
            report(member_range, std::format("The enum '{}' has no value named '{}'.", enum_name, member_name));
        }

        std::optional<std::pmr::vector<std::int32_t>> const numbers = evaluate_enum_values(declaration_database, tag_declaration->module_name, enum_declaration, temporaries_allocator);
        if (numbers.has_value())
        {
            for (std::size_t index = 1; index < numbers->size(); ++index)
            {
                auto const end = numbers->begin() + index;
                auto const location = std::find(numbers->begin(), end, numbers.value()[index]);
                if (location != end)
                {
                    report(
                        tag_range,
                        std::format(
                            "The enum '{}' cannot be a tag, because '{}' and '{}' have the same value.",
                            enum_name,
                            enum_declaration.values[static_cast<std::size_t>(std::distance(numbers->begin(), location))].name,
                            enum_declaration.values[index].name
                        )
                    );
                }
            }
        }

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_union_declaration(
        iris::Module const& core_module,
        iris::Union_declaration const& declaration,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        std::pmr::unordered_set<std::string_view> all_names{temporaries_allocator};

        for (std::size_t member_index = 0; member_index < declaration.member_names.size(); ++member_index)
        {
            std::string_view const member_name = declaration.member_names[member_index];

            std::optional<Source_position> const member_source_position =
                declaration.member_source_positions.has_value() ?
                declaration.member_source_positions.value()[member_index] :
                std::optional<Source_position>{std::nullopt};

            if (all_names.contains(member_name))
            {
                diagnostics.push_back(
                    create_error_diagnostic(
                        core_module.source_file_path,
                        create_source_range_from_source_position(member_source_position, member_name.size()),
                        std::format("Duplicate union member name '{}.{}'.", declaration.name, member_name)
                    )
                );
            }
            else
            {
                all_names.insert(member_name);
            }

            // Nothing says which member of a union is the active one, so nothing can say who owns the memory.
            if (is_owned_type(declaration_database, declaration.member_types[member_index]))
            {
                std::optional<iris::compiler::Diagnostic> diagnostic = create_memory_safety_diagnostic(
                    core_module,
                    Scope{},
                    declaration_database,
                    create_source_range_from_source_position(member_source_position, member_name.size()),
                    std::format("The union member '{}.{}' cannot own memory. Use a type without 'owned'.", declaration.name, member_name)
                );
                if (diagnostic.has_value())
                    diagnostics.push_back(std::move(diagnostic.value()));
            }
        }

        return diagnostics;
    }

    static std::pmr::vector<iris::compiler::Diagnostic> create_function_missing_return_diagnostic(
        iris::Module const& core_module,
        std::string_view const function_name,
        std::optional<Source_range> const& source_range
    )
    {
        return
        {
            create_error_diagnostic(
                core_module.source_file_path,
                source_range,
                std::format("'{}.{}': not all control paths return a value.", core_module.name, function_name)
            )
        };
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_function_return_expressions_with_statements(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::string_view const function_name,
        std::span<iris::Statement const> const statements,
        std::optional<Source_range> const source_range
    );

    static std::pmr::vector<iris::compiler::Diagnostic> validate_function_return_expressions_with_statement_expression(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::string_view const function_name,
        iris::Statement const& last_statement,
        iris::Expression const& last_statement_expression,
        std::optional<Source_range> const source_range
    )
    {
        if (std::holds_alternative<iris::Return_expression>(last_statement_expression.data))
        {
            return {};
        }
        else if (std::holds_alternative<iris::Block_expression>(last_statement_expression.data))
        {
            iris::Block_expression const& block_expression = std::get<iris::Block_expression>(last_statement_expression.data);
            return validate_function_return_expressions_with_statements(core_module, declaration_database, function_name, block_expression.statements, source_range);
        }
        else if (std::holds_alternative<iris::Compile_time_expression>(last_statement_expression.data))
        {
            iris::Compile_time_expression const& compile_time_expression = std::get<iris::Compile_time_expression>(last_statement_expression.data);
            iris::Expression const& right_side_expression = last_statement.expressions[compile_time_expression.expression.expression_index];
            return validate_function_return_expressions_with_statement_expression(core_module, declaration_database, function_name, last_statement, right_side_expression, source_range);
        }
        else if (std::holds_alternative<iris::If_expression>(last_statement_expression.data))
        {
            iris::If_expression const& if_expression = std::get<iris::If_expression>(last_statement_expression.data);

            for (iris::Condition_statement_pair const& serie : if_expression.series)
            {
                std::pmr::vector<iris::compiler::Diagnostic> const serie_diagnostics = validate_function_return_expressions_with_statements(core_module, declaration_database, function_name, serie.then_statements, source_range);
                if (!serie_diagnostics.empty())
                    return serie_diagnostics;
            }

            bool const has_else_clause = !if_expression.series.empty() && !if_expression.series.back().condition.has_value();
            if (!has_else_clause)
                return create_function_missing_return_diagnostic(core_module, function_name, source_range);

            return {};
        }
        else if (std::holds_alternative<iris::Switch_expression>(last_statement_expression.data))
        {
            iris::Switch_expression const& switch_expression = std::get<iris::Switch_expression>(last_statement_expression.data);

            bool has_default_case = false;

            for (std::size_t case_index = 0; case_index < switch_expression.cases.size(); ++case_index)
            {
                iris::Switch_case_expression_pair const& switch_case = switch_expression.cases[case_index];

                if (!switch_case.case_value.has_value())
                    has_default_case = true;

                // An empty case falls through into the next one, which decides whether it returns.
                bool const falls_through_to_next_case = switch_case.statements.empty() && (case_index + 1) < switch_expression.cases.size();
                if (falls_through_to_next_case)
                    continue;

                std::pmr::vector<iris::compiler::Diagnostic> const switch_case_diagnostics = validate_function_return_expressions_with_statements(core_module, declaration_database, function_name, switch_case.statements, source_range);
                if (!switch_case_diagnostics.empty())
                    return switch_case_diagnostics;
            }

            // A switch over an enum has a case for every value, or validate_switch_expression reports it.
            bool const is_enum_switch = std::any_of(
                switch_expression.cases.begin(),
                switch_expression.cases.end(),
                [&](iris::Switch_case_expression_pair const& switch_case) -> bool
                {
                    return switch_case.case_value.has_value() && is_enum_member_expression(declaration_database, core_module.name, last_statement, switch_case.case_value.value());
                }
            );

            if (!has_default_case && !is_enum_switch)
                return create_function_missing_return_diagnostic(core_module, function_name, source_range);

            return {};
        }
        else
        {
            return create_function_missing_return_diagnostic(core_module, function_name, source_range);
        }
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_function_return_expressions_with_statements(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        std::string_view const function_name,
        std::span<iris::Statement const> const statements,
        std::optional<Source_range> const source_range
    )
    {
        if (statements.empty())
            return create_function_missing_return_diagnostic(core_module, function_name, source_range);

        iris::Statement const& last_statement = statements[statements.size() - 1];
        if (last_statement.expressions.empty())
            return create_function_missing_return_diagnostic(core_module, function_name, source_range);

        iris::Expression const& last_statement_expression = last_statement.expressions[0];
        return validate_function_return_expressions_with_statement_expression(core_module, declaration_database, function_name, last_statement, last_statement_expression, source_range);
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_function_return_expressions(
        iris::Module const& core_module,
        Declaration_database const& declaration_database,
        iris::Function_declaration const& declaration,
        iris::Function_definition const& definition
    )
    {
        if (declaration.type.output_parameter_types.empty())
            return {};

        std::optional<iris::Source_range> const source_range = declaration.source_location.has_value() ? declaration.source_location->range : std::optional<iris::Source_range>{std::nullopt};
        return validate_function_return_expressions_with_statements(core_module, declaration_database, declaration.name, definition.statements, source_range);
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_function(
        iris::Module const& core_module,
        iris::Function_declaration const& declaration,
        iris::Function_definition const* const definition,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator,
        bool const is_function_constructor_instance
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        // TODO validate parameters

        {
            std::pmr::vector<iris::compiler::Diagnostic> soa_array_diagnostics = validate_soa_array_function_type(
                core_module,
                declaration.type,
                declaration.source_location.has_value() ? std::optional<iris::Source_range>{ declaration.source_location->range } : std::nullopt,
                declaration_database,
                temporaries_allocator
            );
            diagnostics.insert(diagnostics.end(), std::make_move_iterator(soa_array_diagnostics.begin()), std::make_move_iterator(soa_array_diagnostics.end()));
        }

        {
            Scope scope
            {
                .variables{temporaries_allocator}
            };

            add_parameters_to_scope(
                scope,
                declaration.input_parameter_names,
                declaration.type.input_parameter_types,
                declaration.input_parameter_source_positions
            );
            add_module_pipelines_to_scope(scope, core_module);

            std::pmr::vector<iris::compiler::Diagnostic> pre_condition_diagnostics = validate_function_contracts(
                core_module,
                declaration,
                scope,
                declaration.preconditions,
                declaration_database,
                temporaries_allocator
            );
            if (!pre_condition_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), pre_condition_diagnostics.begin(), pre_condition_diagnostics.end());

            add_parameters_to_scope(
                scope,
                declaration.output_parameter_names,
                declaration.type.output_parameter_types,
                declaration.output_parameter_source_positions
            );
            add_module_pipelines_to_scope(scope, core_module);

            std::pmr::vector<iris::compiler::Diagnostic> post_condition_diagnostics = validate_function_contracts(
                core_module,
                declaration,
                scope,
                declaration.postconditions,
                declaration_database,
                temporaries_allocator
            );
            if (!post_condition_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), post_condition_diagnostics.begin(), post_condition_diagnostics.end());
        }

        {
            std::pmr::vector<iris::compiler::Diagnostic> dependency_diagnostics = validate_function_dependencies(
                core_module,
                declaration,
                is_function_constructor_instance,
                declaration_database,
                temporaries_allocator
            );
            diagnostics.insert(diagnostics.end(), std::make_move_iterator(dependency_diagnostics.begin()), std::make_move_iterator(dependency_diagnostics.end()));
        }

        if (definition != nullptr)
        {
            Scope scope
            {
                .variables{temporaries_allocator},
                .is_function_constructor_instance = is_function_constructor_instance
            };

            add_parameters_to_scope(
                scope,
                declaration.input_parameter_names,
                declaration.type.input_parameter_types,
                declaration.input_parameter_source_positions
            );
            add_module_pipelines_to_scope(scope, core_module);

            std::pmr::vector<iris::compiler::Diagnostic> const definition_diagnostics = validate_statements(
                core_module,
                &declaration,
                scope,
                definition->statements,
                declaration_database,
                temporaries_allocator
            );
            if (!definition_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), definition_diagnostics.begin(), definition_diagnostics.end());

            std::pmr::vector<iris::compiler::Diagnostic> function_missing_return_diagnostics = validate_function_return_expressions(
                core_module,
                declaration_database,
                declaration,
                *definition
            );
            if (!function_missing_return_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), function_missing_return_diagnostics.begin(), function_missing_return_diagnostics.end());

            // The lifetime analysis relies on the types of a body without errors.
            bool const contains_errors = std::any_of(
                diagnostics.begin(),
                diagnostics.end(),
                [](iris::compiler::Diagnostic const& diagnostic) -> bool { return diagnostic.severity == iris::compiler::Diagnostic_severity::Error; }
            );
            if (!contains_errors)
            {
                std::pmr::vector<iris::compiler::Diagnostic> lifetime_diagnostics = check_function_lifetimes(
                    core_module,
                    declaration,
                    *definition,
                    declaration_database,
                    temporaries_allocator
                );
                diagnostics.insert(diagnostics.end(), std::make_move_iterator(lifetime_diagnostics.begin()), std::make_move_iterator(lifetime_diagnostics.end()));
            }
        }

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_function_contracts(
        iris::Module const& core_module,
        Function_declaration const& function_declaration,
        iris::compiler::Scope const& scope,
        std::span<iris::Function_condition const> const function_conditions,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        for (iris::Function_condition const& function_condition : function_conditions)
        {
            std::pmr::vector<iris::compiler::Diagnostic> statement_diagnostics = validate_statement(
                core_module,
                &function_declaration,
                scope,
                function_condition.condition,
                create_bool_type_reference(),
                declaration_database,
                temporaries_allocator
            );
            if (!statement_diagnostics.empty())
            {
                diagnostics.insert(diagnostics.end(), statement_diagnostics.begin(), statement_diagnostics.end());
                continue;
            }

            std::optional<iris::Type_reference> const condition_type_optional = get_expression_type(
                core_module.name,
                &function_declaration,
                scope,
                function_condition.condition,
                std::nullopt,
                declaration_database
            );

            if (!condition_type_optional.has_value() || (!is_bool(condition_type_optional.value()) && !is_c_bool(condition_type_optional.value())))
            {
                std::pmr::string const provided_type_name = iris::format_type_reference(core_module.dependencies, condition_type_optional, temporaries_allocator, temporaries_allocator);

                diagnostics.push_back(
                    create_error_diagnostic(
                        core_module.source_file_path,
                        get_statement_source_range(function_condition.condition),
                        std::format("Expression type '{}' does not match expected type 'Bool'.", provided_type_name)
                    )
                );
            }

            auto const process_expression = [&](iris::Expression const& expression, iris::Statement const& statement) -> bool
            {
                bool const is_mutable_global_constant = is_mutable_global_variable(
                    core_module.name,
                    expression,
                    declaration_database
                );
                if (is_mutable_global_constant)
                {
                    diagnostics.push_back(
                        create_error_diagnostic(
                            core_module.source_file_path,
                            expression.source_range,
                            "Cannot use mutable global variable in function preconditions and postconditions. Consider making the global constant."
                        )
                    );
                }

                return false;
            };

            visit_expressions(
                function_condition.condition,
                process_expression
            );
        }

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_statements(
        iris::Module const& core_module,
        Function_declaration const* const function_declaration,
        Scope const& scope,
        std::span<iris::Statement const> const statements,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        Scope new_scope = scope;

        for (std::size_t statement_index = 0; statement_index < statements.size(); ++statement_index)
        {
            iris::Statement const& statement = statements[statement_index];

            std::pmr::vector<iris::compiler::Diagnostic> const statement_diagnostics = validate_statement(
                core_module,
                function_declaration,
                new_scope,
                statement,
                std::nullopt,
                declaration_database,
                temporaries_allocator
            );
            if (!statement_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), statement_diagnostics.begin(), statement_diagnostics.end());

            if (!statement.expressions.empty())
            {
                iris::Expression const& expression = statement.expressions[0];
                
                if (std::holds_alternative<iris::Variable_declaration_expression>(expression.data))
                {
                    iris::Variable_declaration_expression const& variable_declaration = std::get<iris::Variable_declaration_expression>(expression.data);

                    std::optional<iris::Type_reference> variable_type = get_expression_type(
                        core_module.name,
                        function_declaration,
                        new_scope,
                        statement,
                        statement.expressions[variable_declaration.right_hand_side.expression_index],
                        std::nullopt,
                        declaration_database
                    );

                    if (variable_type.has_value())
                    {
                        new_scope.variables.push_back(
                            create_variable(variable_declaration.name, std::move(variable_type.value()), variable_declaration.is_mutable, false, expression.source_range)
                        );
                    }
                }
                else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
                {
                    iris::Variable_declaration_with_type_expression const& variable_declaration_with_type = std::get<iris::Variable_declaration_with_type_expression>(expression.data);

                    std::optional<iris::Type_reference> const variable_type = iris::get_variable_declaration_with_type_expression_type(statement, variable_declaration_with_type);
                    if (variable_type.has_value())
                    {
                        new_scope.variables.push_back(
                            create_variable(variable_declaration_with_type.name, std::move(variable_type.value()), variable_declaration_with_type.is_mutable, false, expression.source_range)
                        );
                    }
                }
                else if (std::holds_alternative<iris::Pipeline_expression>(expression.data))
                {
                    add_pipeline_to_scope(new_scope, std::get<iris::Pipeline_expression>(expression.data));
                }
                else if (std::holds_alternative<iris::Compile_time_expression>(expression.data))
                {
                    add_compile_time_variable_to_scope(core_module.name, function_declaration, new_scope, statement, declaration_database);
                }
            }
        }

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_statement(
        iris::Module const& core_module,
        Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        std::optional<iris::Type_reference> const& expected_statement_type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<std::optional<Type_info>> const expression_types = calculate_expression_type_infos_of_statement(
            core_module.name,
            function_declaration,
            scope,
            statement,
            expected_statement_type,
            declaration_database,
            temporaries_allocator
        );

        Validate_expression_parameters parameters
        {
            .core_module = core_module,
            .function_declaration = function_declaration,
            .scope = scope,
            .statement = statement,
            .expected_statement_type = expected_statement_type,
            .expression_types = expression_types,
            .expression_index = 0,
            .declaration_database = declaration_database,
            .temporaries_allocator = temporaries_allocator
        };

        // A warning must not stop validation: the expressions that contain the warned one (an
        // identity cast passed as a mistyped argument) still have to report their errors.
        std::pmr::vector<iris::compiler::Diagnostic> statement_diagnostics{temporaries_allocator};

        for (std::size_t index = 0; index < statement.expressions.size(); ++index)
        {
            std::size_t const expression_index = statement.expressions.size() - 1 - index;
            parameters.expression_index = expression_index;

            std::pmr::vector<iris::compiler::Diagnostic> diagnostics = validate_expression(
                parameters
            );

            bool const contains_errors = std::any_of(
                diagnostics.begin(),
                diagnostics.end(),
                [](iris::compiler::Diagnostic const& diagnostic) -> bool
                {
                    return diagnostic.severity == iris::compiler::Diagnostic_severity::Error;
                }
            );

            statement_diagnostics.insert(statement_diagnostics.end(), diagnostics.begin(), diagnostics.end());

            if (contains_errors)
                return statement_diagnostics;
        }

        return statement_diagnostics;
    }

    std::optional<iris::Type_reference> get_expected_expression_type(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        Declaration_database const& declaration_database,
        iris::Statement const& statement,
        std::optional<iris::Type_reference> const expected_statement_type,
        std::size_t const expression_index
    );

    // True when the expression at `expression_index` is what a `return` in this statement returns.
    static bool is_returned_expression(
        iris::Statement const& statement,
        std::size_t const expression_index
    )
    {
        for (iris::Expression const& expression : statement.expressions)
        {
            if (!std::holds_alternative<iris::Return_expression>(expression.data))
                continue;

            iris::Return_expression const& return_expression = std::get<iris::Return_expression>(expression.data);
            if (!return_expression.expression.has_value())
                continue;

            std::size_t current_index = return_expression.expression->expression_index;

            // Follow parentheses, so that `return (lambda ...)` reads the same as `return lambda ...`.
            while (current_index < statement.expressions.size())
            {
                if (current_index == expression_index)
                    return true;

                if (!std::holds_alternative<iris::Parenthesis_expression>(statement.expressions[current_index].data))
                    break;

                current_index = std::get<iris::Parenthesis_expression>(statement.expressions[current_index].data).expression.expression_index;
            }
        }

        return false;
    }

    std::pmr::vector<std::pmr::string> get_lambda_captures(
        iris::Lambda_expression const& lambda_expression,
        Scope const& scope
    )
    {
        if (lambda_expression.captured_variables.has_value())
            return lambda_expression.captured_variables.value();

        std::pmr::vector<std::pmr::string> enclosing_names;
        enclosing_names.reserve(scope.variables.size());
        for (Variable const& variable : scope.variables)
            enclosing_names.push_back(variable.name);

        iris::Lambda_expression lambda_expression_copy = lambda_expression;
        compute_lambda_captures(lambda_expression_copy, enclosing_names, scope.pipelines);

        if (!lambda_expression_copy.captured_variables.has_value())
            return {};

        return lambda_expression_copy.captured_variables.value();
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_pipeline_fold_function(
        Validate_expression_parameters const& parameters,
        iris::Pipeline_expression const& pipeline,
        iris::Call_expression const& call_expression
    );

    static std::pmr::vector<iris::compiler::Diagnostic> validate_pipeline_key_function(
        Validate_expression_parameters const& parameters,
        Pipeline_sink_call const& sink_call,
        iris::Call_expression const& call_expression
    );

    // When the lambda at `parameters.expression_index` is the function of a pipeline 'fold' sink or the
    // key of 'min_by' / 'max_by', checks the rules that come from inlining it. They run before the
    // generic lambda checks, which would otherwise report a parameter that conflicts with an outer name,
    // or a lambda whose type cannot be inferred, as a confusing type error.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_lambda_as_pipeline_fold_function(
        Validate_expression_parameters const& parameters
    )
    {
        for (iris::Expression const& expression : parameters.statement.expressions)
        {
            if (!std::holds_alternative<iris::Call_expression>(expression.data))
                continue;

            iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);

            if (call_expression.arguments.size() == 2 && call_expression.arguments[1].expression_index == parameters.expression_index)
            {
                std::optional<Pipeline_sink_call> const sink_call = get_pipeline_sink_call(parameters.scope, parameters.statement, expression);
                if (sink_call.has_value() && sink_call->sink_name == "fold")
                    return validate_pipeline_fold_function(parameters, *sink_call->pipeline, call_expression);
            }

            if (call_expression.arguments.size() == 1 && call_expression.arguments[0].expression_index == parameters.expression_index)
            {
                std::optional<Pipeline_sink_call> const sink_call = get_pipeline_sink_call(parameters.scope, parameters.statement, expression);
                if (sink_call.has_value() && is_pipeline_key_sink_name(sink_call->sink_name))
                    return validate_pipeline_key_function(parameters, sink_call.value(), call_expression);
            }
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_lambda_expression(
        Validate_expression_parameters const& parameters,
        iris::Lambda_expression const& lambda_expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        {
            std::pmr::vector<iris::compiler::Diagnostic> fold_diagnostics = validate_lambda_as_pipeline_fold_function(parameters);
            if (!fold_diagnostics.empty())
                return fold_diagnostics;
        }

        // The type the literal is being used as, which supplies whatever it left unwritten.
        std::optional<iris::Type_reference> const expected_type = get_expected_expression_type(
            parameters.core_module.name,
            parameters.function_declaration,
            parameters.scope,
            parameters.declaration_database,
            parameters.statement,
            parameters.expected_statement_type,
            parameters.expression_index
        );

        std::optional<iris::Lambda_type> const expected_lambda_type = resolve_lambda_type(
            parameters.declaration_database,
            expected_type
        );

        // A wrong parameter count is reported on its own. It is also the reason inference
        // fails when there are too many parameters, so it has to be checked first.
        if (expected_lambda_type.has_value()
            && expected_lambda_type->input_parameter_types.size() != lambda_expression.parameter_names.size())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Lambda parameter count mismatch: expected {} parameters, but {} were provided.",
                        expected_lambda_type->input_parameter_types.size(),
                        lambda_expression.parameter_names.size()
                    )
                )
            };
        }

        // An explicitly written parameter type has to agree with the expected one. Checking it
        // here reports the parameter itself, rather than letting the mismatch surface later as
        // an error about whatever the body does with that parameter.
        if (expected_lambda_type.has_value())
        {
            for (std::size_t index = 0; index < lambda_expression.parameter_types.size(); ++index)
            {
                if (!lambda_expression.parameter_types[index].has_value())
                    continue;

                if (index >= expected_lambda_type->input_parameter_types.size())
                    break;

                iris::Type_reference const& written_type = lambda_expression.parameter_types[index].value();
                iris::Type_reference const& expected_parameter_type = expected_lambda_type->input_parameter_types[index];

                if (are_compatible_types(parameters.declaration_database, expected_parameter_type, written_type))
                    continue;

                std::pmr::string const written_type_name = iris::format_type_reference(parameters.core_module.dependencies, written_type, parameters.temporaries_allocator, parameters.temporaries_allocator);
                std::pmr::string const expected_type_name = iris::format_type_reference(parameters.core_module.dependencies, expected_parameter_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Lambda parameter '{}' type mismatch: expected '{}', but got '{}'.",
                            lambda_expression.parameter_names[index],
                            expected_type_name,
                            written_type_name
                        )
                    )
                };
            }
        }

        // A lambda literal may leave its parameter and return types unwritten, in which case
        // they come from the type the literal is being used as. With neither source of
        // information there is nothing to resolve the signature from.
        std::optional<Type_info> const& lambda_type_info = parameters.expression_types[parameters.expression_index];
        if (!lambda_type_info.has_value())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    "Cannot infer lambda type — no expected type available."
                )
            };
        }

        std::optional<iris::Lambda_type> const lambda_type = resolve_lambda_type(
            parameters.declaration_database,
            lambda_type_info->type
        );
        if (!lambda_type.has_value())
            return {};

        // The captured values live in an environment allocated in the frame of the function the
        // lambda was written in, and the lambda holds a pointer to it. Returning the lambda would
        // outlive that frame and leave the pointer dangling, so it is rejected here rather than
        // miscompiled. A lambda that captures nothing carries a null environment and is free to
        // travel anywhere.
        if (is_returned_expression(parameters.statement, parameters.expression_index))
        {
            std::pmr::vector<std::pmr::string> const captured_variables = get_lambda_captures(lambda_expression, parameters.scope);

            if (!captured_variables.empty())
            {
                std::string captured_names;
                for (std::size_t index = 0; index < captured_variables.size(); ++index)
                {
                    if (index > 0)
                        captured_names += "', '";

                    captured_names += std::string_view{captured_variables[index]};
                }

                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Lambda captures '{}' from the enclosing function and cannot be returned from it.",
                            captured_names
                        )
                    )
                };
            }
        }

        // Validate the body itself, with the lambda parameters in scope. Without this, names
        // used only inside the body are never checked.
        Scope body_scope = parameters.scope;
        for (std::size_t index = 0; index < lambda_expression.parameter_names.size(); ++index)
        {
            if (index >= lambda_type->input_parameter_types.size())
                break;

            body_scope.variables.push_back(
                create_variable(
                    lambda_expression.parameter_names[index],
                    lambda_type->input_parameter_types[index],
                    false,
                    false,
                    std::optional<iris::Source_position>{std::nullopt}
                )
            );
        }

        std::optional<iris::Type_reference> const expected_return_type_optional =
            !lambda_type->output_parameter_types.empty() ?
            std::optional<iris::Type_reference>{lambda_type->output_parameter_types[0]} :
            std::optional<iris::Type_reference>{std::nullopt};

        // A `return` inside the body returns from the lambda, not from the enclosing function,
        // so the body is validated against a declaration standing in for the lambda itself.
        // A lambda declared inside a test function is compiled with it, so builtins that are only
        // available in test functions, such as check(), are available in its body too.
        bool const is_inside_test_function = parameters.function_declaration != nullptr && parameters.function_declaration->is_test;

        iris::Function_declaration const lambda_function_declaration
        {
            .name = "lambda",
            .type = iris::Function_type
            {
                .input_parameter_types = lambda_type->input_parameter_types,
                .output_parameter_types = lambda_type->output_parameter_types,
                .is_variadic = false,
            },
            .input_parameter_names = lambda_expression.parameter_names,
            .is_test = is_inside_test_function,
        };

        // A block body is a sequence of statements rather than a value, so only an inline
        // expression body is checked against the return type here.
        bool const has_block_body =
            !lambda_expression.body.expressions.empty() &&
            std::holds_alternative<iris::Block_expression>(lambda_expression.body.expressions[0].data);

        {
            std::pmr::vector<iris::compiler::Diagnostic> body_diagnostics = validate_statement(
                parameters.core_module,
                &lambda_function_declaration,
                body_scope,
                lambda_expression.body,
                has_block_body ? std::optional<iris::Type_reference>{std::nullopt} : expected_return_type_optional,
                parameters.declaration_database,
                parameters.temporaries_allocator
            );
            if (!body_diagnostics.empty())
                return body_diagnostics;
        }

        if (has_block_body)
            return {};

        if (!expected_return_type_optional.has_value())
            return {};

        iris::Type_reference const& expected_return_type = expected_return_type_optional.value();

        // Compute the body's own type rather than passing the expected one in, so that a
        // mismatch is not masked by the body adopting the type it is being checked against.
        std::optional<iris::Type_reference> const body_type = get_expression_type(
            parameters.core_module.name,
            parameters.function_declaration,
            body_scope,
            lambda_expression.body,
            std::nullopt,
            parameters.declaration_database
        );

        // A block body returns through `return` statements, which are validated separately;
        // only an inline expression body is compared here.
        if (!body_type.has_value())
            return {};

        // The body value is assigned into the return slot, so the assignment rules apply
        // rather than strict type equality.
        if (!can_assign_type(parameters.declaration_database, expected_return_type, body_type))
        {
            std::pmr::string const body_type_name = iris::format_type_reference(parameters.core_module.dependencies, body_type, parameters.temporaries_allocator, parameters.temporaries_allocator);
            std::pmr::string const expected_type_name = iris::format_type_reference(parameters.core_module.dependencies, expected_return_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    add_c_string_conversion_hint(std::format("Type mismatch: expected '{}', but got '{}'.", expected_type_name, body_type_name), parameters.declaration_database, expected_return_type, body_type)
                )
            };
        }

        {
            std::optional<iris::compiler::Diagnostic> null_diagnostic = validate_null_conversion(parameters.core_module, body_scope, parameters.declaration_database, expected_return_type, body_type, lambda_expression.body.expressions[0]);
            if (null_diagnostic.has_value())
                return { std::move(null_diagnostic.value()) };
        }

        {
            std::optional<Type_info> const body_type_info = get_expression_type_info(
                parameters.core_module.name,
                parameters.function_declaration,
                body_scope,
                lambda_expression.body,
                lambda_expression.body.expressions[0],
                std::nullopt,
                parameters.declaration_database
            );

            std::optional<iris::compiler::Diagnostic> diagnostic = validate_array_to_slice_mutability(
                parameters.core_module,
                parameters.declaration_database,
                lambda_expression.body,
                expected_return_type,
                iris::Expression_index{ .expression_index = 0 },
                body_type_info,
                lambda_expression.body.expressions[0].source_range
            );
            if (diagnostic.has_value())
                return { std::move(diagnostic.value()) };
        }

        return {};
    }


    // `p->member` where p points at a Fixed_capacity_array or a Constant_array: only their public
    // members exist.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_tagged_union_member_access(
        Validate_expression_parameters const& parameters,
        Declaration const& declaration,
        iris::Type_reference const& type,
        std::string_view const member_name,
        bool const is_type_name,
        std::optional<iris::Source_range> const& source_range
    );

    static std::pmr::vector<iris::compiler::Diagnostic> validate_array_dereference_and_access_expression(
        Validate_expression_parameters const& parameters,
        iris::Dereference_and_access_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<iris::Type_reference> const& pointer_type = get_expression_type_from_type_info(parameters.expression_types, expression.expression);
        if (!pointer_type.has_value() || !std::holds_alternative<iris::Pointer_type>(pointer_type->data))
            return {};

        iris::Pointer_type const& pointer = std::get<iris::Pointer_type>(pointer_type->data);
        if (pointer.element_type.empty())
            return {};

        iris::Type_reference const array_type = resolve_array_alias(parameters.declaration_database, pointer.element_type[0]);

        {
            std::pmr::vector<iris::Declaration_instance_storage> temporary_storage{parameters.temporaries_allocator};
            std::optional<Declaration> const declaration =
                std::holds_alternative<iris::Custom_type_reference>(array_type.data) || std::holds_alternative<iris::Type_instance>(array_type.data) ?
                find_declaration_to_instantiate(parameters.declaration_database, array_type, temporary_storage) :
                std::nullopt;
            if (declaration.has_value() && std::holds_alternative<iris::Tagged_union_declaration const*>(declaration->data))
                return validate_tagged_union_member_access(parameters, declaration.value(), pointer.element_type[0], expression.member_name, false, source_range);
        }

        bool is_known_member = false;
        if (std::holds_alternative<iris::Fixed_capacity_array_type>(array_type.data))
        {
            is_known_member =
                expression.member_name == "length" ||
                expression.member_name == "capacity" ||
                expression.member_name == "view" ||
                iris::get_fixed_capacity_array_method_builtin_name(expression.member_name).has_value();
        }
        else if (std::holds_alternative<iris::Constant_array_type>(array_type.data))
        {
            is_known_member = expression.member_name == "view";
        }
        else if (std::holds_alternative<iris::Array_slice_type>(array_type.data) || iris::is_string_view_type_reference(array_type))
        {
            is_known_member = expression.member_name == "data" || expression.member_name == "length" || expression.member_name == "view";
        }
        else
        {
            return {};
        }

        if (is_known_member)
            return {};

        std::pmr::string const type_full_name = iris::format_type_reference(parameters.core_module.dependencies, pointer.element_type[0], parameters.temporaries_allocator, parameters.temporaries_allocator);

        return
        {
            create_error_diagnostic(
                parameters.core_module.source_file_path,
                source_range,
                std::format(
                    "Member '{}' does not exist in the type '{}'.",
                    expression.member_name,
                    type_full_name
                )
            )
        };
    }

    // The Optional::<*T> that an expression evaluates to, looking through aliases. An Optional::<C_string>
    // has no pointee to access.
    static std::optional<iris::Type_reference> get_optional_pointer_type(
        Validate_expression_parameters const& parameters,
        iris::Expression_index const expression_index
    )
    {
        std::optional<iris::Type_reference> const& type = get_expression_type_from_type_info(parameters.expression_types, expression_index);
        std::optional<iris::Type_reference> underlying_type = type.has_value() ? get_underlying_type(parameters.declaration_database, type.value()) : std::nullopt;
        if (!underlying_type.has_value())
            return std::nullopt;

        std::optional<iris::Type_reference> const value_type = iris::get_optional_value_type(underlying_type.value());
        if (!value_type.has_value() || !is_non_void_pointer(value_type.value()))
            return std::nullopt;

        return underlying_type;
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_dereference_and_access_expression(
        Validate_expression_parameters const& parameters,
        iris::Dereference_and_access_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<iris::Type_reference> const optional_type = get_optional_pointer_type(parameters, expression.expression);
        if (!optional_type.has_value())
            return validate_array_dereference_and_access_expression(parameters, expression, source_range);

        return
        {
            create_error_diagnostic(
                parameters.core_module.source_file_path,
                source_range,
                std::format(
                    "Cannot access member '{}' through '{}', which may be null. Test '.has_value' and use '.value->{}'.",
                    expression.member_name,
                    iris::format_type_reference(parameters.core_module.dependencies, optional_type, parameters.temporaries_allocator, parameters.temporaries_allocator),
                    expression.member_name
                )
            )
        };
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_access_array_expression(
        Validate_expression_parameters const& parameters,
        iris::Access_array_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<iris::Type_reference> const optional_type = get_optional_pointer_type(parameters, expression.expression);
        if (!optional_type.has_value())
            return {};

        return
        {
            create_error_diagnostic(
                parameters.core_module.source_file_path,
                source_range,
                std::format(
                    "Cannot index '{}', which may be null. Test '.has_value' and use '.value[...]'.",
                    iris::format_type_reference(parameters.core_module.dependencies, optional_type, parameters.temporaries_allocator, parameters.temporaries_allocator)
                )
            )
        };
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_expression_by_kind(
        Validate_expression_parameters const& parameters
    );

    static std::pmr::vector<iris::compiler::Diagnostic> validate_spatial_safety(
        Validate_expression_parameters const& parameters
    );

    static std::pmr::vector<iris::compiler::Diagnostic> validate_null_safety(
        Validate_expression_parameters const& parameters
    );

    static std::pmr::vector<iris::compiler::Diagnostic> validate_ownership(
        Validate_expression_parameters const& parameters
    );

    std::optional<std::pair<std::string_view, iris::Instance_call_expression>> find_builtin_instance_call_expression(
        iris::Statement const& statement,
        iris::Call_expression const& expression
    );

    static std::pmr::vector<iris::compiler::Diagnostic> validate_c_string_indexing(
        Validate_expression_parameters const& parameters
    );

    // Whether a value of this type is, or has inside it, a Soa_array. Pointers and views only refer to one.
    static bool contains_soa_array(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type,
        std::uint32_t const depth
    )
    {
        if (depth > 16)
            return false;

        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, type);
        if (!underlying_type.has_value())
            return false;

        iris::Type_reference const& value = underlying_type.value();

        auto const any_contains = [&](std::pmr::vector<iris::Type_reference> const& types) -> bool
        {
            return std::any_of(types.begin(), types.end(), [&](iris::Type_reference const& current) { return contains_soa_array(declaration_database, current, depth + 1); });
        };

        if (std::holds_alternative<iris::Soa_array_type>(value.data))
            return true;

        if (std::holds_alternative<iris::Constant_array_type>(value.data))
            return any_contains(std::get<iris::Constant_array_type>(value.data).value_type);

        if (std::holds_alternative<iris::Fixed_capacity_array_type>(value.data))
            return any_contains(std::get<iris::Fixed_capacity_array_type>(value.data).value_type);

        if (std::holds_alternative<iris::Optional_type>(value.data))
            return any_contains(std::get<iris::Optional_type>(value.data).value_type);

        if (!std::holds_alternative<iris::Custom_type_reference>(value.data) && !std::holds_alternative<iris::Type_instance>(value.data))
            return false;

        std::pmr::vector<iris::Declaration_instance_storage> temporary_storage;
        std::optional<Declaration> const declaration = find_declaration_to_instantiate(declaration_database, value, temporary_storage);
        if (!declaration.has_value())
            return false;

        if (std::holds_alternative<iris::Struct_declaration const*>(declaration->data))
            return any_contains(std::get<iris::Struct_declaration const*>(declaration->data)->member_types);

        if (std::holds_alternative<iris::Union_declaration const*>(declaration->data))
            return any_contains(std::get<iris::Union_declaration const*>(declaration->data)->member_types);

        if (std::holds_alternative<iris::Tagged_union_declaration const*>(declaration->data))
            return any_contains(get_data_member_types(*std::get<iris::Tagged_union_declaration const*>(declaration->data)));

        return false;
    }

    static iris::compiler::Diagnostic create_soa_array_storage_diagnostic(
        iris::Module const& core_module,
        std::optional<iris::Source_range> const& source_range,
        std::string_view const action,
        iris::Type_reference const& type,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        return create_error_diagnostic(
            core_module.source_file_path,
            source_range,
            std::format(
                "Cannot {} a '{}' by value. The elements of a Soa_array are stored on the stack of the function that declares it. Use a pointer or a Soa_array_view instead.",
                action,
                iris::format_type_reference(core_module.dependencies, type, temporaries_allocator, temporaries_allocator)
            )
        );
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_soa_array_function_type(
        iris::Module const& core_module,
        iris::Function_type const& function_type,
        std::optional<iris::Source_range> const& source_range,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};

        auto const validate_types = [&](std::pmr::vector<iris::Type_reference> const& types, std::string_view const action) -> void
        {
            for (iris::Type_reference const& type : types)
            {
                if (contains_soa_array(declaration_database, type, 0))
                    diagnostics.push_back(create_soa_array_storage_diagnostic(core_module, type.source_range.has_value() ? type.source_range : source_range, action, type, temporaries_allocator));
            }
        };

        validate_types(function_type.input_parameter_types, "pass");
        validate_types(function_type.output_parameter_types, "return");

        return diagnostics;
    }

    // A Soa_array value only points at its elements, so a copy shares them, and a copy that outlives
    // the function that made the array points at dead stack memory. Only a literal makes new storage,
    // and only a local variable keeps it. Function signatures are checked where they are declared.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_soa_array_storage(
        Validate_expression_parameters const& parameters
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{parameters.temporaries_allocator};
        iris::Expression const& expression = parameters.statement.expressions[parameters.expression_index];

        auto const report_if_soa_array = [&](std::string_view const action, std::optional<iris::Type_reference> const& type, std::optional<iris::Source_range> const& source_range) -> void
        {
            if (type.has_value() && contains_soa_array(parameters.declaration_database, type.value(), 0))
                diagnostics.push_back(create_soa_array_storage_diagnostic(parameters.core_module, source_range, action, type.value(), parameters.temporaries_allocator));
        };

        auto const is_literal = [](iris::Statement const& statement, std::size_t expression_index) -> bool
        {
            while (std::holds_alternative<iris::Parenthesis_expression>(statement.expressions[expression_index].data))
                expression_index = std::get<iris::Parenthesis_expression>(statement.expressions[expression_index].data).expression.expression_index;

            return
                std::holds_alternative<iris::Constant_array_expression>(statement.expressions[expression_index].data) ||
                std::holds_alternative<iris::Instantiate_expression>(statement.expressions[expression_index].data);
        };

        // An array that converts to a slice is not copied: the slice refers to it.
        auto const is_stored_as_type_without_soa_array = [&](iris::Expression_index const value) -> bool
        {
            std::optional<iris::Type_reference> const expected_type = get_type_to_instantiate(
                parameters.core_module.name,
                parameters.function_declaration,
                parameters.scope,
                parameters.statement,
                parameters.statement.expressions[value.expression_index],
                parameters.expected_statement_type,
                parameters.declaration_database
            );
            return expected_type.has_value() && !contains_soa_array(parameters.declaration_database, expected_type.value(), 0);
        };

        auto const report_value_if_soa_array = [&](std::string_view const action, iris::Expression_index const value) -> void
        {
            std::optional<iris::Type_reference> const type = get_expression_type_from_type_info(parameters.expression_types, value);
            if (type.has_value() && contains_soa_array(parameters.declaration_database, type.value(), 0) && !is_stored_as_type_without_soa_array(value))
                diagnostics.push_back(create_soa_array_storage_diagnostic(parameters.core_module, parameters.statement.expressions[value.expression_index].source_range, action, type.value(), parameters.temporaries_allocator));
        };

        auto const validate_copy = [&](iris::Expression_index const value) -> void
        {
            if (!is_literal(parameters.statement, value.expression_index))
                report_value_if_soa_array("copy", value);
        };

        if (std::holds_alternative<iris::Variable_declaration_expression>(expression.data))
        {
            validate_copy(std::get<iris::Variable_declaration_expression>(expression.data).right_hand_side);
        }
        else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
        {
            validate_copy(std::get<iris::Variable_declaration_with_type_expression>(expression.data).right_hand_side);
        }
        else if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
        {
            for (iris::Instantiate_member_value_pair const& pair : std::get<iris::Instantiate_expression>(expression.data).members)
                validate_copy(pair.value);
        }
        else if (std::holds_alternative<iris::Constant_array_expression>(expression.data))
        {
            for (iris::Statement const& element : std::get<iris::Constant_array_expression>(expression.data).array_data)
            {
                if (element.expressions.empty() || is_literal(element, 0))
                    continue;

                std::optional<iris::Type_reference> const type = get_expression_type(parameters.core_module.name, parameters.function_declaration, parameters.scope, element, std::nullopt, parameters.declaration_database);
                report_if_soa_array("copy", type, get_statement_source_range(element));
            }
        }
        else if (std::holds_alternative<iris::Assignment_expression>(expression.data))
        {
            // Even a literal is rejected: the destination may be reached through a pointer, and so
            // outlive the storage of the literal.
            iris::Assignment_expression const& assignment_expression = std::get<iris::Assignment_expression>(expression.data);
            report_if_soa_array("assign", get_expression_type_from_type_info(parameters.expression_types, assignment_expression.left_hand_side), expression.source_range);
        }
        else if (std::holds_alternative<iris::Call_expression>(expression.data))
        {
            for (iris::Expression_index const argument : std::get<iris::Call_expression>(expression.data).arguments)
                report_value_if_soa_array("pass", argument);
        }
        else if (std::holds_alternative<iris::Lambda_expression>(expression.data))
        {
            for (std::pmr::string const& name : get_lambda_captures(std::get<iris::Lambda_expression>(expression.data), parameters.scope))
            {
                Variable const* const variable = find_variable_from_scope(parameters.scope, name);
                if (variable != nullptr)
                    report_if_soa_array("capture", variable->type, expression.source_range);
            }

            std::optional<Type_info> const& type_info = parameters.expression_types[parameters.expression_index];
            std::optional<iris::Lambda_type> const lambda_type = type_info.has_value() ? resolve_lambda_type(parameters.declaration_database, type_info->type) : std::nullopt;
            if (lambda_type.has_value())
            {
                iris::Function_type const function_type
                {
                    .input_parameter_types = lambda_type->input_parameter_types,
                    .output_parameter_types = lambda_type->output_parameter_types,
                    .is_variadic = false,
                };
                std::pmr::vector<iris::compiler::Diagnostic> type_diagnostics = validate_soa_array_function_type(parameters.core_module, function_type, expression.source_range, parameters.declaration_database, parameters.temporaries_allocator);
                diagnostics.insert(diagnostics.end(), std::make_move_iterator(type_diagnostics.begin()), std::make_move_iterator(type_diagnostics.end()));
            }
        }

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_expression(
        Validate_expression_parameters const& parameters
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> soa_array_diagnostics = validate_soa_array_storage(parameters);
        if (!soa_array_diagnostics.empty())
            return soa_array_diagnostics;

        std::pmr::vector<iris::compiler::Diagnostic> diagnostics = validate_expression_by_kind(parameters);

        std::pmr::vector<iris::compiler::Diagnostic> c_string_diagnostics = validate_c_string_indexing(parameters);
        diagnostics.insert(diagnostics.end(), std::make_move_iterator(c_string_diagnostics.begin()), std::make_move_iterator(c_string_diagnostics.end()));

        std::pmr::vector<iris::compiler::Diagnostic> null_diagnostics = validate_null_safety(parameters);
        diagnostics.insert(diagnostics.end(), std::make_move_iterator(null_diagnostics.begin()), std::make_move_iterator(null_diagnostics.end()));

        std::pmr::vector<iris::compiler::Diagnostic> ownership_diagnostics = validate_ownership(parameters);
        diagnostics.insert(diagnostics.end(), std::make_move_iterator(ownership_diagnostics.begin()), std::make_move_iterator(ownership_diagnostics.end()));

        std::pmr::vector<iris::compiler::Diagnostic> safety_diagnostics = validate_spatial_safety(parameters);
        diagnostics.insert(diagnostics.end(), std::make_move_iterator(safety_diagnostics.begin()), std::make_move_iterator(safety_diagnostics.end()));

        return diagnostics;
    }

    // Whether a value of this type holds a pointer, so that reinterpreting its bits can produce an
    // address that no bounds check knows about.
    static bool contains_pointer(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type,
        std::uint32_t const depth
    )
    {
        if (depth > 16)
            return false;

        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, type);
        if (!underlying_type.has_value())
            return false;

        iris::Type_reference const& value = underlying_type.value();

        if (is_pointer(value) || is_null_pointer_type(value) || is_function_pointer(value) || iris::is_string_view_type_reference(value) || iris::is_c_string_type_reference(value))
            return true;

        if (std::holds_alternative<iris::Array_slice_type>(value.data) || std::holds_alternative<iris::Soa_array_view_type>(value.data) || std::holds_alternative<iris::Optional_type>(value.data))
        {
            if (std::holds_alternative<iris::Optional_type>(value.data))
            {
                iris::Optional_type const& optional_type = std::get<iris::Optional_type>(value.data);
                return !optional_type.value_type.empty() && contains_pointer(declaration_database, optional_type.value_type[0], depth + 1);
            }
            return true;
        }

        if (std::holds_alternative<iris::Constant_array_type>(value.data))
        {
            iris::Constant_array_type const& array_type = std::get<iris::Constant_array_type>(value.data);
            return !array_type.value_type.empty() && contains_pointer(declaration_database, array_type.value_type[0], depth + 1);
        }

        if (std::holds_alternative<iris::Custom_type_reference>(value.data))
        {
            iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(value.data);
            std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, custom_type_reference.module_reference.name, custom_type_reference.name);
            if (!declaration.has_value())
                return false;

            if (std::holds_alternative<iris::Struct_declaration const*>(declaration->data))
            {
                iris::Struct_declaration const& struct_declaration = *std::get<iris::Struct_declaration const*>(declaration->data);
                return std::any_of(struct_declaration.member_types.begin(), struct_declaration.member_types.end(), [&](iris::Type_reference const& member_type) { return contains_pointer(declaration_database, member_type, depth + 1); });
            }

            if (std::holds_alternative<iris::Union_declaration const*>(declaration->data))
            {
                iris::Union_declaration const& union_declaration = *std::get<iris::Union_declaration const*>(declaration->data);
                return std::any_of(union_declaration.member_types.begin(), union_declaration.member_types.end(), [&](iris::Type_reference const& member_type) { return contains_pointer(declaration_database, member_type, depth + 1); });
            }

            if (std::holds_alternative<iris::Tagged_union_declaration const*>(declaration->data))
            {
                std::pmr::vector<iris::Type_reference> const member_types = get_data_member_types(*std::get<iris::Tagged_union_declaration const*>(declaration->data));
                return std::any_of(member_types.begin(), member_types.end(), [&](iris::Type_reference const& member_type) { return contains_pointer(declaration_database, member_type, depth + 1); });
            }
        }

        return false;
    }

    // Whether reinterpret_slice may see a value of this type as other bytes, or other bytes as it.
    // Plain data holds no pointer, slice or view, so reinterpreting it cannot create an address or a
    // length. When allow_invalid_bit_patterns is false, every bit pattern of the type must also be a
    // valid value, which rules out Bool and enums. Size, alignment and padding are checked when the
    // code is generated, since they depend on the target's data layout.
    static bool is_reinterpretable_plain_data_type(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type,
        bool const allow_invalid_bit_patterns,
        std::uint32_t const depth
    )
    {
        if (depth > 16)
            return false;

        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, type);
        if (!underlying_type.has_value())
            return false;

        iris::Type_reference const& value = underlying_type.value();

        if (std::holds_alternative<iris::Integer_type>(value.data))
        {
            std::uint32_t const number_of_bits = std::get<iris::Integer_type>(value.data).number_of_bits;
            return number_of_bits == 8 || number_of_bits == 16 || number_of_bits == 32 || number_of_bits == 64 || number_of_bits == 128;
        }

        if (std::holds_alternative<iris::Decimal_type>(value.data))
            return true;

        if (std::holds_alternative<iris::Fundamental_type>(value.data))
        {
            switch (std::get<iris::Fundamental_type>(value.data))
            {
            case iris::Fundamental_type::Byte:
            case iris::Fundamental_type::Float16:
            case iris::Fundamental_type::Float32:
            case iris::Fundamental_type::Float64:
            case iris::Fundamental_type::C_char:
            case iris::Fundamental_type::C_schar:
            case iris::Fundamental_type::C_uchar:
            case iris::Fundamental_type::C_short:
            case iris::Fundamental_type::C_ushort:
            case iris::Fundamental_type::C_int:
            case iris::Fundamental_type::C_uint:
            case iris::Fundamental_type::C_long:
            case iris::Fundamental_type::C_ulong:
            case iris::Fundamental_type::C_longlong:
            case iris::Fundamental_type::C_ulonglong:
                return true;
            case iris::Fundamental_type::Bool:
            case iris::Fundamental_type::C_bool:
                return allow_invalid_bit_patterns;
            default:
                return false;
            }
        }

        if (std::holds_alternative<iris::Simd_type>(value.data))
        {
            iris::Simd_type const& simd_type = std::get<iris::Simd_type>(value.data);
            return !simd_type.element_type.empty() && is_reinterpretable_plain_data_type(declaration_database, simd_type.element_type[0], allow_invalid_bit_patterns, depth + 1);
        }

        if (std::holds_alternative<iris::Constant_array_type>(value.data))
        {
            iris::Constant_array_type const& array_type = std::get<iris::Constant_array_type>(value.data);
            return !array_type.value_type.empty() && is_reinterpretable_plain_data_type(declaration_database, array_type.value_type[0], allow_invalid_bit_patterns, depth + 1);
        }

        if (std::holds_alternative<iris::Custom_type_reference>(value.data))
        {
            iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(value.data);
            std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, custom_type_reference.module_reference.name, custom_type_reference.name);
            if (!declaration.has_value())
                return false;

            if (std::holds_alternative<iris::Struct_declaration const*>(declaration->data))
            {
                iris::Struct_declaration const& struct_declaration = *std::get<iris::Struct_declaration const*>(declaration->data);
                return std::all_of(struct_declaration.member_types.begin(), struct_declaration.member_types.end(), [&](iris::Type_reference const& member_type) { return is_reinterpretable_plain_data_type(declaration_database, member_type, allow_invalid_bit_patterns, depth + 1); });
            }

            if (std::holds_alternative<iris::Enum_declaration const*>(declaration->data))
                return allow_invalid_bit_patterns;
        }

        return false;
    }

    // A pointer, a function pointer or null.
    static bool is_plain_pointer(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type
    )
    {
        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, type);
        if (!underlying_type.has_value())
            return false;

        return is_pointer(underlying_type.value()) || is_function_pointer(underlying_type.value()) || is_null_pointer_type(underlying_type.value());
    }

    // A slice or view (whose length bounds checks trust), or an aggregate with a pointer inside.
    static bool contains_view_or_embedded_pointer(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type
    )
    {
        return contains_pointer(declaration_database, type, 0) && !is_plain_pointer(declaration_database, type);
    }

    // What zero-filling a value would make null although its type says it never is.
    enum class Non_null_kind
    {
        Pointer,
        C_string
    };

    static std::optional<iris::Type_reference> find_member_type_with_tag_zero(
        Declaration_database const& declaration_database,
        Declaration const& tagged_union_declaration
    )
    {
        std::optional<Declaration> const tag_enum = find_tag_enum(declaration_database, tagged_union_declaration);
        if (!tag_enum.has_value())
            return std::nullopt;

        iris::Enum_declaration const& enum_declaration = *std::get<iris::Enum_declaration const*>(tag_enum->data);
        std::optional<std::pmr::vector<std::int32_t>> const numbers = evaluate_enum_values(declaration_database, tag_enum->module_name, enum_declaration, {});
        if (!numbers.has_value())
            return std::nullopt;

        auto const location = std::find(numbers->begin(), numbers->end(), 0);
        if (location == numbers->end())
            return std::nullopt;

        std::string_view const member_name = enum_declaration.values[static_cast<std::size_t>(std::distance(numbers->begin(), location))].name;
        return get_member_type(*std::get<iris::Tagged_union_declaration const*>(tagged_union_declaration.data), member_name);
    }

    // Finds a pointer or C_string in a value of this type that zero-filling would make null. An
    // Optional::<*T> may be null, function pointers are nullable, and a slice is empty when zero-filled.
    static std::optional<Non_null_kind> find_non_null_value(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type,
        std::uint32_t const depth
    )
    {
        if (depth > 16)
            return std::nullopt;

        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, type);
        if (!underlying_type.has_value())
            return std::nullopt;

        iris::Type_reference const& value = underlying_type.value();

        if (iris::is_c_string_type_reference(value))
            return Non_null_kind::C_string;

        if (is_pointer(value))
            return Non_null_kind::Pointer;

        if (std::holds_alternative<iris::Constant_array_type>(value.data))
        {
            iris::Constant_array_type const& array_type = std::get<iris::Constant_array_type>(value.data);
            if (array_type.value_type.empty() || array_type.size == 0)
                return std::nullopt;

            return find_non_null_value(declaration_database, array_type.value_type[0], depth + 1);
        }

        if (std::holds_alternative<iris::Custom_type_reference>(value.data))
        {
            iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(value.data);
            std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, custom_type_reference.module_reference.name, custom_type_reference.name);
            if (!declaration.has_value())
                return std::nullopt;

            if (std::holds_alternative<iris::Struct_declaration const*>(declaration->data))
            {
                iris::Struct_declaration const& struct_declaration = *std::get<iris::Struct_declaration const*>(declaration->data);
                for (std::size_t member_index = 0; member_index < struct_declaration.member_types.size(); ++member_index)
                {
                    // A counted pointer may be null when its count is zero, which zero-filling makes it.
                    if (is_counted_member(struct_declaration, member_index))
                        continue;

                    std::optional<Non_null_kind> const kind = find_non_null_value(declaration_database, struct_declaration.member_types[member_index], depth + 1);
                    if (kind.has_value())
                        return kind;
                }
            }
            else if (std::holds_alternative<iris::Union_declaration const*>(declaration->data))
            {
                iris::Union_declaration const& union_declaration = *std::get<iris::Union_declaration const*>(declaration->data);
                for (iris::Type_reference const& member_type : union_declaration.member_types)
                {
                    std::optional<Non_null_kind> const kind = find_non_null_value(declaration_database, member_type, depth + 1);
                    if (kind.has_value())
                        return kind;
                }
            }
            else if (std::holds_alternative<iris::Tagged_union_declaration const*>(declaration->data))
            {
                // Zero-filling makes the member whose tag is 0 the active one.
                std::optional<iris::Type_reference> const member_type = find_member_type_with_tag_zero(declaration_database, declaration.value());
                if (member_type.has_value())
                    return find_non_null_value(declaration_database, member_type.value(), depth + 1);
            }
        }

        return std::nullopt;
    }

    // Finds what garbage in a value of this type would corrupt: an address, or a length that bounds checks
    // trust. Returns what to call it in a message. Unlike zero-filling, this includes what may be null.
    static std::optional<std::string_view> find_address(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type,
        std::uint32_t const depth
    )
    {
        if (depth > 16)
            return std::nullopt;

        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, type);
        if (!underlying_type.has_value())
            return std::nullopt;

        iris::Type_reference const& value = underlying_type.value();

        auto const find_in_types = [&](std::span<iris::Type_reference const> const types) -> std::optional<std::string_view>
        {
            for (iris::Type_reference const& element : types)
            {
                std::optional<std::string_view> const address = find_address(declaration_database, element, depth + 1);
                if (address.has_value())
                    return address;
            }
            return std::nullopt;
        };

        if (iris::is_c_string_type_reference(value))
            return "C_string";
        if (iris::is_string_view_type_reference(value))
            return "String_view";
        if (is_function_pointer(value))
            return "function pointer";
        if (is_pointer(value))
            return "pointer";
        if (is_lambda_type(value))
            return "lambda";
        if (std::holds_alternative<iris::Array_slice_type>(value.data))
            return "slice";
        if (std::holds_alternative<iris::Soa_array_view_type>(value.data))
            return "Soa_array_view";
        if (std::holds_alternative<iris::Fixed_capacity_array_type>(value.data))
            return "Fixed_capacity_array";
        if (std::holds_alternative<iris::Optional_type>(value.data))
            return find_in_types(std::get<iris::Optional_type>(value.data).value_type);
        if (std::holds_alternative<iris::Constant_array_type>(value.data))
            return find_in_types(std::get<iris::Constant_array_type>(value.data).value_type);
        if (std::holds_alternative<iris::Soa_array_type>(value.data))
            return find_in_types(std::get<iris::Soa_array_type>(value.data).value_type);

        if (std::holds_alternative<iris::Custom_type_reference>(value.data))
        {
            iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(value.data);
            std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, custom_type_reference.module_reference.name, custom_type_reference.name);
            if (!declaration.has_value())
                return std::nullopt;

            if (std::holds_alternative<iris::Lambda_declaration const*>(declaration->data))
                return "lambda";
            if (std::holds_alternative<iris::Struct_declaration const*>(declaration->data))
                return find_in_types(std::get<iris::Struct_declaration const*>(declaration->data)->member_types);
            if (std::holds_alternative<iris::Union_declaration const*>(declaration->data))
                return find_in_types(std::get<iris::Union_declaration const*>(declaration->data)->member_types);
            if (std::holds_alternative<iris::Tagged_union_declaration const*>(declaration->data))
                return find_in_types(get_data_member_types(*std::get<iris::Tagged_union_declaration const*>(declaration->data)));
        }

        if (std::holds_alternative<iris::Type_instance>(value.data))
        {
            Declaration_instance_storage const storage = instantiate_type_instance(declaration_database, std::get<iris::Type_instance>(value.data));
            if (std::holds_alternative<iris::Struct_declaration>(storage.data))
                return find_in_types(std::get<iris::Struct_declaration>(storage.data).member_types);
            if (std::holds_alternative<iris::Union_declaration>(storage.data))
                return find_in_types(std::get<iris::Union_declaration>(storage.data).member_types);
            if (std::holds_alternative<iris::Tagged_union_declaration>(storage.data))
                return find_in_types(get_data_member_types(std::get<iris::Tagged_union_declaration>(storage.data)));
        }

        return std::nullopt;
    }

    // `[]` zero-fills an array that has a size. The literal doesn't know that size, so this looks at
    // the type it is stored in.
    static bool fills_array_with_null(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& destination,
        iris::Expression const& source
    )
    {
        if (!destination.has_value() || !std::holds_alternative<iris::Constant_array_expression>(source.data) || !std::get<iris::Constant_array_expression>(source.data).array_data.empty())
            return false;

        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, destination.value());
        return underlying_type.has_value() && std::holds_alternative<iris::Constant_array_type>(underlying_type->data) && find_non_null_value(declaration_database, underlying_type.value(), 0).has_value();
    }

    // Reading a character of a C_string by index would need its length, which only a scan finds.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_c_string_indexing(
        Validate_expression_parameters const& parameters
    )
    {
        iris::Expression const& expression = parameters.statement.expressions[parameters.expression_index];
        if (!std::holds_alternative<iris::Access_array_expression>(expression.data))
            return {};

        iris::Access_array_expression const& access_expression = std::get<iris::Access_array_expression>(expression.data);
        std::optional<iris::Type_reference> const indexed_type = get_expression_type_from_type_info(parameters.expression_types, access_expression.expression);
        if (!indexed_type.has_value() || !is_underlying_c_string(parameters.declaration_database, indexed_type.value()))
            return {};

        return
        {
            create_error_diagnostic(
                parameters.core_module.source_file_path,
                expression.source_range,
                "A C_string cannot be indexed. Convert it to a String_view with create_string_view_from_c_string() first."
            )
        };
    }

    // `s.p` or `s->p` where member p of s is counted by another member (C counted_by). Indexing it is
    // checked against that count.
    static bool is_counted_member_access(
        Validate_expression_parameters const& parameters,
        iris::Expression const& expression
    )
    {
        std::optional<iris::Expression_index> object;
        bool is_through_pointer = false;
        std::string_view member_name;

        if (std::holds_alternative<iris::Access_expression>(expression.data))
        {
            iris::Access_expression const& access_expression = std::get<iris::Access_expression>(expression.data);
            object = access_expression.expression;
            member_name = access_expression.member_name;
        }
        else if (std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
        {
            iris::Dereference_and_access_expression const& access_expression = std::get<iris::Dereference_and_access_expression>(expression.data);
            object = access_expression.expression;
            member_name = access_expression.member_name;
            is_through_pointer = true;
        }

        if (!object.has_value())
            return false;

        std::optional<iris::Type_reference> object_type = get_expression_type_from_type_info(parameters.expression_types, object.value());
        if (object_type.has_value() && is_through_pointer)
            object_type = is_pointer(object_type.value()) ? remove_pointer(object_type.value()) : std::nullopt;
        if (!object_type.has_value() || !std::holds_alternative<iris::Custom_type_reference>(object_type->data))
            return false;

        iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(object_type->data);
        std::optional<Declaration> const declaration = find_underlying_declaration(parameters.declaration_database, custom_type_reference.module_reference.name, custom_type_reference.name);
        if (!declaration.has_value() || !std::holds_alternative<iris::Struct_declaration const*>(declaration->data))
            return false;

        iris::Struct_declaration const& struct_declaration = *std::get<iris::Struct_declaration const*>(declaration->data);
        auto const member_location = std::find(struct_declaration.member_names.begin(), struct_declaration.member_names.end(), member_name);
        if (member_location == struct_declaration.member_names.end())
            return false;

        std::size_t const member_index = static_cast<std::size_t>(std::distance(struct_declaration.member_names.begin(), member_location));
        return member_index < struct_declaration.member_counted_by.size() && struct_declaration.member_counted_by[member_index].has_value();
    }

    std::optional<iris::Function_pointer_type> get_function_pointer_type_from_callable(
        Validate_expression_parameters const& parameters,
        iris::Call_expression const& expression,
        std::optional<iris::Type_reference> const& callable_type_optional
    );

    iris::Function_constructor const* find_function_constructor_using_call_expression(
        std::string_view const current_module_name,
        Declaration_database const& declaration_database,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Call_expression const& expression
    );

    // Finds the places that are copied when a value is stored in something of the destination type, which owns
    // memory. An arm of a ternary and an element of an array literal are stored too.
    static void find_owned_copies(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& destination_type,
        iris::Statement const& statement,
        std::size_t const expression_index,
        std::vector<iris::Expression const*>& output
    )
    {
        if (!destination_type.has_value() || expression_index >= statement.expressions.size())
            return;

        iris::Expression const& expression = statement.expressions[expression_index];

        if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
        {
            find_owned_copies(declaration_database, destination_type, statement, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index, output);
        }
        else if (std::holds_alternative<iris::Ternary_condition_expression>(expression.data))
        {
            iris::Ternary_condition_expression const& ternary = std::get<iris::Ternary_condition_expression>(expression.data);
            find_owned_copies(declaration_database, destination_type, ternary.then_statement, 0, output);
            find_owned_copies(declaration_database, destination_type, ternary.else_statement, 0, output);
        }
        else if (std::holds_alternative<iris::Constant_array_expression>(expression.data))
        {
            std::optional<iris::Type_reference> const element_type = get_array_literal_element_type(declaration_database, destination_type);
            for (iris::Statement const& element : std::get<iris::Constant_array_expression>(expression.data).array_data)
                find_owned_copies(declaration_database, element_type, element, 0, output);
        }
        else if (is_place(statement, expression_index) && is_owned_type(declaration_database, destination_type.value()))
        {
            output.push_back(&expression);
        }
    }

    // Whether the member is the only part of a value of the type that owns memory. The elements of a slice, a view
    // or an array are not members.
    static bool is_only_owned_member(
        Validate_expression_parameters const& parameters,
        iris::Type_reference const& type,
        std::string_view const member_name
    )
    {
        Declaration_database const& declaration_database = parameters.declaration_database;

        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, type);
        if (!underlying_type.has_value())
            return false;

        if (is_optional_type_reference(underlying_type.value()))
            return member_name == "value";

        if (!std::holds_alternative<iris::Custom_type_reference>(underlying_type->data) && !std::holds_alternative<iris::Type_instance>(underlying_type->data))
            return false;

        std::pmr::vector<iris::Declaration_instance_storage> temporary_storage{parameters.temporaries_allocator};
        std::optional<Declaration> const declaration = find_declaration_to_instantiate(declaration_database, type, temporary_storage);
        if (!declaration.has_value())
            return false;

        bool is_owned = false;
        for (Declaration_member_info const& member_info : get_declaration_member_infos(declaration.value(), parameters.temporaries_allocator))
        {
            if (!is_owned_type(declaration_database, member_info.member_type))
                continue;
            if (member_info.member_name != member_name)
                return false;
            is_owned = true;
        }
        return is_owned;
    }

    // Whether the expression is memory that a call returned and that nothing owns yet: `create()`, or
    // `create_buffer().values` when nothing else in the buffer has to be freed.
    static bool is_new_owned_value(
        Validate_expression_parameters const& parameters,
        std::size_t const expression_index
    )
    {
        if (expression_index >= parameters.statement.expressions.size())
            return false;

        iris::Expression const& expression = parameters.statement.expressions[expression_index];

        if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
            return is_new_owned_value(parameters, std::get<iris::Parenthesis_expression>(expression.data).expression.expression_index);

        if (std::holds_alternative<iris::Call_expression>(expression.data))
        {
            std::optional<iris::Type_reference> const type = get_expression_type_from_type_info(parameters.expression_types, { expression_index });
            return type.has_value() && is_owned_type(parameters.declaration_database, type.value());
        }

        if (std::holds_alternative<iris::Access_expression>(expression.data))
        {
            iris::Access_expression const& access_expression = std::get<iris::Access_expression>(expression.data);
            if (!is_new_owned_value(parameters, access_expression.expression.expression_index))
                return false;

            std::optional<iris::Type_reference> const type = get_expression_type_from_type_info(parameters.expression_types, access_expression.expression);
            return type.has_value() && is_only_owned_member(parameters, type.value(), access_expression.member_name);
        }

        return false;
    }

    // A value that owns memory has a single owner, so it is moved and never copied.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_ownership(
        Validate_expression_parameters const& parameters
    )
    {
        iris::Expression const& expression = parameters.statement.expressions[parameters.expression_index];
        Declaration_database const& declaration_database = parameters.declaration_database;

        // Expressions that the compiler generates have no source range.
        if (!expression.source_range.has_value())
            return {};

        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{parameters.temporaries_allocator};

        auto const report = [&](std::optional<iris::Source_range> const& source_range, std::string_view const message) -> void
        {
            std::optional<iris::compiler::Diagnostic> diagnostic = create_memory_safety_diagnostic(
                parameters.core_module,
                parameters.scope,
                declaration_database,
                source_range.has_value() ? source_range : expression.source_range,
                message
            );
            if (diagnostic.has_value())
                diagnostics.push_back(std::move(diagnostic.value()));
        };

        auto const get_type = [&](iris::Expression_index const index) -> std::optional<iris::Type_reference>
        {
            return get_expression_type_from_type_info(parameters.expression_types, index);
        };

        auto const report_lost_memory = [&](std::size_t const index) -> void
        {
            report(parameters.statement.expressions[index].source_range, "This call returns memory that the caller owns, and it is only borrowed here, so it is never freed. Store it in a variable that owns it first.");
        };

        // Only a part of what the operand returned is left after `.`, `->`, `*` or an index is applied to it.
        auto const check_operand = [&](iris::Expression_index const operand) -> void
        {
            if (is_new_owned_value(parameters, operand.expression_index))
                report_lost_memory(operand.expression_index);
        };

        auto const check_statement_value = [&](std::optional<iris::Type_reference> const& destination_type, iris::Statement const& statement, std::size_t const index) -> void
        {
            // Nothing can free what a call returned once only a borrow of it is left.
            if (&statement == &parameters.statement && destination_type.has_value() && !is_owned_type(declaration_database, destination_type.value()) && is_new_owned_value(parameters, index))
            {
                report_lost_memory(index);
                return;
            }

            std::vector<iris::Expression const*> copies;
            find_owned_copies(declaration_database, destination_type, statement, index, copies);
            for (iris::Expression const* const copy : copies)
            {
                if (std::holds_alternative<iris::Variable_expression>(copy->data))
                {
                    std::string_view const name = std::get<iris::Variable_expression>(copy->data).name;
                    if (find_variable_from_scope(parameters.scope, name) != nullptr)
                    {
                        report(copy->source_range, std::format("'{0}' owns memory, so it cannot be copied. Use 'move {0}' to hand it over, or store it in a type without 'owned' to borrow it.", name));
                        continue;
                    }
                }

                report(copy->source_range, "This value owns memory, so it cannot be copied. Use 'take(&place)' from 'iris.memory' to move it out, or store it in a type without 'owned' to borrow it.");
            }
        };

        auto const check_value = [&](std::optional<iris::Type_reference> const& destination_type, iris::Expression_index const source) -> void
        {
            check_statement_value(destination_type, parameters.statement, source.expression_index);
        };

        if (std::holds_alternative<iris::Variable_declaration_expression>(expression.data))
        {
            iris::Expression_index const value = std::get<iris::Variable_declaration_expression>(expression.data).right_hand_side;
            check_value(get_type(value), value);
        }
        else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
        {
            iris::Variable_declaration_with_type_expression const& declaration = std::get<iris::Variable_declaration_with_type_expression>(expression.data);
            check_value(iris::get_variable_declaration_with_type_expression_type(parameters.statement, declaration), declaration.right_hand_side);
        }
        else if (std::holds_alternative<iris::Assignment_expression>(expression.data))
        {
            iris::Assignment_expression const& assignment = std::get<iris::Assignment_expression>(expression.data);
            if (!assignment.additional_operation.has_value())
                check_value(get_type(assignment.left_hand_side), assignment.right_hand_side);
        }
        else if (std::holds_alternative<iris::Return_expression>(expression.data))
        {
            iris::Return_expression const& return_expression = std::get<iris::Return_expression>(expression.data);
            if (return_expression.expression.has_value() && parameters.function_declaration != nullptr && !parameters.function_declaration->type.output_parameter_types.empty())
                check_value(parameters.function_declaration->type.output_parameter_types[0], return_expression.expression.value());
        }
        else if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
        {
            iris::Instantiate_expression const& instantiate_expression = std::get<iris::Instantiate_expression>(expression.data);
            bool const may_copy = std::any_of(instantiate_expression.members.begin(), instantiate_expression.members.end(), [&](iris::Instantiate_member_value_pair const& pair) -> bool { return !std::holds_alternative<iris::Constant_expression>(parameters.statement.expressions[pair.value.expression_index].data); });
            std::optional<iris::Type_reference> const type = get_type({ parameters.expression_index });
            if (!may_copy || !type.has_value() || !is_owned_type(declaration_database, type.value()))
                return diagnostics;

            std::pmr::vector<iris::Declaration_instance_storage> temporary_storage{parameters.temporaries_allocator};
            std::optional<Declaration> const declaration = find_declaration_to_instantiate(declaration_database, type.value(), temporary_storage);
            if (!declaration.has_value())
                return diagnostics;

            for (Declaration_member_info const& member_info : get_declaration_member_infos(declaration.value(), parameters.temporaries_allocator))
            {
                for (iris::Instantiate_member_value_pair const& pair : instantiate_expression.members)
                {
                    if (pair.member_name == member_info.member_name)
                        check_value(member_info.member_type, pair.value);
                }
            }
        }
        else if (std::holds_alternative<iris::Lambda_expression>(expression.data))
        {
            iris::Lambda_expression const& lambda_expression = std::get<iris::Lambda_expression>(expression.data);
            for (std::pmr::string const& capture : get_lambda_captures(lambda_expression, parameters.scope))
            {
                Variable const* const variable = find_variable_from_scope(parameters.scope, capture);
                if (variable != nullptr && is_owned_type(declaration_database, variable->type))
                    report(expression.source_range, std::format("A lambda copies what it captures, and '{0}' owns memory. Capture a pointer or a slice that borrows from '{0}' instead.", std::string_view{capture}));
            }

            std::optional<iris::Lambda_type> const lambda_type = resolve_lambda_type(declaration_database, get_type({ parameters.expression_index }));
            bool const is_inline_body = !lambda_expression.body.expressions.empty() && !std::holds_alternative<iris::Block_expression>(lambda_expression.body.expressions[0].data);
            if (is_inline_body && lambda_type.has_value() && !lambda_type->output_parameter_types.empty())
                check_statement_value(lambda_type->output_parameter_types[0], lambda_expression.body, 0);
        }
        else if (std::holds_alternative<iris::Access_expression>(expression.data))
        {
            // The member is checked where it is used when nothing else is lost.
            if (!is_new_owned_value(parameters, parameters.expression_index))
                check_operand(std::get<iris::Access_expression>(expression.data).expression);
        }
        else if (std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
        {
            check_operand(std::get<iris::Dereference_and_access_expression>(expression.data).expression);
        }
        else if (std::holds_alternative<iris::Access_array_expression>(expression.data))
        {
            check_operand(std::get<iris::Access_array_expression>(expression.data).expression);
        }
        else if (std::holds_alternative<iris::Unary_expression>(expression.data))
        {
            iris::Unary_expression const& unary_expression = std::get<iris::Unary_expression>(expression.data);
            if (unary_expression.operation == iris::Unary_operation::Indirection)
                check_operand(unary_expression.expression);
        }
        else if (std::holds_alternative<iris::Cast_expression>(expression.data))
        {
            iris::Cast_expression const& cast_expression = std::get<iris::Cast_expression>(expression.data);
            std::optional<iris::Type_reference> const source_type = get_type(cast_expression.source);
            if (is_owned_type(declaration_database, cast_expression.destination_type) && source_type.has_value() && !is_owned_type(declaration_database, source_type.value()))
                report(expression.source_range, "This cast makes an owner out of a pointer that does not own its memory. Do it in an unsafe block.");
        }
        else if (std::holds_alternative<iris::Call_expression>(expression.data))
        {
            iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);

            if (std::optional<std::pair<std::string_view, iris::Instance_call_expression>> const instance_call = find_builtin_instance_call_expression(parameters.statement, call_expression))
            {
                std::optional<iris::Type_reference> const type = get_type({ parameters.expression_index });
                if (instance_call->first == "reinterpret_as" && type.has_value() && is_owned_type(declaration_database, type.value()))
                    report(expression.source_range, "'reinterpret_as' to a type that owns memory makes a new owner. Do it in an unsafe block.");
                return diagnostics;
            }

            // Almost no call has an argument that owns memory.
            bool const has_owned_argument = std::any_of(
                call_expression.arguments.begin(),
                call_expression.arguments.end(),
                [&](iris::Expression_index const argument) -> bool
                {
                    iris::Expression const& argument_expression = parameters.statement.expressions[argument.expression_index];
                    bool const may_be_lost = is_place(parameters.statement, argument.expression_index) || std::holds_alternative<iris::Call_expression>(argument_expression.data) || std::holds_alternative<iris::Access_expression>(argument_expression.data) || std::holds_alternative<iris::Ternary_condition_expression>(argument_expression.data) || std::holds_alternative<iris::Constant_array_expression>(argument_expression.data) || std::holds_alternative<iris::Parenthesis_expression>(argument_expression.data);
                    std::optional<iris::Type_reference> const type = may_be_lost ? get_type(argument) : std::nullopt;
                    return type.has_value() && is_owned_type(declaration_database, type.value());
                }
            );

            Function_constructor const* const function_constructor = find_function_constructor_using_call_expression(parameters.core_module.name, declaration_database, parameters.scope, parameters.statement, call_expression);
            bool const has_owned_parameter = function_constructor != nullptr && visit_expressions(function_constructor->statements, [&](iris::Expression const& current, iris::Statement const&) -> bool
            {
                if (!std::holds_alternative<iris::Function_expression>(current.data))
                    return false;

                std::pmr::vector<iris::Type_reference> const& types = std::get<iris::Function_expression>(current.data).declaration.type.input_parameter_types;
                return std::any_of(types.begin(), types.end(), [&](iris::Type_reference const& type) -> bool { return is_owned_type(declaration_database, type); });
            });
            if (!has_owned_parameter && !has_owned_argument)
                return diagnostics;

            std::optional<iris::Type_reference> const callable_type = get_type(call_expression.expression);
            if (callable_type.has_value() && is_builtin_type_reference(callable_type.value()))
            {
                std::string_view const name = std::get<iris::Builtin_type_reference>(callable_type->data).value;
                if (name == "fixed_capacity_array_push" || name == "create_optional")
                {
                    for (iris::Expression_index const argument : call_expression.arguments)
                        check_value(get_type(argument), argument);
                }
                return diagnostics;
            }

            // The arguments of a deduced call are not checked against the parameters elsewhere, and a borrowed
            // slice must not become an owned one.
            std::vector<iris::Type_reference> parameter_types;
            if (function_constructor != nullptr)
            {
                std::optional<Deduced_instance_call> const deduced_call = deduce_instance_call_arguments(declaration_database, parameters.core_module.name, parameters.scope, parameters.statement, call_expression, parameters.temporaries_allocator);
                if (!deduced_call.has_value())
                    return diagnostics;

                iris::Instance_call_key const key
                {
                    .module_name = deduced_call->custom_type_reference.module_reference.name,
                    .function_constructor_name = deduced_call->custom_type_reference.name,
                    .arguments = deduced_call->arguments,
                };
                Function_expression const instance = create_instance_call_expression_value(deduced_call->function_constructor, deduced_call->arguments, key);
                parameter_types.assign(instance.declaration.type.input_parameter_types.begin(), instance.declaration.type.input_parameter_types.end());
            }
            else if (std::optional<iris::Lambda_type> const lambda_type = resolve_lambda_type(declaration_database, callable_type); lambda_type.has_value())
            {
                parameter_types.assign(lambda_type->input_parameter_types.begin(), lambda_type->input_parameter_types.end());
            }
            else if (std::optional<iris::Function_pointer_type> const function_type = get_function_pointer_type_from_callable(parameters, call_expression, callable_type); function_type.has_value())
            {
                parameter_types.assign(function_type->type.input_parameter_types.begin(), function_type->type.input_parameter_types.end());
            }

            std::optional<Implicit_argument> const receiver = get_implicit_first_call_argument(parameters.statement, call_expression, parameters.scope, declaration_database);
            std::size_t const first_parameter = receiver.has_value() ? 1 : 0;
            for (std::size_t index = 0; index < call_expression.arguments.size() && first_parameter + index < parameter_types.size(); ++index)
            {
                iris::Expression_index const argument = call_expression.arguments[index];
                iris::Type_reference const& parameter_type = parameter_types[first_parameter + index];

                // Other calls check whether the argument converts to the type of the parameter.
                if (function_constructor != nullptr && is_owned_type(declaration_database, parameter_type))
                {
                    std::optional<iris::Type_reference> const argument_type = get_type(argument);
                    if (argument_type.has_value() && !is_owned_type(declaration_database, argument_type.value()) && !is_null_pointer_type(argument_type.value()))
                    {
                        report(parameters.statement.expressions[argument.expression_index].source_range, std::format("Argument {} must own its memory, but '{}' does not.", first_parameter + index, iris::format_type_reference(parameters.core_module.dependencies, argument_type, parameters.temporaries_allocator, parameters.temporaries_allocator)));
                        continue;
                    }
                }

                check_value(parameter_type, argument);
            }
        }

        return diagnostics;
    }

    // Null safety rules (Plans/non_null_pointers.md): a *T is never null. They report through
    // create_memory_safety_diagnostic, like the spatial safety rules.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_null_safety(
        Validate_expression_parameters const& parameters
    )
    {
        iris::Expression const& expression = parameters.statement.expressions[parameters.expression_index];

        // Expressions that the compiler generates have no source range.
        if (!expression.source_range.has_value())
            return {};

        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{parameters.temporaries_allocator};

        auto const report = [&](std::optional<iris::Source_range> const& source_range, std::string_view const message) -> void
        {
            std::optional<iris::compiler::Diagnostic> diagnostic = create_memory_safety_diagnostic(
                parameters.core_module,
                parameters.scope,
                parameters.declaration_database,
                source_range.has_value() ? source_range : expression.source_range,
                message
            );
            if (diagnostic.has_value())
                diagnostics.push_back(std::move(diagnostic.value()));
        };

        auto const check_conversion = [&](std::optional<iris::Type_reference> const& destination_type, iris::Expression_index const source) -> void
        {
            iris::Expression const& source_expression = parameters.statement.expressions[source.expression_index];
            std::optional<iris::compiler::Diagnostic> diagnostic = validate_null_conversion(
                parameters.core_module,
                parameters.scope,
                parameters.declaration_database,
                destination_type,
                get_expression_type_from_type_info(parameters.expression_types, source),
                source_expression
            );
            if (diagnostic.has_value())
                diagnostics.push_back(std::move(diagnostic.value()));
        };

        if (std::holds_alternative<iris::Assignment_expression>(expression.data))
        {
            iris::Assignment_expression const& assignment = std::get<iris::Assignment_expression>(expression.data);
            check_conversion(get_expression_type_from_type_info(parameters.expression_types, assignment.left_hand_side), assignment.right_hand_side);
        }
        else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
        {
            iris::Variable_declaration_with_type_expression const& declaration = std::get<iris::Variable_declaration_with_type_expression>(expression.data);
            check_conversion(iris::get_variable_declaration_with_type_expression_type(parameters.statement, declaration), declaration.right_hand_side);
        }
        else if (std::holds_alternative<iris::Return_expression>(expression.data))
        {
            iris::Return_expression const& return_expression = std::get<iris::Return_expression>(expression.data);
            if (return_expression.expression.has_value() && parameters.function_declaration != nullptr && !parameters.function_declaration->type.output_parameter_types.empty())
                check_conversion(parameters.function_declaration->type.output_parameter_types[0], return_expression.expression.value());
        }
        else if (std::holds_alternative<iris::Binary_expression>(expression.data))
        {
            iris::Binary_expression const& binary_expression = std::get<iris::Binary_expression>(expression.data);
            if (is_equality_binary_operation(binary_expression.operation))
            {
                std::optional<iris::Type_reference> const left_type = get_expression_type_from_type_info(parameters.expression_types, binary_expression.left_hand_side);
                std::optional<iris::Type_reference> const right_type = get_expression_type_from_type_info(parameters.expression_types, binary_expression.right_hand_side);

                if (converts_null_to_pointer(parameters.declaration_database, left_type, right_type) || converts_null_to_pointer(parameters.declaration_database, right_type, left_type))
                {
                    report(
                        expression.source_range,
                        std::format("A pointer is never null, so this comparison is always {}. Use Optional::<*T> for a pointer that may be null.", binary_expression.operation == iris::Binary_operation::Equal ? "false" : "true")
                    );
                }
            }
        }
        else if (std::holds_alternative<iris::Call_expression>(expression.data))
        {
            std::optional<std::pair<std::string_view, iris::Instance_call_expression>> const instance_call = find_builtin_instance_call_expression(parameters.statement, std::get<iris::Call_expression>(expression.data));
            if (!instance_call.has_value() || instance_call->first != "create_stack_array_uninitialized")
                return diagnostics;

            std::optional<iris::Type_reference> const slice_type = get_expression_type_from_type_info(parameters.expression_types, parameters.expression_index);
            if (!slice_type.has_value() || !std::holds_alternative<iris::Array_slice_type>(slice_type->data))
                return diagnostics;

            for (iris::Type_reference const& element_type : std::get<iris::Array_slice_type>(slice_type->data).element_type)
            {
                std::optional<std::string_view> const address = find_address(parameters.declaration_database, element_type, 0);
                if (address.has_value())
                    report(expression.source_range, std::format("'create_stack_array_uninitialized' leaves a {} in each element with an unknown address or length. Use an array with values, or do it in an unsafe block.", address.value()));
            }
        }
        else if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
        {
            iris::Instantiate_expression const& instantiate_expression = std::get<iris::Instantiate_expression>(expression.data);
            std::optional<iris::Type_reference> const instantiated_type = get_expression_type_from_type_info(parameters.expression_types, parameters.expression_index);
            std::optional<iris::Type_reference> const underlying_type = instantiated_type.has_value() ? get_underlying_type(parameters.declaration_database, instantiated_type.value()) : std::nullopt;
            if (!underlying_type.has_value())
                return diagnostics;

            bool const is_zero_initialized = instantiate_expression.type == iris::Instantiate_expression_type::Zero_initialized;
            bool const is_uninitialized = instantiate_expression.type == iris::Instantiate_expression_type::Uninitialized;

            // `{}` zero-fills a pointer or an array, whatever the defaults of its elements are.
            bool const is_zero_filled_by_default =
                !is_zero_initialized && !is_uninitialized &&
                instantiate_expression.members.empty() &&
                (is_pointer(underlying_type.value()) || std::holds_alternative<iris::Constant_array_type>(underlying_type->data));

            // `{}` gives the first member of a tagged union the value that `{}` has for the type of that member.
            std::shared_ptr<iris::Tagged_union_declaration const> const tagged_union = find_tagged_union(parameters.declaration_database, underlying_type.value());
            std::optional<iris::Type_reference> const first_member_type =
                tagged_union != nullptr && !tagged_union->member_types.empty() && tagged_union->member_types[0].has_value() ?
                get_underlying_type(parameters.declaration_database, tagged_union->member_types[0].value()) :
                std::nullopt;
            bool const is_first_member_zero_filled =
                instantiate_expression.members.empty() &&
                first_member_type.has_value() &&
                (is_pointer(first_member_type.value()) || std::holds_alternative<iris::Constant_array_type>(first_member_type->data));

            if (is_uninitialized)
            {
                std::optional<std::string_view> const address = find_address(parameters.declaration_database, underlying_type.value(), 0);
                if (address.has_value())
                    report(expression.source_range, std::format("'uninitialized' leaves a {} with an unknown address or length. Give it a value, or do it in an unsafe block.", address.value()));
            }
            else if (is_zero_initialized || is_zero_filled_by_default || is_first_member_zero_filled)
            {
                iris::Type_reference const& zero_filled_type = is_first_member_zero_filled ? first_member_type.value() : underlying_type.value();
                std::optional<Non_null_kind> const kind = find_non_null_value(parameters.declaration_database, zero_filled_type, 0);
                if (kind.has_value())
                {
                    bool const is_c_string = kind.value() == Non_null_kind::C_string;
                    std::string_view const value_name = is_c_string ? "C_string" : "pointer";
                    std::string_view const optional_name = is_c_string ? "Optional::<C_string>" : "Optional::<*T>";

                    report(expression.source_range, std::format("'{}' makes a {} null. Give it a value, use {}, or do it in an unsafe block.", is_zero_initialized ? "zero_initialized" : "{}", value_name, optional_name));
                }
            }

            if (is_zero_initialized || is_uninitialized)
                return diagnostics;

            // A slice or a view is empty by default, and setting its members is a spatial safety rule.
            if (!std::holds_alternative<iris::Custom_type_reference>(underlying_type->data) && !std::holds_alternative<iris::Type_instance>(underlying_type->data))
                return diagnostics;

            std::pmr::vector<iris::Declaration_instance_storage> temporary_storage{parameters.temporaries_allocator};
            std::optional<Declaration> const declaration = find_declaration_to_instantiate(parameters.declaration_database, instantiated_type.value(), temporary_storage);
            if (!declaration.has_value())
                return diagnostics;

            for (Declaration_member_info const& member_info : get_declaration_member_infos(declaration.value(), parameters.temporaries_allocator))
            {
                for (iris::Instantiate_member_value_pair const& pair : instantiate_expression.members)
                {
                    if (pair.member_name == member_info.member_name)
                        check_conversion(member_info.member_type, pair.value);
                }
            }

            // A struct of an imported header or of an unchecked module may default a pointer to null.
            // In this module, the declaration itself is reported.
            if (declaration->module_name != parameters.core_module.name && std::holds_alternative<iris::Struct_declaration const*>(declaration->data))
            {
                iris::Struct_declaration const& struct_declaration = *std::get<iris::Struct_declaration const*>(declaration->data);
                for (std::size_t member_index = 0; member_index < struct_declaration.member_default_values.size(); ++member_index)
                {
                    std::pmr::string const& member_name = struct_declaration.member_names[member_index];
                    iris::Statement const& default_value = struct_declaration.member_default_values[member_index];

                    bool const defaults_to_null = !default_value.expressions.empty() && std::holds_alternative<iris::Null_pointer_expression>(default_value.expressions[0].data);
                    if (!defaults_to_null || is_counted_member(struct_declaration, member_index))
                        continue;

                    if (!converts_null_to_pointer(parameters.declaration_database, struct_declaration.member_types[member_index], create_null_pointer_type_type_reference()))
                        continue;

                    bool const is_set = std::any_of(instantiate_expression.members.begin(), instantiate_expression.members.end(), [&](iris::Instantiate_member_value_pair const& pair) { return pair.member_name == member_name; });
                    if (!is_set)
                        report(expression.source_range, std::format("The pointer '{}.{}' defaults to null. Give it a value, or do it in an unsafe block.", struct_declaration.name, member_name));
                }
            }
        }

        return diagnostics;
    }

    // Spatial memory safety rules (Plans/spatial_safety.md). Each one reports through
    // create_memory_safety_diagnostic, so it is an error in a checked module, a warning in a warn
    // module, and nothing in an unchecked module or an unsafe block.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_spatial_safety(
        Validate_expression_parameters const& parameters
    )
    {
        iris::Expression const& expression = parameters.statement.expressions[parameters.expression_index];

        // Expressions that the compiler generates, such as pipeline expansions, have no source range.
        if (!expression.source_range.has_value())
            return {};

        auto const report = [&](std::string_view const message) -> std::pmr::vector<iris::compiler::Diagnostic>
        {
            std::optional<iris::compiler::Diagnostic> diagnostic = create_memory_safety_diagnostic(
                parameters.core_module,
                parameters.scope,
                parameters.declaration_database,
                expression.source_range,
                message
            );
            if (!diagnostic.has_value())
                return {};

            return { std::move(diagnostic.value()) };
        };

        if (std::holds_alternative<iris::Access_array_expression>(expression.data))
        {
            iris::Access_array_expression const& access_expression = std::get<iris::Access_array_expression>(expression.data);
            std::optional<iris::Type_reference> const indexed_type = get_expression_type_from_type_info(parameters.expression_types, access_expression.expression);
            std::optional<iris::Type_reference> const underlying_indexed_type = indexed_type.has_value() ? get_underlying_type(parameters.declaration_database, indexed_type.value()) : std::nullopt;

            if (underlying_indexed_type.has_value() && is_pointer(underlying_indexed_type.value()) && !is_counted_member_access(parameters, parameters.statement.expressions[access_expression.expression.expression_index]))
                return report("Indexing a pointer is not bounds-checked. Index an Array_slice or a String_view instead, or do it in an unsafe block.");

            return {};
        }

        if (std::holds_alternative<iris::Call_expression>(expression.data))
        {
            iris::Call_expression const& call_expression = std::get<iris::Call_expression>(expression.data);

            if (std::optional<std::pair<std::string_view, iris::Instance_call_expression>> const instance_call = find_builtin_instance_call_expression(parameters.statement, call_expression))
            {
                if (instance_call->first == "create_soa_array_view_from_pointer")
                    return report("'create_soa_array_view_from_pointer' trusts its length argument. Create views in an unchecked module or an unsafe block, and pass them to checked code.");

                if (instance_call->first == "reinterpret_as")
                {
                    std::optional<iris::Type_reference> const destination_type = get_expression_type_from_type_info(parameters.expression_types, parameters.expression_index);
                    std::optional<iris::Type_reference> const source_type = call_expression.arguments.empty() ? std::nullopt : get_expression_type_from_type_info(parameters.expression_types, call_expression.arguments[0]);

                    if (!destination_type.has_value() || !source_type.has_value())
                        return {};

                    // Pointer to pointer and pointer to integer only change how memory is read, which is a
                    // type safety question: indexing the result is checked by its own rule. These two cases
                    // make an address or a length that no bounds check knows about.
                    if (contains_view_or_embedded_pointer(parameters.declaration_database, destination_type.value()) || contains_view_or_embedded_pointer(parameters.declaration_database, source_type.value()))
                        return report("'reinterpret_as' to or from a slice, a view or a type that contains a pointer can change a length or an address. Do it in an unsafe block.");

                    if (is_plain_pointer(parameters.declaration_database, destination_type.value()) && !is_plain_pointer(parameters.declaration_database, source_type.value()))
                        return report("'reinterpret_as' from a value that is not a pointer creates an address that no bounds check knows about. Do it in an unsafe block.");
                }

                return {};
            }

            std::optional<iris::Type_reference> const callee_type = get_expression_type_from_type_info(parameters.expression_types, call_expression.expression);
            if (!callee_type.has_value() || !is_builtin_type_reference(callee_type.value()))
                return {};

            std::string_view const builtin_name = std::get<iris::Builtin_type_reference>(callee_type->data).value;

            if (builtin_name == "offset_pointer")
                return report("'offset_pointer' is not bounds-checked. Use an Array_slice and its view() instead, or do it in an unsafe block.");

            if (builtin_name == "create_array_slice_from_pointer" || builtin_name == "create_string_view_from_pointer" || builtin_name == "create_soa_array_view_from_pointer")
                return report(std::format("'{}' trusts its length argument. Create slices and views in an unchecked module or an unsafe block, and pass them to checked code.", builtin_name));

            if (builtin_name == "create_c_string_from_pointer")
                return report("'create_c_string_from_pointer' trusts that the characters are null-terminated. Use a \"...\"c literal or create_c_string_from_array(), or do it in an unsafe block.");

            if (builtin_name == "create_string_view_from_c_string" && !call_expression.arguments.empty())
            {
                std::optional<iris::Type_reference> const argument_type = get_expression_type_from_type_info(parameters.expression_types, call_expression.arguments[0]);
                std::optional<iris::Type_reference> const underlying_argument_type = argument_type.has_value() ? get_underlying_type(parameters.declaration_database, argument_type.value()) : std::nullopt;
                if (underlying_argument_type.has_value() && is_pointer(underlying_argument_type.value()))
                    return report("'create_string_view_from_c_string' of a *C_char trusts that it is null-terminated. Pass a C_string, or do it in an unsafe block.");
            }

            return {};
        }

        if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
        {
            iris::Instantiate_expression const& instantiate_expression = std::get<iris::Instantiate_expression>(expression.data);

            if (instantiate_expression.members.empty())
                return {};

            std::optional<iris::Type_reference> const instantiated_type = get_expression_type_from_type_info(parameters.expression_types, parameters.expression_index);
            std::optional<iris::Type_reference> const underlying_type = instantiated_type.has_value() ? get_underlying_type(parameters.declaration_database, instantiated_type.value()) : std::nullopt;
            if (!underlying_type.has_value())
                return {};

            bool const is_view =
                std::holds_alternative<iris::Array_slice_type>(underlying_type->data) ||
                std::holds_alternative<iris::Soa_array_view_type>(underlying_type->data) ||
                iris::is_string_view_type_reference(underlying_type.value());

            if (is_view)
                return report("Setting the data and length of a slice or view trusts the length. Create it from an array or with view() instead, or do it in an unsafe block.");

            return {};
        }

        return {};
    }

    // The elements of `[...]` are statements of their own, so nothing else reaches the expressions in them.
    // Reports each element of an array literal that does not convert to the type that the array
    // expects. When no element fits and there is nothing to add about them, the array as a whole is
    // the one to report, which is left to the caller.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_array_literal_element_types(
        iris::Module const& core_module,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& element_type,
        iris::Constant_array_expression const& expression,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{temporaries_allocator};
        if (!element_type.has_value())
            return diagnostics;

        std::pmr::vector<std::optional<iris::Type_reference>> types{temporaries_allocator};
        types.reserve(expression.array_data.size());
        for (iris::Statement const& element : expression.array_data)
            types.push_back(get_expression_type(core_module.name, function_declaration, scope, element, element_type, declaration_database));

        // A list with only nulls is reported by the null safety rules. When null is next to other
        // values the list is one of Optional pointers, so null is an element that doesn't fit.
        bool const is_every_element_null = std::all_of(
            types.begin(),
            types.end(),
            [&](std::optional<iris::Type_reference> const& type) -> bool { return converts_null_to_pointer(declaration_database, element_type, type); }
        );

        bool has_element_that_fits = false;
        bool has_hint = false;

        for (std::size_t index = 0; index < expression.array_data.size(); ++index)
        {
            std::optional<iris::Type_reference> const& type = types[index];

            bool const is_null_next_to_values =
                !is_every_element_null &&
                type.has_value() && is_null_pointer_type(type.value()) &&
                converts_null_to_pointer(declaration_database, element_type, type);

            if (!is_null_next_to_values && can_assign_type(declaration_database, element_type, type))
            {
                has_element_that_fits = true;
                continue;
            }

            iris::Statement const& element = expression.array_data[index];
            std::pmr::string buffer_name{temporaries_allocator};

            if (!get_c_string_conversion_hint(declaration_database, element_type, type).empty())
            {
                has_hint = true;

                std::pmr::vector<std::optional<Type_info>> const expression_types = calculate_expression_type_infos_of_statement(
                    core_module.name,
                    function_declaration,
                    scope,
                    element,
                    element_type,
                    declaration_database,
                    temporaries_allocator
                );
                buffer_name = find_c_string_buffer_name(core_module, declaration_database, element, expression_types, 0, temporaries_allocator);
            }

            diagnostics.push_back(
                create_error_diagnostic_with_code(
                    core_module.source_file_path,
                    get_statement_source_range(element),
                    add_c_string_conversion_hint(
                        std::format(
                            "Array element {} type is '{}' but '{}' was provided.",
                            index,
                            iris::format_type_reference(core_module.dependencies, element_type, temporaries_allocator, temporaries_allocator),
                            iris::format_type_reference(core_module.dependencies, type, temporaries_allocator, temporaries_allocator)
                        ),
                        declaration_database,
                        element_type,
                        type,
                        buffer_name
                    ),
                    Diagnostic_code::Type_mismatch,
                    create_diagnostic_mismatch_type_data(type, element_type)
                )
            );
        }

        if (!has_element_that_fits && !has_hint)
            diagnostics.clear();

        return diagnostics;
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_constant_array_expression(
        Validate_expression_parameters const& parameters,
        iris::Constant_array_expression const& expression
    )
    {
        // Where the array is stored gives the type of elements such as `{ ... }`.
        std::optional<iris::Type_reference> array_type = get_type_to_instantiate(
            parameters.core_module.name,
            parameters.function_declaration,
            parameters.scope,
            parameters.statement,
            parameters.statement.expressions[parameters.expression_index],
            parameters.expected_statement_type,
            parameters.declaration_database
        );
        bool const is_type_expected = array_type.has_value();
        if (!is_type_expected)
            array_type = get_expression_type_from_type_info(parameters.expression_types, parameters.expression_index);

        std::optional<iris::Type_reference> const element_type = get_array_literal_element_type(parameters.declaration_database, array_type);

        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{parameters.temporaries_allocator};

        for (iris::Statement const& element : expression.array_data)
        {
            std::pmr::vector<iris::compiler::Diagnostic> const element_diagnostics = validate_statement(
                parameters.core_module,
                parameters.function_declaration,
                parameters.scope,
                element,
                element_type,
                parameters.declaration_database,
                parameters.temporaries_allocator
            );
            diagnostics.insert(diagnostics.end(), element_diagnostics.begin(), element_diagnostics.end());
        }

        if (!diagnostics.empty() || expression.array_data.empty())
            return diagnostics;

        if (is_type_expected && element_type.has_value())
        {
            return validate_array_literal_element_types(
                parameters.core_module,
                parameters.function_declaration,
                parameters.scope,
                parameters.declaration_database,
                element_type,
                expression,
                parameters.temporaries_allocator
            );
        }

        auto const type_of_element = [&](iris::Statement const& element) -> std::optional<iris::Type_reference>
        {
            return get_expression_type(
                parameters.core_module.name,
                parameters.function_declaration,
                parameters.scope,
                element,
                element_type,
                parameters.declaration_database
            );
        };

        std::optional<iris::Type_reference> const first_type = type_of_element(expression.array_data[0]);
        if (!first_type.has_value() || (element_type.has_value() && !can_assign_type(parameters.declaration_database, element_type, first_type)))
            return diagnostics;

        // Nothing expects a type, so the elements must have one in common, as in code generation.
        iris::Type_reference common_type = first_type.value();
        for (std::size_t index = 1; index < expression.array_data.size(); ++index)
        {
            iris::Statement const& element = expression.array_data[index];
            std::optional<iris::Type_reference> const type = type_of_element(element);

            if (element_type.has_value() && type.has_value() && can_assign_type(parameters.declaration_database, element_type, type))
                continue;

            std::optional<iris::Type_reference> new_common_type = type.has_value() ? common_value_type(parameters.declaration_database, common_type, type.value()) : std::nullopt;
            if (new_common_type.has_value())
            {
                common_type = std::move(new_common_type.value());
                continue;
            }

            diagnostics.push_back(
                create_error_diagnostic_with_code(
                    parameters.core_module.source_file_path,
                    get_statement_source_range(element),
                    std::format(
                        "Type mismatch between elements of the array. The first element has type '{}' but this one has type '{}'.",
                        iris::format_type_reference(parameters.core_module.dependencies, first_type, parameters.temporaries_allocator, parameters.temporaries_allocator),
                        iris::format_type_reference(parameters.core_module.dependencies, type, parameters.temporaries_allocator, parameters.temporaries_allocator)
                    ),
                    Diagnostic_code::Type_mismatch,
                    create_diagnostic_mismatch_type_data(type, first_type)
                )
            );
        }

        return diagnostics;
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_expression_by_kind(
        Validate_expression_parameters const& parameters
    )
    {
        iris::Expression const& expression = parameters.statement.expressions[parameters.expression_index];

        if (std::holds_alternative<iris::Access_expression>(expression.data))
        {
            iris::Access_expression const& value = std::get<iris::Access_expression>(expression.data);
            return validate_access_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Assert_expression>(expression.data))
        {
            iris::Assert_expression const& value = std::get<iris::Assert_expression>(expression.data);
            return validate_assert_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Assignment_expression>(expression.data))
        {
            iris::Assignment_expression const& value = std::get<iris::Assignment_expression>(expression.data);
            return validate_assignment_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Binary_expression>(expression.data))
        {
            iris::Binary_expression const& value = std::get<iris::Binary_expression>(expression.data);
            return validate_binary_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Block_expression>(expression.data))
        {
            iris::Block_expression const& value = std::get<iris::Block_expression>(expression.data);
            return validate_block_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Break_expression>(expression.data))
        {
            iris::Break_expression const& value = std::get<iris::Break_expression>(expression.data);
            return validate_break_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Access_array_expression>(expression.data))
        {
            iris::Access_array_expression const& value = std::get<iris::Access_array_expression>(expression.data);
            return validate_access_array_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Call_expression>(expression.data))
        {
            iris::Call_expression const& value = std::get<iris::Call_expression>(expression.data);
            return validate_call_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Cast_expression>(expression.data))
        {
            iris::Cast_expression const& value = std::get<iris::Cast_expression>(expression.data);
            return validate_cast_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Constant_expression>(expression.data))
        {
            iris::Constant_expression const& value = std::get<iris::Constant_expression>(expression.data);
            return validate_constant_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Constant_array_expression>(expression.data))
        {
            iris::Constant_array_expression const& value = std::get<iris::Constant_array_expression>(expression.data);
            return validate_constant_array_expression(parameters, value);
        }
        else if (std::holds_alternative<iris::Continue_expression>(expression.data))
        {
            iris::Continue_expression const& value = std::get<iris::Continue_expression>(expression.data);
            return validate_continue_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::For_each_expression>(expression.data))
        {
            iris::For_each_expression const& value = std::get<iris::For_each_expression>(expression.data);
            return validate_for_each_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::For_loop_expression>(expression.data))
        {
            iris::For_loop_expression const& value = std::get<iris::For_loop_expression>(expression.data);
            return validate_for_loop_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Pipeline_expression>(expression.data))
        {
            iris::Pipeline_expression const& value = std::get<iris::Pipeline_expression>(expression.data);
            return validate_pipeline_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Range_expression>(expression.data))
        {
            iris::Range_expression const& value = std::get<iris::Range_expression>(expression.data);
            return validate_range_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::If_expression>(expression.data))
        {
            iris::If_expression const& value = std::get<iris::If_expression>(expression.data);
            return validate_if_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
        {
            iris::Instantiate_expression const& value = std::get<iris::Instantiate_expression>(expression.data);
            return validate_instantiate_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Lambda_expression>(expression.data))
        {
            iris::Lambda_expression const& value = std::get<iris::Lambda_expression>(expression.data);
            return validate_lambda_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Reflection_expression>(expression.data))
        {
            iris::Reflection_expression const& value = std::get<iris::Reflection_expression>(expression.data);
            return validate_reflection_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Return_expression>(expression.data))
        {
            iris::Return_expression const& value = std::get<iris::Return_expression>(expression.data);
            return validate_return_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Switch_expression>(expression.data))
        {
            iris::Switch_expression const& value = std::get<iris::Switch_expression>(expression.data);
            return validate_switch_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Ternary_condition_expression>(expression.data))
        {
            iris::Ternary_condition_expression const& value = std::get<iris::Ternary_condition_expression>(expression.data);
            return validate_ternary_condition_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Unary_expression>(expression.data))
        {
            iris::Unary_expression const& value = std::get<iris::Unary_expression>(expression.data);
            return validate_unary_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Variable_declaration_expression>(expression.data))
        {
            iris::Variable_declaration_expression const& value = std::get<iris::Variable_declaration_expression>(expression.data);
            return validate_variable_declaration_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
        {
            iris::Variable_declaration_with_type_expression const& value = std::get<iris::Variable_declaration_with_type_expression>(expression.data);
            return validate_variable_declaration_with_type_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Variable_expression>(expression.data))
        {
            iris::Variable_expression const& value = std::get<iris::Variable_expression>(expression.data);
            return validate_variable_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::While_loop_expression>(expression.data))
        {
            iris::While_loop_expression const& value = std::get<iris::While_loop_expression>(expression.data);
            return validate_while_loop_expression(parameters, value, expression.source_range);
        }
        else if (std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
        {
            iris::Dereference_and_access_expression const& value = std::get<iris::Dereference_and_access_expression>(expression.data);
            return validate_dereference_and_access_expression(parameters, value, expression.source_range);
        }

        return {};
    }

    // Checks `shape.circle`, `shape.tag` and, if it is the name of the type that is accessed, `Shape.circle`.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_tagged_union_member_access(
        Validate_expression_parameters const& parameters,
        Declaration const& declaration,
        iris::Type_reference const& type,
        std::string_view const member_name,
        bool const is_type_name,
        std::optional<iris::Source_range> const& source_range
    )
    {
        iris::Tagged_union_declaration const& tagged_union = *std::get<iris::Tagged_union_declaration const*>(declaration.data);

        std::optional<std::size_t> const member_index = find_member_index(tagged_union, member_name);
        if (member_index.has_value() ? (is_type_name || tagged_union.member_types[member_index.value()].has_value()) : (!is_type_name && member_name == "tag"))
            return {};

        std::pmr::string const type_name = iris::format_type_reference(parameters.core_module.dependencies, type, parameters.temporaries_allocator, parameters.temporaries_allocator);

        if (member_index.has_value())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format("'{0}.{1}' carries no data. Compare '.tag' with '{0}.{1}' instead.", type_name, member_name)
                )
            };
        }

        if (!is_type_name)
        {
            std::optional<Declaration> const function_declaration = find_underlying_declaration(parameters.declaration_database, declaration.module_name, member_name);
            if (function_declaration.has_value() && (std::holds_alternative<iris::Function_declaration const*>(function_declaration->data) || std::holds_alternative<iris::Function_constructor const*>(function_declaration->data)))
                return {};
        }

        return
        {
            create_error_diagnostic(
                parameters.core_module.source_file_path,
                source_range,
                std::format("Member '{}' does not exist in the type '{}'.", member_name, type_name)
            )
        };
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_access_expression(
        Validate_expression_parameters const& parameters,
        iris::Access_expression const& access_expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        // `p(inputs).<sink>`: the sink call that contains this access validates it, and a pipeline
        // call used any other way is reported by validate_call_expression.
        if (get_pipeline_from_call_expression(parameters.scope, parameters.statement, parameters.statement.expressions[access_expression.expression.expression_index]) != nullptr)
            return {};

        // `p(inputs).separate(...).<sink>`: the same, after a separate.
        {
            std::optional<Pipeline_sink_call> const object_call = get_pipeline_sink_call(parameters.scope, parameters.statement, parameters.statement.expressions[access_expression.expression.expression_index]);
            if (object_call.has_value() && object_call->sink_name == "separate")
                return {};
        }

        // `p.<sink>`: the same, for a sink written on the pipeline name.
        {
            iris::Expression const& object = parameters.statement.expressions[access_expression.expression.expression_index];
            if (std::holds_alternative<iris::Variable_expression>(object.data) && find_variable_from_scope(parameters.scope, std::get<iris::Variable_expression>(object.data).name) == nullptr && find_pipeline_from_scope(parameters.scope, std::get<iris::Variable_expression>(object.data).name) != nullptr)
                return {};
        }

        std::optional<iris::Type_reference> const& left_hand_side_type = get_expression_type_from_type_info(parameters.expression_types, access_expression.expression);

        if (left_hand_side_type.has_value())
        {
            std::pmr::vector<iris::Declaration_instance_storage> temporary_storage{parameters.temporaries_allocator};

            std::optional<Declaration> declaration_optional = iris::find_underlying_declaration(
                parameters.declaration_database,
                left_hand_side_type.value()
            );

            std::optional<iris::Type_reference> const underlying_left_hand_side_type = get_underlying_type(
                parameters.declaration_database,
                left_hand_side_type.value()
            );

            // Alias-backed type instances (e.g. using V = Vector3::<Float32>) can resolve to
            // the type constructor declaration when no concrete instance declaration exists.
            // Prefer a materialized declaration for member validation in this case.
            if (underlying_left_hand_side_type.has_value() && std::holds_alternative<iris::Type_instance>(underlying_left_hand_side_type->data))
            {
                std::optional<Declaration> const declaration_to_instantiate = find_declaration_to_instantiate(
                    parameters.declaration_database,
                    left_hand_side_type.value(),
                    temporary_storage
                );
                if (declaration_to_instantiate.has_value())
                {
                    declaration_optional = declaration_to_instantiate;
                }
            }

            // `Result.value`, where Result is a type constructor.
            if (declaration_optional.has_value() && std::holds_alternative<iris::Type_constructor const*>(declaration_optional->data))
            {
                iris::Tagged_union_declaration const* const tagged_union = find_tagged_union_of_type_constructor(*std::get<iris::Type_constructor const*>(declaration_optional->data));
                if (tagged_union != nullptr)
                    declaration_optional->data = tagged_union;
            }

            if (declaration_optional.has_value() && std::holds_alternative<iris::Tagged_union_declaration const*>(declaration_optional->data))
            {
                bool const is_type_name = is_tagged_union_type_name(parameters.declaration_database, parameters.core_module.name, parameters.scope, parameters.statement, access_expression.expression);
                return validate_tagged_union_member_access(parameters, declaration_optional.value(), left_hand_side_type.value(), access_expression.member_name, is_type_name, source_range);
            }
            else if (declaration_optional.has_value())
            {
                Declaration const& declaration = declaration_optional.value();

                std::pmr::vector<Declaration_member_info> const member_infos = get_declaration_member_infos(
                    declaration,
                    parameters.temporaries_allocator
                );

                auto const member_location = std::find_if(
                    member_infos.begin(),
                    member_infos.end(),
                    [&](Declaration_member_info const& member_info) -> bool { return member_info.member_name == access_expression.member_name; }
                );
                if (member_location == member_infos.end())
                {
                    std::optional<Declaration> const function_declaration = find_underlying_declaration(
                        parameters.declaration_database,
                        declaration.module_name,
                        access_expression.member_name
                    );
                    if (!function_declaration.has_value() || (!std::holds_alternative<iris::Function_declaration const*>(function_declaration->data) && !std::holds_alternative<iris::Function_constructor const*>(function_declaration->data)))
                    {
                        std::pmr::string const type_full_name = iris::format_type_reference(parameters.core_module.dependencies, left_hand_side_type.value(), parameters.temporaries_allocator, parameters.temporaries_allocator);

                        return
                        {
                            create_error_diagnostic(
                                parameters.core_module.source_file_path,
                                source_range,
                                std::format(
                                    "Member '{}' does not exist in the type '{}'.",
                                    access_expression.member_name,
                                    type_full_name
                                )
                            )
                        };
                    }
                }
            }

            iris::Type_reference const array_type = resolve_array_alias(parameters.declaration_database, left_hand_side_type.value());

            if (std::holds_alternative<iris::Array_slice_type>(array_type.data) || iris::is_string_view_type_reference(array_type))
            {
                if (access_expression.member_name != "data" && access_expression.member_name != "length" && access_expression.member_name != "view")
                {
                    std::pmr::string const type_full_name = iris::format_type_reference(parameters.core_module.dependencies, left_hand_side_type.value(), parameters.temporaries_allocator, parameters.temporaries_allocator);

                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format(
                                "Member '{}' does not exist in the type '{}'.",
                                access_expression.member_name,
                                type_full_name
                            )
                        )
                    };
                }
            }
            else if (std::holds_alternative<iris::Fixed_capacity_array_type>(array_type.data))
            {
                bool const is_known_member =
                    access_expression.member_name == "length" ||
                    access_expression.member_name == "capacity" ||
                    access_expression.member_name == "view" ||
                    iris::get_fixed_capacity_array_method_builtin_name(access_expression.member_name).has_value();

                if (!is_known_member)
                {
                    std::pmr::string const type_full_name = iris::format_type_reference(parameters.core_module.dependencies, left_hand_side_type.value(), parameters.temporaries_allocator, parameters.temporaries_allocator);

                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format(
                                "Member '{}' does not exist in the type '{}'.",
                                access_expression.member_name,
                                type_full_name
                            )
                        )
                    };
                }
            }
            else if (std::holds_alternative<iris::Constant_array_type>(array_type.data))
            {
                if (access_expression.member_name != "view")
                {
                    std::pmr::string const type_full_name = iris::format_type_reference(parameters.core_module.dependencies, left_hand_side_type.value(), parameters.temporaries_allocator, parameters.temporaries_allocator);

                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format(
                                "Member '{}' does not exist in the type '{}'.",
                                access_expression.member_name,
                                type_full_name
                            )
                        )
                    };
                }
            }
            else if (std::holds_alternative<iris::Optional_type>(array_type.data))
            {
                if (access_expression.member_name != "value" && access_expression.member_name != "has_value")
                {
                    std::pmr::string const type_full_name = iris::format_type_reference(parameters.core_module.dependencies, left_hand_side_type.value(), parameters.temporaries_allocator, parameters.temporaries_allocator);

                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format(
                                "Member '{}' does not exist in the type '{}'.",
                                access_expression.member_name,
                                type_full_name
                            )
                        )
                    };
                }
            }
            else if (std::holds_alternative<iris::Soa_array_type>(array_type.data))
            {
                if (access_expression.member_name != "data" && access_expression.member_name != "length" && access_expression.member_name != "view")
                {
                    std::pmr::string const type_full_name = iris::format_type_reference(parameters.core_module.dependencies, left_hand_side_type.value(), parameters.temporaries_allocator, parameters.temporaries_allocator);

                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format(
                                "Member '{}' does not exist in the type '{}'.",
                                access_expression.member_name,
                                type_full_name
                            )
                        )
                    };
                }
            }
            else if (std::holds_alternative<iris::Soa_array_view_type>(array_type.data))
            {
                if (access_expression.member_name != "data" && access_expression.member_name != "length" && access_expression.member_name != "start_index" && access_expression.member_name != "end_index" && access_expression.member_name != "view")
                {
                    std::pmr::string const type_full_name = iris::format_type_reference(parameters.core_module.dependencies, left_hand_side_type.value(), parameters.temporaries_allocator, parameters.temporaries_allocator);

                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format(
                                "Member '{}' does not exist in the type '{}'.",
                                access_expression.member_name,
                                type_full_name
                            )
                        )
                    };
                }
            }
        }
        else
        {
            iris::Expression const& left_hand_side_expression = parameters.statement.expressions[access_expression.expression.expression_index];

            if (std::holds_alternative<iris::Variable_expression>(left_hand_side_expression.data))
            {
                iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(left_hand_side_expression.data);

                // Try enum:
                {
                    std::optional<Declaration> const declaration_optional = find_underlying_declaration(
                        parameters.declaration_database,
                        parameters.core_module.name,
                        variable_expression.name
                    );
                    if (declaration_optional.has_value())
                    {
                        if (std::holds_alternative<iris::Tagged_union_declaration const*>(declaration_optional->data))
                        {
                            iris::Type_reference const type = create_custom_type_reference(parameters.core_module.name, variable_expression.name);
                            return validate_tagged_union_member_access(parameters, declaration_optional.value(), type, access_expression.member_name, true, source_range);
                        }

                        if (std::holds_alternative<iris::Enum_declaration const*>(declaration_optional->data))
                        {
                            iris::Enum_declaration const& enum_declaration = *std::get<iris::Enum_declaration const*>(declaration_optional->data);

                            auto const location = std::find_if(
                                enum_declaration.values.begin(),
                                enum_declaration.values.end(),
                                [&](iris::Enum_value const& enum_value) -> bool { return enum_value.name == access_expression.member_name; }
                            );
                            if (location == enum_declaration.values.end())
                            {
                                return
                                {
                                    create_error_diagnostic(
                                        parameters.core_module.source_file_path,
                                        source_range,
                                        std::format(
                                            "Member '{}' does not exist in the type '{}'.",
                                            access_expression.member_name,
                                            enum_declaration.name
                                        )
                                    )
                                };
                            }
                        }
                    }
                }

                // Check declaration inside imported module:
                {
                    Import_module_with_alias const* const import_alias = find_import_module_with_alias(
                        parameters.core_module.dependencies,
                        variable_expression.name
                    );
                    if (import_alias != nullptr)
                    {
                        std::optional<Declaration> const declaration_optional = find_underlying_declaration(
                            parameters.declaration_database,
                            import_alias->module_name,
                            access_expression.member_name
                        );

                        if (!declaration_optional.has_value())
                        {
                            return
                            {
                                create_error_diagnostic(
                                    parameters.core_module.source_file_path,
                                    source_range,
                                    std::format(
                                        "Declaration '{}' does not exist in the module '{}' (alias '{}').",
                                        access_expression.member_name,
                                        import_alias->module_name,
                                        variable_expression.name
                                    )
                                )
                            };
                        }

                        if (!declaration_optional->is_export)
                        {
                            return
                            {
                                create_error_diagnostic(
                                    parameters.core_module.source_file_path,
                                    source_range,
                                    std::format(
                                        "'{}.{}' (alias '{}') is not marked with export.",
                                        import_alias->module_name,
                                        access_expression.member_name,
                                        variable_expression.name
                                    )
                                )
                            };
                        }
                    }
                }
            }
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_assert_expression(
        Validate_expression_parameters const& parameters,
        iris::Assert_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<iris::Type_reference> const condition_type_optional = get_expression_type(
            parameters.core_module.name,
            parameters.function_declaration,
            parameters.scope,
            expression.statement,
            std::nullopt,
            parameters.declaration_database
        );

        if (!condition_type_optional.has_value() || (!is_bool(condition_type_optional.value()) && !is_c_bool(condition_type_optional.value())))
        {
            std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, condition_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return 
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    get_statement_source_range(expression.statement),
                    std::format(
                        "Expression type '{}' does not match expected type 'Bool'.",
                        provided_type_name
                    )
                )
            };
        }

        return {};
    }

    std::optional<iris::Type_reference> get_underlying_simd_type(
        Declaration_database const& declaration_database,
        std::optional<iris::Type_reference> const& type
    )
    {
        if (!type.has_value())
            return std::nullopt;

        std::optional<iris::Type_reference> underlying_type = get_underlying_type(declaration_database, type.value());
        if (!underlying_type.has_value())
            return std::nullopt;

        if (!is_simd_type_reference(underlying_type.value()) && !is_simd_mask_type_reference(underlying_type.value()))
            return std::nullopt;

        return underlying_type;
    }

    // Lane-wise operations: both operands are the same Simd or Simd_mask type, or one is a Simd
    // and the other a scalar of its lane type, which is broadcast to every lane.
    std::pmr::vector<iris::compiler::Diagnostic> validate_simd_binary_operation(
        Validate_expression_parameters const& parameters,
        iris::Binary_operation const operation,
        iris::Type_reference const& left_hand_side_type,
        iris::Type_reference const& right_hand_side_type,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::string_view const symbol = iris::binary_operation_symbol_to_string(operation);

        auto const create_error = [&](std::string message) -> std::pmr::vector<iris::compiler::Diagnostic>
        {
            return { create_error_diagnostic(parameters.core_module.source_file_path, source_range, std::move(message)) };
        };

        auto const format_type = [&](iris::Type_reference const& type) -> std::pmr::string
        {
            return iris::format_type_reference(parameters.core_module.dependencies, type, parameters.temporaries_allocator, parameters.temporaries_allocator);
        };

        std::optional<iris::Type_reference> const left_simd_type = get_underlying_simd_type(parameters.declaration_database, left_hand_side_type);
        std::optional<iris::Type_reference> const right_simd_type = get_underlying_simd_type(parameters.declaration_database, right_hand_side_type);
        iris::Type_reference const& simd_type = left_simd_type.has_value() ? left_simd_type.value() : right_simd_type.value();
        bool const is_mask = is_simd_mask_type_reference(simd_type);

        if (is_logical_binary_operation(operation))
            return create_error(std::format("Binary operation '{}' cannot be applied to Simd or Simd_mask values. Use '&' or '|' to combine masks lane by lane.", symbol));

        if (operation == iris::Binary_operation::Has)
            return create_error(std::format("Binary operation '{}' cannot be applied to Simd or Simd_mask values.", symbol));

        if (left_simd_type.has_value() && right_simd_type.has_value())
        {
            if (left_simd_type.value() != right_simd_type.value())
            {
                return
                {
                    create_error_diagnostic_with_code(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Binary expression requires both operands to be of the same type. Left side type '{}' does not match right hand side type '{}'.",
                            format_type(left_hand_side_type),
                            format_type(right_hand_side_type)
                        ),
                        Diagnostic_code::Type_mismatch,
                        create_diagnostic_mismatch_type_data(left_hand_side_type, right_hand_side_type)
                    )
                };
            }
        }
        else
        {
            if (is_mask)
                return create_error(std::format("Binary operation '{}' cannot combine a Simd_mask with a scalar.", symbol));

            iris::Type_reference const& scalar_type = left_simd_type.has_value() ? right_hand_side_type : left_hand_side_type;
            std::optional<iris::Type_reference> const element_type = get_simd_element_type(simd_type);
            std::optional<iris::Type_reference> const underlying_scalar_type = get_underlying_type(parameters.declaration_database, scalar_type);
            std::optional<iris::Type_reference> const underlying_element_type = element_type.has_value() ? get_underlying_type(parameters.declaration_database, element_type.value()) : std::nullopt;

            if (!underlying_scalar_type.has_value() || !underlying_element_type.has_value() || underlying_scalar_type.value() != underlying_element_type.value())
            {
                return create_error(
                    std::format(
                        "Binary operation '{}' between '{}' and '{}' requires the scalar to have the lane type '{}'.",
                        symbol,
                        format_type(left_hand_side_type),
                        format_type(right_hand_side_type),
                        element_type.has_value() ? format_type(element_type.value()) : std::pmr::string{}
                    )
                );
            }
        }

        if (is_mask)
        {
            if (!is_bitwise_binary_operation(operation) && !is_equality_binary_operation(operation))
                return create_error(std::format("Binary operation '{}' cannot be applied to Simd_mask values. Masks support '&', '|', '^', '==' and '!='.", symbol));

            return {};
        }

        std::optional<iris::Type_reference> const element_type = get_simd_element_type(simd_type);
        std::optional<iris::Type_reference> const underlying_element_type = element_type.has_value() ? get_underlying_type(parameters.declaration_database, element_type.value()) : std::nullopt;
        bool const has_integer_lanes = underlying_element_type.has_value() && is_integer(underlying_element_type.value());

        bool const requires_integer_lanes =
            is_bit_shift_binary_operation(operation) ||
            is_bitwise_binary_operation(operation) ||
            operation == iris::Binary_operation::Modulus;

        if (requires_integer_lanes && !has_integer_lanes)
            return create_error(std::format("Binary operation '{}' can only be applied to Simd values with integer lanes.", symbol));

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_binary_operation(
        Validate_expression_parameters const& parameters,
        iris::Expression_index const left_hand_side,
        iris::Expression_index const right_hand_side,
        iris::Binary_operation const operation,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<iris::Type_reference> const& left_hand_side_type_optional = get_expression_type_from_type_info(parameters.expression_types, left_hand_side);
        std::optional<iris::Type_reference> const& right_hand_side_type_optional = get_expression_type_from_type_info(parameters.expression_types, right_hand_side);

        if (!left_hand_side_type_optional.has_value() || !right_hand_side_type_optional.has_value())
            return {};

        if (get_underlying_simd_type(parameters.declaration_database, left_hand_side_type_optional).has_value() ||
            get_underlying_simd_type(parameters.declaration_database, right_hand_side_type_optional).has_value())
            return validate_simd_binary_operation(parameters, operation, left_hand_side_type_optional.value(), right_hand_side_type_optional.value(), source_range);

        std::optional<iris::Type_reference> const type_optional = get_underlying_type(parameters.declaration_database, left_hand_side_type_optional.value());
        if (!type_optional.has_value())
            return {};
        
        iris::Type_reference const& type = type_optional.value();

        if (is_bit_shift_binary_operation(operation))
        {
            if (!is_integer(type) && !is_byte(type))
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Binary operation '{}' can only be applied to integers or bytes.",
                            iris::binary_operation_symbol_to_string(operation)
                        )
                    )
                };
            }
        }
        else if (is_bitwise_binary_operation(operation))
        {
            if (!is_integer(type) && !is_byte(type) && !is_enum_type(parameters.declaration_database, type))
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Binary operation '{}' can only be applied to integers, bytes or enums.",
                            iris::binary_operation_symbol_to_string(operation)
                        )
                    )
                };
            }
        }
        else if (is_equality_binary_operation(operation))
        {
            if (iris::is_c_string_type_reference(type))
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Binary operation '{}' on C_string values would compare their addresses. Compare their characters with iris.string.equals after create_string_view_from_c_string(), or call strcmp.",
                            iris::binary_operation_symbol_to_string(operation)
                        )
                    )
                };
            }

            // Comparing an Optional::<*T> with null is the same as reading has_value.
            {
                std::optional<iris::Type_reference> const right_type = get_underlying_type(parameters.declaration_database, right_hand_side_type_optional.value());
                if (right_type.has_value())
                {
                    if (is_optional_represented_as_pointer(type) && is_null_pointer_type(right_type.value()))
                        return {};

                    if (is_null_pointer_type(type) && is_optional_represented_as_pointer(right_type.value()))
                        return {};
                }
            }

            if (is_pointer(type) || is_null_pointer_type(type))
            {
                iris::Type_reference const& right_hand_side_type = right_hand_side_type_optional.value();

                if (!is_pointer(right_hand_side_type) && !is_null_pointer_type(right_hand_side_type))
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format(
                                "Binary operation '{}' can only be applied to numbers, bytes or booleans.",
                                iris::binary_operation_symbol_to_string(operation)
                            )
                        )
                    };
                }
            }
            else if (!is_integer(type) && !is_floating_point(type) && !is_decimal(type) && !is_byte(type) && !is_bool(type) && !is_c_bool(type) && !is_enum_type(parameters.declaration_database, type) && !is_function_pointer(type))
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Binary operation '{}' can only be applied to numbers, bytes, booleans, enums or functions.",
                            iris::binary_operation_symbol_to_string(operation)
                        )
                    )
                };
            }
        }
        else if (is_comparison_binary_operation(operation))
        {
            if (!is_integer(type) && !is_floating_point(type) && !is_decimal(type))
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Binary operation '{}' can only be applied to numeric types.",
                            iris::binary_operation_symbol_to_string(operation)
                        )
                    )
                };
            }
        }
        else if (is_logical_binary_operation(operation))
        {
            if (!is_bool(type) && !is_c_bool(type))
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Binary operation '{}' can only be applied to a boolean value.",
                            iris::binary_operation_symbol_to_string(operation)
                        )
                    )
                };
            }
        }
        else if (is_numeric_binary_operation(operation))
        {
            if (!is_integer(type) && !is_floating_point(type) && !is_decimal(type))
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Binary operation '{}' can only be applied to numeric types.",
                            iris::binary_operation_symbol_to_string(operation)
                        )
                    )
                };
            }
        }
        else if (operation == iris::Binary_operation::Has)
        {
            if (!is_enum_type(parameters.declaration_database, type))
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Binary operation 'has' can only be applied to enum values.",
                            iris::binary_operation_symbol_to_string(operation)
                        )
                    )
                };
            }
        }

        return {};
    }

    // Whether the expression is `shape.tag` or `shape->tag`.
    static bool is_tag_of_tagged_union(
        Validate_expression_parameters const& parameters,
        iris::Expression_index const expression_index
    )
    {
        iris::Expression const& expression = parameters.statement.expressions[expression_index.expression_index];

        auto const is_tagged_union = [&](std::optional<iris::Type_reference> const& type) -> bool
        {
            if (!type.has_value())
                return false;

            std::pmr::vector<iris::Declaration_instance_storage> temporary_storage{parameters.temporaries_allocator};
            std::optional<Declaration> const declaration = find_declaration_to_instantiate(parameters.declaration_database, type.value(), temporary_storage);
            return declaration.has_value() && std::holds_alternative<iris::Tagged_union_declaration const*>(declaration->data);
        };

        if (std::holds_alternative<iris::Access_expression>(expression.data))
        {
            iris::Access_expression const& access_expression = std::get<iris::Access_expression>(expression.data);
            return access_expression.member_name == "tag" && is_tagged_union(get_expression_type_from_type_info(parameters.expression_types, access_expression.expression));
        }

        if (std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
        {
            iris::Dereference_and_access_expression const& access_expression = std::get<iris::Dereference_and_access_expression>(expression.data);
            std::optional<iris::Type_reference> const pointer_type = get_expression_type_from_type_info(parameters.expression_types, access_expression.expression);
            return access_expression.member_name == "tag" && pointer_type.has_value() && is_tagged_union(remove_pointer(pointer_type.value()));
        }

        return false;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_assignment_expression(
        Validate_expression_parameters const& parameters,
        iris::Assignment_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<iris::Type_reference> const& left_hand_side_type_optional = get_expression_type_from_type_info(parameters.expression_types, expression.left_hand_side);
        std::optional<iris::Type_reference> const& right_hand_side_type_optional = get_expression_type_from_type_info(parameters.expression_types, expression.right_hand_side);

        // `vector *= scalar` broadcasts the scalar; the binary operation below checks its type.
        bool const is_simd_compound_assignment =
            expression.additional_operation.has_value() &&
            get_underlying_simd_type(parameters.declaration_database, left_hand_side_type_optional).has_value();
        
        if (!is_simd_compound_assignment && !can_assign_type(parameters.declaration_database, left_hand_side_type_optional, right_hand_side_type_optional))
        {
            iris::Expression const& right_hand_side_expression = parameters.statement.expressions[expression.right_hand_side.expression_index];
            std::pmr::string const left_hand_side_type_name = iris::format_type_reference(parameters.core_module.dependencies, left_hand_side_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);
            std::pmr::string const right_hand_side_type_name = iris::format_type_reference(parameters.core_module.dependencies, right_hand_side_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    right_hand_side_expression.source_range,
                    add_c_string_conversion_hint(
                        std::format(
                            "Expected type is '{}' but got '{}'.",
                            left_hand_side_type_name,
                            right_hand_side_type_name
                        ),
                        parameters.declaration_database,
                        left_hand_side_type_optional,
                        right_hand_side_type_optional,
                        find_c_string_buffer_name(parameters, expression.right_hand_side.expression_index)
                    )
                )
            };
        }

        if (!is_simd_compound_assignment)
        {
            std::optional<iris::compiler::Diagnostic> diagnostic = validate_array_to_slice_mutability(
                parameters,
                left_hand_side_type_optional,
                expression.right_hand_side,
                parameters.statement.expressions[expression.right_hand_side.expression_index].source_range
            );
            if (diagnostic.has_value())
                return { std::move(diagnostic.value()) };
        }

        std::optional<Type_info> left_hand_side_type_info = parameters.expression_types[expression.left_hand_side.expression_index];
        if (left_hand_side_type_info.has_value() && !left_hand_side_type_info->is_mutable)
        {
            if (is_tag_of_tagged_union(parameters, expression.left_hand_side))
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        "The tag of a tagged union can only be read. Assign the whole tagged union, as in 'shape = { circle: 2.0f32 }', to change the active member."
                    )
                };
            }

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    "Cannot modify non-mutable value."
                )
            };
        }

        if (expression.additional_operation.has_value())
        {
            std::pmr::vector<iris::compiler::Diagnostic> diagnostics = validate_binary_operation(
                parameters,
                expression.left_hand_side,
                expression.right_hand_side,
                expression.additional_operation.value(),
                source_range
            );

            if (!diagnostics.empty())
                return diagnostics;
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_binary_expression(
        Validate_expression_parameters const& parameters,
        iris::Binary_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<iris::Type_reference> const& left_hand_side_type_optional = get_expression_type_from_type_info(parameters.expression_types, expression.left_hand_side);
        std::optional<iris::Type_reference> const& right_hand_side_type_optional = get_expression_type_from_type_info(parameters.expression_types, expression.right_hand_side);

        // Simd operands have their own rules, which allow a scalar on one side.
        bool const has_simd_operand =
            get_underlying_simd_type(parameters.declaration_database, left_hand_side_type_optional).has_value() ||
            get_underlying_simd_type(parameters.declaration_database, right_hand_side_type_optional).has_value();

        // Not a memory safety rule: a C_string cannot be null even in an unsafe block, and code
        // generation has no comparison of a C_string with null.
        if (is_equality_binary_operation(expression.operation) && is_c_string_null_comparison(parameters.declaration_database, left_hand_side_type_optional, right_hand_side_type_optional))
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format("A C_string is never null, so this comparison is always {}. Use Optional::<C_string> for a string that may be missing.", expression.operation == iris::Binary_operation::Equal ? "false" : "true")
                )
            };
        }

        if (!has_simd_operand && !are_compatible_types(parameters.declaration_database, left_hand_side_type_optional, right_hand_side_type_optional))
        {
            std::pmr::string const left_hand_side_type_name = iris::format_type_reference(parameters.core_module.dependencies, left_hand_side_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);
            std::pmr::string const right_hand_side_type_name = iris::format_type_reference(parameters.core_module.dependencies, right_hand_side_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic_with_code(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Binary expression requires both operands to be of the same type. Left side type '{}' does not match right hand side type '{}'.",
                        left_hand_side_type_name,
                        right_hand_side_type_name
                    ),
                    Diagnostic_code::Type_mismatch,
                    create_diagnostic_mismatch_type_data(left_hand_side_type_optional, right_hand_side_type_optional)
                )
            };
        }

        return validate_binary_operation(
            parameters,
            expression.left_hand_side,
            expression.right_hand_side,
            expression.operation,
            source_range
        );
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_block_expression(
        Validate_expression_parameters const& parameters,
        iris::Block_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        if (expression.is_unsafe && !parameters.scope.is_unsafe)
        {
            Scope unsafe_scope = parameters.scope;
            unsafe_scope.is_unsafe = true;

            return validate_statements(
                parameters.core_module,
                parameters.function_declaration,
                unsafe_scope,
                expression.statements,
                parameters.declaration_database,
                parameters.temporaries_allocator
            );
        }

        return validate_statements(
            parameters.core_module,
            parameters.function_declaration,
            parameters.scope,
            expression.statements,
            parameters.declaration_database,
            parameters.temporaries_allocator
        );
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_break_expression(
        Validate_expression_parameters const& parameters,
        iris::Break_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::size_t const block_count = parameters.scope.blocks.size();
        if (block_count == 0)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    "Expression 'break' can only be placed inside for loops, while loops and switch cases."
                )
            };
        }

        if (block_count < expression.loop_count)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    create_sub_source_range(source_range, 6, 1),
                    std::format(
                        "Expression 'break' loop count of {} is invalid.",
                        expression.loop_count
                    )
                )
            };
        }


        return {};
    }

    std::optional<std::pair<std::string_view, iris::Instance_call_expression>> find_builtin_instance_call_expression(
        iris::Statement const& statement,
        iris::Call_expression const& expression
    )
    {
        iris::Expression const& left_side_expression = statement.expressions[expression.expression.expression_index];

        if (std::holds_alternative<iris::Instance_call_expression>(left_side_expression.data))
        {
            iris::Instance_call_expression const& instance_call_expression = std::get<iris::Instance_call_expression>(left_side_expression.data);

            iris::Expression const& instance_call_left_expression = statement.expressions[instance_call_expression.left_hand_side.expression_index];

            if (std::holds_alternative<iris::Variable_expression>(instance_call_left_expression.data))
            {
                iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(instance_call_left_expression.data);

                if (variable_expression.name == "create_stack_array_uninitialized")
                {
                    return std::pair<std::string_view, iris::Instance_call_expression>{"create_stack_array_uninitialized", instance_call_expression};
                }
                else if (variable_expression.name == "create_optional")
                {
                    return std::pair<std::string_view, iris::Instance_call_expression>{"create_optional", instance_call_expression};
                }
                else if (variable_expression.name == "reinterpret_as")
                {
                    return std::pair<std::string_view, iris::Instance_call_expression>{"reinterpret_as", instance_call_expression};
                }
                else if (variable_expression.name == "reinterpret_slice")
                {
                    return std::pair<std::string_view, iris::Instance_call_expression>{"reinterpret_slice", instance_call_expression};
                }
                else if (variable_expression.name == "create_soa_array_view_from_pointer")
                {
                    return std::pair<std::string_view, iris::Instance_call_expression>{"create_soa_array_view_from_pointer", instance_call_expression};
                }
            }
        }

        return std::nullopt;
    }

    iris::Function_constructor const* find_function_constructor_using_call_expression(
        std::string_view const current_module_name,
        Declaration_database const& declaration_database,
        Scope const& scope,
        iris::Statement const& statement,
        iris::Call_expression const& expression
    )
    {
        iris::Expression const& left_side_expression = statement.expressions[expression.expression.expression_index];

        if (std::holds_alternative<iris::Access_expression>(left_side_expression.data))
        {
            iris::Access_expression const& access_expression = std::get<iris::Access_expression>(left_side_expression.data);

            iris::Expression const& access_left_side_expression = statement.expressions[access_expression.expression.expression_index];

            if (std::holds_alternative<iris::Variable_expression>(access_left_side_expression.data))
            {
                iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(access_left_side_expression.data);
                // Left side can be a module alias or a variable name

                Variable const* const variable = find_variable_from_scope(
                    scope,
                    variable_expression.name
                );
                if (variable != nullptr)
                {
                    std::optional<std::string_view> const module_name = get_type_module_name(variable->type);
                    if (module_name.has_value())
                    {
                        std::optional<Declaration> const declaration = find_underlying_declaration(
                            declaration_database,
                            module_name.value(),
                            access_expression.member_name
                        );
                        if (declaration.has_value())
                        {
                            if (std::holds_alternative<iris::Function_constructor const*>(declaration->data))
                                return std::get<iris::Function_constructor const*>(declaration->data);
                        }
                    }

                    return nullptr;
                }

                std::optional<Declaration> const declaration = find_declaration_using_import_alias(
                    declaration_database,
                    current_module_name,
                    variable_expression.name,
                    access_expression.member_name
                );
                if (declaration.has_value() && std::holds_alternative<iris::Function_constructor const*>(declaration->data))
                    return std::get<iris::Function_constructor const*>(declaration->data);
            }
        }
        else if (std::holds_alternative<iris::Variable_expression>(left_side_expression.data))
        {
            iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(left_side_expression.data);

            std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, current_module_name, variable_expression.name);
            if (declaration.has_value())
            {
                if (std::holds_alternative<iris::Function_constructor const*>(declaration->data))
                    return std::get<iris::Function_constructor const*>(declaration->data);
            }
        }

        return nullptr;
    }

    // `a.push(v)`, `a.pop()` and `a.clear()`: the receiver `a` and its type info, or nullopt when the
    // callee is not an access on a Fixed_capacity_array.
    // `a.push(v)`, `a.pop()` and `a.clear()`, or the same through a pointer, `p->push(v)`: the
    // Fixed_capacity_array they act on, mutable when `a` is, or when `p` is a *mutable pointer. Nullopt
    // when the callee is not one of these.
    static std::optional<Type_info> get_fixed_capacity_array_method_receiver_type_info(
        Validate_expression_parameters const& parameters,
        iris::Call_expression const& expression
    )
    {
        iris::Expression const& callee_expression = parameters.statement.expressions[expression.expression.expression_index];

        std::size_t receiver_index = 0;
        bool is_through_pointer = false;
        if (std::holds_alternative<iris::Access_expression>(callee_expression.data))
        {
            receiver_index = std::get<iris::Access_expression>(callee_expression.data).expression.expression_index;
        }
        else if (std::holds_alternative<iris::Dereference_and_access_expression>(callee_expression.data))
        {
            receiver_index = std::get<iris::Dereference_and_access_expression>(callee_expression.data).expression.expression_index;
            is_through_pointer = true;
        }
        else
        {
            return std::nullopt;
        }

        if (receiver_index >= parameters.expression_types.size() || !parameters.expression_types[receiver_index].has_value())
            return std::nullopt;

        Type_info const& receiver_type_info = parameters.expression_types[receiver_index].value();

        if (is_through_pointer)
        {
            if (!std::holds_alternative<iris::Pointer_type>(receiver_type_info.type.data))
                return std::nullopt;

            iris::Pointer_type const& pointer_type = std::get<iris::Pointer_type>(receiver_type_info.type.data);
            if (pointer_type.element_type.empty())
                return std::nullopt;

            iris::Type_reference array_type = resolve_array_alias(parameters.declaration_database, pointer_type.element_type[0]);
            if (!std::holds_alternative<iris::Fixed_capacity_array_type>(array_type.data))
                return std::nullopt;

            return Type_info
            {
                .type = std::move(array_type),
                .is_mutable = pointer_type.is_mutable,
            };
        }

        iris::Type_reference array_type = resolve_array_alias(parameters.declaration_database, receiver_type_info.type);
        if (!std::holds_alternative<iris::Fixed_capacity_array_type>(array_type.data))
            return std::nullopt;

        return Type_info
        {
            .type = std::move(array_type),
            .is_mutable = receiver_type_info.is_mutable,
        };
    }

    static std::optional<iris::Type_reference> get_fixed_capacity_array_method_receiver_value_type(
        Validate_expression_parameters const& parameters,
        iris::Call_expression const& expression
    )
    {
        std::optional<Type_info> const receiver_type_info = get_fixed_capacity_array_method_receiver_type_info(parameters, expression);
        if (!receiver_type_info.has_value())
            return std::nullopt;

        return iris::get_fixed_capacity_array_value_type(receiver_type_info->type);
    }

    std::optional<iris::Function_pointer_type> get_function_pointer_type_from_callable(
        Validate_expression_parameters const& parameters,
        iris::Call_expression const& expression,
        std::optional<iris::Type_reference> const& callable_type
    )
    {
        if (!callable_type.has_value())
            return std::nullopt;

        if (is_function_pointer(callable_type.value()))
            return std::get<iris::Function_pointer_type>(callable_type->data);

        if (std::optional<iris::Lambda_type> const lambda_type = resolve_lambda_type(parameters.declaration_database, callable_type); lambda_type.has_value())
        {
            return iris::Function_pointer_type
            {
                .type = iris::Function_type
                {
                    .input_parameter_types = lambda_type->input_parameter_types,
                    .output_parameter_types = lambda_type->output_parameter_types,
                    .is_variadic = false,
                },
                .input_parameter_names = {},
                .output_parameter_names = {},
            };
        }

        if (is_builtin_type_reference(callable_type.value()))
        {
            iris::Builtin_type_reference const& builtin_type_reference = std::get<iris::Builtin_type_reference>(callable_type->data);
            if (builtin_type_reference.value == "check")
            {
                iris::Function_type function_type
                {
                    .input_parameter_types = { iris::create_bool_type_reference() },
                    .output_parameter_types = {},
                    .is_variadic = false,
                };

                return iris::Function_pointer_type
                {
                    .type = std::move(function_type),
                    .input_parameter_names = { "condition" },
                    .output_parameter_names = {}
                };
            }
            else if (builtin_type_reference.value == "create_optional")
            {
                std::pmr::vector<iris::Type_reference> value_type;

                if (expression.arguments.size() > 0)
                {
                    std::optional<Type_info> const first_argument_type_info = get_expression_type_info(parameters.core_module.name, nullptr, parameters.scope, parameters.statement, parameters.statement.expressions[expression.arguments[0].expression_index], std::nullopt, parameters.declaration_database);
                    if (first_argument_type_info.has_value())
                        value_type.push_back(first_argument_type_info->type);
                }

                iris::Function_type function_type
                {
                    .input_parameter_types = value_type,
                    .output_parameter_types = {
                        create_optional_type_reference(value_type)
                    },
                    .is_variadic = false,
                };

                return iris::Function_pointer_type
                {
                    .type = std::move(function_type),
                    .input_parameter_names = { "value" },
                    .output_parameter_names = { "optional" }
                };
            }
            else if (builtin_type_reference.value == "create_array_slice_from_pointer")
            {
                std::pmr::vector<iris::Type_reference> element_type;

                if (expression.arguments.size() > 0)
                {
                    std::optional<Type_info> const first_argument_type_info = get_expression_type_info(parameters.core_module.name, nullptr, parameters.scope, parameters.statement, parameters.statement.expressions[expression.arguments[0].expression_index], std::nullopt, parameters.declaration_database);
                    if (first_argument_type_info.has_value() && std::holds_alternative<iris::Pointer_type>(first_argument_type_info->type.data))
                    {
                        std::optional<Type_reference> value_type = remove_pointer(first_argument_type_info->type);
                        if (value_type.has_value())
                            element_type.push_back(std::move(value_type.value()));
                    }
                }

                iris::Function_type function_type
                {
                    .input_parameter_types = {
                        create_pointer_type_type_reference(element_type, false),
                        create_integer_type_type_reference(64, false)
                    },
                    .output_parameter_types = {
                        create_array_slice_type_reference(element_type, true)
                    },
                    .is_variadic = false,
                };

                return iris::Function_pointer_type
                {
                    .type = std::move(function_type),
                    .input_parameter_names = {"data", "length"},
                    .output_parameter_names = {"array"}
                };
            }
            else if (builtin_type_reference.value == "create_string_view_from_c_string")
            {
                // Takes a C_string. A *C_char is still accepted, and validate_spatial_safety reports it.
                iris::Type_reference parameter_type = create_c_string_type_reference();

                if (expression.arguments.size() > 0)
                {
                    std::optional<Type_info> const first_argument_type_info = get_expression_type_info(parameters.core_module.name, nullptr, parameters.scope, parameters.statement, parameters.statement.expressions[expression.arguments[0].expression_index], std::nullopt, parameters.declaration_database);
                    std::optional<iris::Type_reference> const underlying_argument_type = first_argument_type_info.has_value() ? get_underlying_type(parameters.declaration_database, first_argument_type_info->type) : std::nullopt;
                    if (underlying_argument_type.has_value() && is_pointer(underlying_argument_type.value()))
                        parameter_type = create_c_char_pointer_type_reference(false);
                }

                return iris::Function_pointer_type
                {
                    .type = iris::Function_type
                    {
                        .input_parameter_types = { std::move(parameter_type) },
                        .output_parameter_types = { create_string_view_type_reference() },
                        .is_variadic = false,
                    },
                    .input_parameter_names = {"value"},
                    .output_parameter_names = {"string_view"}
                };
            }
            else if (builtin_type_reference.value == "create_c_string_from_array")
            {
                // Accepts a Constant_array::<C_char, N> of any N, or a slice of C_char.
                iris::Type_reference characters_type = create_array_slice_type_reference({ create_fundamental_type_type_reference(iris::Fundamental_type::C_char) }, false);

                if (expression.arguments.size() > 0)
                {
                    std::optional<Type_info> const first_argument_type_info = get_expression_type_info(parameters.core_module.name, nullptr, parameters.scope, parameters.statement, parameters.statement.expressions[expression.arguments[0].expression_index], std::nullopt, parameters.declaration_database);
                    std::optional<iris::Type_reference> const underlying_argument_type = first_argument_type_info.has_value() ? get_underlying_type(parameters.declaration_database, first_argument_type_info->type) : std::nullopt;
                    if (underlying_argument_type.has_value() && std::holds_alternative<iris::Constant_array_type>(underlying_argument_type->data))
                    {
                        iris::Constant_array_type const& constant_array_type = std::get<iris::Constant_array_type>(underlying_argument_type->data);
                        characters_type = create_constant_array_type_reference({ create_fundamental_type_type_reference(iris::Fundamental_type::C_char) }, constant_array_type.size);
                    }
                }

                return iris::Function_pointer_type
                {
                    .type = iris::Function_type
                    {
                        .input_parameter_types = { std::move(characters_type) },
                        .output_parameter_types = { create_c_string_type_reference() },
                        .is_variadic = false,
                    },
                    .input_parameter_names = {"characters"},
                    .output_parameter_names = {"c_string"}
                };
            }
            else if (builtin_type_reference.value == "create_c_string_from_pointer")
            {
                return iris::Function_pointer_type
                {
                    .type = iris::Function_type
                    {
                        .input_parameter_types = { create_c_char_pointer_type_reference(false) },
                        .output_parameter_types = { create_optional_type_reference({ create_c_string_type_reference() }) },
                        .is_variadic = false,
                    },
                    .input_parameter_names = {"value"},
                    .output_parameter_names = {"c_string"}
                };
            }
            else if (builtin_type_reference.value == "create_c_string_from_suffix")
            {
                return iris::Function_pointer_type
                {
                    .type = iris::Function_type
                    {
                        .input_parameter_types = { create_c_string_type_reference(), create_integer_type_type_reference(64, false) },
                        .output_parameter_types = { create_c_string_type_reference() },
                        .is_variadic = false,
                    },
                    .input_parameter_names = {"text", "offset"},
                    .output_parameter_names = {"c_string"}
                };
            }
            else if (builtin_type_reference.value == "create_string_view_from_pointer")
            {
                return iris::Function_pointer_type
                {
                    .type = iris::Function_type
                    {
                        .input_parameter_types = { create_c_char_pointer_type_reference(false), create_integer_type_type_reference(64, false) },
                        .output_parameter_types = { create_string_view_type_reference() },
                        .is_variadic = false,
                    },
                    .input_parameter_names = {"data", "length"},
                    .output_parameter_names = {"string_view"}
                };
            }
            else if (builtin_type_reference.value == "create_string_view_from_array")
            {
                // Accepts a Constant_array::<C_char, N> of any N, so the parameter takes the argument's type.
                iris::Type_reference array_type = create_constant_array_type_reference({ create_fundamental_type_type_reference(iris::Fundamental_type::C_char) }, 0);

                if (expression.arguments.size() > 0)
                {
                    std::optional<Type_info> const first_argument_type_info = get_expression_type_info(parameters.core_module.name, nullptr, parameters.scope, parameters.statement, parameters.statement.expressions[expression.arguments[0].expression_index], std::nullopt, parameters.declaration_database);
                    if (first_argument_type_info.has_value() && std::holds_alternative<iris::Constant_array_type>(first_argument_type_info->type.data))
                    {
                        iris::Constant_array_type const& constant_array_type = std::get<iris::Constant_array_type>(first_argument_type_info->type.data);
                        array_type = create_constant_array_type_reference({ create_fundamental_type_type_reference(iris::Fundamental_type::C_char) }, constant_array_type.size);
                    }
                }

                return iris::Function_pointer_type
                {
                    .type = iris::Function_type
                    {
                        .input_parameter_types = { std::move(array_type) },
                        .output_parameter_types = { create_string_view_type_reference() },
                        .is_variadic = false,
                    },
                    .input_parameter_names = {"array"},
                    .output_parameter_names = {"string_view"}
                };
            }
            else if (builtin_type_reference.value == "offset_pointer")
            {
                iris::Type_reference pointer_type;

                if (expression.arguments.size() > 0)
                {
                    std::optional<Type_info> first_argument_type_info = get_expression_type_info(parameters.core_module.name, nullptr, parameters.scope, parameters.statement, parameters.statement.expressions[expression.arguments[0].expression_index], std::nullopt, parameters.declaration_database);
                    if (first_argument_type_info.has_value() && std::holds_alternative<iris::Pointer_type>(first_argument_type_info->type.data))
                        pointer_type = std::move(first_argument_type_info->type);
                }

                iris::Function_type function_type
                {
                    .input_parameter_types = {
                        pointer_type,
                        create_integer_type_type_reference(64, true)
                    },
                    .output_parameter_types = {
                        pointer_type
                    },
                    .is_variadic = false,
                };

                return iris::Function_pointer_type
                {
                    .type = std::move(function_type),
                    .input_parameter_names = {"pointer", "offset"},
                    .output_parameter_names = {"result"}
                };
            }
            else if (
                builtin_type_reference.value == "fixed_capacity_array_push" ||
                builtin_type_reference.value == "fixed_capacity_array_pop" ||
                builtin_type_reference.value == "fixed_capacity_array_clear"
            )
            {
                std::optional<iris::Type_reference> const value_type = get_fixed_capacity_array_method_receiver_value_type(parameters, expression);

                iris::Function_type function_type
                {
                    .input_parameter_types = {},
                    .output_parameter_types = {},
                    .is_variadic = false,
                };
                std::pmr::vector<std::pmr::string> input_parameter_names;
                std::pmr::vector<std::pmr::string> output_parameter_names;

                if (builtin_type_reference.value == "fixed_capacity_array_push" && value_type.has_value())
                {
                    function_type.input_parameter_types.push_back(value_type.value());
                    input_parameter_names.push_back("value");
                }
                else if (builtin_type_reference.value == "fixed_capacity_array_pop" && value_type.has_value())
                {
                    function_type.output_parameter_types.push_back(value_type.value());
                    output_parameter_names.push_back("value");
                }

                return iris::Function_pointer_type
                {
                    .type = std::move(function_type),
                    .input_parameter_names = std::move(input_parameter_names),
                    .output_parameter_names = std::move(output_parameter_names)
                };
            }
            else if (builtin_type_reference.value == "soa_array_view")
            {
                iris::Function_type function_type
                {
                    .input_parameter_types = {},
                    .output_parameter_types = {},
                    .is_variadic = true,
                };

                return iris::Function_pointer_type
                {
                    .type = std::move(function_type),
                    .input_parameter_names = {},
                    .output_parameter_names = {}
                };
            }
        }

        return std::nullopt;
    }

    static std::optional<iris::compiler::Diagnostic> create_missing_import_diagnostic_for_implicit_call(
        Validate_expression_parameters const& parameters,
        iris::Call_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        iris::Expression const& callee_expression = parameters.statement.expressions[expression.expression.expression_index];

        iris::Expression_index receiver_expression_index = {};
        std::string_view member_name = {};
        bool dereference = false;

        if (std::holds_alternative<iris::Access_expression>(callee_expression.data))
        {
            iris::Access_expression const& access_expression = std::get<iris::Access_expression>(callee_expression.data);
            receiver_expression_index = access_expression.expression;
            member_name = access_expression.member_name;
        }
        else if (std::holds_alternative<iris::Dereference_and_access_expression>(callee_expression.data))
        {
            iris::Dereference_and_access_expression const& access_expression = std::get<iris::Dereference_and_access_expression>(callee_expression.data);
            receiver_expression_index = access_expression.expression;
            member_name = access_expression.member_name;
            dereference = true;
        }
        else
        {
            return std::nullopt;
        }

        iris::Expression const& receiver_expression = parameters.statement.expressions[receiver_expression_index.expression_index];
        if (!std::holds_alternative<iris::Variable_expression>(receiver_expression.data))
            return std::nullopt;

        iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(receiver_expression.data);

        Variable const* const variable = find_variable_from_scope(parameters.scope, variable_expression.name);
        if (variable == nullptr)
            return std::nullopt;

        std::optional<Type_reference> const receiver_type =
            dereference ?
            (is_non_void_pointer(variable->type) ? remove_pointer(variable->type) : std::nullopt) :
            std::optional<Type_reference>{variable->type};
        if (!receiver_type.has_value())
            return std::nullopt;

        std::optional<Declaration> const declaration = find_underlying_declaration(
            parameters.declaration_database,
            receiver_type.value()
        );
        if (!declaration.has_value() || !std::holds_alternative<Struct_declaration const*>(declaration->data))
            return std::nullopt;

        Struct_declaration const& struct_declaration = *std::get<Struct_declaration const*>(declaration->data);

        auto const member_location = std::find(
            struct_declaration.member_names.begin(),
            struct_declaration.member_names.end(),
            member_name
        );
        if (member_location != struct_declaration.member_names.end())
            return std::nullopt;

        std::optional<std::pmr::string> const function_module_name = find_implicit_function_module(
            parameters.declaration_database,
            declaration.value(),
            member_name
        );
        if (!function_module_name.has_value())
            return std::nullopt;

        if (is_module_visible_from(parameters.declaration_database, parameters.core_module.name, function_module_name.value()))
            return std::nullopt;

        return create_error_diagnostic(
            parameters.core_module.source_file_path,
            source_range,
            std::format(
                "'{}' is declared in module '{}', which is not imported by '{}'. Add 'import {} as ...;'.",
                member_name,
                std::string_view{function_module_name.value()},
                std::string_view{parameters.core_module.name},
                std::string_view{function_module_name.value()}
            )
        );
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_pipeline_sink_call(
        Validate_expression_parameters const& parameters,
        Pipeline_sink_call const& sink_call,
        iris::Call_expression const& call_expression,
        std::optional<iris::Source_range> const& source_range
    );

    std::pmr::vector<iris::compiler::Diagnostic> validate_simd_builtin_call_expression(
        Validate_expression_parameters const& parameters,
        iris::Call_expression const& expression,
        Simd_builtin_call const& simd_builtin_call,
        std::optional<iris::Source_range> const& source_range
    )
    {
        auto const create_error = [&](std::string_view const message) -> std::pmr::vector<iris::compiler::Diagnostic>
        {
            return { create_error_diagnostic(parameters.core_module.source_file_path, source_range, std::string{ message }) };
        };

        if (simd_builtin_call.has_invalid_type_arguments)
            return create_error(std::format("'{}' takes the type arguments <T> or <T, N>, where T is the lane type and N the number of lanes.", simd_builtin_call.name));

        std::expected<Simd_builtin_signature, std::pmr::string> const signature = get_simd_builtin_call_signature(
            parameters.core_module.name,
            parameters.scope,
            parameters.statement,
            expression,
            simd_builtin_call,
            parameters.declaration_database
        );
        if (!signature.has_value())
            return create_error(signature.error());

        if (expression.arguments.size() != signature->input_parameter_types.size())
        {
            return create_error(
                std::format(
                    "Function '{}' expects {} arguments, but {} were provided.",
                    simd_builtin_call.name,
                    signature->input_parameter_types.size(),
                    expression.arguments.size()
                )
            );
        }

        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{ parameters.temporaries_allocator };

        for (std::size_t argument_index = 0; argument_index < expression.arguments.size(); ++argument_index)
        {
            iris::Expression_index const argument = expression.arguments[argument_index];
            std::optional<iris::Type_reference> const& argument_type = get_expression_type_from_type_info(parameters.expression_types, argument);
            iris::Type_reference const& parameter_type = signature->input_parameter_types[argument_index];

            if (!argument_type.has_value() || can_assign_type(parameters.declaration_database, parameter_type, argument_type))
                continue;

            iris::Expression const& argument_expression = parameters.statement.expressions[argument.expression_index];
            diagnostics.push_back(
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    argument_expression.source_range.has_value() ? argument_expression.source_range : source_range,
                    std::format(
                        "Argument '{}' of '{}' expects type '{}' but got '{}'.",
                        signature->input_parameter_names[argument_index],
                        simd_builtin_call.name,
                        iris::format_type_reference(parameters.core_module.dependencies, parameter_type, parameters.temporaries_allocator, parameters.temporaries_allocator),
                        iris::format_type_reference(parameters.core_module.dependencies, argument_type, parameters.temporaries_allocator, parameters.temporaries_allocator)
                    )
                )
            );
        }

        return diagnostics;
    }

    // reinterpret_slice::<U>(source) and reinterpret_slice::<mutable U>(source). The compiler computes
    // the length, so only the element types and the mutability need checking here.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_reinterpret_slice_call(
        Validate_expression_parameters const& parameters,
        iris::Call_expression const& expression,
        iris::Instance_call_expression const& instance_call_expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        auto const report = [&](std::string message) -> std::pmr::vector<iris::compiler::Diagnostic>
        {
            return { create_error_diagnostic(parameters.core_module.source_file_path, source_range, std::move(message)) };
        };

        auto const format_type = [&](iris::Type_reference const& type) -> std::pmr::string
        {
            return iris::format_type_reference(parameters.core_module.dependencies, type, parameters.temporaries_allocator, parameters.temporaries_allocator);
        };

        if (instance_call_expression.arguments.size() != 1)
            return report(std::format("Function expects {} type arguments, but {} were provided.", 1, instance_call_expression.arguments.size()));

        // The argument count is checked against the function type.
        if (expression.arguments.size() != 1)
            return {};

        iris::Expression_index const source = expression.arguments[0];
        if (source.expression_index >= parameters.expression_types.size() || !parameters.expression_types[source.expression_index].has_value())
            return {};

        Type_info const& source_type_info = parameters.expression_types[source.expression_index].value();
        std::optional<iris::Type_reference> const underlying_source_type = get_underlying_type(parameters.declaration_database, source_type_info.type);
        if (!underlying_source_type.has_value())
            return {};

        std::optional<iris::Type_reference> source_element_type;
        bool is_source_mutable = false;

        if (std::holds_alternative<iris::Array_slice_type>(underlying_source_type->data))
        {
            iris::Array_slice_type const& slice_type = std::get<iris::Array_slice_type>(underlying_source_type->data);
            if (!slice_type.element_type.empty())
                source_element_type = slice_type.element_type[0];
            is_source_mutable = slice_type.is_mutable;
        }
        else if (iris::is_string_view_type_reference(underlying_source_type.value()))
        {
            source_element_type = create_fundamental_type_type_reference(iris::Fundamental_type::C_char);
            is_source_mutable = false;
        }
        else if (std::holds_alternative<iris::Constant_array_type>(underlying_source_type->data))
        {
            iris::Constant_array_type const& array_type = std::get<iris::Constant_array_type>(underlying_source_type->data);
            if (!array_type.value_type.empty())
                source_element_type = array_type.value_type[0];
            is_source_mutable = source_type_info.is_mutable || is_temporary_array_expression(parameters.statement, source);
        }
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(underlying_source_type->data))
        {
            iris::Fixed_capacity_array_type const& array_type = std::get<iris::Fixed_capacity_array_type>(underlying_source_type->data);
            if (!array_type.value_type.empty())
                source_element_type = array_type.value_type[0];
            is_source_mutable = source_type_info.is_mutable || is_temporary_array_expression(parameters.statement, source);
        }
        else
        {
            return report(std::format("'reinterpret_slice' expects an Array_slice, String_view, Constant_array or Fixed_capacity_array, but got '{}'.", format_type(source_type_info.type)));
        }

        if (!source_element_type.has_value())
            return {};

        std::optional<iris::Type_reference> destination_element_type;
        {
            iris::Statement const& argument = instance_call_expression.arguments[0];
            if (!argument.expressions.empty() && std::holds_alternative<iris::Type_expression>(argument.expressions[0].data))
                destination_element_type = std::get<iris::Type_expression>(argument.expressions[0].data).type;
            else if (std::optional<Type_info> const result_type_info = parameters.expression_types[parameters.expression_index]; result_type_info.has_value() && std::holds_alternative<iris::Array_slice_type>(result_type_info->type.data))
            {
                iris::Array_slice_type const& result_slice_type = std::get<iris::Array_slice_type>(result_type_info->type.data);
                if (!result_slice_type.element_type.empty())
                    destination_element_type = result_slice_type.element_type[0];
            }
        }

        if (!destination_element_type.has_value())
            return {};

        if (!is_reinterpretable_plain_data_type(parameters.declaration_database, source_element_type.value(), true, 0))
            return report(std::format("'reinterpret_slice' needs plain-data element types: '{}' contains a pointer, a slice or a view.", format_type(source_element_type.value())));

        if (!is_reinterpretable_plain_data_type(parameters.declaration_database, destination_element_type.value(), true, 0))
            return report(std::format("'reinterpret_slice' needs plain-data element types: '{}' contains a pointer, a slice or a view.", format_type(destination_element_type.value())));

        if (!is_reinterpretable_plain_data_type(parameters.declaration_database, destination_element_type.value(), false, 0))
            return report(std::format("'reinterpret_slice' cannot produce '{}' elements: not every bit pattern is a valid value of that type.", format_type(destination_element_type.value())));

        bool const is_destination_mutable = !instance_call_expression.arguments_mutability.empty() && instance_call_expression.arguments_mutability.front();
        if (is_destination_mutable && !is_source_mutable)
            return report("Cannot reinterpret a non-mutable source as a mutable slice. Use 'reinterpret_slice::<U>'.");

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_call_expression(
        Validate_expression_parameters const& parameters,
        iris::Call_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        if (std::optional<Simd_builtin_call> const simd_builtin_call = find_simd_builtin_call(parameters.statement, expression))
            return validate_simd_builtin_call_expression(parameters, expression, simd_builtin_call.value(), source_range);

        if (std::optional<Pipeline_sink_call> const sink_call = get_pipeline_sink_call(parameters.scope, parameters.statement, parameters.statement.expressions[parameters.expression_index]))
            return validate_pipeline_sink_call(parameters, sink_call.value(), expression, source_range);

        iris::Pipeline_expression const* const pipeline = get_pipeline_from_call_expression(
            parameters.scope,
            parameters.statement,
            parameters.statement.expressions[parameters.expression_index]
        );
        if (pipeline != nullptr)
        {
            // A pipeline is never a runtime value: a call to it is only valid where a sink consumes it.
            // The sink validates the inputs.
            bool const is_consumed_by_for_each = std::any_of(
                parameters.statement.expressions.begin(),
                parameters.statement.expressions.end(),
                [&](iris::Expression const& other) -> bool
                {
                    return std::holds_alternative<iris::For_each_expression>(other.data) &&
                        std::get<iris::For_each_expression>(other.data).range_expression.expression_index == parameters.expression_index;
                }
            );
            if (is_consumed_by_for_each)
                return {};

            bool const is_consumed_by_value_sink = std::any_of(
                parameters.statement.expressions.begin(),
                parameters.statement.expressions.end(),
                [&](iris::Expression const& other) -> bool
                {
                    std::optional<Pipeline_sink_call> const sink_call = get_pipeline_sink_call(parameters.scope, parameters.statement, other);
                    return sink_call.has_value() && sink_call->pipeline_call.expression_index == parameters.expression_index;
                }
            );
            if (is_consumed_by_value_sink)
                return {};

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Pipeline '{}' is not a value. Consume it with a sink, for example 'for value in {}(...) {{ ... }}'.",
                        pipeline->name,
                        pipeline->name
                    )
                )
            };
        }

        std::optional<iris::Type_reference> const& expression_type_optional = get_expression_type_from_type_info(parameters.expression_types, expression.expression);
        std::optional<iris::Type_reference> const callable_type_optional = expression_type_optional.has_value() ? get_underlying_type(parameters.declaration_database, expression_type_optional.value()) : std::optional<iris::Type_reference>{};

        if (callable_type_optional.has_value() && is_builtin_type_reference(callable_type_optional.value()))
        {
            iris::Builtin_type_reference const& builtin_type_reference = std::get<iris::Builtin_type_reference>(callable_type_optional->data);
            if (builtin_type_reference.value == "check")
            {
                // The test framework's check function is only declared when compiling in test mode, and a
                // function that is not marked with @test is also compiled outside of it.
                if (parameters.function_declaration == nullptr || !parameters.function_declaration->is_test)
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            "check() can only be called from a function marked with @test."
                        )
                    };
                }
            }
            else if (builtin_type_reference.value == "offset_pointer")
            {
                if (!expression.arguments.empty())
                {
                    std::optional<iris::Type_reference> const& pointer_type = get_expression_type_from_type_info(parameters.expression_types, expression.arguments[0]);
                    std::optional<iris::Type_reference> const underlying_pointer_type = pointer_type.has_value() ? get_underlying_type(parameters.declaration_database, pointer_type.value()) : std::nullopt;
                    if (underlying_pointer_type.has_value() && is_optional_represented_as_pointer(underlying_pointer_type.value()))
                    {
                        return
                        {
                            create_error_diagnostic(
                                parameters.core_module.source_file_path,
                                parameters.statement.expressions[expression.arguments[0].expression_index].source_range,
                                std::format(
                                    "Cannot offset '{}', which may be null. Test '.has_value' and use '.value'.",
                                    iris::format_type_reference(parameters.core_module.dependencies, underlying_pointer_type, parameters.temporaries_allocator, parameters.temporaries_allocator)
                                )
                            )
                        };
                    }
                }
            }
            else if (builtin_type_reference.value == "create_array_slice_from_pointer")
            {
                if (expression.arguments.size() > 1)
                {
                    std::optional<iris::Type_reference> const& first_argument_type_optional = get_expression_type_from_type_info(parameters.expression_types, expression.arguments[0]);

                    if (!first_argument_type_optional.has_value() || is_null_pointer_type(first_argument_type_optional.value()))
                    {
                        iris::Expression const& first_argument_expression = parameters.statement.expressions[expression.arguments[0].expression_index];
                        std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, first_argument_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

                        return
                        {
                            create_error_diagnostic(
                                parameters.core_module.source_file_path,
                                first_argument_expression.source_range,
                                std::format(
                                    "Cannot pass '{}' as first argument to 'create_array_slice_from_pointer'.",
                                    provided_type_name
                                )
                            )
                        };
                    }
                }
            }
            else if (
                builtin_type_reference.value == "fixed_capacity_array_push" ||
                builtin_type_reference.value == "fixed_capacity_array_pop" ||
                builtin_type_reference.value == "fixed_capacity_array_clear"
            )
            {
                std::optional<Type_info> const receiver_type_info = get_fixed_capacity_array_method_receiver_type_info(parameters, expression);
                if (receiver_type_info.has_value() && !receiver_type_info->is_mutable)
                {
                    iris::Expression const& callee_expression = parameters.statement.expressions[expression.expression.expression_index];
                    bool const is_through_pointer = std::holds_alternative<iris::Dereference_and_access_expression>(callee_expression.data);
                    std::string_view const member_name =
                        is_through_pointer ?
                        std::string_view{std::get<iris::Dereference_and_access_expression>(callee_expression.data).member_name} :
                        std::string_view{std::get<iris::Access_expression>(callee_expression.data).member_name};

                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            is_through_pointer ?
                            std::format("Cannot call '{}' through a pointer that is not mutable. Use a '*mutable Fixed_capacity_array'.", member_name) :
                            std::format("Cannot call '{}' on an immutable Fixed_capacity_array.", member_name)
                        )
                    };
                }
            }
            else if (builtin_type_reference.value == "soa_array_view")
            {
                // A Soa_array can be viewed whole, but a view of a view, a slice or an array needs
                // its range.
                iris::Expression const& callee_expression = parameters.statement.expressions[expression.expression.expression_index];
                bool const is_through_pointer = std::holds_alternative<iris::Dereference_and_access_expression>(callee_expression.data);
                std::optional<iris::Expression_index> receiver_index = std::nullopt;
                if (std::holds_alternative<iris::Access_expression>(callee_expression.data))
                    receiver_index = std::get<iris::Access_expression>(callee_expression.data).expression;
                else if (is_through_pointer)
                    receiver_index = std::get<iris::Dereference_and_access_expression>(callee_expression.data).expression;

                std::optional<iris::Type_reference> receiver_type =
                    receiver_index.has_value() ?
                    get_expression_type_from_type_info(parameters.expression_types, receiver_index.value()) :
                    std::nullopt;
                if (is_through_pointer && receiver_type.has_value())
                    receiver_type = is_non_void_pointer(receiver_type.value()) ? remove_pointer(receiver_type.value()) : std::nullopt;

                std::optional<iris::Type_reference> const underlying_receiver_type =
                    receiver_type.has_value() ?
                    get_underlying_type(parameters.declaration_database, receiver_type.value()) :
                    std::nullopt;
                bool const is_sub_view =
                    underlying_receiver_type.has_value() &&
                    (
                        std::holds_alternative<iris::Soa_array_view_type>(underlying_receiver_type->data) ||
                        std::holds_alternative<iris::Array_slice_type>(underlying_receiver_type->data) ||
                        iris::is_string_view_type_reference(underlying_receiver_type.value()) ||
                        std::holds_alternative<iris::Constant_array_type>(underlying_receiver_type->data) ||
                        std::holds_alternative<iris::Fixed_capacity_array_type>(underlying_receiver_type->data)
                    );

                if (is_sub_view && expression.arguments.size() != 2)
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format(
                                "Function expects 2 arguments (start and end), but {} were provided.",
                                expression.arguments.size()
                            )
                        )
                    };
                }

                if (expression.arguments.size() != 0 && expression.arguments.size() != 2)
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format(
                                "Function expects 0 or 2 arguments, but {} were provided.",
                                expression.arguments.size()
                            )
                        )
                    };
                }

                if (expression.arguments.size() == 2)
                {
                    for (std::size_t argument_index = 0; argument_index < expression.arguments.size(); ++argument_index)
                    {
                        iris::Expression const& argument_expression = parameters.statement.expressions[expression.arguments[argument_index].expression_index];
                        std::optional<iris::Type_reference> const argument_type_optional = get_expression_type_from_type_info(
                            parameters.expression_types,
                            expression.arguments[argument_index]
                        );

                        if (!argument_type_optional.has_value() || !iris::is_integer(argument_type_optional.value()))
                        {
                            std::pmr::string const provided_type_name =
                                argument_type_optional.has_value() ?
                                iris::format_type_reference(parameters.core_module.dependencies, argument_type_optional.value(), parameters.temporaries_allocator, parameters.temporaries_allocator) :
                                std::pmr::string{"?", parameters.temporaries_allocator};

                            return
                            {
                                create_error_diagnostic(
                                    parameters.core_module.source_file_path,
                                    argument_expression.source_range,
                                    std::format(
                                        "Expression type '{}' does not match expected type '{}'.",
                                        provided_type_name,
                                        "Uint64"
                                    )
                                )
                            };
                        }
                    }
                }
            }
            else if (builtin_type_reference.value == "create_stack_array_uninitialized")
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Function expects {} type arguments, but {} were provided.",
                            1,
                            0
                        )
                    )
                };
            }
            else if (builtin_type_reference.value == "create_soa_array_view_from_pointer")
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Function expects {} type arguments, but {} were provided.",
                            1,
                            0
                        )
                    )
                };
            }
            else if (builtin_type_reference.value == "calculate_soa_array_size_bytes")
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Function expects {} type arguments, but {} were provided.",
                            1,
                            0
                        )
                    )
                };
            }
        }
        
        {
            std::optional<std::pair<std::string_view, iris::Instance_call_expression>> const builtin_instance_call = find_builtin_instance_call_expression(
                parameters.statement,
                expression
            );

            if (builtin_instance_call.has_value())
            {
                if (builtin_instance_call->first == "create_stack_array_uninitialized")
                {
                    iris::Instance_call_expression const& instance_call_expression = builtin_instance_call->second;

                    if (instance_call_expression.arguments.size() != 1)
                    {
                        return
                        {
                            create_error_diagnostic(
                                parameters.core_module.source_file_path,
                                source_range,
                                std::format(
                                    "Function expects {} type arguments, but {} were provided.",
                                    1,
                                    instance_call_expression.arguments.size()
                                )
                            )
                        };
                    }
                }
                else if (builtin_instance_call->first == "reinterpret_as")
                {
                    iris::Instance_call_expression const& instance_call_expression = builtin_instance_call->second;

                    if (instance_call_expression.arguments.size() != 1)
                    {
                        return
                        {
                            create_error_diagnostic(
                                parameters.core_module.source_file_path,
                                source_range,
                                std::format(
                                    "Function expects {} type arguments, but {} were provided.",
                                    1,
                                    instance_call_expression.arguments.size()
                                )
                            )
                        };
                    }
                }
                else if (builtin_instance_call->first == "reinterpret_slice")
                {
                    std::pmr::vector<iris::compiler::Diagnostic> diagnostics = validate_reinterpret_slice_call(parameters, expression, builtin_instance_call->second, source_range);
                    if (!diagnostics.empty())
                        return diagnostics;
                }
                else if (builtin_instance_call->first == "create_soa_array_view_from_pointer")
                {
                    iris::Instance_call_expression const& instance_call_expression = builtin_instance_call->second;

                    if (instance_call_expression.arguments.size() != 1)
                    {
                        return
                        {
                            create_error_diagnostic(
                                parameters.core_module.source_file_path,
                                source_range,
                                std::format(
                                    "Function expects {} type arguments, but {} were provided.",
                                    1,
                                    instance_call_expression.arguments.size()
                                )
                            )
                        };
                    }

                    if (expression.arguments.size() != 2)
                    {
                        return
                        {
                            create_error_diagnostic(
                                parameters.core_module.source_file_path,
                                source_range,
                                std::format(
                                    "Function expects {} arguments, but {} were provided.",
                                    2,
                                    expression.arguments.size()
                                )
                            )
                        };
                    }
                }
                else if (builtin_instance_call->first == "calculate_soa_array_size_bytes")
                {
                    iris::Instance_call_expression const& instance_call_expression = builtin_instance_call->second;

                    if (instance_call_expression.arguments.size() != 1)
                    {
                        return
                        {
                            create_error_diagnostic(
                                parameters.core_module.source_file_path,
                                source_range,
                                std::format(
                                    "Function expects {} type arguments, but {} were provided.",
                                    1,
                                    instance_call_expression.arguments.size()
                                )
                            )
                        };
                    }

                    if (expression.arguments.size() != 1)
                    {
                        return
                        {
                            create_error_diagnostic(
                                parameters.core_module.source_file_path,
                                source_range,
                                std::format(
                                    "Function expects {} arguments, but {} were provided.",
                                    1,
                                    expression.arguments.size()
                                )
                            )
                        };
                    }
                }
            }
        }

        Function_constructor const* const function_constructor = find_function_constructor_using_call_expression(
            parameters.core_module.name,
            parameters.declaration_database,
            parameters.scope,
            parameters.statement,
            expression
        );

        if (function_constructor != nullptr)
        {
            std::optional<Deduced_instance_call> const deduced_instance_call = deduce_instance_call_arguments(
                parameters.declaration_database,
                parameters.core_module.name,
                parameters.scope,
                parameters.statement,
                expression,
                parameters.temporaries_allocator
            );

            if (!deduced_instance_call.has_value())
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Cannot deduce arguments of implicit call of function constructor '{}'.",
                            function_constructor->name
                        )
                    )
                };
            }

            return {};
        }

        const std::optional<iris::Function_pointer_type> function_pointer_type_optional = get_function_pointer_type_from_callable(
            parameters,
            expression,
            callable_type_optional
        );

        if (!function_pointer_type_optional.has_value())
        {
            std::optional<iris::compiler::Diagnostic> missing_import_diagnostic = create_missing_import_diagnostic_for_implicit_call(
                parameters,
                expression,
                source_range
            );
            if (missing_import_diagnostic.has_value())
                return { std::move(missing_import_diagnostic.value()) };

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    "Expression does not evaluate to a callable expression."
                )
            };
        }

        iris::Function_pointer_type const& function_pointer_type = function_pointer_type_optional.value();

        std::optional<Implicit_argument> const implicit_first_argument = get_implicit_first_call_argument(
            parameters.statement,
            expression,
            parameters.scope,
            parameters.declaration_database
        );

        std::pmr::vector<Expression_index> const call_arguments = get_call_aguments(
            expression,
            implicit_first_argument,
            parameters.temporaries_allocator
        );

        if (function_pointer_type.type.is_variadic)
        {
            if (call_arguments.size() < function_pointer_type.type.input_parameter_types.size())
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Function expects at least {} arguments, but {} were provided.",
                            function_pointer_type.type.input_parameter_types.size(),
                            call_arguments.size()
                        )
                    )
                };  
            }
        }
        else if (call_arguments.size() != function_pointer_type.type.input_parameter_types.size())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Function expects {} arguments, but {} were provided.",
                        function_pointer_type.type.input_parameter_types.size(),
                        call_arguments.size()
                    )
                )
            };
        }

        std::pmr::vector<Diagnostic> diagnostics{parameters.temporaries_allocator};

        for (std::size_t argument_index = 0; argument_index < function_pointer_type.type.input_parameter_types.size(); ++argument_index)
        {
            std::uint64_t const expression_index = call_arguments[argument_index].expression_index;
            bool const take_address_of = argument_index == 0 && implicit_first_argument.has_value() && implicit_first_argument->take_address_of;
            std::optional<iris::Type_reference> const& argument_type_optional = get_expression_type_from_type_info_from_call_arguments(parameters.expression_types, expression_index, take_address_of);
            
            iris::Type_reference const& parameter_type = function_pointer_type.type.input_parameter_types[argument_index];

            if (!can_assign_type(parameters.declaration_database, parameter_type, argument_type_optional))
            {
                std::optional<Source_range> const argument_source_range = parameters.statement.expressions[expression_index].source_range;
                std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, argument_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);
                std::pmr::string const expected_type_name = iris::format_type_reference(parameters.core_module.dependencies, parameter_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                diagnostics.push_back(
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            argument_source_range,
                            add_c_string_conversion_hint(
                                std::format(
                                    "Argument {} type is '{}' but '{}' was provided.",
                                    argument_index,
                                    expected_type_name,
                                    provided_type_name
                                ),
                                parameters.declaration_database,
                                parameter_type,
                                argument_type_optional,
                                find_c_string_buffer_name(parameters, expression_index)
                            )
                        )
                    }
                );
            }
            else if (!take_address_of)
            {
                std::optional<iris::compiler::Diagnostic> null_diagnostic = validate_null_conversion(
                    parameters.core_module,
                    parameters.scope,
                    parameters.declaration_database,
                    parameter_type,
                    argument_type_optional,
                    parameters.statement.expressions[expression_index]
                );
                if (null_diagnostic.has_value())
                    diagnostics.push_back(std::move(null_diagnostic.value()));

                std::optional<iris::compiler::Diagnostic> diagnostic = validate_array_to_slice_mutability(
                    parameters,
                    parameter_type,
                    iris::Expression_index{ .expression_index = expression_index },
                    parameters.statement.expressions[expression_index].source_range
                );
                if (diagnostic.has_value())
                    diagnostics.push_back(std::move(diagnostic.value()));
            }
        }

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_cast_expression(
        Validate_expression_parameters const& parameters,
        iris::Cast_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<iris::Type_reference> const& source_type_optional = get_expression_type_from_type_info(parameters.expression_types, expression.source);
        std::optional<Type_reference> const& underlying_destination_type = get_underlying_type(parameters.declaration_database, expression.destination_type);

        if (!source_type_optional.has_value() || !underlying_destination_type.has_value())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Cannot apply numeric cast from '{}' to '{}'.",
                        iris::format_type_reference(parameters.core_module.dependencies, source_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator),
                        iris::format_type_reference(parameters.core_module.dependencies, underlying_destination_type, parameters.temporaries_allocator, parameters.temporaries_allocator)
                    )
                )
            };
        }
        
        std::optional<Type_reference> const& underlying_source_type = get_underlying_type(parameters.declaration_database, source_type_optional.value());

        bool const is_source_numeric = 
            underlying_source_type.has_value() && 
            (is_number_or_c_number(underlying_source_type.value()) || is_enum_type(parameters.declaration_database, underlying_source_type.value()) || is_bool(underlying_destination_type.value()) || is_c_bool(underlying_destination_type.value()));
        
        bool const is_destination_numeric =
            underlying_destination_type.has_value() &&
            (is_number_or_c_number(underlying_destination_type.value()) || is_enum_type(parameters.declaration_database, underlying_destination_type.value()) || is_bool(underlying_destination_type.value()) || is_c_bool(underlying_destination_type.value()));

        if (!is_source_numeric || !is_destination_numeric)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Cannot apply numeric cast from '{}' to '{}'.",
                        iris::format_type_reference(parameters.core_module.dependencies, underlying_source_type, parameters.temporaries_allocator, parameters.temporaries_allocator),
                        iris::format_type_reference(parameters.core_module.dependencies, underlying_destination_type, parameters.temporaries_allocator, parameters.temporaries_allocator)
                    )
                )
            };
        }

        // In an instance of a function constructor, other type arguments may need the cast.
        if (source_type_optional.value() == expression.destination_type && !parameters.scope.is_function_constructor_instance)
        {
            return
            {
                create_warning_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Numeric cast from '{}' to '{}'.",
                        iris::format_type_reference(parameters.core_module.dependencies, source_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator),
                        iris::format_type_reference(parameters.core_module.dependencies, expression.destination_type, parameters.temporaries_allocator, parameters.temporaries_allocator)
                    )
                )
            };
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_constant_expression(
        Validate_expression_parameters const& parameters,
        iris::Constant_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        if (!std::holds_alternative<iris::Decimal_type>(expression.type.data))
            return {};

        iris::Decimal_type const& decimal_type = std::get<iris::Decimal_type>(expression.type.data);
        std::uint32_t const bits = decimal_type.scale <= 6 ? 32 : 64;

        double multiplier = 1.0;
        for (std::uint32_t i = 0; i < decimal_type.scale; ++i)
            multiplier *= 10.0;

        char* end_ptr = nullptr;
        double const float_value = std::strtod(expression.data.c_str(), &end_ptr);
        double const scaled = float_value * multiplier;

        std::int64_t const min_val = bits < 64
            ? -(std::int64_t(1) << (bits - 1))
            : std::numeric_limits<std::int64_t>::min();
        std::int64_t const max_val = bits < 64
            ? (std::int64_t(1) << (bits - 1)) - 1
            : std::numeric_limits<std::int64_t>::max();

        if (scaled >= static_cast<double>(min_val) && scaled <= static_cast<double>(max_val))
            return {};

        return
        {
            create_error_diagnostic(
                parameters.core_module.source_file_path,
                source_range,
                std::format(
                    "Decimal literal '{}' overflows the {}-bit backing integer of Decimal{} (scaled value {:.0f} is out of range [{}, {}]).",
                    expression.data, bits, decimal_type.scale, scaled, min_val, max_val
                )
            )
        };
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_continue_expression(
        Validate_expression_parameters const& parameters,
        iris::Continue_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        auto const is_loop_block = [](Block_expression_variant const& block) -> bool {
            return std::holds_alternative<iris::For_each_expression const*>(block) ||
                   std::holds_alternative<iris::For_loop_expression const*>(block) ||
                   std::holds_alternative<iris::While_loop_expression const*>(block);
        };

        auto const location = std::find_if(
            parameters.scope.blocks.begin(),
            parameters.scope.blocks.end(),
            is_loop_block
        );
        if (location == parameters.scope.blocks.end())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    "Expression 'continue' can only be placed inside for loops and while loops."
                )
            };
        }

        return {};
    }

    // The names that a pipeline expansion declares as locals: its parameters, then its map bindings.
    static std::pmr::vector<std::string_view> get_pipeline_bound_names(
        iris::Pipeline_expression const& pipeline,
        std::pmr::polymorphic_allocator<> const& allocator
    )
    {
        std::pmr::vector<std::string_view> names{allocator};
        names.reserve(pipeline.input_parameter_names.size() + pipeline.stages.size());

        for (std::pmr::string const& name : pipeline.input_parameter_names)
            names.push_back(name);

        for (iris::Pipeline_stage const& stage : pipeline.stages)
        {
            if (stage.binding_name.has_value())
                names.push_back(stage.binding_name.value());
        }

        return names;
    }

    // Whether a mutable pipeline parameter can write through to the elements of this input: a slice or
    // a view of mutable elements, or a mutable array variable. A range has nothing to write to.
    static bool is_mutable_pipeline_input(
        Validate_expression_parameters const& parameters,
        iris::Expression_index const argument,
        bool const is_range
    )
    {
        if (is_range || argument.expression_index >= parameters.expression_types.size())
            return false;

        std::optional<Type_info> const& type_info = parameters.expression_types[argument.expression_index];
        if (!type_info.has_value())
            return false;

        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(parameters.declaration_database, type_info->type);
        if (!underlying_type.has_value())
            return false;

        if (std::holds_alternative<iris::Array_slice_type>(underlying_type->data))
            return std::get<iris::Array_slice_type>(underlying_type->data).is_mutable;

        if (std::holds_alternative<iris::Soa_array_view_type>(underlying_type->data))
            return std::get<iris::Soa_array_view_type>(underlying_type->data).is_mutable;

        return type_info->is_mutable;
    }

    // Checks the inputs of a pipeline call that a sink consumes, and that the locals the expansion
    // declares do not collide with anything visible where it is expanded.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_pipeline_call_inputs(
        Validate_expression_parameters const& parameters,
        iris::Pipeline_expression const* const pipeline,
        std::span<iris::Expression_index const> const arguments,
        std::optional<iris::Source_range> const& inputs_source_range,
        std::string_view const sink_description
    )
    {
        if (arguments.size() != pipeline->input_parameter_names.size())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    inputs_source_range,
                    std::format(
                        "Pipeline '{}' expects {} input(s) but {} were provided.",
                        pipeline->name,
                        pipeline->input_parameter_names.size(),
                        arguments.size()
                    )
                )
            };
        }

        for (std::size_t index = 0; index < arguments.size(); ++index)
        {
            iris::Expression const& argument_expression = parameters.statement.expressions[arguments[index].expression_index];
            std::optional<iris::Type_reference> const& argument_type = get_expression_type_from_type_info(parameters.expression_types, arguments[index]);

            // A range is typed as its elements; validate_range_expression checks its bounds.
            bool const is_range = std::holds_alternative<iris::Range_expression>(argument_expression.data);
            if (is_range && !argument_type.has_value())
                return {};

            std::optional<iris::Type_reference> const element_type =
                is_range ?
                argument_type :
                argument_type.has_value() ?
                get_pipeline_input_element_type(parameters.declaration_database, argument_type.value()) :
                std::nullopt;

            if (!element_type.has_value())
            {
                std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, argument_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        argument_expression.source_range,
                        std::format(
                            "Pipeline input type '{}' is not supported. Expected 'Array_slice::<T>', 'Constant_array::<T, N>', 'Fixed_capacity_array::<T, N>', 'Soa_array_view::<T>' or a range '<begin> to <end>'.",
                            provided_type_name
                        )
                    )
                };
            }

            if (is_pipeline_parameter_mutable(*pipeline, index) && !is_mutable_pipeline_input(parameters, arguments[index], is_range))
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        argument_expression.source_range,
                        std::format(
                            "Pipeline parameter '{}' is mutable, but its input is not.",
                            pipeline->input_parameter_names[index]
                        )
                    )
                };
            }

            iris::Type_reference const& parameter_type = pipeline->input_parameter_types[index];
            if (!are_compatible_types(parameters.declaration_database, parameter_type, element_type))
            {
                std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, element_type, parameters.temporaries_allocator, parameters.temporaries_allocator);
                std::pmr::string const expected_type_name = iris::format_type_reference(parameters.core_module.dependencies, parameter_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                return
                {
                    create_error_diagnostic_with_code(
                        parameters.core_module.source_file_path,
                        argument_expression.source_range,
                        std::format(
                            "Pipeline input element type '{}' does not match type '{}' of parameter '{}'.",
                            provided_type_name,
                            expected_type_name,
                            pipeline->input_parameter_names[index]
                        ),
                        Diagnostic_code::Type_mismatch,
                        create_diagnostic_mismatch_type_data(element_type, parameter_type)
                    )
                };
            }
        }

        // The expansion declares the pipeline parameters and bindings as locals here, so they
        // must not collide with anything visible at this point.
        std::pmr::vector<std::string_view> const bound_names = get_pipeline_bound_names(*pipeline, parameters.temporaries_allocator);

        for (std::string_view const bound_name : bound_names)
        {
            if (find_variable_from_scope(parameters.scope, bound_name) != nullptr)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        inputs_source_range,
                        std::format(
                            "Pipeline '{}' binds '{}', which conflicts with a variable of the same name declared before this {}.",
                            pipeline->name,
                            bound_name,
                            sink_description
                        )
                    )
                };
            }
        }

        // The expansion repeats the stages here, so every name they read must still mean the variable
        // it meant where the pipeline was declared. Locals cannot shadow, but a lambda parameter can.
        if (Scope_pipeline const* const scope_pipeline = find_scope_pipeline(parameters.scope, pipeline->name); scope_pipeline != nullptr)
        {
            std::pmr::vector<std::pmr::string> const free_names = get_pipeline_free_names(
                *pipeline,
                get_pipelines_visible_at_declaration(parameters.scope, *scope_pipeline)
            );

            for (std::pmr::string const& free_name : free_names)
            {
                for (std::size_t index = scope_pipeline->visible_variable_count; index < parameters.scope.variables.size(); ++index)
                {
                    if (parameters.scope.variables[index].name != free_name)
                        continue;

                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            inputs_source_range,
                            std::format(
                                "Pipeline '{}' reads '{}', which is hidden here by a variable of the same name.",
                                pipeline->name,
                                free_name
                            )
                        )
                    };
                }
            }
        }

        return {};
    }

    static bool is_bool_type(iris::Type_reference const& type)
    {
        return is_bool(type) || is_c_bool(type);
    }

    // `p.in_place(values)` writes the kept elements back to the front of `values`. The write index
    // never passes the read index, so this is safe for one input whose elements keep their type.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_pipeline_in_place(
        Validate_expression_parameters const& parameters,
        iris::Pipeline_expression const& pipeline,
        iris::Call_expression const& call_expression,
        iris::Type_reference const& output_type,
        std::optional<iris::Source_range> const& source_range
    )
    {
        if (pipeline.input_parameter_names.size() != 1)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Pipeline sink 'in_place' needs a pipeline with one input, but pipeline '{}' has {}.",
                        pipeline.name,
                        pipeline.input_parameter_names.size()
                    )
                )
            };
        }

        iris::Expression_index const input_index = call_expression.arguments[0];
        std::optional<iris::Type_reference> const& input_type = get_expression_type_from_type_info(parameters.expression_types, input_index);
        std::optional<iris::Type_reference> const underlying_input_type = input_type.has_value() ? get_underlying_type(parameters.declaration_database, input_type.value()) : std::nullopt;

        bool const is_mutable_slice =
            underlying_input_type.has_value() &&
            std::holds_alternative<iris::Array_slice_type>(underlying_input_type->data) &&
            std::get<iris::Array_slice_type>(underlying_input_type->data).is_mutable;
        if (!is_mutable_slice)
        {
            std::pmr::string const input_type_name = iris::format_type_reference(parameters.core_module.dependencies, input_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    parameters.statement.expressions[input_index.expression_index].source_range,
                    std::format(
                        "Pipeline sink 'in_place' overwrites its input, so it expects an 'Array_slice::<mutable T>' but got '{}'.",
                        input_type_name
                    )
                )
            };
        }

        iris::Type_reference const& input_element_type = pipeline.input_parameter_types[0];
        if (!are_compatible_types(parameters.declaration_database, input_element_type, output_type))
        {
            std::pmr::string const output_type_name = iris::format_type_reference(parameters.core_module.dependencies, output_type, parameters.temporaries_allocator, parameters.temporaries_allocator);
            std::pmr::string const input_type_name = iris::format_type_reference(parameters.core_module.dependencies, input_element_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Pipeline sink 'in_place' writes the output back into the input, but pipeline '{}' turns '{}' into '{}'.",
                        pipeline.name,
                        input_type_name,
                        output_type_name
                    )
                )
            };
        }

        return {};
    }

    // `fold(init, f)` with a function name or a lambda value: f is called on every element, so it
    // must take (type of init, output element) and return the type of init.
    // The key of min_by / max_by: a lambda literal with one parameter and an expression body, inlined,
    // or a function from the element to the key, called. Keys are compared with '<'.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_pipeline_key_function(
        Validate_expression_parameters const& parameters,
        Pipeline_sink_call const& sink_call,
        iris::Call_expression const& call_expression
    )
    {
        iris::Pipeline_expression const& pipeline = *sink_call.pipeline;
        iris::Expression const& key_expression = parameters.statement.expressions[call_expression.arguments[0].expression_index];

        if (std::holds_alternative<iris::Lambda_expression>(key_expression.data))
        {
            iris::Lambda_expression const& lambda_expression = std::get<iris::Lambda_expression>(key_expression.data);

            if (lambda_expression.parameter_names.size() != 1)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        key_expression.source_range,
                        std::format(
                            "The lambda of pipeline sink '{}' takes 1 parameter, the element, but {} were provided.",
                            sink_call.sink_name,
                            lambda_expression.parameter_names.size()
                        )
                    )
                };
            }

            bool const has_block_body =
                !lambda_expression.body.expressions.empty() &&
                std::holds_alternative<iris::Block_expression>(lambda_expression.body.expressions[0].data);
            if (has_block_body)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        key_expression.source_range,
                        std::format("The lambda of pipeline sink '{}' must have an expression body, for example 'lambda (target) => target.distance'.", sink_call.sink_name)
                    )
                };
            }

            // The element may reuse the name of the pipeline's output element, since it is that value.
            std::string_view const element_name = lambda_expression.parameter_names[0];
            std::optional<std::string_view> const output_name = get_pipeline_output_name(pipeline);
            std::pmr::vector<std::string_view> const bound_names = get_pipeline_bound_names(pipeline, parameters.temporaries_allocator);
            bool const is_output_element = output_name.has_value() && element_name == output_name.value();
            bool const conflicts_with_pipeline = !is_output_element && std::find(bound_names.begin(), bound_names.end(), element_name) != bound_names.end();

            if (conflicts_with_pipeline || find_variable_from_scope(parameters.scope, element_name) != nullptr)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        key_expression.source_range,
                        std::format(
                            "Parameter '{}' of the '{}' lambda conflicts with {} of the same name.",
                            element_name,
                            sink_call.sink_name,
                            conflicts_with_pipeline ? std::format("a binding of pipeline '{}'", pipeline.name) : std::string{ "a variable" }
                        )
                    )
                };
            }
        }
        else
        {
            std::optional<iris::Type_reference> const output_type = get_pipeline_output_type(parameters.core_module.name, parameters.function_declaration, parameters.scope, pipeline, parameters.declaration_database);
            std::optional<iris::Type_reference> const& function_type = get_expression_type_from_type_info(parameters.expression_types, call_expression.arguments[0]);

            std::optional<iris::Function_type> callable_type;
            if (function_type.has_value() && is_function_pointer(function_type.value()))
                callable_type = std::get<iris::Function_pointer_type>(function_type->data).type;
            else if (std::optional<iris::Lambda_type> const lambda_type = resolve_lambda_type(parameters.declaration_database, function_type); lambda_type.has_value())
                callable_type = iris::Function_type{ .input_parameter_types = lambda_type->input_parameter_types, .output_parameter_types = lambda_type->output_parameter_types, .is_variadic = false };

            bool const matches =
                callable_type.has_value() &&
                !callable_type->is_variadic &&
                callable_type->input_parameter_types.size() == 1 &&
                callable_type->output_parameter_types.size() == 1 &&
                are_compatible_types(parameters.declaration_database, output_type, callable_type->input_parameter_types[0]);

            if (!matches)
            {
                std::pmr::string const output_type_name = iris::format_type_reference(parameters.core_module.dependencies, output_type, parameters.temporaries_allocator, parameters.temporaries_allocator);
                std::pmr::string const function_type_name = iris::format_type_reference(parameters.core_module.dependencies, function_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        key_expression.source_range,
                        std::format(
                            "Pipeline sink '{}' expects a function of type '({}) -> K', but got '{}'.",
                            sink_call.sink_name,
                            output_type_name,
                            function_type_name
                        )
                    )
                };
            }
        }

        std::optional<iris::Type_reference> const key_type = get_pipeline_key_type(parameters.core_module.name, parameters.function_declaration, parameters.scope, parameters.statement, sink_call, parameters.declaration_database);
        bool const is_ordered =
            key_type.has_value() &&
            (iris::is_integer(key_type.value()) || iris::is_floating_point(key_type.value()) || iris::is_decimal(key_type.value()));

        if (!is_ordered)
        {
            std::pmr::string const key_type_name = iris::format_type_reference(parameters.core_module.dependencies, key_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    key_expression.source_range,
                    std::format(
                        "The key of pipeline sink '{}' must be a number compared with '<', but it is '{}'.",
                        sink_call.sink_name,
                        key_type_name
                    )
                )
            };
        }

        return {};
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_pipeline_fold_callable(
        Validate_expression_parameters const& parameters,
        iris::Pipeline_expression const& pipeline,
        iris::Call_expression const& call_expression
    )
    {
        iris::Expression_index const function_index = call_expression.arguments[1];
        iris::Expression const& function_expression = parameters.statement.expressions[function_index.expression_index];

        std::optional<iris::Type_reference> const& initial_type = get_expression_type_from_type_info(parameters.expression_types, call_expression.arguments[0]);
        std::optional<iris::Type_reference> const output_type = get_pipeline_output_type(
            parameters.core_module.name,
            parameters.function_declaration,
            parameters.scope,
            pipeline,
            parameters.declaration_database
        );
        if (!initial_type.has_value() || !output_type.has_value())
            return {};

        std::optional<iris::Type_reference> const& function_type = get_expression_type_from_type_info(parameters.expression_types, function_index);

        std::optional<iris::Function_type> callable_type;
        if (function_type.has_value() && is_function_pointer(function_type.value()))
            callable_type = std::get<iris::Function_pointer_type>(function_type->data).type;
        else if (std::optional<iris::Lambda_type> const lambda_type = resolve_lambda_type(parameters.declaration_database, function_type); lambda_type.has_value())
            callable_type = iris::Function_type{ .input_parameter_types = lambda_type->input_parameter_types, .output_parameter_types = lambda_type->output_parameter_types, .is_variadic = false };

        bool const matches =
            callable_type.has_value() &&
            !callable_type->is_variadic &&
            callable_type->input_parameter_types.size() == 2 &&
            callable_type->output_parameter_types.size() == 1 &&
            are_compatible_types(parameters.declaration_database, initial_type, callable_type->input_parameter_types[0]) &&
            are_compatible_types(parameters.declaration_database, output_type, callable_type->input_parameter_types[1]) &&
            are_compatible_types(parameters.declaration_database, initial_type, callable_type->output_parameter_types[0]);

        if (matches)
            return {};

        std::pmr::string const initial_type_name = iris::format_type_reference(parameters.core_module.dependencies, initial_type, parameters.temporaries_allocator, parameters.temporaries_allocator);
        std::pmr::string const output_type_name = iris::format_type_reference(parameters.core_module.dependencies, output_type, parameters.temporaries_allocator, parameters.temporaries_allocator);
        std::pmr::string const function_type_name = iris::format_type_reference(parameters.core_module.dependencies, function_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

        return
        {
            create_error_diagnostic(
                parameters.core_module.source_file_path,
                function_expression.source_range,
                std::format(
                    "Pipeline sink 'fold' expects a function of type '({}, {}) -> {}', but got '{}'.",
                    initial_type_name,
                    output_type_name,
                    initial_type_name,
                    function_type_name
                )
            )
        };
    }

    // The function of `fold(init, lambda (accumulator, element) => expression)` is expanded inline:
    // the accumulator becomes the loop's running value and the element is bound to the output
    // element. So it has to be a lambda literal with two parameters and an expression body, and
    // its parameters become locals of the expansion. The body itself is checked as any lambda is,
    // against the type (init, element) -> init.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_pipeline_fold_function(
        Validate_expression_parameters const& parameters,
        iris::Pipeline_expression const& pipeline,
        iris::Call_expression const& call_expression
    )
    {
        iris::Expression const& function_expression = parameters.statement.expressions[call_expression.arguments[1].expression_index];

        if (!std::holds_alternative<iris::Lambda_expression>(function_expression.data))
            return validate_pipeline_fold_callable(parameters, pipeline, call_expression);

        iris::Lambda_expression const& lambda_expression = std::get<iris::Lambda_expression>(function_expression.data);

        if (lambda_expression.parameter_names.size() != 2)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    function_expression.source_range,
                    std::format(
                        "The lambda of pipeline sink 'fold' takes 2 parameters, the accumulator and the element, but {} were provided.",
                        lambda_expression.parameter_names.size()
                    )
                )
            };
        }

        bool const has_block_body =
            !lambda_expression.body.expressions.empty() &&
            std::holds_alternative<iris::Block_expression>(lambda_expression.body.expressions[0].data);
        if (has_block_body)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    function_expression.source_range,
                    "The lambda of pipeline sink 'fold' must have an expression body, for example 'lambda (sum, value) => sum + value'."
                )
            };
        }

        std::string_view const accumulator_name = lambda_expression.parameter_names[0];
        std::string_view const element_name = lambda_expression.parameter_names[1];

        if (accumulator_name == element_name)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    function_expression.source_range,
                    std::format("The lambda of pipeline sink 'fold' declares parameter '{}' twice.", accumulator_name)
                )
            };
        }

        // The element may reuse the name of the pipeline's output element, since it is that value.
        std::optional<std::string_view> const output_name = get_pipeline_output_name(pipeline);
        std::pmr::vector<std::string_view> const bound_names = get_pipeline_bound_names(pipeline, parameters.temporaries_allocator);

        for (std::string_view const parameter_name : { accumulator_name, element_name })
        {
            bool const is_output_element = parameter_name == element_name && output_name.has_value() && parameter_name == output_name.value();

            bool const conflicts_with_pipeline =
                !is_output_element &&
                std::find(bound_names.begin(), bound_names.end(), parameter_name) != bound_names.end();

            if (conflicts_with_pipeline || find_variable_from_scope(parameters.scope, parameter_name) != nullptr)
            {
                std::string const conflict = conflicts_with_pipeline ?
                    std::format("a binding of pipeline '{}'", pipeline.name) :
                    std::string{ "a variable" };

                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        function_expression.source_range,
                        std::format(
                            "Parameter '{}' of the 'fold' lambda conflicts with {} of the same name.",
                            parameter_name,
                            conflict
                        )
                    )
                };
            }
        }

        return {};
    }

    // `p(inputs).separate([scratch]).into(out)` runs one loop per stage, in a linear chain: each stage
    // after the first sees only the element the stage before it produced. Elements of the output type
    // live in `out` between loops, and elements of any other type in `scratch`, so there can be at
    // most one such type.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_pipeline_separate(
        Validate_expression_parameters const& parameters,
        Pipeline_sink_call const& sink_call,
        std::optional<iris::Source_range> const& source_range
    )
    {
        iris::Pipeline_expression const& pipeline = *sink_call.pipeline;
        Pipeline_separate_call const& separate = sink_call.separate.value();
        std::optional<iris::Source_range> const& separate_source_range = parameters.statement.expressions[separate.call.expression_index].source_range;

        auto const create_error = [&](std::optional<iris::Source_range> const& range, std::string message) -> std::pmr::vector<iris::compiler::Diagnostic>
        {
            return { create_error_diagnostic(parameters.core_module.source_file_path, range, std::move(message)) };
        };

        if (sink_call.sink_name != "into")
            return create_error(source_range, std::format("Only sink 'into' supports 'separate', but got '{}'.", sink_call.sink_name));

        if (separate.call_expression->arguments.size() > 1)
            return create_error(separate_source_range, std::format("'separate' takes at most 1 argument, the scratch buffer, but {} were provided.", separate.call_expression->arguments.size()));

        for (iris::Pipeline_stage const& stage : pipeline.stages)
        {
            if (stage.kind == iris::Pipeline_stage_kind::Enumerate)
                return create_error(stage.source_range.has_value() ? stage.source_range : separate_source_range, std::format("Pipeline '{}' cannot be separated because it has an 'enumerate' stage.", pipeline.name));
        }

        if (pipeline.input_parameter_names.size() > 1 && (pipeline.stages.empty() || pipeline.stages[0].kind != iris::Pipeline_stage_kind::Map))
            return create_error(separate_source_range, std::format("Pipeline '{}' cannot be separated: with several inputs, its first stage must be a 'map'.", pipeline.name));

        // Each stage after the first sees only the previous element, since every other binding stays
        // behind in the loop that produced it.
        {
            std::pmr::vector<std::string_view> const pipeline_names = get_pipeline_bound_names(pipeline, parameters.temporaries_allocator);

            std::optional<std::string_view> element_name =
                pipeline.input_parameter_names.size() == 1 ?
                std::optional<std::string_view>{ pipeline.input_parameter_names[0] } :
                std::nullopt;

            for (std::size_t stage_index = 0; stage_index < pipeline.stages.size(); ++stage_index)
            {
                iris::Pipeline_stage const& stage = pipeline.stages[stage_index];

                if (stage_index > 0 && element_name.has_value())
                {
                    for (std::pmr::string const& name : get_statement_free_names(stage.expression))
                    {
                        bool const is_pipeline_name = std::find(pipeline_names.begin(), pipeline_names.end(), name) != pipeline_names.end();
                        if (!is_pipeline_name || name == element_name.value())
                            continue;

                        return create_error(
                            stage.source_range.has_value() ? stage.source_range : separate_source_range,
                            std::format(
                                "Stage {} of pipeline '{}' reads '{}', but a separated stage only sees the element of the stage before it, '{}'.",
                                stage_index + 1,
                                pipeline.name,
                                name,
                                element_name.value()
                            )
                        );
                    }
                }

                if (stage.kind == iris::Pipeline_stage_kind::Map && stage.binding_name.has_value())
                    element_name = stage.binding_name.value();
            }
        }

        std::optional<Separated_pipeline_layout> const layout = get_separated_pipeline_layout(
            parameters.core_module.name,
            parameters.function_declaration,
            parameters.scope,
            pipeline,
            parameters.declaration_database
        );
        if (!layout.has_value())
            return {};

        if (layout->has_several_scratch_types)
            return create_error(separate_source_range, std::format("Pipeline '{}' cannot be separated: its stages produce more than one element type other than the output type, and the scratch buffer holds only one.", pipeline.name));

        std::pmr::string const output_type_name = iris::format_type_reference(parameters.core_module.dependencies, layout->output_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

        if (!layout->scratch_type.has_value())
        {
            if (!separate.scratch_argument.has_value())
                return {};

            return create_error(
                parameters.statement.expressions[separate.scratch_argument->expression_index].source_range,
                std::format("Pipeline '{}' does not need a scratch buffer to be separated, since every stage produces '{}'.", pipeline.name, output_type_name)
            );
        }

        std::pmr::string const scratch_type_name = iris::format_type_reference(parameters.core_module.dependencies, layout->scratch_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

        if (!separate.scratch_argument.has_value())
        {
            return create_error(
                separate_source_range,
                std::format(
                    "Pipeline '{}' needs a scratch buffer of type 'Array_slice::<mutable {}>' to be separated: write '{}(values).separate(scratch).into(out)'.",
                    pipeline.name,
                    scratch_type_name,
                    pipeline.name
                )
            );
        }

        iris::Expression_index const scratch_index = separate.scratch_argument.value();
        std::optional<iris::Type_reference> const& scratch_type = get_expression_type_from_type_info(parameters.expression_types, scratch_index);
        std::optional<iris::Type_reference> const underlying_scratch_type = scratch_type.has_value() ? get_underlying_type(parameters.declaration_database, scratch_type.value()) : std::nullopt;

        bool const is_valid_scratch =
            underlying_scratch_type.has_value() &&
            std::holds_alternative<iris::Array_slice_type>(underlying_scratch_type->data) &&
            std::get<iris::Array_slice_type>(underlying_scratch_type->data).is_mutable &&
            !std::get<iris::Array_slice_type>(underlying_scratch_type->data).element_type.empty() &&
            are_compatible_types(parameters.declaration_database, layout->scratch_type, std::get<iris::Array_slice_type>(underlying_scratch_type->data).element_type[0]);

        if (is_valid_scratch)
            return {};

        std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, scratch_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

        return create_error(
            parameters.statement.expressions[scratch_index.expression_index].source_range,
            std::format(
                "'separate' expects a scratch buffer of type 'Array_slice::<mutable {}>' but got '{}'.",
                scratch_type_name,
                provided_type_name
            )
        );
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_pipeline_sink_call(
        Validate_expression_parameters const& parameters,
        Pipeline_sink_call const& sink_call,
        iris::Call_expression const& call_expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        iris::Pipeline_expression const& pipeline = *sink_call.pipeline;

        // `p(inputs).separate(...)` is not a sink of its own: the sink called on it validates it.
        if (sink_call.sink_name == "separate" && !sink_call.is_on_pipeline_name)
        {
            bool const is_object_of_sink = std::any_of(
                parameters.statement.expressions.begin(),
                parameters.statement.expressions.end(),
                [&](iris::Expression const& expression) -> bool
                {
                    return std::holds_alternative<iris::Access_expression>(expression.data) &&
                        std::get<iris::Access_expression>(expression.data).expression.expression_index == parameters.expression_index;
                }
            );
            if (is_object_of_sink)
                return {};

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format("'separate' must be followed by a sink: write '{}(values).separate().into(out)'.", pipeline.name)
                )
            };
        }

        if (sink_call.separate.has_value())
        {
            std::pmr::vector<iris::compiler::Diagnostic> separate_diagnostics = validate_pipeline_separate(parameters, sink_call, source_range);
            if (!separate_diagnostics.empty())
                return separate_diagnostics;
        }

        if (!is_pipeline_sink_name(sink_call.sink_name))
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Unknown pipeline sink '{}'. Expected 'count', 'any', 'all', 'first', 'fold', 'into', 'into_fixed' or 'in_place'.",
                        sink_call.sink_name
                    )
                )
            };
        }

        // in_place overwrites its input, so it is written on the pipeline itself and takes the inputs
        // as its arguments. Every other sink consumes a pipeline call.
        bool const is_in_place = sink_call.sink_name == "in_place";
        if (is_in_place != sink_call.is_on_pipeline_name)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    is_in_place ?
                    std::format("Pipeline sink 'in_place' takes the inputs itself: write '{}.in_place(values)'.", pipeline.name) :
                    std::format("Pipeline '{}' needs its inputs before sink '{}': write '{}(values).{}(...)'.", pipeline.name, sink_call.sink_name, pipeline.name, sink_call.sink_name)
                )
            };
        }

        std::size_t const expected_argument_count =
            sink_call.sink_name == "fold" ? 2 :
            sink_call.sink_name == "into" ? 1 :
            is_pipeline_key_sink_name(sink_call.sink_name) ? 1 :
            0;
        if (!is_in_place && call_expression.arguments.size() != expected_argument_count)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Pipeline sink '{}' expects {} argument(s) but {} were provided.",
                        sink_call.sink_name,
                        expected_argument_count,
                        call_expression.arguments.size()
                    )
                )
            };
        }

        // in_place and separate write the input themselves, element by element.
        if (is_in_place || sink_call.separate.has_value())
        {
            for (std::size_t index = 0; index < pipeline.input_parameter_names.size(); ++index)
            {
                if (!is_pipeline_parameter_mutable(pipeline, index))
                    continue;

                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format(
                            "Pipeline sink '{}' cannot be used with mutable parameter '{}'.",
                            is_in_place ? "in_place" : "separate",
                            pipeline.input_parameter_names[index]
                        )
                    )
                };
            }
        }

        // There is nothing to write back to in a range, and its length is not known at compile time.
        if (is_in_place || sink_call.sink_name == "into_fixed")
        {
            for (iris::Expression_index const input_index : sink_call.input_arguments)
            {
                iris::Expression const& input_expression = parameters.statement.expressions[input_index.expression_index];
                if (!std::holds_alternative<iris::Range_expression>(input_expression.data))
                    continue;

                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        input_expression.source_range,
                        is_in_place ?
                        "Pipeline sink 'in_place' cannot take a range: there is nothing to write back to." :
                        "Pipeline sink 'into_fixed' cannot take a range, whose length is not known at compile time. Use 'into(out)'."
                    )
                };
            }
        }

        // For `p.in_place(inputs)` the whole sink is the pipeline call.
        std::optional<iris::Source_range> const inputs_source_range =
            sink_call.is_on_pipeline_name ?
            source_range :
            parameters.statement.expressions[sink_call.pipeline_call.expression_index].source_range;
        {
            std::pmr::vector<iris::compiler::Diagnostic> input_diagnostics = validate_pipeline_call_inputs(parameters, &pipeline, sink_call.input_arguments, inputs_source_range, "expression");
            if (!input_diagnostics.empty())
                return input_diagnostics;
        }

        std::optional<iris::Type_reference> const output_type = get_pipeline_output_type(
            parameters.core_module.name,
            parameters.function_declaration,
            parameters.scope,
            pipeline,
            parameters.declaration_database
        );
        if (!output_type.has_value())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    inputs_source_range,
                    std::format("Cannot deduce the output element type of pipeline '{}'.", pipeline.name)
                )
            };
        }

        if ((sink_call.sink_name == "any" || sink_call.sink_name == "all") && !is_bool_type(output_type.value()))
        {
            std::pmr::string const output_type_name = iris::format_type_reference(parameters.core_module.dependencies, output_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Pipeline sink '{}' needs a 'Bool' output element, but pipeline '{}' produces '{}'.",
                        sink_call.sink_name,
                        pipeline.name,
                        output_type_name
                    )
                )
            };
        }

        if (is_in_place)
        {
            std::pmr::vector<iris::compiler::Diagnostic> in_place_diagnostics = validate_pipeline_in_place(parameters, pipeline, call_expression, output_type.value(), source_range);
            if (!in_place_diagnostics.empty())
                return in_place_diagnostics;
        }

        if (sink_call.sink_name == "fold")
        {
            std::pmr::vector<iris::compiler::Diagnostic> fold_diagnostics = validate_pipeline_fold_function(parameters, pipeline, call_expression);
            if (!fold_diagnostics.empty())
                return fold_diagnostics;
        }

        if (is_pipeline_key_sink_name(sink_call.sink_name))
        {
            std::pmr::vector<iris::compiler::Diagnostic> key_diagnostics = validate_pipeline_key_function(parameters, sink_call, call_expression);
            if (!key_diagnostics.empty())
                return key_diagnostics;
        }

        // into_fixed collects into a Fixed_capacity_array::<U, N>, so every input needs a length known at
        // compile time, and they must agree on it. map keeps the count and filter only removes, so N
        // elements always fit.
        if (sink_call.sink_name == "into_fixed")
        {
            std::optional<std::uint64_t> capacity = std::nullopt;

            for (iris::Expression_index const input_index : sink_call.input_arguments)
            {
                std::optional<iris::Type_reference> const& input_type = get_expression_type_from_type_info(parameters.expression_types, input_index);
                std::optional<std::uint64_t> const input_capacity = input_type.has_value() ? get_pipeline_input_static_capacity(parameters.declaration_database, input_type.value()) : std::nullopt;
                std::optional<iris::Source_range> const& input_source_range = parameters.statement.expressions[input_index.expression_index].source_range;

                if (!input_capacity.has_value())
                {
                    std::pmr::string const input_type_name = iris::format_type_reference(parameters.core_module.dependencies, input_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            input_source_range,
                            std::format(
                                "Pipeline sink 'into_fixed' needs inputs of type 'Constant_array' or 'Fixed_capacity_array', but got '{}'. Use 'into(out)' for other inputs.",
                                input_type_name
                            )
                        )
                    };
                }

                if (capacity.has_value() && capacity.value() != input_capacity.value())
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            input_source_range,
                            std::format(
                                "Pipeline sink 'into_fixed' needs inputs of the same size, but got {} and {}.",
                                capacity.value(),
                                input_capacity.value()
                            )
                        )
                    };
                }

                capacity = input_capacity;
            }
        }

        if (sink_call.sink_name == "into")
        {
            iris::Expression_index const buffer_index = call_expression.arguments[0];
            std::optional<iris::Type_reference> const& buffer_type = get_expression_type_from_type_info(parameters.expression_types, buffer_index);
            std::optional<iris::Type_reference> const underlying_buffer_type = buffer_type.has_value() ? get_underlying_type(parameters.declaration_database, buffer_type.value()) : std::nullopt;

            bool const is_valid_buffer =
                underlying_buffer_type.has_value() &&
                std::holds_alternative<iris::Array_slice_type>(underlying_buffer_type->data) &&
                std::get<iris::Array_slice_type>(underlying_buffer_type->data).is_mutable &&
                !std::get<iris::Array_slice_type>(underlying_buffer_type->data).element_type.empty() &&
                are_compatible_types(parameters.declaration_database, output_type, std::get<iris::Array_slice_type>(underlying_buffer_type->data).element_type[0]);

            if (!is_valid_buffer)
            {
                std::pmr::string const output_type_name = iris::format_type_reference(parameters.core_module.dependencies, output_type, parameters.temporaries_allocator, parameters.temporaries_allocator);
                std::pmr::string const buffer_type_name = iris::format_type_reference(parameters.core_module.dependencies, buffer_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        parameters.statement.expressions[buffer_index.expression_index].source_range,
                        std::format(
                            "Pipeline sink 'into' expects a buffer of type 'Array_slice::<mutable {}>' but got '{}'.",
                            output_type_name,
                            buffer_type_name
                        )
                    )
                };
            }
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_range_expression(
        Validate_expression_parameters const& parameters,
        iris::Range_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        // `p.in_place(range)` counts as an input here: the sink explains why it cannot take one.
        bool const is_pipeline_input = std::any_of(
            parameters.statement.expressions.begin(),
            parameters.statement.expressions.end(),
            [&](iris::Expression const& other) -> bool
            {
                if (!std::holds_alternative<iris::Call_expression>(other.data))
                    return false;

                iris::Call_expression const& call_expression = std::get<iris::Call_expression>(other.data);
                bool const is_argument = std::any_of(
                    call_expression.arguments.begin(),
                    call_expression.arguments.end(),
                    [&](iris::Expression_index const argument) -> bool { return argument.expression_index == parameters.expression_index; }
                );
                if (!is_argument)
                    return false;

                if (get_pipeline_from_call_expression(parameters.scope, parameters.statement, other) != nullptr)
                    return true;

                std::optional<Pipeline_sink_call> const sink_call = get_pipeline_sink_call(parameters.scope, parameters.statement, other);
                return sink_call.has_value() && sink_call->is_on_pipeline_name;
            }
        );

        if (!is_pipeline_input)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    "A range can only be a pipeline input, as in 'p(0u32 to count)'."
                )
            };
        }

        std::optional<iris::Type_reference> const begin_type = get_expression_type_from_type_info(parameters.expression_types, expression.begin);
        std::optional<iris::Type_reference> const end_type = get_expression_type_from_type_info(parameters.expression_types, expression.end);

        for (std::optional<iris::Type_reference> const& bound_type : { begin_type, end_type })
        {
            if (!bound_type.has_value() || !iris::is_integer(bound_type.value()))
            {
                std::pmr::string const bound_type_name = iris::format_type_reference(parameters.core_module.dependencies, bound_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format("The bounds of a range must be integers, but got '{}'.", bound_type_name)
                    )
                };
            }
        }

        if (!are_compatible_types(parameters.declaration_database, begin_type.value(), end_type))
        {
            std::pmr::string const begin_type_name = iris::format_type_reference(parameters.core_module.dependencies, begin_type, parameters.temporaries_allocator, parameters.temporaries_allocator);
            std::pmr::string const end_type_name = iris::format_type_reference(parameters.core_module.dependencies, end_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format("The bounds of a range must have the same type, but got '{}' and '{}'.", begin_type_name, end_type_name)
                )
            };
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_for_each_expression(
        Validate_expression_parameters const& parameters,
        iris::For_each_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        iris::Expression const& range_expression = parameters.statement.expressions[expression.range_expression.expression_index];

        iris::Pipeline_expression const* const pipeline = get_pipeline_from_call_expression(parameters.scope, parameters.statement, range_expression);
        if (pipeline == nullptr)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    range_expression.source_range,
                    "For-each loops can only iterate over a pipeline call, for example 'for value in my_pipeline(values)'."
                )
            };
        }

        {
            std::pmr::vector<iris::compiler::Diagnostic> input_diagnostics = validate_pipeline_call_inputs(parameters, pipeline, std::get<iris::Call_expression>(range_expression.data).arguments, range_expression.source_range, "loop");
            if (!input_diagnostics.empty())
                return input_diagnostics;
        }

        std::optional<std::string_view> const output_name = get_pipeline_output_name(*pipeline);
        std::pmr::vector<std::string_view> const bound_names = get_pipeline_bound_names(*pipeline, parameters.temporaries_allocator);

        std::optional<iris::Source_range> const variable_source_range = create_sub_source_range(source_range, 4, expression.variable_name.size());

        if (find_variable_from_scope(parameters.scope, expression.variable_name) != nullptr)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    variable_source_range,
                    std::format("Duplicate variable name '{}'.", expression.variable_name)
                )
            };
        }

        bool const variable_is_output = output_name.has_value() && output_name.value() == expression.variable_name;
        if (!variable_is_output && std::find(bound_names.begin(), bound_names.end(), expression.variable_name) != bound_names.end())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    variable_source_range,
                    std::format(
                        "Loop variable '{}' conflicts with a parameter or binding of pipeline '{}'.",
                        expression.variable_name,
                        pipeline->name
                    )
                )
            };
        }

        std::optional<iris::Type_reference> const output_type = get_pipeline_output_type(
            parameters.core_module.name,
            parameters.function_declaration,
            parameters.scope,
            *pipeline,
            parameters.declaration_database
        );
        if (!output_type.has_value())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    range_expression.source_range,
                    std::format("Cannot deduce the output element type of pipeline '{}'.", pipeline->name)
                )
            };
        }

        Scope new_scope = parameters.scope;
        std::optional<iris::Source_position> const variable_source_position =
            expression.variable_name_source_position.has_value() ?
            expression.variable_name_source_position :
            (source_range.has_value() ? std::optional<iris::Source_position>{ source_range->start } : std::nullopt);
        add_for_each_variables_to_scope(
            parameters.core_module.name,
            parameters.function_declaration,
            new_scope,
            *pipeline,
            expression.variable_name,
            variable_source_position,
            parameters.declaration_database
        );
        new_scope.blocks.push_back(&expression);

        return validate_statements(
            parameters.core_module,
            parameters.function_declaration,
            new_scope,
            expression.then_statements,
            parameters.declaration_database,
            parameters.temporaries_allocator
        );
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_pipeline_expression(
        Validate_expression_parameters const& parameters,
        iris::Pipeline_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<iris::Source_range> const name_source_range = create_sub_source_range(source_range, 9, expression.name.size());

        if (find_variable_from_scope(parameters.scope, expression.name) != nullptr || find_pipeline_from_scope(parameters.scope, expression.name) != nullptr)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    name_source_range,
                    std::format("Duplicate pipeline name '{}'.", expression.name)
                )
            };
        }

        if (expression.input_parameter_names.empty())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    name_source_range,
                    std::format("Pipeline '{}' must have at least one parameter.", expression.name)
                )
            };
        }

        Scope new_scope = parameters.scope;

        for (std::size_t index = 0; index < expression.input_parameter_names.size(); ++index)
        {
            std::pmr::string const& parameter_name = expression.input_parameter_names[index];
            iris::Type_reference const& parameter_type = expression.input_parameter_types[index];

            std::pmr::vector<iris::compiler::Diagnostic> const type_diagnostics = validate_type_reference(
                parameters.core_module,
                parameter_type,
                parameters.declaration_database,
                parameters.temporaries_allocator
            );
            if (!type_diagnostics.empty())
                return type_diagnostics;

            if (find_variable_from_scope(new_scope, parameter_name) != nullptr)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        name_source_range,
                        std::format("Pipeline parameter '{}' conflicts with a variable of the same name.", parameter_name)
                    )
                };
            }

            new_scope.variables.push_back(
                create_variable(parameter_name, parameter_type, false, false, source_range)
            );

            if (is_owned_type(parameters.declaration_database, parameter_type))
            {
                std::optional<iris::compiler::Diagnostic> diagnostic = create_memory_safety_diagnostic(
                    parameters.core_module,
                    parameters.scope,
                    parameters.declaration_database,
                    parameter_type.source_range.has_value() ? parameter_type.source_range : name_source_range,
                    std::format("A pipeline copies its elements, and '{}' owns memory. Loop over the indices and use the elements in place instead.", parameter_name)
                );
                if (diagnostic.has_value())
                    return { std::move(diagnostic.value()) };
            }
        }

        bool has_map = false;

        for (iris::Pipeline_stage const& stage : expression.stages)
        {
            // enumerate => <name>: binds the original input index.
            if (stage.kind == iris::Pipeline_stage_kind::Enumerate)
            {
                if (!stage.binding_name.has_value())
                    continue;

                if (find_variable_from_scope(new_scope, stage.binding_name.value()) != nullptr)
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            stage.source_range,
                            std::format("Pipeline enumerate binding '{}' conflicts with a variable of the same name.", stage.binding_name.value())
                        )
                    };
                }

                new_scope.variables.push_back(
                    create_variable(stage.binding_name.value(), create_integer_type_type_reference(64, false), false, false, stage.source_range)
                );
                continue;
            }

            std::pmr::vector<iris::compiler::Diagnostic> const stage_diagnostics = validate_statement(
                parameters.core_module,
                parameters.function_declaration,
                new_scope,
                stage.expression,
                std::nullopt,
                parameters.declaration_database,
                parameters.temporaries_allocator
            );
            if (!stage_diagnostics.empty())
                return stage_diagnostics;

            std::optional<iris::Type_reference> const stage_type = get_expression_type(
                parameters.core_module.name,
                parameters.function_declaration,
                new_scope,
                stage.expression,
                std::nullopt,
                parameters.declaration_database
            );

            if (stage.kind == iris::Pipeline_stage_kind::Filter || stage.kind == iris::Pipeline_stage_kind::Take_while)
            {
                if (!stage_type.has_value() || (!is_bool(stage_type.value()) && !is_c_bool(stage_type.value())))
                {
                    std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, stage_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            get_statement_source_range(stage.expression),
                            std::format(
                                "Pipeline {} expression type '{}' does not match expected type 'Bool'.",
                                stage.kind == iris::Pipeline_stage_kind::Filter ? "filter" : "take_while",
                                provided_type_name
                            )
                        )
                    };
                }
            }
            else if (stage.kind == iris::Pipeline_stage_kind::Map)
            {
                has_map = true;

                if (!stage_type.has_value())
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            get_statement_source_range(stage.expression),
                            "Pipeline map expression must produce a value."
                        )
                    };
                }

                std::vector<iris::Expression const*> copies;
                find_owned_copies(parameters.declaration_database, stage_type, stage.expression, 0, copies);
                if (!copies.empty())
                {
                    std::optional<iris::compiler::Diagnostic> diagnostic = create_memory_safety_diagnostic(
                        parameters.core_module,
                        parameters.scope,
                        parameters.declaration_database,
                        get_statement_source_range(stage.expression),
                        "A pipeline copies the value of a map stage, and this one owns memory."
                    );
                    if (diagnostic.has_value())
                        return { std::move(diagnostic.value()) };
                }

                if (!stage.binding_name.has_value())
                    continue;

                if (find_variable_from_scope(new_scope, stage.binding_name.value()) != nullptr)
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            stage.source_range,
                            std::format("Pipeline map binding '{}' conflicts with a variable of the same name.", stage.binding_name.value())
                        )
                    };
                }

                new_scope.variables.push_back(
                    create_variable(stage.binding_name.value(), stage_type.value(), false, false, stage.source_range)
                );
            }
        }

        if (!has_map && expression.input_parameter_names.size() > 1)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    name_source_range,
                    std::format(
                        "Pipeline '{}' has several parameters and no map stage, so it has no single output element.",
                        expression.name
                    )
                )
            };
        }

        return {};
    }

    // True for `compile_time if` and `compile_time for`.
    static bool is_marked_as_compile_time(
        Validate_expression_parameters const& parameters
    )
    {
        return std::any_of(
            parameters.statement.expressions.begin(),
            parameters.statement.expressions.end(),
            [&](iris::Expression const& expression) -> bool
            {
                return std::holds_alternative<iris::Compile_time_expression>(expression.data) &&
                    std::get<iris::Compile_time_expression>(expression.data).expression.expression_index == parameters.expression_index;
            }
        );
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_for_loop_expression(
        Validate_expression_parameters const& parameters,
        iris::For_loop_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<iris::Type_reference> const& range_begin_type_optional = get_expression_type_from_type_info(parameters.expression_types, expression.range_begin);

        if (!range_begin_type_optional.has_value() || (!is_integer(range_begin_type_optional.value()) && !is_floating_point(range_begin_type_optional.value())))
        {
            iris::Expression const& range_begin_expression = parameters.statement.expressions[expression.range_begin.expression_index];
            std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, range_begin_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    range_begin_expression.source_range,
                    std::format(
                        "For loop range begin type '{}' is not a number.",
                        provided_type_name
                    )
                )
            };
        }

        Scope new_scope = parameters.scope;
        new_scope.variables.push_back(
            create_variable(expression.variable_name, range_begin_type_optional.value(), true, false, source_range)
        );
        new_scope.blocks.push_back(&expression);

        {
            std::pmr::vector<iris::compiler::Diagnostic> const range_end_statement_diagnostics = validate_statement(
                parameters.core_module,
                parameters.function_declaration,
                new_scope,
                expression.range_end,
                std::nullopt,
                parameters.declaration_database,
                parameters.temporaries_allocator
            );
            if (!range_end_statement_diagnostics.empty())
                return range_end_statement_diagnostics;
        }

        std::optional<iris::Type_reference> const range_end_type_optional = get_expression_type(
            parameters.core_module.name,
            parameters.function_declaration,
            new_scope,
            expression.range_end,
            std::nullopt,
            parameters.declaration_database
        );

        if (!are_compatible_types(parameters.declaration_database, range_begin_type_optional, range_end_type_optional))
        {
            std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, range_end_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);
            std::pmr::string const expected_type_name = iris::format_type_reference(parameters.core_module.dependencies, range_begin_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic_with_code(
                    parameters.core_module.source_file_path,
                    get_statement_source_range(expression.range_end),
                    std::format(
                        "For loop range end type '{}' does not match range begin type '{}'.",
                        provided_type_name,
                        expected_type_name
                    ),
                    Diagnostic_code::Type_mismatch,
                    create_diagnostic_mismatch_type_data(range_end_type_optional, range_begin_type_optional)
                )
            };
        }

        if (expression.step_by.has_value())
        {
            std::optional<iris::Type_reference> const& step_by_type_optional = get_expression_type_from_type_info(parameters.expression_types, expression.step_by.value());

            if (!are_compatible_types(parameters.declaration_database, range_begin_type_optional, step_by_type_optional))
            {
                iris::Expression const& step_by_expression = parameters.statement.expressions[expression.step_by->expression_index];
                std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, step_by_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);
                std::pmr::string const expected_type_name = iris::format_type_reference(parameters.core_module.dependencies, range_begin_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

                return
                {
                    create_error_diagnostic_with_code(
                        parameters.core_module.source_file_path,
                        step_by_expression.source_range,
                        std::format(
                            "For loop step_by type '{}' does not match range begin type '{}'.",
                            provided_type_name,
                            expected_type_name
                        ),
                        Diagnostic_code::Type_mismatch,
                        create_diagnostic_mismatch_type_data(step_by_type_optional, range_begin_type_optional)
                    )
                };
            }
        }

        if (!parameters.scope.is_function_constructor_instance || !is_marked_as_compile_time(parameters))
        {
            std::pmr::vector<iris::compiler::Diagnostic> const statements_diagnostics = validate_statements(
                parameters.core_module,
                parameters.function_declaration,
                new_scope,
                expression.then_statements,
                parameters.declaration_database,
                parameters.temporaries_allocator
            );
            if (!statements_diagnostics.empty())
                return statements_diagnostics;
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_if_expression(
        Validate_expression_parameters const& parameters,
        iris::If_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{parameters.temporaries_allocator};

        bool const is_compile_time_if = is_marked_as_compile_time(parameters);

        for (Condition_statement_pair const& pair : expression.series)
        {
            if (pair.condition.has_value())
            {
                std::pmr::vector<iris::compiler::Diagnostic> const condition_diagnostics = validate_statement(
                    parameters.core_module,
                    parameters.function_declaration,
                    parameters.scope,
                    pair.condition.value(),
                    std::nullopt,
                    parameters.declaration_database,
                    parameters.temporaries_allocator
                );
                if (!condition_diagnostics.empty())
                    diagnostics.insert(diagnostics.end(), condition_diagnostics.begin(), condition_diagnostics.end());

                if (condition_diagnostics.empty())
                {
                    std::optional<iris::Type_reference> const condition_type_optional = get_expression_type(
                        parameters.core_module.name,
                        parameters.function_declaration,
                        parameters.scope,
                        pair.condition.value(),
                        std::nullopt,
                        parameters.declaration_database
                    );

                    if (!condition_type_optional.has_value() || (!is_bool(condition_type_optional.value()) && !is_c_bool(condition_type_optional.value())))
                    {
                        std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, condition_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

                        diagnostics.push_back(
                            create_error_diagnostic(
                                parameters.core_module.source_file_path,
                                get_statement_source_range(pair.condition.value()),
                                std::format(
                                    "Expression type '{}' does not match expected type 'Bool'.",
                                    provided_type_name
                                )
                            )
                        );
                    }
                    else if (is_compile_time_if)
                    {
                        std::pmr::vector<std::optional<Type_info>> const condition_expression_types = calculate_expression_type_infos_of_statement(
                            parameters.core_module.name,
                            parameters.function_declaration,
                            parameters.scope,
                            pair.condition.value(),
                            std::nullopt,
                            parameters.declaration_database,
                            parameters.temporaries_allocator
                        );

                        bool const condition_is_compile_time = is_computable_at_compile_time(
                            parameters.core_module,
                            parameters.scope,
                            pair.condition.value(),
                            condition_expression_types,
                            parameters.declaration_database
                        );

                        if (!condition_is_compile_time)
                        {
                            diagnostics.push_back(
                                create_error_diagnostic(
                                    parameters.core_module.source_file_path,
                                    get_statement_source_range(pair.condition.value()),
                                    "Compile_time if condition must be computable at compile-time."
                                )
                            );
                        }
                    }
                }

            }

            if (is_compile_time_if && parameters.scope.is_function_constructor_instance)
                continue;

            std::pmr::vector<iris::compiler::Diagnostic> const then_diagnostics = validate_statements(
                parameters.core_module,
                parameters.function_declaration,
                parameters.scope,
                pair.then_statements,
                parameters.declaration_database,
                parameters.temporaries_allocator
            );
            if (!then_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), then_diagnostics.begin(), then_diagnostics.end());
        }

        return diagnostics;
    }

    std::optional<Declaration> find_declaration_to_instantiate(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type_to_instantiate,
        std::pmr::vector<iris::Declaration_instance_storage>& temporary_storage
    )
    {
        {
            std::optional<iris::Struct_declaration> builtin_struct_declaration = iris::try_get_builtin_struct_declaration(type_to_instantiate);

            if (builtin_struct_declaration.has_value())
            {
                temporary_storage.push_back(
                    Declaration_instance_storage
                    {
                        .data = std::move(builtin_struct_declaration.value())
                    }
                );
                return Declaration{ .data = &std::get<iris::Struct_declaration>(temporary_storage.back().data), .module_name = "iris.builtin", .is_export = true };
            }
        }

        if (std::holds_alternative<iris::Soa_array_type>(type_to_instantiate.data))
        {
            iris::Soa_array_type const& soa_array_type = std::get<iris::Soa_array_type>(type_to_instantiate.data);
            if (soa_array_type.value_type.empty())
                return std::nullopt;

            return find_underlying_declaration(
                declaration_database,
                soa_array_type.value_type.front()
            );
        }

        if (std::holds_alternative<iris::Soa_array_view_type>(type_to_instantiate.data))
        {
            iris::Soa_array_view_type const& soa_array_view_type = std::get<iris::Soa_array_view_type>(type_to_instantiate.data);
            if (soa_array_view_type.value_type.empty())
                return std::nullopt;

            return find_underlying_declaration(
                declaration_database,
                soa_array_view_type.value_type.front()
            );
        }

        std::optional<Type_reference> const underlying_type_to_instantiate = get_underlying_type(
            declaration_database,
            type_to_instantiate
        );
        if (underlying_type_to_instantiate.has_value() && std::holds_alternative<iris::Type_instance>(underlying_type_to_instantiate->data))
        {
            Type_instance const& type_instance = std::get<iris::Type_instance>(underlying_type_to_instantiate->data);
            temporary_storage.push_back(instantiate_type_instance(declaration_database, type_instance));

            Declaration_instance_storage const& declaration_instance_storage = temporary_storage.back();
            if (std::holds_alternative<iris::Struct_declaration>(declaration_instance_storage.data))
            {
                return Declaration
                {
                    .data = &std::get<iris::Struct_declaration>(declaration_instance_storage.data),
                    .module_name = std::pmr::string{type_instance.type_constructor.module_reference.name},
                    .is_export = true,
                };
            }

            if (std::holds_alternative<iris::Union_declaration>(declaration_instance_storage.data))
            {
                return Declaration
                {
                    .data = &std::get<iris::Union_declaration>(declaration_instance_storage.data),
                    .module_name = std::pmr::string{type_instance.type_constructor.module_reference.name},
                    .is_export = true,
                };
            }

            if (std::holds_alternative<iris::Tagged_union_declaration>(declaration_instance_storage.data))
            {
                return Declaration
                {
                    .data = &std::get<iris::Tagged_union_declaration>(declaration_instance_storage.data),
                    .module_name = std::pmr::string{type_instance.type_constructor.module_reference.name},
                    .is_export = true,
                };
            }

            return std::nullopt;
        }

        std::optional<Declaration> const declaration_optional = find_underlying_declaration(
            declaration_database,
            type_to_instantiate
        );
        if (declaration_optional.has_value())
            return declaration_optional.value();

        return std::nullopt;
    }

    // Whether the expression is the value that `{ member: value }` gives to a member of a tagged union.
    static bool is_value_of_tagged_union_member(
        Validate_expression_parameters const& parameters,
        std::size_t const expression_index
    )
    {
        for (std::size_t index = 0; index < parameters.statement.expressions.size(); ++index)
        {
            iris::Expression const& expression = parameters.statement.expressions[index];
            if (!std::holds_alternative<iris::Instantiate_expression>(expression.data))
                continue;

            std::pmr::vector<iris::Instantiate_member_value_pair> const& members = std::get<iris::Instantiate_expression>(expression.data).members;
            if (std::none_of(members.begin(), members.end(), [&](iris::Instantiate_member_value_pair const& pair) -> bool { return pair.value.expression_index == expression_index; }))
                continue;

            std::optional<iris::Type_reference> const type = get_expression_type_from_type_info(parameters.expression_types, index);
            if (!type.has_value())
                return false;

            std::pmr::vector<iris::Declaration_instance_storage> temporary_storage{parameters.temporaries_allocator};
            std::optional<Declaration> const declaration = find_declaration_to_instantiate(parameters.declaration_database, type.value(), temporary_storage);
            return declaration.has_value() && std::holds_alternative<iris::Tagged_union_declaration const*>(declaration->data);
        }

        return false;
    }

    // Checks everything except the type of the value.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_instantiate_tagged_union(
        Validate_expression_parameters const& parameters,
        iris::Instantiate_expression const& expression,
        iris::Tagged_union_declaration const& declaration,
        iris::Type_reference const& type,
        std::optional<iris::Source_range> const& source_range
    )
    {
        auto const report = [&](std::optional<iris::Source_range> const& range, std::string message) -> std::pmr::vector<iris::compiler::Diagnostic>
        {
            return { create_error_diagnostic(parameters.core_module.source_file_path, range, std::move(message)) };
        };

        if (expression.type != Instantiate_expression_type::Default)
            return report(source_range, "A tagged union can only be created with '{ member: value }', or with '{}' for its first member.");

        if (expression.members.empty())
            return {};

        std::pmr::string const type_name = iris::format_type_reference(parameters.core_module.dependencies, type, parameters.temporaries_allocator, parameters.temporaries_allocator);

        if (expression.members.size() > 1)
            return report(source_range, std::format("Only one member of the tagged union '{}' can have a value.", type_name));

        iris::Instantiate_member_value_pair const& pair = expression.members[0];

        std::optional<std::size_t> const member_index = find_member_index(declaration, pair.member_name);
        if (!member_index.has_value())
            return report(create_sub_source_range(pair.source_range, 0, pair.member_name.size()), std::format("'{}.{}' does not exist.", type_name, pair.member_name));

        if (declaration.member_types[member_index.value()].has_value())
            return {};

        iris::Expression const& value = parameters.statement.expressions[pair.value.expression_index];
        bool const is_empty_value =
            std::holds_alternative<iris::Instantiate_expression>(value.data) &&
            std::get<iris::Instantiate_expression>(value.data).type == Instantiate_expression_type::Default &&
            std::get<iris::Instantiate_expression>(value.data).members.empty();
        if (!is_empty_value)
            return report(value.source_range, std::format("'{0}.{1}' carries no data. Write '{{ {1}: {{}} }}'.", type_name, pair.member_name));

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_instantiate_expression(
        Validate_expression_parameters const& parameters,
        iris::Instantiate_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        for (std::size_t member_index = 1; member_index < expression.members.size(); ++member_index)
        {
            iris::Instantiate_member_value_pair const& pair = expression.members[member_index];

            auto const duplicate_location = std::find_if(
                expression.members.begin(),
                expression.members.begin() + member_index,
                [&](iris::Instantiate_member_value_pair const& other_pair) -> bool
                {
                    return pair.member_name == other_pair.member_name;
                }
            );

            if (duplicate_location != expression.members.begin() + member_index)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        create_sub_source_range(pair.source_range, 0, pair.member_name.size()),
                        std::format(
                            "Duplicate instantiate member '{}'.",
                            pair.member_name
                        )
                    )
                };
            }
        }

        std::optional<iris::Type_reference> const type_to_instantiate = get_expression_type_from_type_info(parameters.expression_types, parameters.expression_index);
        if (!type_to_instantiate.has_value())
        {
            // The `{}` in `{ none: {} }` is checked together with the tagged union that it is in.
            if (is_value_of_tagged_union_member(parameters, parameters.expression_index))
                return {};

            // `lhs = { ... }` takes its type from lhs. When lhs has no type, its own error
            // (validated after this one) names the real problem, so don't report this one.
            bool const is_assigned_to_untyped_left_hand_side = std::any_of(
                parameters.statement.expressions.begin(),
                parameters.statement.expressions.end(),
                [&](iris::Expression const& current_expression) -> bool
                {
                    if (!std::holds_alternative<iris::Assignment_expression>(current_expression.data))
                        return false;

                    iris::Assignment_expression const& assignment_expression = std::get<iris::Assignment_expression>(current_expression.data);
                    return assignment_expression.right_hand_side.expression_index == parameters.expression_index &&
                        !get_expression_type_from_type_info(parameters.expression_types, assignment_expression.left_hand_side).has_value();
                }
            );
            if (is_assigned_to_untyped_left_hand_side)
                return {};

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    "Could not deduce type to instantiate."
                )
            };
        }

        iris::Type_reference const array_type = resolve_array_alias(parameters.declaration_database, type_to_instantiate.value());

        if (std::holds_alternative<iris::Fixed_capacity_array_type>(array_type.data) && !expression.members.empty())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    "A Fixed_capacity_array can only be initialized empty, with '{}'. Use push() to add elements."
                )
            };
        }

        if (std::holds_alternative<iris::Soa_array_type>(array_type.data) && expression.type == Instantiate_expression_type::Explicit)
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    "Explicit Soa_array brace initialization is not implemented. Use [ ... ] initializer syntax."
                )
            };
        }

        if (is_primitive_type(array_type) || is_constant_array_type_reference(array_type) || is_optional_represented_as_pointer(array_type) ||
            is_simd_type_reference(array_type) || is_simd_mask_type_reference(array_type))
        {
            if (!expression.members.empty())
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        "Primitive types cannot have named members in instantiate expressions."
                    )
                };
            }
            return {};
        }

        std::pmr::vector<iris::Declaration_instance_storage> temporary_storage{parameters.temporaries_allocator};
        std::optional<Declaration> const declaration_optional = find_declaration_to_instantiate(
            parameters.declaration_database,
            array_type,
            temporary_storage
        );
        if (!declaration_optional.has_value())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    "Could not find declaration of type to instantiate."
                )
            };
        }

        Declaration const& declaration = declaration_optional.value();

        if (std::holds_alternative<iris::Tagged_union_declaration const*>(declaration.data))
        {
            std::pmr::vector<iris::compiler::Diagnostic> tagged_union_diagnostics = validate_instantiate_tagged_union(
                parameters,
                expression,
                *std::get<iris::Tagged_union_declaration const*>(declaration.data),
                type_to_instantiate.value(),
                source_range
            );
            if (!tagged_union_diagnostics.empty() || expression.members.empty() || !get_member_type(*std::get<iris::Tagged_union_declaration const*>(declaration.data), expression.members[0].member_name).has_value())
                return tagged_union_diagnostics;
        }

        std::pmr::vector<Declaration_member_info> const member_infos = get_declaration_member_infos(declaration, parameters.temporaries_allocator);

        std::size_t previous_original_index = 0;

        for (std::size_t member_index = 0; member_index < expression.members.size(); ++member_index)
        {
            iris::Instantiate_member_value_pair const& pair = expression.members[member_index];

            auto const location = std::find_if(
                member_infos.begin(),
                member_infos.end(),
                [&](Declaration_member_info const& member_info) -> bool
                {
                    return pair.member_name == member_info.member_name;
                }
            );

            if (location == member_infos.end())
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        create_sub_source_range(pair.source_range, 0, pair.member_name.size()),
                        std::format(
                            "'{}.{}' does not exist.",
                            iris::format_type_reference(parameters.core_module.dependencies, type_to_instantiate, parameters.temporaries_allocator, parameters.temporaries_allocator),
                            pair.member_name
                        )
                    )
                };
            }

            iris::Type_reference const& member_type = location->member_type;

            iris::Expression const& member_value_expression = parameters.statement.expressions[pair.value.expression_index];
            std::optional<iris::Type_reference> const assigned_value_type = get_expression_type(
                parameters.core_module.name,
                parameters.function_declaration,
                parameters.scope,
                parameters.statement,
                member_value_expression,
                member_type,
                parameters.declaration_database
            );

            if (!can_assign_type(parameters.declaration_database, member_type, assigned_value_type))
            {
                std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, assigned_value_type, parameters.temporaries_allocator, parameters.temporaries_allocator);
                std::pmr::string const expected_type_name = iris::format_type_reference(parameters.core_module.dependencies, member_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                return
                {
                    create_error_diagnostic_with_code(
                        parameters.core_module.source_file_path,
                        member_value_expression.source_range,
                        add_c_string_conversion_hint(
                            std::format(
                                "Cannot assign value of type '{}' to member '{}.{}' of type '{}'.",
                                provided_type_name,
                                iris::format_type_reference(parameters.core_module.dependencies, type_to_instantiate, parameters.temporaries_allocator, parameters.temporaries_allocator),
                                pair.member_name,
                                expected_type_name
                            ),
                            parameters.declaration_database,
                            member_type,
                            assigned_value_type,
                            find_c_string_buffer_name(parameters, pair.value.expression_index)
                        ),
                        Diagnostic_code::Type_mismatch,
                        create_diagnostic_mismatch_type_data(assigned_value_type, member_type)
                    )
                };
            }

            {
                std::optional<iris::compiler::Diagnostic> diagnostic = validate_array_to_slice_mutability(
                    parameters,
                    member_type,
                    pair.value,
                    member_value_expression.source_range
                );
                if (diagnostic.has_value())
                    return { std::move(diagnostic.value()) };
            }

            std::size_t const original_index = std::distance(member_infos.begin(), location);
            if (member_index > 0)
            {
                if (original_index < previous_original_index)
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            "Instantiate members are not sorted. They must appear in the order they were declarated in the struct declaration."
                        )
                    };
                }
            }
            previous_original_index = original_index;
        }

        if (expression.type == Instantiate_expression_type::Explicit)
        {
            if (expression.members.size() != member_infos.size())
            {
                std::pmr::vector<iris::compiler::Diagnostic> diagnostics{parameters.temporaries_allocator};

                for (std::size_t member_index = 0; member_index < member_infos.size(); ++member_index)
                {
                    Declaration_member_info const& member_info = member_infos[member_index];

                    auto const location = std::find_if(
                        expression.members.begin(),
                        expression.members.end(),
                        [&](iris::Instantiate_member_value_pair const& pair) -> bool
                        {
                            return pair.member_name == member_info.member_name;
                        }
                    );

                    if (location == expression.members.end())
                    {
                        diagnostics.push_back(
                            create_error_diagnostic(
                                parameters.core_module.source_file_path,
                                source_range,
                                std::format(
                                    "'{}.{}' is not set. Explicit instantiate expression requires all members to be set.",
                                    iris::format_type_reference(parameters.core_module.dependencies, type_to_instantiate, parameters.temporaries_allocator, parameters.temporaries_allocator),
                                    member_info.member_name
                                )
                            )
                        );
                    }
                }

                return diagnostics;
            }
        }

        return {};
    }

    static bool has_reflected_members(
        Declaration_database const& declaration_database,
        iris::Type_reference const& type
    )
    {
        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(declaration_database, type);
        if (!underlying_type.has_value())
            return false;

        std::optional<Declaration> const declaration = find_declaration(declaration_database, underlying_type.value());
        if (!declaration.has_value())
            return false;

        // A type instance that was not instantiated yet only has its type constructor, which makes structs or tagged unions.
        return
            std::holds_alternative<Tagged_union_declaration const*>(declaration->data) ||
            std::holds_alternative<Struct_declaration const*>(declaration->data) ||
            std::holds_alternative<Union_declaration const*>(declaration->data) ||
            (std::holds_alternative<iris::Type_instance>(underlying_type->data) && std::holds_alternative<Type_constructor const*>(declaration->data));
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_reflection_expression(
        Validate_expression_parameters const& parameters,
        iris::Reflection_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        if (expression.name == "simd_lane_count")
        {
            if (expression.type_arguments.size() != 1 || expression.arguments.size() != 0)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        "@simd_lane_count takes one type argument and no arguments, as in @simd_lane_count::<Float32>()."
                    )
                };
            }

            iris::Type_reference const& type_argument = expression.type_arguments[0];
            if (!std::holds_alternative<iris::Parameter_type>(type_argument.data))
            {
                std::optional<iris::Type_reference> const underlying_type = get_underlying_type(parameters.declaration_database, type_argument);
                bool const is_valid =
                    underlying_type.has_value() &&
                    (is_valid_simd_element_type(underlying_type.value()) || is_simd_type_reference(underlying_type.value()) || is_simd_mask_type_reference(underlying_type.value()));

                if (!is_valid)
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format(
                                "@simd_lane_count expects a lane type (an integer or floating point type) or a Simd type, but got '{}'.",
                                iris::format_type_reference(parameters.core_module.dependencies, type_argument, parameters.temporaries_allocator, parameters.temporaries_allocator)
                            )
                        )
                    };
                }
            }
        }
        else if (expression.name == "size_of" || expression.name == "alignment_of")
        {
            if (expression.type_arguments.size() != 1)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format("@{} requires only 1 type argument.", expression.name)
                    )
                };
            }

            if (expression.arguments.size() != 0)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format("@{} does not have any parameters.", expression.name)
                    )
                };
            }
        }
        else if (expression.name == "member_count")
        {
            if (expression.type_arguments.size() != 1)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format("@{} requires only 1 type argument.", expression.name)
                    )
                };
            }

            if (expression.arguments.size() != 0)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format("@{} does not have any parameters.", expression.name)
                    )
                };
            }

            if (!std::holds_alternative<iris::Parameter_type>(expression.type_arguments[0].data))
            {
                if (!has_reflected_members(parameters.declaration_database, expression.type_arguments[0]))
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format("@{} type argument must be a struct, union or tagged union type.", expression.name)
                        )
                    };
                }
            }
        }
        else if (
            expression.name == "member_type" ||
            expression.name == "member_name" ||
            expression.name == "member_offset")
        {
            if (expression.type_arguments.size() != 1)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format("@{} requires only 1 type argument.", expression.name)
                    )
                };
            }

            if (expression.arguments.size() != 1)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format("@{} requires 1 index parameter.", expression.name)
                    )
                };
            }

            if (!std::holds_alternative<iris::Parameter_type>(expression.type_arguments[0].data))
            {
                if (!has_reflected_members(parameters.declaration_database, expression.type_arguments[0]))
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format("@{} type argument must be a struct, union or tagged union type.", expression.name)
                        )
                    };
                }
            }
        }
        else if (expression.name == "member_access")
        {
            if (expression.type_arguments.size() != 1)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format("@{} requires only 1 type argument.", expression.name)
                    )
                };
            }

            if (expression.arguments.size() != 2)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format("@{} requires a value parameter and an index parameter.", expression.name)
                    )
                };
            }

            if (!std::holds_alternative<iris::Parameter_type>(expression.type_arguments[0].data))
            {
                if (!has_reflected_members(parameters.declaration_database, expression.type_arguments[0]))
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format("@{} type argument must be a struct, union or tagged union type.", expression.name)
                        )
                    };
                }
            }
        }
        else if (
            expression.name == "enum_count" ||
            expression.name == "enum_name" ||
            expression.name == "enum_value")
        {
            if (expression.type_arguments.size() != 1)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format("@{} requires only 1 type argument.", expression.name)
                    )
                };
            }

            std::size_t const expected_argument_count = expression.name == "enum_count" ? 0 : 1;
            if (expression.arguments.size() != expected_argument_count)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        expected_argument_count == 0 ?
                            std::format("@{} does not have any parameters.", expression.name) :
                            std::format("@{} requires 1 index parameter.", expression.name)
                    )
                };
            }

            if (!std::holds_alternative<iris::Parameter_type>(expression.type_arguments[0].data))
            {
                std::optional<Declaration> const declaration = find_underlying_declaration(
                    parameters.declaration_database,
                    expression.type_arguments[0]
                );
                if (!declaration.has_value() || !std::holds_alternative<Enum_declaration const*>(declaration.value().data))
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format("@{} type argument must be an enum type.", expression.name)
                        )
                    };
                }
            }
        }
        else if (expression.name == "type_name" || expression.name == "get_type_kind" || expression.name == "element_type")
        {
            if (expression.type_arguments.size() != 1)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format("@{} requires only 1 type argument.", expression.name)
                    )
                };
            }

            if (expression.arguments.size() != 0)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        std::format("@{} does not have any parameters.", expression.name)
                    )
                };
            }
        }
        else if (expression.name == "type_of")
        {
            if (!expression.type_arguments.empty())
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        "@type_of does not have any type arguments."
                    )
                };
            }

            if (expression.arguments.size() != 1)
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        source_range,
                        "@type_of requires 1 parameter."
                    )
                };
            }
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_return_expression(
        Validate_expression_parameters const& parameters,
        iris::Return_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        if (parameters.function_declaration == nullptr)
            return {};

        std::optional<iris::Type_reference> const expected_type = 
            !parameters.function_declaration->type.output_parameter_types.empty() ?
            get_underlying_type(parameters.declaration_database, parameters.function_declaration->type.output_parameter_types[0]) :
            std::optional<iris::Type_reference>{std::nullopt};

        if (expression.expression.has_value())
        {
            std::optional<iris::Type_reference> const& provided_type = get_expression_type_from_type_info(parameters.expression_types, expression.expression.value());
            std::optional<iris::Type_reference> const underlying_provided_type = provided_type.has_value() ? get_underlying_type(parameters.declaration_database, provided_type.value()) : std::optional<iris::Type_reference>{};

            if (!can_assign_type(parameters.declaration_database, expected_type, underlying_provided_type))
            {
                std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, underlying_provided_type, parameters.temporaries_allocator, parameters.temporaries_allocator);
                std::pmr::string const expected_type_name = iris::format_type_reference(parameters.core_module.dependencies, expected_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                return
                {
                    create_error_diagnostic_with_code(
                        parameters.core_module.source_file_path,
                        source_range,
                        add_c_string_conversion_hint(
                            std::format(
                                "Function '{}' expects a return value of type '{}', but '{}' was provided.",
                                parameters.function_declaration->name,
                                expected_type_name,
                                provided_type_name
                            ),
                            parameters.declaration_database,
                            expected_type,
                            underlying_provided_type,
                            find_c_string_buffer_name(parameters, expression.expression->expression_index)
                        ),
                        Diagnostic_code::Type_mismatch,
                        create_diagnostic_mismatch_type_data(provided_type, expected_type)
                    )
                };
            }

            std::optional<iris::compiler::Diagnostic> diagnostic = validate_array_to_slice_mutability(
                parameters,
                expected_type,
                expression.expression.value(),
                parameters.statement.expressions[expression.expression->expression_index].source_range
            );
            if (diagnostic.has_value())
                return { std::move(diagnostic.value()) };
        }
        else
        {
            if (parameters.function_declaration != nullptr)
            {
                if (!parameters.function_declaration->type.output_parameter_types.empty())
                {
                    std::pmr::string const expected_type_name = iris::format_type_reference(parameters.core_module.dependencies, expected_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                    return {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            std::format(
                                "Function '{}' expects a return value of type '{}', but none was provided.",
                                parameters.function_declaration->name,
                                expected_type_name
                            )
                        )
                    };
                }
            }
        }

        return {};
    }

    // Whether what comes after the statements can run. It is exact enough for a case of a switch, which goes on with
    // the next case then.
    static bool can_reach_end_of_statements(std::span<iris::Statement const> const statements)
    {
        for (std::size_t index = statements.size(); index > 0; --index)
        {
            iris::Statement const& statement = statements[index - 1];
            if (statement.expressions.empty() || std::holds_alternative<iris::Comment_expression>(statement.expressions[0].data))
                continue;

            iris::Expression const& expression = statement.expressions[0];

            if (std::holds_alternative<iris::Block_expression>(expression.data))
                return can_reach_end_of_statements(std::get<iris::Block_expression>(expression.data).statements);

            if (std::holds_alternative<iris::If_expression>(expression.data))
            {
                std::span<iris::Condition_statement_pair const> const series = std::get<iris::If_expression>(expression.data).series;
                bool const has_else = !series.empty() && !series.back().condition.has_value();
                return !has_else || std::ranges::any_of(series, [](iris::Condition_statement_pair const& pair) -> bool { return can_reach_end_of_statements(pair.then_statements); });
            }

            return
                !std::holds_alternative<iris::Break_expression>(expression.data) &&
                !std::holds_alternative<iris::Continue_expression>(expression.data) &&
                !std::holds_alternative<iris::Return_expression>(expression.data);
        }

        return true;
    }

    // What to write before the name of a member in a case.
    static std::pmr::string format_switch_case_type(
        Validate_expression_parameters const& parameters,
        iris::Type_reference const& value_type
    )
    {
        return iris::format_type_reference(parameters.core_module.dependencies, get_switch_case_type(parameters.declaration_database, value_type), parameters.temporaries_allocator, parameters.temporaries_allocator);
    }

    // `as radius` in `case Shape.circle as radius:`.
    static std::optional<iris::compiler::Diagnostic> validate_switch_case_binding(
        Validate_expression_parameters const& parameters,
        iris::Switch_expression const& expression,
        std::size_t const case_index,
        std::optional<iris::Type_reference> const& value_type
    )
    {
        Switch_case_expression_pair const& pair = expression.cases[case_index];
        std::string_view const name = pair.binding_name.value();

        auto const create_binding_error = [&](std::string_view const message) -> iris::compiler::Diagnostic
        {
            return create_error_diagnostic(
                parameters.core_module.source_file_path,
                create_source_range_from_source_position(pair.binding_source_position, name.size()),
                message
            );
        };

        std::shared_ptr<iris::Tagged_union_declaration const> const tagged_union = find_switched_tagged_union(parameters.declaration_database, value_type);
        if (tagged_union == nullptr)
            return create_binding_error(std::format("'as {}' needs a switch over a tagged union.", name));

        std::optional<std::string_view> const member_name = get_switch_case_member_name(parameters.statement, pair);
        if (!member_name.has_value() || !is_enum_member_expression(parameters.declaration_database, parameters.core_module.name, parameters.statement, pair.case_value.value()))
            return create_binding_error(std::format("'as {}' needs a case with the name of a member, such as '{}.{}'.", name, format_switch_case_type(parameters, value_type.value()), tagged_union->member_names[0]));

        // The type of the case value is reported on its own.
        if (!find_member_index(*tagged_union, member_name.value()).has_value())
            return std::nullopt;

        if (!get_switch_case_binding_type(parameters.declaration_database, parameters.statement, expression, pair, value_type).has_value())
            return create_binding_error(std::format("'{}.{}' carries no data, so its case cannot have 'as {}'.", format_switch_case_type(parameters, value_type.value()), member_name.value(), name));

        if (case_index > 0 && can_reach_end_of_statements(expression.cases[case_index - 1].statements))
            return create_binding_error(std::format("The case before this one goes on here, and then '{}' may not be the active member. End that case with 'break;'.", member_name.value()));

        if (find_variable_from_scope(parameters.scope, name) != nullptr)
            return create_binding_error(std::format("Duplicate variable name '{}'.", name));

        bool const is_copied = !is_non_void_pointer(value_type.value()) && is_place(parameters.statement, expression.value.expression_index);
        if (is_copied && !get_borrowed_type(parameters.declaration_database, iris::get_member_type(*tagged_union, member_name.value()).value()).has_value())
        {
            return create_memory_safety_diagnostic(
                parameters.core_module,
                parameters.scope,
                parameters.declaration_database,
                create_source_range_from_source_position(pair.binding_source_position, name.size()),
                std::format("'{}.{}' owns memory, so 'as {}' cannot copy it. Use 'switch &value' to get a pointer to it, or 'switch move value' to take it.", format_switch_case_type(parameters, value_type.value()), member_name.value(), name)
            );
        }

        return std::nullopt;
    }

    // `switch move shape` and `switch create()` get the only copy of the value, so each member that owns memory needs
    // a case that takes it.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_owned_switch_cases(
        Validate_expression_parameters const& parameters,
        iris::Switch_expression const& expression,
        iris::Type_reference const& value_type
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{parameters.temporaries_allocator};

        if (is_place(parameters.statement, expression.value.expression_index) || !is_owned_type(parameters.declaration_database, value_type))
            return diagnostics;

        auto const report = [&](std::optional<iris::Source_range> const& source_range, std::string_view const message) -> void
        {
            std::optional<iris::compiler::Diagnostic> diagnostic = create_memory_safety_diagnostic(parameters.core_module, parameters.scope, parameters.declaration_database, source_range, message);
            if (diagnostic.has_value())
                diagnostics.push_back(std::move(diagnostic.value()));
        };

        std::optional<iris::Source_range> const& value_range = parameters.statement.expressions[expression.value.expression_index].source_range;

        if (is_non_void_pointer(value_type))
        {
            report(value_range, "The cases only borrow what this pointer owns, so it is never freed. Store it in a variable, and use 'switch' without 'move'.");
            return diagnostics;
        }

        std::shared_ptr<iris::Tagged_union_declaration const> const tagged_union_pointer = find_switched_tagged_union(parameters.declaration_database, value_type);
        iris::Tagged_union_declaration const& tagged_union = *tagged_union_pointer;
        std::pmr::string const case_type_name = format_switch_case_type(parameters, value_type);

        std::pmr::vector<std::string_view> ignored_members{parameters.temporaries_allocator};
        for (std::size_t member_index = 0; member_index < tagged_union.member_names.size(); ++member_index)
        {
            std::string_view const member_name = tagged_union.member_names[member_index];
            if (!tagged_union.member_types[member_index].has_value() || !is_owned_type(parameters.declaration_database, tagged_union.member_types[member_index].value()))
                continue;

            auto const location = std::find_if(
                expression.cases.begin(),
                expression.cases.end(),
                [&](Switch_case_expression_pair const& pair) -> bool { return get_switch_case_member_name(parameters.statement, pair) == member_name; }
            );
            if (location == expression.cases.end())
            {
                ignored_members.push_back(member_name);
            }
            else if (!location->binding_name.has_value())
            {
                report(
                    parameters.statement.expressions[location->case_value->expression_index].source_range,
                    std::format("This case ignores '{0}.{1}', which owns memory, so it is never freed. Use 'case {0}.{1} as value:', and move the value to the function that frees it.", case_type_name, member_name)
                );
            }
        }

        // Without a default case, the missing cases are reported.
        bool const has_default_case = std::any_of(expression.cases.begin(), expression.cases.end(), [](Switch_case_expression_pair const& pair) -> bool { return !pair.case_value.has_value(); });
        if (has_default_case && !ignored_members.empty())
        {
            std::string const members = format_enum_values(case_type_name, ignored_members);
            report(
                value_range,
                ignored_members.size() == 1 ?
                    std::format("The 'default:' case ignores {}, so the memory that it owns is never freed. Add a case that takes it.", members) :
                    std::format("The 'default:' case ignores {}, so the memory that they own is never freed. Add cases that take them.", members)
            );
        }

        return diagnostics;
    }

    static std::pmr::vector<iris::compiler::Diagnostic> validate_enum_switch_cases(
        Validate_expression_parameters const& parameters,
        iris::Switch_expression const& expression,
        iris::Type_reference const& type,
        iris::Type_reference const& type_to_name,
        bool const has_default_case
    )
    {
        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{parameters.temporaries_allocator};

        std::optional<Declaration> const enum_declaration = find_underlying_declaration(parameters.declaration_database, type);
        if (!enum_declaration.has_value())
            return diagnostics;

        Enum_switch_cases const cases = find_enum_switch_cases(
            parameters.declaration_database,
            parameters.core_module.name,
            enum_declaration.value(),
            parameters.statement,
            expression,
            parameters.temporaries_allocator
        );

        auto const get_case_expression = [&](std::size_t const case_index) -> iris::Expression const&
        {
            return parameters.statement.expressions[expression.cases[case_index].case_value->expression_index];
        };

        for (Duplicate_switch_case const& duplicate_case : cases.duplicate_cases)
        {
            std::optional<iris::Source_range> const& first_range = get_case_expression(duplicate_case.first_case_index).source_range;
            diagnostics.push_back(
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    get_case_expression(duplicate_case.case_index).source_range,
                    first_range.has_value() ?
                    std::format("This value already has a case on line {}.", first_range->start.line) :
                    std::string{"This value already has a case."}
                )
            );
        }

        if (!has_default_case && !cases.missing_values.empty())
        {
            std::pmr::string const enum_name = iris::format_type_reference(parameters.core_module.dependencies, type_to_name, parameters.temporaries_allocator, parameters.temporaries_allocator);
            diagnostics.push_back(
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    parameters.statement.expressions[expression.value.expression_index].source_range,
                    std::format("The switch has no case for {}. Add the missing cases, or a 'default:' case.", format_enum_values(enum_name, cases.missing_values))
                )
            );
        }

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_switch_expression(
        Validate_expression_parameters const& parameters,
        iris::Switch_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<Type_reference> const value_type = get_expression_type_from_type_info(parameters.expression_types, expression.value);

        // The cases of a tagged union are the values of its tag.
        std::shared_ptr<iris::Tagged_union_declaration const> const tagged_union = find_switched_tagged_union(parameters.declaration_database, value_type);
        std::optional<Type_reference> const type_optional = tagged_union != nullptr ? std::optional<Type_reference>{tagged_union->tag_type} : value_type;

        if (!type_optional.has_value() || (!is_enum_type(parameters.declaration_database, type_optional.value()) && !is_integer(type_optional.value())))
        {
            iris::Expression const& value_expression = parameters.statement.expressions[expression.value.expression_index];
            std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    value_expression.source_range,
                    std::format(
                        "Switch condition type is '{}' but expected an integer, an enum value or a tagged union.",
                        provided_type_name
                    )
                )
            };
        }

        std::pmr::vector<iris::compiler::Diagnostic> diagnostics{parameters.temporaries_allocator};

        std::size_t default_case_count = 0;
        bool has_valid_cases = true;

        Scope new_scope = parameters.scope;
        new_scope.blocks.push_back(&expression);

        for (std::size_t case_index = 0; case_index < expression.cases.size(); ++case_index)
        {
            Switch_case_expression_pair const& pair = expression.cases[case_index];

            if (pair.binding_name.has_value())
            {
                std::optional<iris::compiler::Diagnostic> diagnostic = validate_switch_case_binding(parameters, expression, case_index, value_type);
                if (diagnostic.has_value())
                    diagnostics.push_back(std::move(diagnostic.value()));
            }

            if (!pair.case_value.has_value())
            {
                default_case_count += 1;

                if (default_case_count > 1)
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            "Switch expression cannot have more than one default case."
                        )
                    };
                }
            }
            else
            {
                iris::Expression const& case_value_expression = parameters.statement.expressions[pair.case_value->expression_index];
                std::optional<iris::Type_reference> const case_value_type_optional = get_expression_type_from_type_info(parameters.expression_types, pair.case_value.value());

                if (!are_compatible_types(parameters.declaration_database, type_optional, case_value_type_optional))
                {
                    has_valid_cases = false;
                    std::pmr::string const expected_type_name = iris::format_type_reference(parameters.core_module.dependencies, type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);
                    std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, case_value_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

                    diagnostics.push_back(
                        create_error_diagnostic_with_code(
                            parameters.core_module.source_file_path,
                            case_value_expression.source_range,
                            std::format(
                                "Switch case value type '{}' does not match switch condition type '{}'.",
                                provided_type_name,
                                expected_type_name
                            ),
                            Diagnostic_code::Type_mismatch,
                            create_diagnostic_mismatch_type_data(case_value_type_optional, type_optional)
                        )
                    );
                }
                else if (!is_computable_at_compile_time(case_value_expression, case_value_type_optional, parameters))
                {
                    has_valid_cases = false;
                    diagnostics.push_back(
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            case_value_expression.source_range,
                            "Switch case expression must be computable at compile-time, and evaluate to an integer or an enum value."
                        )
                    );
                }
            }

            {
                std::size_t const variable_count = new_scope.variables.size();
                add_switch_case_binding_to_scope(parameters.core_module.name, parameters.function_declaration, new_scope, parameters.statement, expression, pair, parameters.declaration_database);

                std::pmr::vector<iris::compiler::Diagnostic> const statements_diagnostics = validate_statements(
                    parameters.core_module,
                    parameters.function_declaration,
                    new_scope,
                    pair.statements,
                    parameters.declaration_database,
                    parameters.temporaries_allocator
                );
                if (!statements_diagnostics.empty())
                    diagnostics.insert(diagnostics.end(), statements_diagnostics.begin(), statements_diagnostics.end());

                new_scope.variables.erase(new_scope.variables.begin() + variable_count, new_scope.variables.end());
            }
        }

        // A case that is not valid can be the one that is missing.
        if (has_valid_cases && is_enum_type(parameters.declaration_database, type_optional.value()))
        {
            std::pmr::vector<iris::compiler::Diagnostic> const case_diagnostics = validate_enum_switch_cases(
                parameters,
                expression,
                type_optional.value(),
                get_switch_case_type(parameters.declaration_database, value_type.value()),
                default_case_count > 0
            );
            diagnostics.insert(diagnostics.begin(), case_diagnostics.begin(), case_diagnostics.end());
        }

        if (tagged_union != nullptr)
        {
            std::pmr::vector<iris::compiler::Diagnostic> const owned_diagnostics = validate_owned_switch_cases(parameters, expression, value_type.value());
            diagnostics.insert(diagnostics.begin(), owned_diagnostics.begin(), owned_diagnostics.end());
        }

        return diagnostics;
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_ternary_condition_expression(
        Validate_expression_parameters const& parameters,
        iris::Ternary_condition_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<iris::Type_reference> const& condition_type_optional = get_expression_type_from_type_info(parameters.expression_types, expression.condition);

        if (!condition_type_optional.has_value() || (!is_bool(condition_type_optional.value()) && !is_c_bool(condition_type_optional.value())))
        {
            iris::Expression const& condition_expression = parameters.statement.expressions[expression.condition.expression_index];
            std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, condition_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    condition_expression.source_range,
                    std::format(
                        "Expression type '{}' does not match expected type 'Bool'.",
                        provided_type_name
                    )
                )
            };
        }

        {
            std::pmr::vector<iris::compiler::Diagnostic> diagnostics{parameters.temporaries_allocator};

            std::pmr::vector<iris::compiler::Diagnostic> const then_statement_diagnostics = validate_statement(
                parameters.core_module,
                parameters.function_declaration,
                parameters.scope,
                expression.then_statement,
                std::nullopt,
                parameters.declaration_database,
                parameters.temporaries_allocator
            );
            if (!then_statement_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), then_statement_diagnostics.begin(), then_statement_diagnostics.end());

            std::pmr::vector<iris::compiler::Diagnostic> const else_statement_diagnostics = validate_statement(
                parameters.core_module,
                parameters.function_declaration,
                parameters.scope,
                expression.else_statement,
                std::nullopt,
                parameters.declaration_database,
                parameters.temporaries_allocator
            );
            if (!else_statement_diagnostics.empty())
                diagnostics.insert(diagnostics.end(), else_statement_diagnostics.begin(), else_statement_diagnostics.end());

            if (!diagnostics.empty())
                return diagnostics;
        }

        std::optional<iris::Type_reference> const then_type_optional = get_expression_type(
            parameters.core_module.name,
            parameters.function_declaration,
            parameters.scope,
            expression.then_statement,
            std::nullopt,
            parameters.declaration_database
        );

        std::optional<iris::Type_reference> const else_type_optional = get_expression_type(
            parameters.core_module.name,
            parameters.function_declaration,
            parameters.scope,
            expression.else_statement,
            std::nullopt,
            parameters.declaration_database
        );

        if (!are_compatible_types(parameters.declaration_database, then_type_optional, else_type_optional) && !are_pointers_differing_in_mutability(parameters.declaration_database, then_type_optional, else_type_optional) && !are_c_string_and_c_char_pointer(parameters.declaration_database, then_type_optional, else_type_optional) && !find_common_nullable_pointer_type(parameters.declaration_database, then_type_optional, else_type_optional).has_value())
        {
            std::pmr::string const then_type_name = iris::format_type_reference(parameters.core_module.dependencies, then_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);
            std::pmr::string const else_type_name = iris::format_type_reference(parameters.core_module.dependencies, else_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format(
                        "Ternary condition expression requires both branches to be of the same type. Left side type '{}' does not match right side type '{}'.",
                        then_type_name,
                        else_type_name
                    )
                )
            };
        }

        return {};
    }

    static bool is_pointer_expression(
        Validate_expression_parameters const& parameters,
        iris::Expression_index const expression_index
    )
    {
        std::optional<iris::Type_reference> const type = get_expression_type_from_type_info(parameters.expression_types, expression_index);
        if (!type.has_value())
            return false;

        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(parameters.declaration_database, type.value());
        return underlying_type.has_value() && is_pointer(underlying_type.value());
    }

    // An Array_slice or a String_view points at memory it does not own, so its elements are
    // addressable even when the view itself is a temporary.
    static bool is_slice_or_string_view_expression(
        Validate_expression_parameters const& parameters,
        iris::Expression_index const expression_index
    )
    {
        std::optional<iris::Type_reference> const type = get_expression_type_from_type_info(parameters.expression_types, expression_index);
        if (!type.has_value())
            return false;

        std::optional<iris::Type_reference> const underlying_type = get_underlying_type(parameters.declaration_database, type.value());
        return underlying_type.has_value() &&
            (std::holds_alternative<iris::Array_slice_type>(underlying_type->data) || iris::is_string_view_type_reference(underlying_type.value()));
    }

    static bool can_take_address_of_expression(
        Validate_expression_parameters const& parameters,
        iris::Expression const& expression
    )
    {
        iris::Statement const& statement = parameters.statement;

        if (std::holds_alternative<iris::Access_expression>(expression.data))
        {
            iris::Access_expression const& access_expression = std::get<iris::Access_expression>(expression.data);
            iris::Expression const& left_expression = statement.expressions[access_expression.expression.expression_index];
            return can_take_address_of_expression(parameters, left_expression);
        }
        else if (std::holds_alternative<iris::Access_array_expression>(expression.data))
        {
            // p[i] and slice[i] name memory that p or slice points at, whatever expression produced it.
            // A constant array's elements live inside the array, so it must be addressable itself.
            iris::Access_array_expression const& access_expression = std::get<iris::Access_array_expression>(expression.data);
            if (is_pointer_expression(parameters, access_expression.expression) || is_slice_or_string_view_expression(parameters, access_expression.expression))
                return true;

            iris::Expression const& left_expression = statement.expressions[access_expression.expression.expression_index];
            return can_take_address_of_expression(parameters, left_expression);
        }
        else if (std::holds_alternative<iris::Dereference_and_access_expression>(expression.data))
        {
            // p->field names memory that p points at, whatever expression produced p.
            iris::Dereference_and_access_expression const& access_expression = std::get<iris::Dereference_and_access_expression>(expression.data);
            if (is_pointer_expression(parameters, access_expression.expression))
                return true;

            iris::Expression const& left_expression = statement.expressions[access_expression.expression.expression_index];
            return can_take_address_of_expression(parameters, left_expression);
        }
        else if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
        {
            iris::Parenthesis_expression const& parenthesis_expression = std::get<iris::Parenthesis_expression>(expression.data);
            return can_take_address_of_expression(parameters, statement.expressions[parenthesis_expression.expression.expression_index]);
        }
        else if (std::holds_alternative<iris::Unary_expression>(expression.data))
        {
            return std::get<iris::Unary_expression>(expression.data).operation == iris::Unary_operation::Indirection;
        }
        else if (std::holds_alternative<iris::Variable_expression>(expression.data))
        {
            return true;
        }

        return false;
    }

    static bool is_constant_1(iris::Expression const& expression)
    {
        if (std::holds_alternative<iris::Constant_expression>(expression.data))
        {
            iris::Constant_expression const& constant_expression = std::get<iris::Constant_expression>(expression.data);
            return constant_expression.data == "1";
        }

        return false;
    }

    // `move x` ends the use of a whole variable. The compiler cannot follow what is left of a variable, or of
    // memory behind a pointer, after a part of it was moved.
    static std::pmr::vector<iris::compiler::Diagnostic> validate_move_operand(
        Validate_expression_parameters const& parameters,
        iris::Expression_index const operand,
        std::optional<iris::Source_range> const& source_range
    )
    {
        iris::Expression const* expression = &parameters.statement.expressions[operand.expression_index];
        while (std::holds_alternative<iris::Parenthesis_expression>(expression->data))
            expression = &parameters.statement.expressions[std::get<iris::Parenthesis_expression>(expression->data).expression.expression_index];

        if (std::holds_alternative<iris::Variable_expression>(expression->data) &&
            find_variable_from_scope(parameters.scope, std::get<iris::Variable_expression>(expression->data).name) != nullptr)
            return {};

        return
        {
            create_error_diagnostic(
                parameters.core_module.source_file_path,
                source_range,
                "'move' takes a local variable or a parameter. To move something out of a member, an element, a global or memory behind a pointer, use 'take(&place)' from 'iris.memory'."
            )
        };
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_unary_expression(
        Validate_expression_parameters const& parameters,
        iris::Unary_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        std::optional<iris::Type_reference> const& operand_type_optional = get_expression_type_from_type_info(parameters.expression_types, expression.expression);

        if (!operand_type_optional.has_value())
            return {}; // TODO error

        std::optional<iris::Type_reference> const type_optional = get_underlying_type(parameters.declaration_database, operand_type_optional.value());
        if (!type_optional.has_value())
            return {}; // TODO error
        
        iris::Type_reference const& type = type_optional.value();

        if (expression.operation == Unary_operation::Move)
            return validate_move_operand(parameters, expression.expression, source_range);

        if (is_simd_type_reference(type) || is_simd_mask_type_reference(type))
        {
            std::optional<iris::Type_reference> const element_type = get_simd_element_type(type);
            std::optional<iris::Type_reference> const underlying_element_type = element_type.has_value() ? get_underlying_type(parameters.declaration_database, element_type.value()) : std::nullopt;
            bool const is_mask = is_simd_mask_type_reference(type);

            auto const create_error = [&](std::string message) -> std::pmr::vector<iris::compiler::Diagnostic>
            {
                return { create_error_diagnostic(parameters.core_module.source_file_path, source_range, std::move(message)) };
            };

            switch (expression.operation)
            {
            case Unary_operation::Not:
                if (!is_mask)
                    return create_error("Unary operation '!' can only be applied to Simd_mask values. Use '~' to flip the bits of integer lanes.");
                return {};
            case Unary_operation::Bitwise_not:
                if (!is_mask && !(underlying_element_type.has_value() && is_integer(underlying_element_type.value())))
                    return create_error("Unary operation '~' can only be applied to Simd values with integer lanes and to Simd_mask values.");
                return {};
            case Unary_operation::Minus:
                if (is_mask || !underlying_element_type.has_value() || !(is_floating_point(underlying_element_type.value()) || is_signed_integer(underlying_element_type.value())))
                    return create_error("Unary operation '-' can only be applied to Simd values with signed integer or floating point lanes.");
                return {};
            case Unary_operation::Pre_increment:
            case Unary_operation::Post_increment:
            case Unary_operation::Pre_decrement:
            case Unary_operation::Post_decrement:
                return create_error("Increment and decrement cannot be applied to Simd or Simd_mask values. Add or subtract a vector instead.");
            default:
                break;
            }
        }

        switch (expression.operation)
        {
            case Unary_operation::Not:
            {
                if (!is_bool(type) && !is_c_bool(type))
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            create_sub_source_range(source_range, 0, 1),
                            std::format(
                                "Cannot apply unary operation '{}' to expression.",
                                iris::unary_operation_symbol_to_string(expression.operation)
                            )
                        )
                    };
                }
                break;
            }
            case Unary_operation::Bitwise_not:
            {
                if (!is_integer(type) && !is_byte(type))
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            create_sub_source_range(source_range, 0, 1),
                            std::format(
                                "Cannot apply unary operation '{}' to expression.",
                                iris::unary_operation_symbol_to_string(expression.operation)
                            )
                        )
                    };
                }
                break;
            }
            case Unary_operation::Minus:
            {
                if (!is_integer(type) && !is_floating_point(type) && !is_decimal(type))
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            create_sub_source_range(source_range, 0, 1),
                            std::format(
                                "Cannot apply unary operation '{}' to expression.",
                                iris::unary_operation_symbol_to_string(expression.operation)
                            )
                        )
                    };
                }
                else if (is_unsigned_integer(type))
                {
                    iris::Expression const& operand_expression = parameters.statement.expressions[expression.expression.expression_index];
                    if (!is_constant_1(operand_expression))
                    {
                        return
                        {
                            create_error_diagnostic(
                                parameters.core_module.source_file_path,
                                create_sub_source_range(source_range, 0, 1),
                                std::format(
                                    "Cannot apply unary operation '-' to unsigned integer.",
                                    iris::unary_operation_symbol_to_string(expression.operation)
                                )
                            )
                        };
                    }
                }
                break;
            }
            case Unary_operation::Indirection:
            {
                if (std::optional<iris::Type_reference> const optional_type = get_optional_pointer_type(parameters, expression.expression); optional_type.has_value())
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            create_sub_source_range(source_range, 0, 1),
                            std::format(
                                "Cannot dereference '{}', which may be null. Test '.has_value' and use '*x.value'.",
                                iris::format_type_reference(parameters.core_module.dependencies, optional_type, parameters.temporaries_allocator, parameters.temporaries_allocator)
                            )
                        )
                    };
                }

                if (!is_non_void_pointer(type))
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            create_sub_source_range(source_range, 0, 1),
                            std::format(
                                "Cannot apply unary operation '{}' to expression.",
                                iris::unary_operation_symbol_to_string(expression.operation)
                            )
                        )
                    };
                }
                break;
            }
            case Unary_operation::Address_of:
            {
                Expression const& operand_expression = parameters.statement.expressions[expression.expression.expression_index];
                bool const can_take_adress = can_take_address_of_expression(parameters, operand_expression);
                if (!can_take_adress)
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            create_sub_source_range(source_range, 0, 1),
                            std::format(
                                "Cannot apply unary operation '{}' to expression.",
                                iris::unary_operation_symbol_to_string(expression.operation)
                            )
                        )
                    };
                }
                else if (is_macro_global_variable(parameters.core_module.name, operand_expression, parameters.declaration_database))
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            create_sub_source_range(source_range, 0, 1),
                            "Cannot take address of a global macro."
                        )
                    };
                }

                if (is_tag_of_tagged_union(parameters, expression.expression))
                {
                    return
                    {
                        create_error_diagnostic(
                            parameters.core_module.source_file_path,
                            source_range,
                            "Cannot take the address of the tag of a tagged union. Copy the tag instead."
                        )
                    };
                }
                break;
            }
            default:
                break;
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_variable_declaration_expression(
        Validate_expression_parameters const& parameters,
        iris::Variable_declaration_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        Variable const* const variable = find_variable_from_scope(
            parameters.scope,
            expression.name
        );
        if (variable != nullptr)
        {
            std::optional<iris::Source_range> const& name_source_range = create_sub_source_range(
                source_range,
                expression.is_mutable ? 8 : 4,
                expression.name.size()
            );

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    name_source_range,
                    std::format("Duplicate variable name '{}'.", expression.name)
                )
            };
        }

        std::optional<iris::Type_reference> const& type_optional = get_expression_type_from_type_info(parameters.expression_types, expression.right_hand_side);
        if (!type_optional.has_value())
        {
            iris::Expression const& right_hand_side = parameters.statement.expressions[expression.right_hand_side.expression_index];

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    right_hand_side.source_range,
                    std::format("Cannot assign expression of type 'void' to variable '{}'.", expression.name)
                )
            };
        }

        iris::Expression const& right_hand_side = parameters.statement.expressions[expression.right_hand_side.expression_index];
        if (std::holds_alternative<iris::Reflection_expression>(right_hand_side.data))
        {
            iris::Reflection_expression const& reflection_expression = std::get<iris::Reflection_expression>(right_hand_side.data);
            if (reflection_expression.name == "type_of")
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        right_hand_side.source_range,
                        std::format("Cannot assign expression 'type_of' to variable '{}'.", expression.name)
                    )
                };
            }
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_variable_declaration_with_type_expression(
        Validate_expression_parameters const& parameters,
        iris::Variable_declaration_with_type_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        Variable const* const variable = find_variable_from_scope(
            parameters.scope,
            expression.name
        );
        if (variable != nullptr)
        {
            std::optional<iris::Source_range> const& name_source_range = create_sub_source_range(
                source_range,
                expression.is_mutable ? 8 : 4,
                expression.name.size()
            );

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    name_source_range,
                    std::format("Duplicate variable name '{}'.", expression.name)
                )
            };
        }
        
        iris::Expression const& right_hand_side = parameters.statement.expressions[expression.right_hand_side.expression_index];
        std::optional<iris::Type_reference> const type_optional = iris::get_variable_declaration_with_type_expression_type(parameters.statement, expression);
        if (!type_optional.has_value())
        {
            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format("Invalid declared type expression for variable '{}'.", expression.name)
                )
            };
        }

        iris::Type_reference const& type = type_optional.value();

        iris::Type_reference const underlying_type = resolve_array_alias(parameters.declaration_database, type);

        if (
            std::holds_alternative<iris::Instantiate_expression>(right_hand_side.data) &&
            !std::holds_alternative<iris::Array_slice_type>(underlying_type.data) &&
            !iris::is_string_view_type_reference(underlying_type) &&
            !std::holds_alternative<iris::Optional_type>(underlying_type.data) &&
            !std::holds_alternative<iris::Fixed_capacity_array_type>(underlying_type.data) &&
            !std::holds_alternative<iris::Soa_array_type>(underlying_type.data) &&
            !std::holds_alternative<iris::Soa_array_view_type>(underlying_type.data) &&
            !std::holds_alternative<iris::Constant_array_type>(underlying_type.data) &&
            !std::holds_alternative<iris::Simd_type>(underlying_type.data) &&
            !std::holds_alternative<iris::Simd_mask_type>(underlying_type.data) &&
            !is_integer(underlying_type) && !is_floating_point(underlying_type) &&
            !is_bool(underlying_type) && !is_c_bool(underlying_type) && !is_byte(underlying_type) && !is_decimal(underlying_type) &&
            !is_pointer(underlying_type) && !is_null_pointer_type(underlying_type) && !is_function_pointer(underlying_type)
        )
        {
            std::optional<Declaration> const declaration_optional = find_underlying_declaration(parameters.declaration_database, type);
            if (!declaration_optional.has_value() || (!std::holds_alternative<iris::Struct_declaration const*>(declaration_optional->data) && !std::holds_alternative<iris::Union_declaration const*>(declaration_optional->data) && !std::holds_alternative<iris::Tagged_union_declaration const*>(declaration_optional->data) && !std::holds_alternative<iris::Type_constructor const*>(declaration_optional->data) && !std::holds_alternative<iris::Enum_declaration const*>(declaration_optional->data)))
            {
                return
                {
                    create_error_diagnostic(
                        parameters.core_module.source_file_path,
                        right_hand_side.source_range,
                        std::format(
                            "Cannot assign expression of type '{}' to variable '{}'. Expected struct or union type.",
                            iris::format_type_reference(parameters.core_module.dependencies, type, parameters.temporaries_allocator, parameters.temporaries_allocator),
                            expression.name
                        )
                    )
                };
            }
        }
        else
        {
            std::optional<iris::Type_reference> const& right_hand_side_type = get_expression_type(
                parameters.core_module.name,
                parameters.function_declaration,
                parameters.scope,
                parameters.statement,
                right_hand_side,
                type,
                parameters.declaration_database
            );

            if (!can_assign_type(parameters.declaration_database, type, right_hand_side_type))
            {
                std::pmr::string const expected_type_name = iris::format_type_reference(parameters.core_module.dependencies, type, parameters.temporaries_allocator, parameters.temporaries_allocator);
                std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, right_hand_side_type, parameters.temporaries_allocator, parameters.temporaries_allocator);

                return
                {
                    create_error_diagnostic_with_code(
                        parameters.core_module.source_file_path,
                        right_hand_side.source_range,
                        add_c_string_conversion_hint(
                            std::format(
                                "Expression type '{}' does not match expected type '{}'.",
                                provided_type_name,
                                expected_type_name
                            ),
                            parameters.declaration_database,
                            type,
                            right_hand_side_type,
                            find_c_string_buffer_name(parameters, expression.right_hand_side.expression_index)
                        ),
                        Diagnostic_code::Type_mismatch,
                        create_diagnostic_mismatch_type_data(right_hand_side_type, type)
                    )
                };
            }

            std::optional<iris::compiler::Diagnostic> diagnostic = validate_array_to_slice_mutability(
                parameters,
                type,
                expression.right_hand_side,
                right_hand_side.source_range
            );
            if (diagnostic.has_value())
                return { std::move(diagnostic.value()) };
        }

        return {};
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_variable_expression(
        Validate_expression_parameters const& parameters,
        iris::Variable_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        Variable const* const variable = find_variable_from_scope(
            parameters.scope,
            expression.name
        );
        if (variable != nullptr)
            return {};

        if (find_pipeline_from_scope(parameters.scope, expression.name) != nullptr)
        {
            bool const is_callee = std::any_of(
                parameters.statement.expressions.begin(),
                parameters.statement.expressions.end(),
                [&](iris::Expression const& other) -> bool
                {
                    return std::holds_alternative<iris::Call_expression>(other.data) &&
                        std::get<iris::Call_expression>(other.data).expression.expression_index == parameters.expression_index;
                }
            );
            if (is_callee)
                return {};

            bool const is_sink_object = std::any_of(
                parameters.statement.expressions.begin(),
                parameters.statement.expressions.end(),
                [&](iris::Expression const& other) -> bool
                {
                    std::optional<Pipeline_sink_call> const sink_call = get_pipeline_sink_call(parameters.scope, parameters.statement, other);
                    return sink_call.has_value() && sink_call->is_on_pipeline_name && sink_call->pipeline_call.expression_index == parameters.expression_index;
                }
            );
            if (is_sink_object)
                return {};

            return
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    source_range,
                    std::format("Pipeline '{}' is not a value. It can only be called and consumed by a sink.", expression.name)
                )
            };
        }

        std::optional<Declaration> const declaration_optional = find_declaration(
            parameters.declaration_database,
            parameters.core_module.name,
            expression.name
        );
        if (declaration_optional.has_value())
            return {};

        Import_module_with_alias const* const import_alias = find_import_module_with_alias(
            parameters.core_module.dependencies,
            expression.name
        );
        if (import_alias != nullptr)
            return {};

        if (is_builtin_function_name(expression.name))
            return {};

        if (expression.name == "Type_kind")
            return {};

        return
        {
            create_error_diagnostic(
                parameters.core_module.source_file_path,
                source_range,
                std::format("Variable '{}' does not exist.", expression.name)
            )
        };
    }

    std::pmr::vector<iris::compiler::Diagnostic> validate_while_loop_expression(
        Validate_expression_parameters const& parameters,
        iris::While_loop_expression const& expression,
        std::optional<iris::Source_range> const& source_range
    )
    {
        {
            std::pmr::vector<iris::compiler::Diagnostic> const condition_statement_diagnostics = validate_statement(
                parameters.core_module,
                parameters.function_declaration,
                parameters.scope,
                expression.condition,
                std::nullopt,
                parameters.declaration_database,
                parameters.temporaries_allocator
            );
            if (!condition_statement_diagnostics.empty())
                return condition_statement_diagnostics;
        }

        std::optional<iris::Type_reference> const condition_type_optional = get_expression_type(
            parameters.core_module.name,
            parameters.function_declaration,
            parameters.scope,
            expression.condition,
            std::nullopt,
            parameters.declaration_database
        );

        if (!condition_type_optional.has_value() || (!is_bool(condition_type_optional.value()) && !is_c_bool(condition_type_optional.value())))
        {
            std::pmr::string const provided_type_name = iris::format_type_reference(parameters.core_module.dependencies, condition_type_optional, parameters.temporaries_allocator, parameters.temporaries_allocator);

            return 
            {
                create_error_diagnostic(
                    parameters.core_module.source_file_path,
                    get_statement_source_range(expression.condition),
                    std::format(
                        "Expression type '{}' does not match expected type 'Bool'.",
                        provided_type_name
                    )
                )
            };
        }

        {
            Scope new_scope = parameters.scope;
            new_scope.blocks.push_back(&expression);

            std::pmr::vector<iris::compiler::Diagnostic> const statements_diagnostics = validate_statements(
                parameters.core_module,
                parameters.function_declaration,
                new_scope,
                expression.then_statements,
                parameters.declaration_database,
                parameters.temporaries_allocator
            );
            if (!statements_diagnostics.empty())
                return statements_diagnostics;
        }

        return {};
    }

    std::optional<iris::Type_reference> get_expected_expression_type(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        Declaration_database const& declaration_database,
        iris::Statement const& statement,
        std::optional<iris::Type_reference> const expected_statement_type,
        std::size_t const expression_index
    )
    {
        if (expression_index >= statement.expressions.size())
            return expected_statement_type;

        // The statement's expected type is also what its operands are expected to be, which is how
        // literals get their type. A lambda literal nested inside the statement, though, is typed by
        // where it sits (a call argument, a fold function, a typed declaration), and only falls back
        // to the statement's type when nothing there gives one.
        bool const is_nested_lambda =
            expression_index != 0 &&
            std::holds_alternative<iris::Lambda_expression>(statement.expressions[expression_index].data);

        // So is a nested `{ ... }` or `[...]`: in `{ inner: { x: 1 } }` the inner one is a member.
        bool const is_nested_literal =
            expression_index != 0 &&
            (std::holds_alternative<iris::Instantiate_expression>(statement.expressions[expression_index].data) ||
             std::holds_alternative<iris::Constant_array_expression>(statement.expressions[expression_index].data));

        if (expected_statement_type.has_value() && is_nested_literal)
        {
            std::optional<iris::Type_reference> literal_type = get_type_to_instantiate(
                module_name,
                function_declaration,
                scope,
                statement,
                statement.expressions[expression_index],
                expected_statement_type,
                declaration_database
            );
            if (literal_type.has_value())
                return literal_type;
        }

        if (expected_statement_type.has_value() && !is_nested_lambda)
            return expected_statement_type.value();

        if (expression_index == 1)
        {
            iris::Expression const& expression = statement.expressions[0];
            if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
            {
                iris::Variable_declaration_with_type_expression const& data = std::get<iris::Variable_declaration_with_type_expression>(expression.data);
                return iris::get_variable_declaration_with_type_expression_type(statement, data);
            }
        }

        if (!std::holds_alternative<iris::Lambda_expression>(statement.expressions[expression_index].data))
            return std::nullopt;

        for (iris::Expression const& expression : statement.expressions)
        {
            // var x: T = <lambda>: the declared type. The right hand side is not always at
            // index 1, so the rule above does not always reach it.
            if (std::holds_alternative<iris::Variable_declaration_with_type_expression>(expression.data))
            {
                iris::Variable_declaration_with_type_expression const& data = std::get<iris::Variable_declaration_with_type_expression>(expression.data);
                if (data.right_hand_side.expression_index == expression_index)
                    return iris::get_variable_declaration_with_type_expression_type(statement, data);
            }

            // return <lambda>: the enclosing function's first output type.
            if (function_declaration != nullptr && std::holds_alternative<iris::Return_expression>(expression.data))
            {
                iris::Return_expression const& data = std::get<iris::Return_expression>(expression.data);
                if (data.expression.has_value()
                    && data.expression->expression_index == expression_index
                    && !function_declaration->type.output_parameter_types.empty())
                {
                    return function_declaration->type.output_parameter_types[0];
                }
            }

            // f(..., <lambda>, ...): the matching input parameter type of the callee.
            if (std::holds_alternative<iris::Call_expression>(expression.data))
            {
                iris::Call_expression const& data = std::get<iris::Call_expression>(expression.data);

                // p(inputs).fold(init, <lambda>): (type of init, element type) -> type of init.
                if (data.arguments.size() == 2 && data.arguments[1].expression_index == expression_index)
                {
                    std::optional<Pipeline_sink_call> const sink_call = get_pipeline_sink_call(scope, statement, expression);
                    if (sink_call.has_value() && sink_call->sink_name == "fold")
                        return get_pipeline_fold_lambda_type(module_name, function_declaration, scope, statement, sink_call.value(), declaration_database);
                }

                // p(inputs).min_by(<lambda>): (element type) -> key type.
                if (data.arguments.size() == 1 && data.arguments[0].expression_index == expression_index)
                {
                    std::optional<Pipeline_sink_call> const sink_call = get_pipeline_sink_call(scope, statement, expression);
                    if (sink_call.has_value() && is_pipeline_key_sink_name(sink_call->sink_name))
                        return get_pipeline_key_lambda_type(module_name, function_declaration, scope, statement, sink_call.value(), declaration_database);
                }

                for (std::size_t argument_index = 0; argument_index < data.arguments.size(); ++argument_index)
                {
                    if (data.arguments[argument_index].expression_index != expression_index)
                        continue;

                    std::optional<iris::Function_type> const function_type = get_function_type_to_call(
                        module_name,
                        scope,
                        statement,
                        statement.expressions[data.expression.expression_index],
                        declaration_database
                    );

                    if (function_type.has_value() && argument_index < function_type->input_parameter_types.size())
                        return function_type->input_parameter_types[argument_index];
                }
            }
        }

        return expected_statement_type;
    }

    std::pmr::vector<std::optional<Type_info>> calculate_expression_type_infos_of_statement(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        std::optional<iris::Type_reference> const expected_statement_type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<std::optional<Type_info>> expression_types{temporaries_allocator};
        expression_types.resize(statement.expressions.size(), std::nullopt);

        for (std::size_t expression_index = 0; expression_index < statement.expressions.size(); ++expression_index)
        {
            iris::Expression const& expression = statement.expressions[expression_index];
            std::optional<iris::Type_reference> const expected_expression_type = get_expected_expression_type(
                module_name,
                function_declaration,
                scope,
                declaration_database,
                statement,
                expected_statement_type,
                expression_index
            );
            
            expression_types[expression_index] = get_expression_type_info(
                module_name,
                function_declaration,
                scope,
                statement,
                expression,
                expected_expression_type,
                declaration_database
            );
        }

        return expression_types;
    }

    std::pmr::vector<std::optional<iris::Type_reference>> calculate_expression_types_of_statement(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope const& scope,
        iris::Statement const& statement,
        std::optional<iris::Type_reference> const expected_statement_type,
        Declaration_database const& declaration_database,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<std::optional<iris::Type_reference>> expression_types{temporaries_allocator};
        expression_types.resize(statement.expressions.size(), std::nullopt);

        for (std::size_t expression_index = 0; expression_index < statement.expressions.size(); ++expression_index)
        {
            iris::Expression const& expression = statement.expressions[expression_index];
            
            expression_types[expression_index] = get_expression_type(
                module_name,
                function_declaration,
                scope,
                statement,
                expression,
                expected_statement_type,
                declaration_database
            );
        }

        return expression_types;
    }

    std::optional<iris::Type_reference> get_expression_type_from_type_info(
        std::span<std::optional<Type_info> const> const type_infos,
        std::uint64_t const expression_index
    )
    {
        if (expression_index >= type_infos.size())
            return std::nullopt;

        std::optional<Type_info> const& type_info = type_infos[expression_index];
        if (!type_info.has_value())
            return std::nullopt;
        
        return type_info->type;
    }

    std::optional<iris::Type_reference> get_expression_type_from_type_info(
        std::span<std::optional<Type_info> const> const type_infos,
        iris::Expression_index const expression_index
    )
    {
        return get_expression_type_from_type_info(type_infos, expression_index.expression_index);
    }

    std::optional<iris::Type_reference> get_expression_type_from_type_info_from_call_arguments(
        std::span<std::optional<Type_info> const> const type_infos,
        std::uint64_t const expression_index,
        bool const take_address_of
    )
    {
        if (expression_index >= type_infos.size())
            return std::nullopt;

        std::optional<Type_info> const& type_info = type_infos[expression_index];
        if (!type_info.has_value())
            return std::nullopt;
        
        if (take_address_of)
            return create_pointer_type_type_reference({type_info->type}, type_info->is_mutable);
        
        return type_info->type;
    }


    bool is_computable_at_compile_time(
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expression_type,
        Validate_expression_parameters const& parameters
    )
    {
        return is_computable_at_compile_time(
            parameters.core_module,
            parameters.scope,
            parameters.statement,
            expression,
            expression_type,
            parameters.expression_types,
            parameters.declaration_database
        );
    }

    bool is_computable_at_compile_time(
        iris::Module const& core_module,
        iris::compiler::Scope const& scope,
        iris::Statement const& statement,
        std::span<std::optional<Type_info> const> const expression_types,
        Declaration_database const& declaration_database
    )
    {
        if (statement.expressions.empty())
            return true;

        iris::Expression const& expression = statement.expressions[0];
        std::optional<Type_info> const& expression_type = expression_types[0];

        return is_computable_at_compile_time(
            core_module,
            scope,
            statement,
            expression,
            expression_type.has_value() ? std::optional<iris::Type_reference>{expression_type->type} : std::optional<iris::Type_reference>{std::nullopt},
            expression_types,
            declaration_database
        );
    }

    bool is_computable_at_compile_time(
        iris::Module const& core_module,
        iris::compiler::Scope const& scope,
        iris::Statement const& statement,
        iris::Expression_index const& expression_index,
        std::span<std::optional<Type_info> const> const expression_types,
        Declaration_database const& declaration_database
    )
    {
        iris::Expression const& expression = statement.expressions[expression_index.expression_index];
        std::optional<Type_info> const& expression_type = expression_types[expression_index.expression_index];

        return is_computable_at_compile_time(
            core_module,
            scope,
            statement,
            expression,
            expression_type.has_value() ? std::optional<iris::Type_reference>{expression_type->type} : std::optional<iris::Type_reference>{std::nullopt},
            expression_types,
            declaration_database
        );
    }

    static bool is_declaration_value_computable_at_compile_time(Declaration const& declaration)
    {
        if (std::holds_alternative<iris::Enum_declaration const*>(declaration.data))
        {
            return true;
        }
        else if (std::holds_alternative<iris::Global_variable_declaration const*>(declaration.data))
        {
            iris::Global_variable_declaration const& global_variable_declaration = *std::get<iris::Global_variable_declaration const*>(declaration.data);
            return global_variable_declaration.global_type != Global_variable_type::Mutable;
        }
        else if (std::holds_alternative<iris::Function_declaration const*>(declaration.data))
        {
            return true;
        }

        return false;
    }

    bool is_computable_at_compile_time(
        iris::Module const& core_module,
        iris::compiler::Scope const& scope,
        iris::Statement const& statement,
        iris::Expression const& expression,
        std::optional<iris::Type_reference> const& expression_type,
        std::span<std::optional<Type_info> const> const expression_types,
        Declaration_database const& declaration_database
    )
    {
        if (std::holds_alternative<iris::Access_expression>(expression.data))
        {
            iris::Access_expression const& access_expression = std::get<iris::Access_expression>(expression.data);

            if (expression_type.has_value())
            {
                std::optional<iris::Type_reference> const left_hand_side_type = get_expression_type_from_type_info(expression_types, access_expression.expression);
                if (left_hand_side_type.has_value() && find_tagged_union(declaration_database, left_hand_side_type.value()) != nullptr)
                    return is_tagged_union_type_name(declaration_database, core_module.name, scope, statement, access_expression.expression);

                if (is_enum_type(declaration_database, expression_type.value()))
                    return true;

                iris::Expression const& left_hand_side = statement.expressions[access_expression.expression.expression_index];

                if (std::holds_alternative<iris::Variable_expression>(left_hand_side.data))
                {
                    iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(left_hand_side.data);

                    std::optional<Declaration> const declaration = find_declaration_using_import_alias(
                        declaration_database,
                        core_module.name,
                        variable_expression.name,
                        access_expression.member_name
                    );
                    if (declaration.has_value())
                        return is_declaration_value_computable_at_compile_time(declaration.value());
                }
            }
        }
        else if (std::holds_alternative<iris::Binary_expression>(expression.data))
        {
            iris::Binary_expression const& binary_expression = std::get<iris::Binary_expression>(expression.data);

            bool const is_lhs_compile_time = is_computable_at_compile_time(
                core_module,
                scope,
                statement,
                binary_expression.left_hand_side,
                expression_types,
                declaration_database
            );
            if (!is_lhs_compile_time)
                return false;

            bool const is_rhs_compile_time = is_computable_at_compile_time(
                core_module,
                scope,
                statement,
                binary_expression.right_hand_side,
                expression_types,
                declaration_database
            );
            if (!is_rhs_compile_time)
                return false;

            return true;
        }
        else if (std::holds_alternative<iris::Cast_expression>(expression.data))
        {
            return true;
        }
        else if (std::holds_alternative<iris::Constant_expression>(expression.data))
        {
            return true;
        }
        else if (std::holds_alternative<iris::Constant_array_expression>(expression.data))
        {
            iris::Constant_array_expression const& constant_array_expression = std::get<iris::Constant_array_expression>(expression.data);

            for (iris::Statement const& element : constant_array_expression.array_data)
            {
                // An element is a statement of its own, so `expression_types` does not describe it.
                std::pmr::vector<std::optional<Type_info>> const element_expression_types = calculate_expression_type_infos_of_statement(
                    core_module.name,
                    nullptr,
                    scope,
                    element,
                    std::nullopt,
                    declaration_database,
                    {}
                );

                bool const is_compile_time = is_computable_at_compile_time(
                    core_module,
                    scope,
                    element,
                    element_expression_types,
                    declaration_database
                );
                if (!is_compile_time)
                    return false;
            }

            return true;
        }
        else if (std::holds_alternative<iris::Null_pointer_expression>(expression.data))
        {
            return true;
        }
        else if (std::holds_alternative<iris::Reflection_expression>(expression.data))
        {
            return true;
        }
        else if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
        {
            iris::Parenthesis_expression const& parenthesis_expression = std::get<iris::Parenthesis_expression>(expression.data);

            return is_computable_at_compile_time(
                core_module,
                scope,
                statement,
                parenthesis_expression.expression,
                expression_types,
                declaration_database
            );
        }
        else if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
        {
            iris::Instantiate_expression const& instantiate_expression = std::get<iris::Instantiate_expression>(expression.data);

            for (iris::Instantiate_member_value_pair const& pair : instantiate_expression.members)
            {
                bool const is_compile_time = is_computable_at_compile_time(
                    core_module,
                    scope,
                    statement,
                    pair.value,
                    expression_types,
                    declaration_database
                );

                if (!is_compile_time)
                    return false;
            }

            return true;
        }
        else if (std::holds_alternative<iris::Instance_call_expression>(expression.data))
        {
            iris::Instance_call_expression const& instance_call_expression = std::get<iris::Instance_call_expression>(expression.data);
            iris::Expression const& left_hand_side = statement.expressions[instance_call_expression.left_hand_side.expression_index];

            if (std::holds_alternative<iris::Variable_expression>(left_hand_side.data))
            {
                iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(left_hand_side.data);
                std::optional<Declaration> const declaration = find_declaration(
                    declaration_database,
                    core_module.name,
                    variable_expression.name
                );

                if (declaration.has_value() && std::holds_alternative<iris::Function_constructor const*>(declaration->data))
                    return true;
            }
            else if (std::holds_alternative<iris::Access_expression>(left_hand_side.data))
            {
                iris::Access_expression const& access_expression = std::get<iris::Access_expression>(left_hand_side.data);
                iris::Expression const& module_alias = statement.expressions[access_expression.expression.expression_index];
                if (std::holds_alternative<iris::Variable_expression>(module_alias.data))
                {
                    iris::Variable_expression const& alias_variable = std::get<iris::Variable_expression>(module_alias.data);
                    std::optional<Declaration> const declaration = find_declaration_using_import_alias(
                        declaration_database,
                        core_module.name,
                        alias_variable.name,
                        access_expression.member_name
                    );

                    if (declaration.has_value() && std::holds_alternative<iris::Function_constructor const*>(declaration->data))
                        return true;
                }
            }

            return false;
        }
        else if (std::holds_alternative<iris::Unary_expression>(expression.data))
        {
            iris::Unary_expression const& unary_expression = std::get<iris::Unary_expression>(expression.data);

            switch (unary_expression.operation)
            {
                case iris::Unary_operation::Pre_increment:
                case iris::Unary_operation::Post_increment:
                case iris::Unary_operation::Pre_decrement:
                case iris::Unary_operation::Post_decrement:
                case iris::Unary_operation::Indirection:
                case iris::Unary_operation::Address_of:
                    return false;
                default:
                    break;
            }

            return is_computable_at_compile_time(
                core_module,
                scope,
                statement,
                statement.expressions[unary_expression.expression.expression_index],
                expression_type,
                expression_types,
                declaration_database
            );
        }
        else if (std::holds_alternative<iris::Variable_expression>(expression.data))
        {
            iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(expression.data);
            Variable const* const variable = find_variable_from_scope(scope, variable_expression.name);
            if (variable != nullptr)
                return variable->is_compile_time;

            std::optional<Declaration> const declaration = find_declaration(
                declaration_database,
                core_module.name,
                variable_expression.name
            );

            if (declaration.has_value())
                return is_declaration_value_computable_at_compile_time(declaration.value());
            
            return false;
        }

        return false;
    }

    Global_variable_declaration const* get_global_variable(
        std::string_view const current_module_name,
        iris::Expression const& expression,
        Declaration_database const& declaration_database
    )
    {
        // TODO can also be access expression

        if (std::holds_alternative<iris::Variable_expression>(expression.data))
        {
            iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(expression.data);

            std::optional<Declaration> const declaration = find_underlying_declaration(
                declaration_database,
                current_module_name,
                variable_expression.name
            );
            if (!declaration.has_value())
                return nullptr;

            if (std::holds_alternative<Global_variable_declaration const*>(declaration->data))
            {
                return std::get<Global_variable_declaration const*>(declaration->data);
            }
        }

        return nullptr;
    }

    bool is_constant_global_variable(
        std::string_view const current_module_name,
        iris::Expression const& expression,
        Declaration_database const& declaration_database
    )
    {
        Global_variable_declaration const* const global_variable = get_global_variable(
            current_module_name,
            expression,
            declaration_database
        );
        if (global_variable == nullptr)
            return false;

        return global_variable->global_type == iris::Global_variable_type::Constant;
    }

    bool is_mutable_global_variable(
        std::string_view const current_module_name,
        iris::Expression const& expression,
        Declaration_database const& declaration_database
    )
    {
        Global_variable_declaration const* const global_variable = get_global_variable(
            current_module_name,
            expression,
            declaration_database
        );
        if (global_variable == nullptr)
            return false;

        return global_variable->global_type == iris::Global_variable_type::Mutable;
    }

    bool is_macro_global_variable(
        std::string_view const current_module_name,
        iris::Expression const& expression,
        Declaration_database const& declaration_database
    )
    {
        Global_variable_declaration const* const global_variable = get_global_variable(
            current_module_name,
            expression,
            declaration_database
        );
        if (global_variable == nullptr)
            return false;

        return global_variable->global_type == iris::Global_variable_type::Macro;
    }

    std::optional<iris::Source_range> get_statement_source_range(
        iris::Statement const& statement
    )
    {
        if (statement.expressions.empty())
            return std::nullopt;

        iris::Expression const& first_expression = statement.expressions.front();
        return first_expression.source_range;
    }

    std::optional<iris::Source_range> create_source_range_from_source_location(
        std::optional<iris::Source_location> const& source_location,
        std::uint32_t const count
    )
    {
        if (!source_location.has_value())
            return std::nullopt;

        return iris::Source_range
        {
            .start =
            {
                .line = source_location->line,
                .column = source_location->column
            },
            .end = 
            {
                .line = source_location->line,
                .column = source_location->column + count
            }
        };
    }

    std::optional<iris::Source_range> create_source_range_from_source_location(
        std::optional<iris::Source_range_location> const& source_location,
        std::uint32_t const count
    )
    {
        if (!source_location.has_value())
            return std::nullopt;

        return iris::Source_range
        {
            .start =
            {
                .line = source_location->range.start.line,
                .column = source_location->range.start.column
            },
            .end = 
            {
                .line = source_location->range.start.line,
                .column = source_location->range.start.column + count
            }
        };
    }

    std::optional<iris::Source_range> create_source_range_from_source_position(
        std::optional<iris::Source_position> const& source_position,
        std::uint32_t const count
    )
    {
        if (!source_position.has_value())
            return std::nullopt;

        return iris::Source_range
        {
            .start =
            {
                .line = source_position->line,
                .column = source_position->column
            },
            .end = 
            {
                .line = source_position->line,
                .column = source_position->column + count
            }
        };
    }

    std::optional<Expression_index> get_implicit_first_call_argument_auxiliary(
        iris::Expression_index const& left_side_access_expression_index,
        iris::Expression const& left_side_access_expression,
        std::string_view const access_expression_member_name,
        bool const dereference,
        Scope const& scope,
        Declaration_database const& declaration_database
    )
    {
        if (std::holds_alternative<iris::Variable_expression>(left_side_access_expression.data))
        {
            iris::Variable_expression const& variable_expression = std::get<iris::Variable_expression>(left_side_access_expression.data);

            Variable const* const variable = find_variable_from_scope(
                scope,
                variable_expression.name
            );
            if (variable != nullptr)
            {
                std::optional<Type_reference> declaration_type_optional =
                    dereference ?
                    (is_non_void_pointer(variable->type) ? remove_pointer(variable->type) : std::nullopt) :
                    std::optional<Type_reference>{variable->type};

                if (declaration_type_optional.has_value())
                {
                    std::optional<Declaration> const declaration = find_underlying_declaration(
                        declaration_database,
                        declaration_type_optional.value()
                    );
                    if (declaration.has_value())
                    {
                        if (std::holds_alternative<Struct_declaration const*>(declaration->data))
                        {
                            Struct_declaration const& struct_declaration = *std::get<Struct_declaration const*>(declaration->data);

                            auto const member_location = std::find(
                                struct_declaration.member_names.begin(),
                                struct_declaration.member_names.end(),
                                access_expression_member_name
                            );

                            if (member_location != struct_declaration.member_names.end())
                                return std::nullopt;

                            return left_side_access_expression_index;
                        }    
                    }
                }
            }
        }

        return std::nullopt;
    }

    std::optional<Implicit_argument> get_implicit_first_call_argument(
        iris::Statement const& statement,
        iris::Call_expression const& expression,
        Scope const& scope,
        Declaration_database const& declaration_database
    )
    {
        iris::Expression const& left_side_expression = statement.expressions[expression.expression.expression_index];

        if (std::holds_alternative<iris::Access_expression>(left_side_expression.data))
        {
            iris::Access_expression const& access_expression = std::get<iris::Access_expression>(left_side_expression.data);
            iris::Expression const& left_side_access_expression = statement.expressions[access_expression.expression.expression_index];

            std::optional<Expression_index> expression_index = get_implicit_first_call_argument_auxiliary(
                access_expression.expression,
                left_side_access_expression,
                access_expression.member_name,
                false,
                scope,
                declaration_database
            );
            if (expression_index.has_value())
            {
                return Implicit_argument
                {
                    .expression = expression_index.value(),
                    .take_address_of = true
                };
            }
        }
        else if (std::holds_alternative<iris::Dereference_and_access_expression>(left_side_expression.data))
        {
            iris::Dereference_and_access_expression const& access_expression = std::get<iris::Dereference_and_access_expression>(left_side_expression.data);
            iris::Expression const& left_side_access_expression = statement.expressions[access_expression.expression.expression_index];

            std::optional<Expression_index> expression_index = get_implicit_first_call_argument_auxiliary(
                access_expression.expression,
                left_side_access_expression,
                access_expression.member_name,
                true,
                scope,
                declaration_database
            );
            if (expression_index.has_value())
            {
                return Implicit_argument
                {
                    .expression = expression_index.value(),
                    .take_address_of = false
                };
            }
        }

        return std::nullopt;
    }

    std::pmr::vector<Expression_index> get_call_aguments(
        iris::Call_expression const& expression,
        std::optional<Implicit_argument> const& implicit_first_argument,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        if (!implicit_first_argument.has_value())
            return std::pmr::vector<Expression_index>{expression.arguments, output_allocator};

        std::pmr::vector<Expression_index> output{output_allocator};
        output.reserve(1 + expression.arguments.size());

        output.push_back(implicit_first_argument->expression);
        output.insert(output.end(), expression.arguments.begin(), expression.arguments.end());

        return output;
    }

    void visit_statements_using_scope_including_lambda_bodies(
        std::string_view const module_name,
        iris::Function_declaration const* const function_declaration,
        Scope& scope,
        std::span<iris::Statement const> const statements,
        Declaration_database const& declaration_database,
        std::function<void(iris::Statement const&, Scope const&)> const& callback
    )
    {
        auto const process_statement = [&](iris::Statement const& statement, Scope const& statement_scope) -> void
        {
            callback(statement, statement_scope);

            for (std::size_t index = 0; index < statement.expressions.size(); ++index)
            {
                iris::Expression const& expression = statement.expressions[index];
                if (!std::holds_alternative<iris::Lambda_expression>(expression.data))
                    continue;

                iris::Lambda_expression const& lambda_expression = std::get<iris::Lambda_expression>(expression.data);

                std::optional<iris::Type_reference> const expected_type = get_expected_expression_type(
                    module_name,
                    function_declaration,
                    statement_scope,
                    declaration_database,
                    statement,
                    std::nullopt,
                    index
                );

                std::optional<Type_info> const type_info = get_expression_type_info(
                    module_name,
                    function_declaration,
                    statement_scope,
                    statement,
                    expression,
                    expected_type,
                    declaration_database
                );
                if (!type_info.has_value())
                    continue;

                std::optional<iris::Lambda_type> const lambda_type = resolve_lambda_type(declaration_database, type_info->type);
                if (!lambda_type.has_value() || lambda_type->input_parameter_types.size() != lambda_expression.parameter_names.size())
                    continue;

                Scope lambda_scope = statement_scope;

                add_parameters_to_scope(
                    lambda_scope,
                    lambda_expression.parameter_names,
                    lambda_type->input_parameter_types,
                    std::nullopt
                );

                iris::Statement const& body = lambda_expression.body;

                visit_statements_using_scope_including_lambda_bodies(
                    module_name,
                    function_declaration,
                    lambda_scope,
                    { &body, 1 },
                    declaration_database,
                    callback
                );
            }
        };

        visit_statements_using_scope(
            module_name,
            function_declaration,
            scope,
            statements,
            declaration_database,
            process_statement
        );
    }
}
