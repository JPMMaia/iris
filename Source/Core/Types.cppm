export module iris.core.types;

import std;

import iris.core;

namespace iris
{
    export Type_reference create_array_slice_type_reference(std::pmr::vector<Type_reference> element_type, bool is_mutable);
    export bool is_array_slice_type_reference(Type_reference const& type);
    export Type_reference create_string_view_type_reference();
    export bool is_string_view_type_reference(Type_reference const& type);
    // A String_view has the layout of an immutable Array_slice::<C_char>, and code generation treats it as one.
    export Type_reference create_string_view_array_slice_type_reference();

    export Type_reference create_bool_type_reference();
    export bool is_bool(Type_reference const& type);
    export bool is_c_bool(Type_reference const& type);

    export Type_reference create_builtin_type_reference(std::pmr::string value);
    export bool is_builtin_type_reference(Type_reference const& type);

    export Type_reference create_constant_array_type_reference(std::pmr::vector<Type_reference> value_type, std::uint64_t size);
    export std::uint64_t get_constant_array_type_size(Type_reference const& type_reference);
    export bool is_constant_array_type_reference(Type_reference const& type);

    export Type_reference create_fixed_capacity_array_type_reference(std::pmr::vector<Type_reference> value_type, std::uint64_t capacity);
    export bool is_fixed_capacity_array_type_reference(Type_reference const& type);
    export std::optional<Type_reference> get_fixed_capacity_array_value_type(Type_reference const& type);
    export std::uint64_t get_fixed_capacity_array_capacity(Type_reference const& type);
    // Maps a Fixed_capacity_array method (push, pop, clear) to the builtin its access is typed as.
    export std::optional<std::string_view> get_fixed_capacity_array_method_builtin_name(std::string_view member_name);

    // Simd::<T> (lane_count unset: the target's native width) and Simd::<T, N>.
    export Type_reference create_simd_type_reference(std::pmr::vector<Type_reference> element_type, std::optional<std::uint64_t> lane_count);
    // Simd_mask::<T> and Simd_mask::<T, N>: the result of lane-wise comparisons on Simd::<T>.
    export Type_reference create_simd_mask_type_reference(std::pmr::vector<Type_reference> element_type, std::optional<std::uint64_t> lane_count);
    export bool is_simd_type_reference(Type_reference const& type);
    export bool is_simd_mask_type_reference(Type_reference const& type);
    // The element type of a Simd or Simd_mask type.
    export std::optional<Type_reference> get_simd_element_type(Type_reference const& type);
    // The lane count written in a Simd or Simd_mask type. Unset when it is the native width.
    export std::optional<std::uint64_t> get_simd_lane_count(Type_reference const& type);
    // The mask with the same element type and width as a Simd type.
    export Type_reference create_simd_mask_type_reference_for(Type_reference const& simd_type);
    // The vector with the same element type and width as a Simd_mask type.
    export Type_reference create_simd_type_reference_for(Type_reference const& simd_mask_type);
    // Lanes are integers (8 to 64 bits) or floating point numbers.
    export bool is_valid_simd_element_type(Type_reference const& type);
    export bool is_valid_simd_lane_count(std::uint64_t lane_count);

    // Type arguments of a Simd builtin call, as in simd_load::<Float32, 4>(...). Both are unset when
    // the call has no type arguments; the lane count is unset for the native width.
    export struct Simd_builtin_type_arguments
    {
        std::optional<Type_reference> element_type;
        std::optional<std::uint64_t> lane_count;
    };

    export struct Simd_builtin_signature
    {
        std::pmr::vector<Type_reference> input_parameter_types;
        std::pmr::vector<std::pmr::string> input_parameter_names;
        std::pmr::vector<Type_reference> output_parameter_types;
    };

    // The parameter and result types of a Simd builtin (simd_load, simd_splat, ...). Without type
    // arguments the lane type is deduced from the arguments and the width is the native one, or
    // the width of the Simd or Simd_mask argument it is deduced from. argument_types are the
    // underlying types of the call arguments, unset where unknown. Returns an error message when
    // the call cannot be typed.
    export std::expected<Simd_builtin_signature, std::pmr::string> get_simd_builtin_signature(
        std::string_view name,
        Simd_builtin_type_arguments const& type_arguments,
        std::span<std::optional<Type_reference> const> argument_types
    );

    export Type_reference create_soa_array_type_reference(std::pmr::vector<Type_reference> value_type, std::uint64_t const size);
    export bool is_soa_array_type_reference(Type_reference const& type);
    export bool is_soa_array_view_type_reference(Type_reference const& type);
    export std::optional<Type_reference> get_soa_element_type(Type_reference const& type);

    export Type_reference create_custom_type_reference(std::string_view module_name, std::string_view name);
    export bool is_custom_type_reference(Type_reference const& type);
    Custom_type_reference fix_custom_type_reference(Custom_type_reference type, Module const& core_module);
    Type_reference fix_custom_type_reference(Type_reference type, Module const& core_module);
    export void fix_custom_type_references(Module& core_module);

    export Type_reference create_function_type_type_reference(Function_type const& function_type, std::pmr::vector<std::pmr::string> input_parameter_names, std::pmr::vector<std::pmr::string> output_parameter_names);
    export std::optional<Type_reference> get_function_output_type_reference(Function_type const& function_type, Module const& core_module);
    export std::optional<Type_reference> get_function_output_type_reference(Type_reference const& type, Module const& core_module);
    export bool is_function_pointer(Type_reference const& type);

    export Type_reference create_lambda_type_type_reference(
        std::pmr::vector<Type_reference> input_parameter_types,
        std::pmr::vector<Type_reference> output_parameter_types
    );
    export bool is_lambda_type(Type_reference const& type);
    export std::optional<Type_reference> get_lambda_output_type_reference(Lambda_type const& lambda_type);

    // Builds the C-ABI struct that represents a lambda value: a function pointer taking the
    // lambda's inputs plus a trailing `user_data`, and the `user_data` pointer itself.
    export Struct_declaration create_lambda_struct_declaration(
        std::pmr::string name,
        std::optional<std::pmr::string> unique_name,
        std::span<Type_reference const> input_parameter_types,
        std::span<Type_reference const> output_parameter_types,
        std::span<std::pmr::string const> input_parameter_names
    );
    export Struct_declaration create_lambda_struct_declaration(Lambda_declaration const& lambda_declaration);
    export std::pmr::vector<Struct_declaration> create_lambda_struct_declarations(std::span<Lambda_declaration const> lambda_declarations);

    export Type_reference create_fundamental_type_type_reference(Fundamental_type const value);
    export bool is_byte(Type_reference const& type);
    export bool is_floating_point(Type_reference const& type);
    export bool is_any_type(Type_reference const& type);
    
    export Type_reference create_c_string_type_reference();
    export bool is_c_string_type_reference(Type_reference const& type);
    export Type_reference create_c_char_pointer_type_reference(bool const is_mutable);
    export bool is_c_string(Type_reference const& type_reference);

    export Type_reference create_integer_type_type_reference(std::uint32_t number_of_bits, bool is_signed);
    export bool is_integer(Type_reference const& type);

    // Reads the text of an integer constant in the same way as the code generation does, which includes
    // hexadecimal numbers. A negative number gives its two's complement.
    export std::optional<std::uint64_t> parse_integer_constant(std::pmr::string const& text);

    export bool is_signed_integer(Type_reference const& type);
    export bool is_unsigned_integer(Type_reference const& type);

    export Type_reference create_decimal_type_reference(std::uint32_t scale);
    export bool is_decimal(Type_reference const& type);
    export std::uint32_t get_decimal_scale(Type_reference const& type);
    export std::uint32_t get_decimal_size_in_bits(std::uint32_t const scale);
    export Type_reference get_decimal_backing_type_reference(std::uint32_t scale);

    export bool is_number_or_c_number(Type_reference const& type);

    export Type_reference create_null_pointer_type_type_reference();
    export bool is_null_pointer_type(Type_reference const& type);

    export Type_reference create_optional_type_reference(std::pmr::vector<Type_reference> value_type);
    export bool is_optional_type_reference(Type_reference const& type);
    export std::optional<Type_reference> get_optional_value_type(Type_reference const& type);
    // True when Optional::<T> is represented as a bare pointer instead of a { value, has_value } record.
    export bool is_optional_represented_as_pointer(Type_reference const& type);

    export Type_reference create_pointer_type_type_reference(std::pmr::vector<Type_reference> element_type, bool const is_mutable);
    export std::optional<Type_reference> remove_pointer(Type_reference const& type);
    export bool is_pointer(Type_reference const& type);
    export bool is_non_void_pointer(Type_reference const& type);
    export bool is_primitive_type(Type_reference const& type);

    export std::optional<Type_reference> get_element_or_pointee_type(Type_reference const& type);

    export std::optional<std::string_view> get_type_module_name(Type_reference const& type);

    export iris::Struct_declaration create_array_slice_type_struct_declaration(std::pmr::vector<Type_reference> const& element_type);
    export iris::Struct_declaration create_optional_type_struct_declaration(std::pmr::vector<Type_reference> const& value_type);

    // Stable, C-identifier-safe record name for one Optional::<T> instantiation. The compiler uses it
    // as the synthetic Clang record name and the C header exporter as the emitted struct name, so the
    // compiled layout and the exported header describe the same type by construction.
    export std::pmr::string mangle_optional_type_name(std::pmr::vector<Type_reference> const& value_type);
    export std::pmr::string mangle_fixed_capacity_array_type_name(std::pmr::vector<Type_reference> const& value_type, std::uint64_t capacity);
    export iris::Struct_declaration create_fixed_capacity_array_type_struct_declaration(std::pmr::vector<Type_reference> const& value_type, std::uint64_t capacity);

    // Returns the synthetic struct declaration that describes the members of a builtin
    // generic type, or nullopt if the type is not one. Member lookup, GEP index computation
    // and member-access validation are then reused from the ordinary struct machinery.
    export std::optional<iris::Struct_declaration> try_get_builtin_struct_declaration(Type_reference const& type_reference);

    // The name of the type inside the names of generated structs, such as `pointer_to_Int32`.
    export std::pmr::string mangle_type_name(Type_reference const& type_reference);

    // Calls the visitor with every Array_slice inside the type, from the outside to the inside. It stops at
    // the names of other declarations, so a type and its C form have the same slices in the same order.
    export void visit_array_slice_types(
        Type_reference& type_reference,
        std::function<void(Array_slice_type&)> const& visitor
    );

    export template <typename Value_t, typename Function_t>
        bool visit_type_references_recursively(
            Value_t const& value,
            Function_t predicate
        );

    export template <typename Function_t>
        bool visit_expressions(
            iris::Expression const& expression,
            iris::Statement const& statement,
            Function_t predicate
        );

    export template <typename Function_t>
        bool visit_expressions(
            iris::Statement const& statement,
            Function_t predicate
        );

    export template <typename Function_t>
        bool visit_expressions(
            std::optional<iris::Statement> const& statement,
            Function_t predicate
        );

    export template <typename Function_t>
        bool visit_expressions(
            std::span<iris::Statement const> const statements,
            Function_t predicate
        );

    export template <typename Function_t>
        bool visit_type_references(
            Type_reference const& type_reference,
            Function_t predicate
        )
    {
        return predicate(type_reference);
    }

    export template <typename Function_t>
        bool visit_type_references_recursively(
            Type_reference const& type_reference,
            Function_t predicate
        )
    {
        bool const done = predicate(type_reference);
        if (done)
            return true;

        if (std::holds_alternative<Array_slice_type>(type_reference.data))
        {
            Array_slice_type const& data = std::get<Array_slice_type>(type_reference.data);
            for (Type_reference const& nested_type_reference : data.element_type)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }

            return false;
        }
        else if (std::holds_alternative<Optional_type>(type_reference.data))
        {
            Optional_type const& data = std::get<Optional_type>(type_reference.data);
            for (Type_reference const& nested_type_reference : data.value_type)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }

            return false;
        }
        else if (std::holds_alternative<Fixed_capacity_array_type>(type_reference.data))
        {
            Fixed_capacity_array_type const& data = std::get<Fixed_capacity_array_type>(type_reference.data);
            for (Type_reference const& nested_type_reference : data.value_type)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }

            return false;
        }
        else if (std::holds_alternative<Simd_type>(type_reference.data))
        {
            Simd_type const& data = std::get<Simd_type>(type_reference.data);
            for (Type_reference const& nested_type_reference : data.element_type)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }

            return false;
        }
        else if (std::holds_alternative<Simd_mask_type>(type_reference.data))
        {
            Simd_mask_type const& data = std::get<Simd_mask_type>(type_reference.data);
            for (Type_reference const& nested_type_reference : data.element_type)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }

            return false;
        }
        else if (std::holds_alternative<Builtin_type_reference>(type_reference.data))
        {
            return false;
        }
        else if (std::holds_alternative<Constant_array_type>(type_reference.data))
        {
            Constant_array_type const& data = std::get<Constant_array_type>(type_reference.data);
            for (Type_reference const& nested_type_reference : data.value_type)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }

            return false;
        }
        else if (std::holds_alternative<Custom_type_reference>(type_reference.data))
        {
            return false;
        }
        else if (std::holds_alternative<Decimal_type>(type_reference.data))
        {
            return false;
        }
        else if (std::holds_alternative<Fundamental_type>(type_reference.data))
        {
            return false;
        }
        else if (std::holds_alternative<Function_pointer_type>(type_reference.data))
        {
            Function_pointer_type const& data = std::get<Function_pointer_type>(type_reference.data);
            for (Type_reference const& nested_type_reference : data.type.input_parameter_types)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }
            for (Type_reference const& nested_type_reference : data.type.output_parameter_types)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }

            return false;
        }
        else if (std::holds_alternative<Integer_type>(type_reference.data))
        {
            return false;
        }
        else if (std::holds_alternative<Lambda_type>(type_reference.data))
        {
            Lambda_type const& data = std::get<Lambda_type>(type_reference.data);
            for (Type_reference const& nested_type_reference : data.input_parameter_types)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }
            for (Type_reference const& nested_type_reference : data.output_parameter_types)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }

            return false;
        }
        else if (std::holds_alternative<Null_pointer_type>(type_reference.data))
        {
            return false;
        }
        else if (std::holds_alternative<Parameter_type>(type_reference.data))
        {
            return false;
        }
        else if (std::holds_alternative<Pointer_type>(type_reference.data))
        {
            Pointer_type const& data = std::get<Pointer_type>(type_reference.data);
            for (Type_reference const& nested_type_reference : data.element_type)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }

            return false;
        }
        else if (std::holds_alternative<Soa_array_type>(type_reference.data))
        {
            Soa_array_type const& data = std::get<Soa_array_type>(type_reference.data);
            for (Type_reference const& nested_type_reference : data.value_type)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }

            return false;
        }
        else if (std::holds_alternative<Soa_array_view_type>(type_reference.data))
        {
            Soa_array_view_type const& data = std::get<Soa_array_view_type>(type_reference.data);
            for (Type_reference const& nested_type_reference : data.value_type)
            {
                if (visit_type_references_recursively(nested_type_reference, predicate))
                    return true;
            }

            return false;
        }
        else if (std::holds_alternative<Type_instance>(type_reference.data))
        {
            Type_instance const& data = std::get<Type_instance>(type_reference.data);
            
            Type_reference const type_constructor = create_custom_type_reference(data.type_constructor.module_reference.name, data.type_constructor.name);
            if (visit_type_references_recursively(type_constructor, predicate))
                return true;

            return visit_type_references_recursively(data.arguments, predicate);
        }
        else
        {
            throw std::runtime_error{"visit_type_references_recursively: Did not handle type!"};
        }
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Alias_type_declaration const& declaration,
            Function_t predicate
        )
    {
        for (iris::Type_reference const& type_reference : declaration.type)
        {
            if (visit_type_references(type_reference, predicate))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Enum_declaration const& declaration,
            Function_t predicate
        )
    {
        return false;
    }

    export template <typename Function_t>
    bool visit_type_references(
        iris::Forward_declaration const& declaration,
        Function_t predicate
    )
    {
        return false;
    }

    export template <typename Function_t>
    bool visit_type_references(
        iris::Global_variable_declaration const& declaration,
        Function_t predicate
    )
    {
        if (declaration.type.has_value())
        {
            if (visit_type_references(*declaration.type, predicate))
                return true;
        }

        if (visit_type_references(declaration.initial_value, predicate))
            return true;

        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Struct_declaration const& declaration,
            Function_t predicate
        )
    {
        for (iris::Type_reference const& type_reference : declaration.member_types)
        {
            if (visit_type_references(type_reference, predicate))
                return true;
        }

        return visit_type_references(declaration.member_default_values, predicate);
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Union_declaration const& declaration,
            Function_t predicate
        )
    {
        for (iris::Type_reference const& type_reference : declaration.member_types)
        {
            if (visit_type_references(type_reference, predicate))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Tagged_union_declaration const& declaration,
            Function_t predicate
        )
    {
        if (visit_type_references(declaration.tag_type, predicate))
            return true;

        for (std::optional<iris::Type_reference> const& type_reference : declaration.member_types)
        {
            if (type_reference.has_value() && visit_type_references(type_reference.value(), predicate))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Lambda_declaration const& declaration,
            Function_t predicate
        )
    {
        for (iris::Type_reference const& type_reference : declaration.input_parameter_types)
        {
            if (visit_type_references(type_reference, predicate))
                return true;
        }

        for (iris::Type_reference const& type_reference : declaration.output_parameter_types)
        {
            if (visit_type_references(type_reference, predicate))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Function_constructor const& declaration,
            Function_t predicate
        )
    {
        for (iris::Function_constructor_parameter const& parameter : declaration.parameters)
        {
            if (visit_type_references(parameter.type, predicate))
                return true;
        }

        return visit_type_references(declaration.statements, predicate);
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Type_constructor const& declaration,
            Function_t predicate
        )
    {
        for (iris::Type_constructor_parameter const& parameter : declaration.parameters)
        {
            if (visit_type_references(parameter.type, predicate))
                return true;
        }

        return visit_type_references(declaration.statements, predicate);
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Function_declaration const& declaration,
            Function_t predicate
        )
    {
        for (iris::Type_reference const& type_reference : declaration.type.input_parameter_types)
        {
            if (visit_type_references(type_reference, predicate))
                return true;
        }

        for (iris::Type_reference const& type_reference : declaration.type.output_parameter_types)
        {
            if (visit_type_references(type_reference, predicate))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Expression const& expression,
            iris::Statement const& statement,
            Function_t predicate
        );

    export template <typename Function_t>
        bool visit_type_references(
            iris::Statement const& statement,
            Function_t predicate
        )
    {
        for (iris::Expression const& expression : statement.expressions)
        {
            if (visit_type_references(expression, statement, predicate))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            std::span<iris::Statement const> const statements,
            Function_t predicate
        )
    {
        for (iris::Statement const& statement : statements)
        {
            for (iris::Expression const& expression : statement.expressions)
            {
                if (visit_type_references(expression, statement, predicate))
                    return true;
            }
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Expression const& expression,
            iris::Statement const& statement,
            Function_t predicate
        )
    {
        auto const process_expression = [&predicate](iris::Expression const& expression, iris::Statement const& statement) -> bool
        {
            if (std::holds_alternative<Cast_expression>(expression.data))
            {
                Cast_expression const& data = std::get<Cast_expression>(expression.data);
                return visit_type_references(data.destination_type, predicate);
            }
            else if (std::holds_alternative<Constant_expression>(expression.data))
            {
                Constant_expression const& data = std::get<Constant_expression>(expression.data);
                return visit_type_references(data.type, predicate);
            }
            else if (std::holds_alternative<Function_expression>(expression.data))
            {
                Function_expression const& data = std::get<Function_expression>(expression.data);
                if (visit_type_references(data.declaration, predicate))
                    return true;
                return visit_type_references(data.definition, predicate);
            }
            else if (std::holds_alternative<Reflection_expression>(expression.data))
            {
                Reflection_expression const& data = std::get<Reflection_expression>(expression.data);
                for (Type_reference const& type : data.type_arguments)
                {
                    if (visit_type_references(type, predicate))
                        return true;
                }
                return false;
            }
            else if (std::holds_alternative<Type_expression>(expression.data))
            {
                Type_expression const& data = std::get<Type_expression>(expression.data);
                return visit_type_references(data.type, predicate);
            }
            else if (std::holds_alternative<Lambda_expression>(expression.data))
            {
                Lambda_expression const& data = std::get<Lambda_expression>(expression.data);

                for (std::optional<Type_reference> const& parameter_type : data.parameter_types)
                {
                    if (parameter_type.has_value() && visit_type_references(parameter_type.value(), predicate))
                        return true;
                }

                if (data.return_type.has_value() && visit_type_references(data.return_type.value(), predicate))
                    return true;

                return false;
            }
            else if (std::holds_alternative<Pipeline_expression>(expression.data))
            {
                Pipeline_expression const& data = std::get<Pipeline_expression>(expression.data);

                for (Type_reference const& parameter_type : data.input_parameter_types)
                {
                    if (visit_type_references(parameter_type, predicate))
                        return true;
                }

                // Stage expressions are reached through visit_expressions.
                return false;
            }
            else if (std::holds_alternative<Struct_expression>(expression.data))
            {
                Struct_expression const& data = std::get<Struct_expression>(expression.data);
                return visit_type_references(data.declaration, predicate);
            }
            else if (std::holds_alternative<Union_expression>(expression.data))
            {
                Union_expression const& data = std::get<Union_expression>(expression.data);
                return visit_type_references(data.declaration, predicate);
            }
            else if (std::holds_alternative<Tagged_union_expression>(expression.data))
            {
                Tagged_union_expression const& data = std::get<Tagged_union_expression>(expression.data);
                return visit_type_references(data.declaration, predicate);
            }
            else if (std::holds_alternative<Variable_declaration_with_type_expression>(expression.data))
            {
                Variable_declaration_with_type_expression const& data = std::get<Variable_declaration_with_type_expression>(expression.data);

                if (data.type.expression_index >= statement.expressions.size())
                    return false;

                return visit_type_references(statement.expressions[data.type.expression_index], statement, predicate);
            }
            else if (std::holds_alternative<Instance_call_expression>(expression.data))
            {
                Instance_call_expression const& data = std::get<Instance_call_expression>(expression.data);
                for (iris::Statement const& argument : data.arguments)
                {
                    if (visit_type_references(argument, predicate))
                        return true;
                }
                return false;
            }

            return false;
        };

        if (visit_expressions(expression, statement, process_expression))
            return true;

        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Function_definition const& definition,
            Function_t predicate
        )
    {
        for (iris::Statement const& statement : definition.statements)
        {
            for (iris::Expression const& expression : statement.expressions)
            {
                if (visit_type_references(expression, statement, predicate))
                    return true;
            }
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            Module_declarations const& declarations,
            Function_t predicate
        )
    {
        for (Alias_type_declaration const& declaration : declarations.alias_type_declarations)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration.name, type_reference);
            };

            if (visit_type_references(declaration, predicate_with_name))
                return true;
        }

        for (Global_variable_declaration const& declaration : declarations.global_variable_declarations)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration.name, type_reference);
            };

            if (visit_type_references(declaration, predicate_with_name))
                return true;
        }

        for (Struct_declaration const& declaration : declarations.struct_declarations)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration.name, type_reference);
            };

            if (visit_type_references(declaration, predicate_with_name))
                return true;
        }

        for (Union_declaration const& declaration : declarations.union_declarations)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration.name, type_reference);
            };

            if (visit_type_references(declaration, predicate_with_name))
                return true;
        }

        for (Tagged_union_declaration const& declaration : declarations.tagged_union_declarations)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration.name, type_reference);
            };

            if (visit_type_references(declaration, predicate_with_name))
                return true;
        }

        for (Function_declaration const& declaration : declarations.function_declarations)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration.name, type_reference);
            };

            if (visit_type_references(declaration, predicate_with_name))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            Module_definitions const& definitions,
            Function_t predicate
        )
    {
        for (Function_definition const& definition : definitions.function_definitions)
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(definition.name, type_reference);
            };

            for (iris::Statement const& statement : definition.statements)
            {
                if (visit_type_references(statement, predicate_with_name))
                    return true;
            }
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            Module const& core_module,
            Function_t predicate
        )
    {
        visit_type_references(core_module.export_declarations, predicate);
        visit_type_references(core_module.internal_declarations, predicate);
        visit_type_references(core_module.definitions, predicate);
        return false;
    }

    export template <typename Function_t>
        bool visit_type_references(
            iris::Module const& core_module,
            std::string_view const declaration_name,
            Function_t predicate
        )
    {
        for (Alias_type_declaration const& declaration : core_module.export_declarations.alias_type_declarations)
        {
            if (declaration.name == declaration_name)
            {
                auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
                {
                    return predicate(declaration.name, type_reference);
                };

                visit_type_references(declaration, predicate_with_name);
                return true;
            }
        }

        for (Alias_type_declaration const& declaration : core_module.internal_declarations.alias_type_declarations)
        {
            if (declaration.name == declaration_name)
            {
                auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
                {
                    return predicate(declaration.name, type_reference);
                };

                visit_type_references(declaration, predicate_with_name);
                return true;
            }
        }

        for (Global_variable_declaration const& declaration : core_module.export_declarations.global_variable_declarations)
        {
            if (declaration.name == declaration_name)
            {
                auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
                {
                    return predicate(declaration.name, type_reference);
                };

                visit_type_references(declaration, predicate_with_name);
                return true;
            }
        }

        for (Global_variable_declaration const& declaration : core_module.internal_declarations.global_variable_declarations)
        {
            if (declaration.name == declaration_name)
            {
                auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
                {
                    return predicate(declaration.name, type_reference);
                };

                visit_type_references(declaration, predicate_with_name);
                return true;
            }
        }


        for (Struct_declaration const& declaration : core_module.export_declarations.struct_declarations)
        {
            if (declaration.name == declaration_name)
            {
                auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
                {
                    return predicate(declaration.name, type_reference);
                };

                visit_type_references(declaration, predicate_with_name);
                return true;
            }
        }

        for (Struct_declaration const& declaration : core_module.internal_declarations.struct_declarations)
        {
            if (declaration.name == declaration_name)
            {
                auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
                {
                    return predicate(declaration.name, type_reference);
                };

                visit_type_references(declaration, predicate_with_name);
                return true;
            }
        }

        for (Union_declaration const& declaration : core_module.export_declarations.union_declarations)
        {
            if (declaration.name == declaration_name)
            {
                auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
                {
                    return predicate(declaration.name, type_reference);
                };

                visit_type_references(declaration, predicate_with_name);
                return true;
            }
        }

        for (Tagged_union_declaration const& declaration : core_module.export_declarations.tagged_union_declarations)
        {
            if (declaration.name == declaration_name)
            {
                auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
                {
                    return predicate(declaration.name, type_reference);
                };

                visit_type_references(declaration, predicate_with_name);
                return true;
            }
        }

        for (Union_declaration const& declaration : core_module.internal_declarations.union_declarations)
        {
            if (declaration.name == declaration_name)
            {
                auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
                {
                    return predicate(declaration.name, type_reference);
                };

                visit_type_references(declaration, predicate_with_name);
                return true;
            }
        }

        for (Tagged_union_declaration const& declaration : core_module.internal_declarations.tagged_union_declarations)
        {
            if (declaration.name == declaration_name)
            {
                auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
                {
                    return predicate(declaration.name, type_reference);
                };

                visit_type_references(declaration, predicate_with_name);
                return true;
            }
        }

        for (Function_declaration const& declaration : core_module.export_declarations.function_declarations)
        {
            if (declaration.name == declaration_name)
            {
                auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
                {
                    return predicate(declaration.name, type_reference);
                };

                visit_type_references(declaration, predicate_with_name);
                return true;
            }
        }

        for (Function_declaration const& declaration : core_module.internal_declarations.function_declarations)
        {
            if (declaration.name == declaration_name)
            {
                auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
                {
                    return predicate(declaration.name, type_reference);
                };

                visit_type_references(declaration, predicate_with_name);
                return true;
            }
        }

        return false;
    }

    export template <typename Value_t, typename Function_t>
        bool visit_type_references_recursively(
            Value_t const& value,
            Function_t predicate
        )
    {
        auto const call_recursive = [&](iris::Type_reference const& type_reference) -> bool
        {
            return visit_type_references_recursively(type_reference, predicate);
        };

        return visit_type_references(value, call_recursive);
    }

    export template <typename Function_t>
        bool visit_type_references_recursively_with_declaration_name(
            iris::Module const& core_module,
            std::string_view const declaration_name,
            Function_t predicate
        )
    {
        auto const call_recursive = [&](std::string_view const declaration_name, iris::Type_reference const& type_reference) -> bool
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration_name, type_reference);
            };

            return visit_type_references_recursively(type_reference, predicate_with_name);
        };

        return visit_type_references(core_module, declaration_name, call_recursive);
    }

    export template <typename Function_t>
        bool visit_type_references_recursively(
            iris::Module const& core_module,
            Function_t predicate
        )
    {
        auto const call_recursive = [&](std::string_view const declaration_name, iris::Type_reference const& type_reference) -> bool
        {
            return visit_type_references_recursively(type_reference, predicate);
        };

        return visit_type_references(core_module, call_recursive);
    }

    export template <typename Value_t, typename Function_t>
        bool visit_type_references_recursively_with_declaration_name(
            Value_t const& value,
            Function_t predicate
        )
    {
        auto const call_recursive = [&](std::string_view const declaration_name, iris::Type_reference const& type_reference) -> bool
        {
            auto const predicate_with_name = [&](iris::Type_reference const& type_reference) -> bool
            {
                return predicate(declaration_name, type_reference);
            };

            return visit_type_references_recursively(type_reference, predicate_with_name);
        };

        return visit_type_references(value, call_recursive);
    }

    export template <typename Function_t>
        bool visit_expressions(
            iris::Expression const& expression,
            iris::Statement const& statement,
            Function_t predicate
        )
    {
        if (predicate(expression, statement))
            return true;

        // Predicate might have emptied th statement
        if (statement.expressions.empty())
            return false;

        if (std::holds_alternative<Block_expression>(expression.data))
        {
            Block_expression const& data = std::get<Block_expression>(expression.data);
            return visit_expressions(data.statements, predicate);
        }
        else if (std::holds_alternative<Constant_array_expression>(expression.data))
        {
            Constant_array_expression const& data = std::get<Constant_array_expression>(expression.data);
            return visit_expressions(data.array_data, predicate);
        }
        else if (std::holds_alternative<Lambda_expression>(expression.data))
        {
            Lambda_expression const& data = std::get<Lambda_expression>(expression.data);
            return visit_expressions(data.body, predicate);
        }
        else if (std::holds_alternative<For_each_expression>(expression.data))
        {
            For_each_expression const& data = std::get<For_each_expression>(expression.data);
            return visit_expressions(data.then_statements, predicate);
        }
        else if (std::holds_alternative<For_loop_expression>(expression.data))
        {
            For_loop_expression const& data = std::get<For_loop_expression>(expression.data);

            if (visit_expressions(data.range_end, predicate))
                return true;

            return visit_expressions(data.then_statements, predicate);
        }
        else if (std::holds_alternative<Pipeline_expression>(expression.data))
        {
            Pipeline_expression const& data = std::get<Pipeline_expression>(expression.data);

            for (Pipeline_stage const& stage : data.stages)
            {
                if (visit_expressions(stage.expression, predicate))
                    return true;
            }

            return false;
        }
        else if (std::holds_alternative<Statement_block_expression>(expression.data))
        {
            Statement_block_expression const& data = std::get<Statement_block_expression>(expression.data);

            if (visit_expressions(data.statements, predicate))
                return true;

            return visit_expressions(data.result, predicate);
        }
        else if (std::holds_alternative<If_expression>(expression.data))
        {
            If_expression const& data = std::get<If_expression>(expression.data);

            for (Condition_statement_pair const& pair : data.series)
            {
                if (visit_expressions(pair.condition, predicate))
                    return true;

                if (visit_expressions(pair.then_statements, predicate))
                    return true;
            }
        }
        else if (std::holds_alternative<Switch_expression>(expression.data))
        {
            Switch_expression const& data = std::get<Switch_expression>(expression.data);

            for (Switch_case_expression_pair const& pair : data.cases)
            {
                if (visit_expressions(pair.statements, predicate))
                    return true;
            }
        }
        else if (std::holds_alternative<Ternary_condition_expression>(expression.data))
        {
            Ternary_condition_expression const& data = std::get<Ternary_condition_expression>(expression.data);

            if (visit_expressions(data.then_statement, predicate))
                return true;

            if (visit_expressions(data.else_statement, predicate))
                return true;
        }
        else if (std::holds_alternative<While_loop_expression>(expression.data))
        {
            While_loop_expression const& data = std::get<While_loop_expression>(expression.data);

            if (visit_expressions(data.condition, predicate))
                return true;

            if (visit_expressions(data.then_statements, predicate))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_expressions(
            iris::Statement const& statement,
            Function_t predicate
        )
    {
        for (std::size_t index = 0; index < statement.expressions.size(); ++index)
        {
            iris::Expression const& expression = statement.expressions[index];
            if (visit_expressions(expression, statement, predicate))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_expressions(
            std::optional<iris::Statement> const& statement,
            Function_t predicate
        )
    {
        if (statement.has_value())
        {
            return visit_expressions(statement.value(), predicate);
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_expressions(
            std::span<iris::Statement const> const statements,
            Function_t predicate
        )
    {
        for (iris::Statement const& statement : statements)
        {
            if (visit_expressions(statement, predicate))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
    bool visit_expressions(
        iris::Function_declaration const& declaration,
        Function_t predicate
    )
    {
        for (Function_condition const& condition : declaration.preconditions)
        {
            if (visit_expressions(condition.condition, predicate))
                return true;
        }

        for (Function_condition const& condition : declaration.postconditions)
        {
            if (visit_expressions(condition.condition, predicate))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_expressions(
            iris::Function_definition const& definition,
            Function_t predicate
        )
    {
        return visit_expressions(definition.statements, predicate);
    }

    export template <typename Function_t>
        bool visit_expressions(
            iris::Enum_declaration const& declaration,
            Function_t predicate
        )
    {
        for (Enum_value const& enum_value : declaration.values)
        {
            if (visit_expressions(enum_value.value, predicate))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
    bool visit_expressions(
        iris::Global_variable_declaration const& declaration,
        Function_t predicate
    )
    {
        if (visit_expressions(declaration.initial_value, predicate))
            return true;

        return false;
    }

    export template <typename Function_t>
        bool visit_expressions(
            iris::Struct_declaration const& declaration,
            Function_t predicate
        )
    {
        return visit_expressions(declaration.member_default_values, predicate);
    }

    export template <typename Function_t>
        bool visit_expressions(
            Module_declarations const& declarations,
            Function_t predicate
        )
    {
        for (Enum_declaration const& declaration : declarations.enum_declarations)
        {
            if (visit_expressions(declaration, predicate))
                return true;
        }

        for (Global_variable_declaration const& declaration : declarations.global_variable_declarations)
        {
            if (visit_expressions(declaration, predicate))
                return true;
        }

        for (Struct_declaration const& declaration : declarations.struct_declarations)
        {
            if (visit_expressions(declaration, predicate))
                return true;
        }

        for (Function_declaration const& declaration : declarations.function_declarations)
        {
            if (visit_expressions(declaration, predicate))
                return true;
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_expressions(
            Module_definitions const& definitions,
            Function_t predicate
        )
    {
        for (Function_definition const& definition : definitions.function_definitions)
        {
            for (iris::Statement const& statement : definition.statements)
            {
                if (visit_expressions(statement, predicate))
                    return true;
            }
        }

        return false;
    }

    export template <typename Function_t>
        bool visit_expressions(
            Module const& core_module,
            Function_t predicate
        )
    {
        if (visit_expressions(core_module.export_declarations, predicate))
            return true;

        if (visit_expressions(core_module.internal_declarations, predicate))
            return true;

        if (visit_expressions(core_module.definitions, predicate))
            return true;

        return false;
    }

    // Visits the types of the members of the type instances, which visit_type_references does not do for a module.
    export template <typename Function_t>
        void visit_instanced_member_types_recursively(
            Module_instanced_declarations const& declarations,
            Function_t const& predicate
        )
    {
        for (Struct_declaration const& declaration : declarations.struct_declarations)
        {
            for (Type_reference const& member_type : declaration.member_types)
                visit_type_references_recursively(member_type, predicate);
        }

        for (Union_declaration const& declaration : declarations.union_declarations)
        {
            for (Type_reference const& member_type : declaration.member_types)
                visit_type_references_recursively(member_type, predicate);
        }
    }

    export bool replace_parameter_types_by_instance_arguments(
        Type_reference& type_reference,
        std::span<Function_constructor_parameter const> function_constructor_parameters,
        std::span<Statement const> instance_arguments
    );

    export bool replace_parameter_types_by_instance_arguments(
        Type_reference& type_reference,
        std::span<Type_constructor_parameter const> type_constructor_parameters,
        std::span<Statement const> instance_arguments
    );

    export bool replace_parameter_types_by_instance_arguments(
        Function_type& function_type,
        std::span<Function_constructor_parameter const> function_constructor_parameters,
        std::span<Statement const> instance_arguments
    );

    export bool replace_parameter_types_by_instance_arguments(
        Function_type& function_type,
        std::span<Type_constructor_parameter const> type_constructor_parameters,
        std::span<Statement const> instance_arguments
    );
}
