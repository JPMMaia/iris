module;

#include <xxhash.h>

module iris.core.hash;

import std;

import iris.common;
import iris.core;

namespace iris
{
    static inline void update_hash(
        XXH64_state_t* const state,
        XXH_NOESCAPE void const* const input,
        size_t const size
    );

    void update_hash_with_declaration(
        XXH64_state_t* const state,
        iris::Module const& core_module,
        std::string_view const declaration_name
    )
    {
        {
            std::optional<iris::Function_declaration const*> const declaration = find_function_declaration(core_module, declaration_name);
            if (declaration)
            {
                update_hash(state, *declaration.value());
                return;
            }
        }

        {
            std::optional<iris::Alias_type_declaration const*> const declaration = find_alias_type_declaration(core_module, declaration_name);
            if (declaration)
            {
                update_hash(state, *declaration.value());
                return;
            }
        }

        {
            std::optional<iris::Enum_declaration const*> const declaration = find_enum_declaration(core_module, declaration_name);
            if (declaration)
            {
                update_hash(state, *declaration.value());
                return;
            }
        }

        {
            std::optional<iris::Struct_declaration const*> const declaration = find_struct_declaration(core_module, declaration_name);
            if (declaration)
            {
                update_hash(state, *declaration.value());
                return;
            }
        }

        {
            std::optional<iris::Union_declaration const*> const declaration = find_union_declaration(core_module, declaration_name);
            if (declaration)
            {
                update_hash(state, *declaration.value());
                return;
            }
        }

        {
            std::optional<iris::Tagged_union_declaration const*> const declaration = find_tagged_union_declaration(core_module, declaration_name);
            if (declaration)
            {
                update_hash(state, *declaration.value());
                return;
            }
        }
    }

    static inline void update_hash(
        XXH64_state_t* const state,
        XXH_NOESCAPE void const* const input,
        size_t const size
    )
    {
        if (XXH64_update(state, input, size) == XXH_ERROR)
            iris::common::print_message_and_exit("Could not update xxhash state!");
    }

    void update_hash(
        XXH64_state_t* const state,
        std::string_view const string
    )
    {
        update_hash(state, string.data(), string.size());
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Function_type const& function_type
    )
    {
        for (iris::Type_reference const& parameter_type : function_type.input_parameter_types)
        {
            update_hash(state, parameter_type);
        }

        for (iris::Type_reference const& parameter_type : function_type.output_parameter_types)
        {
            update_hash(state, parameter_type);
        }

        update_hash(state, &function_type.is_variadic, sizeof(function_type.is_variadic));
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Function_pointer_type const& function_pointer_type
    )
    {
        update_hash(state, function_pointer_type.type);
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Type_reference const& type_reference
    )
    {
        std::uint8_t const kind = static_cast<std::uint8_t>(type_reference.data.index());
        update_hash(state, &kind, sizeof(kind));

        if (std::holds_alternative<iris::Array_slice_type>(type_reference.data))
        {
            iris::Array_slice_type const& data = std::get<iris::Array_slice_type>(type_reference.data);

            for (iris::Type_reference const& element_type : data.element_type)
            {
                update_hash(state, element_type);
            }

            update_hash(state, &data.is_mutable, sizeof(data.is_mutable));
            if (data.is_owned)
                update_hash(state, &data.is_owned, sizeof(data.is_owned));
        }
        else if (std::holds_alternative<iris::Builtin_type_reference>(type_reference.data))
        {
            iris::Builtin_type_reference const& data = std::get<iris::Builtin_type_reference>(type_reference.data);
            update_hash(state, data.value);
        }
        else if (std::holds_alternative<iris::Constant_array_type>(type_reference.data))
        {
            iris::Constant_array_type const& data = std::get<iris::Constant_array_type>(type_reference.data);

            for (iris::Type_reference const& value_type : data.value_type)
            {
                update_hash(state, value_type);
            }

            update_hash(state, &data.size, sizeof(data.size));
        }
        else if (std::holds_alternative<iris::Decimal_type>(type_reference.data))
        {
            iris::Decimal_type const& data = std::get<iris::Decimal_type>(type_reference.data);
            update_hash(state, &data.scale, sizeof(data.scale));
        }
        else if (std::holds_alternative<iris::Custom_type_reference>(type_reference.data))
        {
            iris::Custom_type_reference const& data = std::get<iris::Custom_type_reference>(type_reference.data);
            update_hash(state, data.module_reference.name);
            update_hash(state, data.name);
        }
        else if (std::holds_alternative<iris::Fundamental_type>(type_reference.data))
        {
            iris::Fundamental_type const data = std::get<iris::Fundamental_type>(type_reference.data);
            update_hash(state, &data, sizeof(data));
        }
        else if (std::holds_alternative<iris::Function_pointer_type>(type_reference.data))
        {
            iris::Function_pointer_type const& data = std::get<iris::Function_pointer_type>(type_reference.data);
            update_hash(state, data);
        }
        else if (std::holds_alternative<iris::Integer_type>(type_reference.data))
        {
            iris::Integer_type const& data = std::get<iris::Integer_type>(type_reference.data);
            update_hash(state, &data.number_of_bits, sizeof(data.number_of_bits));
            update_hash(state, &data.is_signed, sizeof(data.is_signed));
        }
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(type_reference.data))
        {
            iris::Fixed_capacity_array_type const& data = std::get<iris::Fixed_capacity_array_type>(type_reference.data);

            for (iris::Type_reference const& value_type : data.value_type)
            {
                update_hash(state, value_type);
            }

            update_hash(state, &data.capacity, sizeof(data.capacity));
        }
        else if (std::holds_alternative<iris::Simd_type>(type_reference.data) || std::holds_alternative<iris::Simd_mask_type>(type_reference.data))
        {
            bool const is_mask = std::holds_alternative<iris::Simd_mask_type>(type_reference.data);
            std::pmr::vector<iris::Type_reference> const& element_type = is_mask ? std::get<iris::Simd_mask_type>(type_reference.data).element_type : std::get<iris::Simd_type>(type_reference.data).element_type;
            std::optional<std::uint64_t> const lane_count = is_mask ? std::get<iris::Simd_mask_type>(type_reference.data).lane_count : std::get<iris::Simd_type>(type_reference.data).lane_count;

            update_hash(state, &is_mask, sizeof(is_mask));

            for (iris::Type_reference const& value_type : element_type)
                update_hash(state, value_type);

            // 0 stands for the native width, which is never a valid explicit lane count.
            std::uint64_t const lane_count_value = lane_count.value_or(0);
            update_hash(state, &lane_count_value, sizeof(lane_count_value));
        }
        else if (std::holds_alternative<iris::Optional_type>(type_reference.data))
        {
            iris::Optional_type const& data = std::get<iris::Optional_type>(type_reference.data);

            for (iris::Type_reference const& value_type : data.value_type)
            {
                update_hash(state, value_type);
            }
        }
        else if (std::holds_alternative<iris::Pointer_type>(type_reference.data))
        {
            iris::Pointer_type const& data = std::get<iris::Pointer_type>(type_reference.data);

            for (iris::Type_reference const& element_type : data.element_type)
            {
                update_hash(state, element_type);
            }

            update_hash(state, &data.is_mutable, sizeof(data.is_mutable));
            if (data.is_owned)
                update_hash(state, &data.is_owned, sizeof(data.is_owned));
        }
        else if (std::holds_alternative<iris::Soa_array_type>(type_reference.data))
        {
            iris::Soa_array_type const& data = std::get<iris::Soa_array_type>(type_reference.data);

            for (iris::Type_reference const& value_type : data.value_type)
            {
                update_hash(state, value_type);
            }

            update_hash(state, &data.size, sizeof(data.size));
        }
        else if (std::holds_alternative<iris::Soa_array_view_type>(type_reference.data))
        {
            iris::Soa_array_view_type const& data = std::get<iris::Soa_array_view_type>(type_reference.data);

            for (iris::Type_reference const& value_type : data.value_type)
            {
                update_hash(state, value_type);
            }

            update_hash(state, &data.is_mutable, sizeof(data.is_mutable));
            if (data.is_owned)
                update_hash(state, &data.is_owned, sizeof(data.is_owned));
        }
        else if (std::holds_alternative<iris::Type_instance>(type_reference.data))
        {
            update_hash(state, std::get<iris::Type_instance>(type_reference.data));
        }
        else if (std::holds_alternative<iris::Parameter_type>(type_reference.data))
        {
            update_hash(state, std::get<iris::Parameter_type>(type_reference.data).name);
        }
        else if (std::holds_alternative<iris::Lambda_type>(type_reference.data))
        {
            iris::Lambda_type const& data = std::get<iris::Lambda_type>(type_reference.data);

            // Separates the inputs from the outputs, which are hashed one after the other.
            std::uint64_t const input_count = data.input_parameter_types.size();
            update_hash(state, &input_count, sizeof(input_count));
            update_hash(state, data);
        }
        else if (std::holds_alternative<iris::Null_pointer_type>(type_reference.data))
        {
            // The kind says it all.
        }
        else
        {
            iris::common::print_message_and_exit("Hash of type reference data is not implemented!");
        }
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Statement const& statement,
        iris::Expression const& expression
    )
    {
        {
            std::size_t const index = expression.data.index();
            update_hash(state, &index, sizeof(index));
        }

        if (std::holds_alternative<iris::Access_expression>(expression.data))
        {
            iris::Access_expression const& data = std::get<iris::Access_expression>(expression.data);
            update_hash(state, statement, data.expression);
            update_hash(state, data.member_name);
        }
        else if (std::holds_alternative<iris::Binary_expression>(expression.data))
        {
            iris::Binary_expression const& data = std::get<iris::Binary_expression>(expression.data);
            update_hash(state, statement, data.left_hand_side);
            update_hash(state, statement, data.right_hand_side);
            update_hash(state, &data.operation, sizeof(data.operation));
        }
        else if (std::holds_alternative<iris::Cast_expression>(expression.data))
        {
            iris::Cast_expression const& data = std::get<iris::Cast_expression>(expression.data);
            update_hash(state, statement, data.source);
            update_hash(state, data.destination_type);
            update_hash(state, &data.cast_type, sizeof(data.cast_type));
        }
        else if (std::holds_alternative<iris::Constant_expression>(expression.data))
        {
            iris::Constant_expression const& data = std::get<iris::Constant_expression>(expression.data);
            update_hash(state, data.type);
            update_hash(state, data.data);
        }
        else if (std::holds_alternative<iris::Constant_array_expression>(expression.data))
        {
            iris::Constant_array_expression const& data = std::get<iris::Constant_array_expression>(expression.data);

            for (iris::Statement const& element_statement : data.array_data)
            {
                update_hash(state, element_statement);
            }
        }
        else if (std::holds_alternative<iris::Instantiate_expression>(expression.data))
        {
            iris::Instantiate_expression const& data = std::get<iris::Instantiate_expression>(expression.data);
            update_hash(state, &data.type, sizeof(data.type));

            for (iris::Instantiate_member_value_pair const& pair : data.members)
            {
                update_hash(state, pair.member_name);
                update_hash(state, statement, pair.value);
            }
        }
        else if (std::holds_alternative<iris::Null_pointer_expression>(expression.data))
        {
            std::uint8_t const null_value = 0;
            update_hash(state, &null_value, sizeof(null_value));
        }
        else if (std::holds_alternative<iris::Parenthesis_expression>(expression.data))
        {
            iris::Parenthesis_expression const& data = std::get<iris::Parenthesis_expression>(expression.data);
            update_hash(state, statement, data.expression);
        }
        else if (std::holds_alternative<iris::Range_expression>(expression.data))
        {
            iris::Range_expression const& data = std::get<iris::Range_expression>(expression.data);
            update_hash(state, statement, data.begin);
            update_hash(state, statement, data.end);
        }
        else if (std::holds_alternative<iris::Type_expression>(expression.data))
        {
            iris::Type_expression const& data = std::get<iris::Type_expression>(expression.data);
            update_hash(state, data.type);
        }
        else if (std::holds_alternative<iris::Unary_expression>(expression.data))
        {
            iris::Unary_expression const& data = std::get<iris::Unary_expression>(expression.data);
            update_hash(state, statement, data.expression);
            update_hash(state, &data.operation, sizeof(data.operation));
        }
        else if (std::holds_alternative<iris::Variable_expression>(expression.data))
        {
            iris::Variable_expression const& data = std::get<iris::Variable_expression>(expression.data);
            update_hash(state, data.name);
        }
        else if (std::holds_alternative<iris::Invalid_expression>(expression.data))
        {
            // replace_expression() leaves invalidated slots behind in the expression pool, and a
            // statement is hashed slot by slot rather than by walking the tree from its root.
            std::uint8_t const invalid_value = 0xFF;
            update_hash(state, &invalid_value, sizeof(invalid_value));
        }
        else
        {
            iris::common::print_message_and_exit("Hash of expression type is not implemented!");
        }
    }

    inline void update_hash(
        XXH64_state_t* const state,
        iris::Statement const& statement,
        Expression_index const expression
    )
    {
        update_hash(state, statement, statement.expressions[expression.expression_index]);
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Statement const& statement
    )
    {
        for (iris::Expression const& expression : statement.expressions)
        {
            update_hash(state, statement, expression);
        }
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Alias_type_declaration const& declaration
    )
    {
        update_hash(state, declaration.name);

        if (declaration.unique_name.has_value())
            update_hash(state, *declaration.unique_name);

        for (iris::Type_reference const& type_reference : declaration.type)
            update_hash(state, type_reference);
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Enum_declaration const& declaration
    )
    {
        update_hash(state, declaration.name);

        if (declaration.unique_name.has_value())
            update_hash(state, *declaration.unique_name);

        for (iris::Enum_value const& enum_value : declaration.values)
        {
            update_hash(state, enum_value.name);
            if (enum_value.value)
                update_hash(state, *enum_value.value);
        }
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Struct_declaration const& declaration
    )
    {
        update_hash(state, declaration.name);

        if (declaration.unique_name.has_value())
            update_hash(state, *declaration.unique_name);

        for (iris::Type_reference const& type_reference : declaration.member_types)
            update_hash(state, type_reference);

        for (std::pmr::string const& member_name : declaration.member_names)
            update_hash(state, member_name);

        for (iris::Statement const& member_default_value : declaration.member_default_values)
            update_hash(state, member_default_value);

        update_hash(state, &declaration.is_packed, sizeof(declaration.is_packed));
        update_hash(state, &declaration.is_literal, sizeof(declaration.is_literal));

        // Indexing a counted member is bounds-checked against its count, so callers depend on it.
        for (std::optional<std::pmr::string> const& counted_by : declaration.member_counted_by)
        {
            if (counted_by.has_value())
                update_hash(state, *counted_by);
            else
                update_hash(state, std::string_view{"-"});
        }
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Union_declaration const& declaration
    )
    {
        update_hash(state, declaration.name);

        if (declaration.unique_name.has_value())
            update_hash(state, *declaration.unique_name);

        for (iris::Type_reference const& type_reference : declaration.member_types)
            update_hash(state, type_reference);

        for (std::pmr::string const& member_name : declaration.member_names)
            update_hash(state, member_name);
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Tagged_union_declaration const& declaration
    )
    {
        update_hash(state, declaration.name);

        if (declaration.unique_name.has_value())
            update_hash(state, *declaration.unique_name);

        update_hash(state, declaration.tag_type);

        for (std::optional<iris::Type_reference> const& type_reference : declaration.member_types)
        {
            if (type_reference.has_value())
                update_hash(state, *type_reference);
            else
                update_hash(state, std::string_view{"-"});
        }

        for (std::pmr::string const& member_name : declaration.member_names)
            update_hash(state, member_name);
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Function_declaration const& declaration
    )
    {
        update_hash(state, declaration.name);

        if (declaration.unique_name.has_value())
            update_hash(state, *declaration.unique_name);

        update_hash(state, declaration.type);
        update_hash(state, &declaration.linkage, sizeof(declaration.linkage));
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Lambda_declaration const& declaration
    )
    {
        update_hash(state, declaration.name);

        if (declaration.unique_name.has_value())
            update_hash(state, *declaration.unique_name);

        for (iris::Type_reference const& type_reference : declaration.input_parameter_types)
            update_hash(state, type_reference);

        for (iris::Type_reference const& type_reference : declaration.output_parameter_types)
            update_hash(state, type_reference);

        for (std::pmr::string const& name : declaration.input_parameter_names)
            update_hash(state, name);

        for (std::pmr::string const& name : declaration.output_parameter_names)
            update_hash(state, name);
    }

    void update_hash(
        XXH64_state_t* const state,
        iris::Lambda_type const& lambda_type
    )
    {
        for (iris::Type_reference const& type_reference : lambda_type.input_parameter_types)
            update_hash(state, type_reference);

        for (iris::Type_reference const& type_reference : lambda_type.output_parameter_types)
            update_hash(state, type_reference);
    }

    void update_hash(
        XXH64_state_t* const state,
        Type_instance const& type_instance
    )
    {
        update_hash(state, type_instance.type_constructor.module_reference.name);
        update_hash(state, type_instance.type_constructor.name);

        for (Statement const& statement : type_instance.arguments)
        {
            update_hash(state, statement);
        }
    }

    std::uint64_t hash_bytes(
        std::span<std::byte const> const bytes
    )
    {
        XXH64_hash_t const seed = 0;
        return XXH64(bytes.data(), bytes.size(), seed);
    }

    std::uint64_t hash_string(
        std::string_view const value
    )
    {
        return hash_bytes(std::as_bytes(std::span{value.data(), value.size()}));
    }

    XXH64_hash_t hash_alias_type_declaration(
        XXH64_state_t* const state,
        iris::Alias_type_declaration const& declaration
    )
    {
        XXH64_hash_t const seed = 0;
        if (XXH64_reset(state, seed) == XXH_ERROR)
            iris::common::print_message_and_exit("Could not reset xxhash state!");

        update_hash(state, declaration);

        XXH64_hash_t const hash = XXH64_digest(state);
        return hash;
    }

    XXH64_hash_t hash_enum_declaration(
        XXH64_state_t* const state,
        iris::Enum_declaration const& declaration
    )
    {
        XXH64_hash_t const seed = 0;
        if (XXH64_reset(state, seed) == XXH_ERROR)
            iris::common::print_message_and_exit("Could not reset xxhash state!");

        update_hash(state, declaration);

        XXH64_hash_t const hash = XXH64_digest(state);
        return hash;
    }

    XXH64_hash_t hash_struct_declaration(
        XXH64_state_t* const state,
        iris::Struct_declaration const& declaration
    )
    {
        XXH64_hash_t const seed = 0;
        if (XXH64_reset(state, seed) == XXH_ERROR)
            iris::common::print_message_and_exit("Could not reset xxhash state!");

        update_hash(state, declaration);

        XXH64_hash_t const hash = XXH64_digest(state);
        return hash;
    }

    XXH64_hash_t hash_union_declaration(
        XXH64_state_t* const state,
        iris::Union_declaration const& declaration
    )
    {
        XXH64_hash_t const seed = 0;
        if (XXH64_reset(state, seed) == XXH_ERROR)
            iris::common::print_message_and_exit("Could not reset xxhash state!");

        update_hash(state, declaration);

        XXH64_hash_t const hash = XXH64_digest(state);
        return hash;
    }

    XXH64_hash_t hash_tagged_union_declaration(
        XXH64_state_t* const state,
        iris::Tagged_union_declaration const& declaration
    )
    {
        XXH64_hash_t const seed = 0;
        if (XXH64_reset(state, seed) == XXH_ERROR)
            iris::common::print_message_and_exit("Could not reset xxhash state!");

        update_hash(state, declaration);

        XXH64_hash_t const hash = XXH64_digest(state);
        return hash;
    }

    XXH64_hash_t hash_function_declaration(
        XXH64_state_t* const state,
        iris::Function_declaration const& declaration
    )
    {
        XXH64_hash_t const seed = 0;
        if (XXH64_reset(state, seed) == XXH_ERROR)
            iris::common::print_message_and_exit("Could not reset xxhash state!");

        update_hash(state, declaration);

        XXH64_hash_t const hash = XXH64_digest(state);
        return hash;
    }

    XXH64_hash_t hash_lambda_declaration(
        XXH64_state_t* const state,
        iris::Lambda_declaration const& declaration
    )
    {
        XXH64_hash_t const seed = 0;
        if (XXH64_reset(state, seed) == XXH_ERROR)
            iris::common::print_message_and_exit("Could not reset xxhash state!");

        update_hash(state, declaration);

        XXH64_hash_t const hash = XXH64_digest(state);
        return hash;
    }

    XXH64_hash_t hash_lambda_type(
        XXH64_state_t* const state,
        iris::Lambda_type const& lambda_type
    )
    {
        XXH64_hash_t const seed = 0;
        if (XXH64_reset(state, seed) == XXH_ERROR)
            iris::common::print_message_and_exit("Could not reset xxhash state!");

        update_hash(state, lambda_type);

        XXH64_hash_t const hash = XXH64_digest(state);
        return hash;
    }

    XXH64_hash_t hash_type_instance(
        XXH64_state_t* const state,
        iris::Type_instance const& type_instance
    )
    {
        XXH64_hash_t const seed = 0;
        if (XXH64_reset(state, seed) == XXH_ERROR)
            iris::common::print_message_and_exit("Could not reset xxhash state!");

        update_hash(state, type_instance);

        XXH64_hash_t const hash = XXH64_digest(state);
        return hash;
    }

    XXH64_hash_t hash_instance_call_key(
        XXH64_state_t* const state,
        iris::Instance_call_key const& instance_call_key
    )
    {
        XXH64_hash_t const seed = 0;
        if (XXH64_reset(state, seed) == XXH_ERROR)
            iris::common::print_message_and_exit("Could not reset xxhash state!");

        update_hash(state, instance_call_key.module_name);
        update_hash(state, instance_call_key.function_constructor_name);

        for (Statement const& statement : instance_call_key.arguments)
        {
            update_hash(state, statement);
        }

        XXH64_hash_t const hash = XXH64_digest(state);
        return hash;
    }

    Symbol_name_to_hash hash_module_declarations(
        iris::Module const& core_module,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        XXH64_state_t* const state = XXH64_createState();
        if (state == nullptr)
            iris::common::print_message_and_exit("Could not initialize xxhash state!");

        std::pmr::unordered_map<std::pmr::string, std::uint64_t> map{ output_allocator };

        for (Alias_type_declaration const& declaration : core_module.export_declarations.alias_type_declarations)
        {
            XXH64_hash_t const hash = hash_alias_type_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Alias_type_declaration const& declaration : core_module.internal_declarations.alias_type_declarations)
        {
            XXH64_hash_t const hash = hash_alias_type_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Enum_declaration const& declaration : core_module.export_declarations.enum_declarations)
        {
            XXH64_hash_t const hash = hash_enum_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Enum_declaration const& declaration : core_module.internal_declarations.enum_declarations)
        {
            XXH64_hash_t const hash = hash_enum_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Struct_declaration const& declaration : core_module.export_declarations.struct_declarations)
        {
            XXH64_hash_t const hash = hash_struct_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Struct_declaration const& declaration : core_module.internal_declarations.struct_declarations)
        {
            XXH64_hash_t const hash = hash_struct_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Union_declaration const& declaration : core_module.export_declarations.union_declarations)
        {
            XXH64_hash_t const hash = hash_union_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Tagged_union_declaration const& declaration : core_module.export_declarations.tagged_union_declarations)
        {
            XXH64_hash_t const hash = hash_tagged_union_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Union_declaration const& declaration : core_module.internal_declarations.union_declarations)
        {
            XXH64_hash_t const hash = hash_union_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Tagged_union_declaration const& declaration : core_module.internal_declarations.tagged_union_declarations)
        {
            XXH64_hash_t const hash = hash_tagged_union_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Function_declaration const& declaration : core_module.export_declarations.function_declarations)
        {
            XXH64_hash_t const hash = hash_function_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Function_declaration const& declaration : core_module.internal_declarations.function_declarations)
        {
            XXH64_hash_t const hash = hash_function_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Lambda_declaration const& declaration : core_module.export_declarations.lambda_declarations)
        {
            XXH64_hash_t const hash = hash_lambda_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        for (Lambda_declaration const& declaration : core_module.internal_declarations.lambda_declarations)
        {
            XXH64_hash_t const hash = hash_lambda_declaration(state, declaration);
            map.insert(std::make_pair(declaration.name, hash));
        }

        XXH64_freeState(state);

        return map;
    }
}
