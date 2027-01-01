module iris.core.declarations;

import std;

import iris.common;
import iris.core;
import iris.core.execution_engine;
import iris.core.types;

namespace iris
{
    static constexpr std::string_view mangled_instance_separator = "__at__";

    static std::optional<std::pair<std::string_view, std::string_view>> parse_mangled_instance_name(
        std::string_view const name
    )
    {
        std::size_t const first_location = name.find(mangled_instance_separator);
        if (first_location == std::string_view::npos)
            return std::nullopt;

        std::size_t const second_location = name.find(
            mangled_instance_separator,
            first_location + mangled_instance_separator.size()
        );
        if (second_location == std::string_view::npos)
            return std::nullopt;

        std::string_view const module_name = name.substr(0, first_location);
        std::string_view const declaration_name = name.substr(
            first_location + mangled_instance_separator.size(),
            second_location - first_location - mangled_instance_separator.size()
        );

        return std::make_pair(module_name, declaration_name);
    }

    bool are_type_instances_equivalent(Type_instance const& lhs, Type_instance const& rhs)
    {
        if (lhs.type_constructor != rhs.type_constructor)
            return false;

        if (lhs.arguments.size() != rhs.arguments.size())
            return false;

        for (std::size_t argument_index = 0; argument_index < lhs.arguments.size(); ++argument_index)
        {
            Statement const& lhs_statement = lhs.arguments[argument_index];
            Statement const& rhs_statement = rhs.arguments[argument_index];

            if (lhs_statement.expressions.size() != rhs_statement.expressions.size())
                return false;
            
            for (std::size_t expression_index = 0; expression_index < lhs_statement.expressions.size(); ++expression_index)
            {
                Expression const& lhs_expression = lhs_statement.expressions[expression_index];
                Expression const& rhs_expression = rhs_statement.expressions[expression_index];

                if (lhs_expression.data != rhs_expression.data)
                    return false;
            }
        }

        return true;
    }

    Declaration_database create_declaration_database()
    {
        return {};
    }

    static void set_dependencies(
        Declaration_database& database,
        std::string_view const module_name,
        Module_dependencies const& dependencies
    )
    {
        database.dependencies[module_name.data()] = &dependencies;
    }

    void add_declarations(
        Declaration_database& database,
        std::string_view const module_name,
        bool const are_export,
        std::span<iris::Alias_type_declaration const> const alias_type_declarations,
        std::span<iris::Enum_declaration const> const enum_declarations,
        std::span<iris::Forward_declaration const> forward_declarations,
        std::span<iris::Global_variable_declaration const> global_variable_declarations,
        std::span<iris::Lambda_declaration const> const lambda_declarations,
        std::span<iris::Struct_declaration const> const struct_declarations,
        std::span<iris::Union_declaration const> const union_declarations,
        std::span<iris::Function_declaration const> const function_declarations,
        std::span<iris::Function_constructor const> const function_constructors,
        std::span<iris::Type_constructor const> const type_constructors
    )
    {
        Declaration_map& map = database.map[module_name.data()];

        for (Forward_declaration const& declaration : forward_declarations)
        {
            map.insert(std::make_pair(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = are_export}));
        }

        for (Alias_type_declaration const& declaration : alias_type_declarations)
        {
            map.insert_or_assign(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = are_export});
        }

        for (Enum_declaration const& declaration : enum_declarations)
        {
            map.insert_or_assign(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = are_export});
        }

        for (Function_constructor const& declaration : function_constructors)
        {
            map.insert_or_assign(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = are_export});
        }

        for (Function_declaration const& declaration : function_declarations)
        {
            map.insert_or_assign(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = are_export});
        }

        for (Global_variable_declaration const& declaration : global_variable_declarations)
        {
            map.insert_or_assign(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = are_export});
        }

        for (Lambda_declaration const& declaration : lambda_declarations)
        {
            map.insert_or_assign(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = are_export});
        }

        for (Struct_declaration const& declaration : struct_declarations)
        {
            map.insert_or_assign(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = are_export});
        }

        for (Type_constructor const& declaration : type_constructors)
        {
            map.insert_or_assign(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = are_export});
            database.has_tagged_unions |= find_tagged_union_of_type_constructor(declaration) != nullptr;
        }

        for (Union_declaration const& declaration : union_declarations)
        {
            map.insert_or_assign(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }});
        }
    }

    void add_declarations(
        Declaration_database& database,
        std::string_view const module_name,
        bool const are_export,
        Module_declarations const& declarations
    )
    {
        add_declarations(
            database,
            module_name,
            are_export,
            declarations.alias_type_declarations,
            declarations.enum_declarations,
            declarations.forward_declarations,
            declarations.global_variable_declarations,
            declarations.lambda_declarations,
            declarations.struct_declarations,
            declarations.union_declarations,
            declarations.function_declarations,
            declarations.function_constructors,
            declarations.type_constructors
        );

        // After the structs, because the struct with the layout of a tagged union has the same name.
        Declaration_map& map = database.map[module_name.data()];
        for (Tagged_union_declaration const& declaration : declarations.tagged_union_declarations)
            map.insert_or_assign(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = are_export});
        database.has_tagged_unions |= !declarations.tagged_union_declarations.empty();
    }

    void add_declarations(
        Declaration_database& database,
        Module const& core_module
    )
    {
        set_dependencies(database, core_module.name, core_module.dependencies);
        database.modules.insert_or_assign(core_module.name, &core_module);

        add_declarations(
            database,
            core_module.name,
            true,
            core_module.export_declarations
        );

        add_declarations(
            database,
            core_module.name,
            false,
            core_module.internal_declarations
        );
    }

    void add_struct_declaration(
        Declaration_database& database,
        std::string_view const module_name,
        bool const is_export,
        iris::Struct_declaration const& declaration
    )
    {
        Declaration_map& map = database.map[module_name.data()];
        map.insert(std::make_pair(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = is_export}));
    }

    void add_union_declaration(
        Declaration_database& database,
        std::string_view const module_name,
        bool const is_export,
        iris::Union_declaration const& declaration
    )
    {
        Declaration_map& map = database.map[module_name.data()];
        map.insert(std::make_pair(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = is_export}));
    }

    void add_tagged_union_declaration(
        Declaration_database& database,
        std::string_view const module_name,
        bool const is_export,
        iris::Tagged_union_declaration const& declaration
    )
    {
        Declaration_map& map = database.map[module_name.data()];
        map.insert(std::make_pair(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = is_export}));
        database.has_tagged_unions = true;
    }

    void add_function_declaration(
        Declaration_database& database,
        std::string_view const module_name,
        bool const is_export,
        iris::Function_declaration const& declaration
    )
    {
        Declaration_map& map = database.map[module_name.data()];
        map.insert(std::make_pair(declaration.name, Declaration{ .data = &declaration, .module_name = std::pmr::string{ module_name }, .is_export = is_export}));
    }

    Module const* find_module(
        Declaration_database const& database,
        std::string_view const module_name
    )
    {
        auto const location = database.modules.find(module_name);
        return location != database.modules.end() ? location->second : nullptr;
    }

    Module_dependencies const& get_module_dependencies(
        Declaration_database const& database,
        std::string_view const module_name
    )
    {
        return *database.dependencies.at(module_name.data());
    }

    std::optional<Declaration> find_declaration(
        Declaration_database const& database,
        std::string_view const module_name,
        std::string_view const declaration_name
    )
    {
        auto const declaration_map_location = database.map.find(module_name);
        if (declaration_map_location == database.map.end())
            return std::nullopt;

        Declaration_map const& declaration_map = declaration_map_location->second;
        auto const declaration_location = declaration_map.find(declaration_name);
        if (declaration_location == declaration_map.end())
            return std::nullopt;

        return declaration_location->second;
    }

    std::optional<Declaration> find_declaration(
        Declaration_database const& database,
        Type_reference const& type_reference
    )
    {
        if (std::holds_alternative<Custom_type_reference>(type_reference.data))
        {
            Custom_type_reference const& custom_type_reference = std::get<Custom_type_reference>(type_reference.data);
            std::string_view const declaration_module_name = custom_type_reference.module_reference.name;
            std::string_view const declaration_name = custom_type_reference.name;
            return find_declaration(database, declaration_module_name, declaration_name);
        }
        else if (std::holds_alternative<Type_instance>(type_reference.data))
        {
            Type_instance const& type_instance = std::get<Type_instance>(type_reference.data);
            std::string_view const declaration_module_name = type_instance.type_constructor.module_reference.name;
            std::pmr::string const mangled_name = mangle_type_instance_name(type_instance);
            std::optional<Declaration> const instanced_declaration = find_declaration(database, declaration_module_name, mangled_name);
            if (instanced_declaration.has_value())
                return instanced_declaration;

            return find_declaration(database, declaration_module_name, type_instance.type_constructor.name);
        }

        return std::nullopt;
    }

    std::optional<Declaration> find_underlying_declaration(
        Declaration_database const& database,
        std::string_view const module_name,
        std::string_view const declaration_name
    )
    {
        std::optional<Declaration> optional_declaration = find_declaration(
            database,
            module_name,
            declaration_name
        );
        if (!optional_declaration.has_value())
            return std::nullopt;

        return get_underlying_declaration(
            database,
            optional_declaration.value()
        );
    }

    std::optional<Declaration> find_underlying_declaration(
        Declaration_database const& database,
        Type_reference const& type_reference
    )
    {
        std::optional<Declaration> optional_declaration = find_declaration(
            database,
            type_reference
        );
        if (!optional_declaration.has_value())
            return std::nullopt;

        return get_underlying_declaration(
            database,
            optional_declaration.value()
        );
    }

    std::optional<Declaration> find_declaration_using_import_alias(
        Declaration_database const& database,
        std::string_view const current_module_name,
        std::string_view const import_alias_name,
        std::string_view const declaration_name
    )
    {
        Module_dependencies const& dependencies = get_module_dependencies(database, current_module_name);

        std::optional<std::string_view> const module_name = find_module_name_using_import_alias(dependencies, import_alias_name);
        if (!module_name.has_value())
            return std::nullopt;

        return find_declaration(
            database,
            module_name.value(),
            declaration_name
        );
    }

    std::optional<Declaration> find_underlying_declaration_using_import_alias(
        Declaration_database const& database,
        std::string_view const current_module_name,
        std::string_view const import_alias_name,
        std::string_view const declaration_name
    )
    {
        std::optional<Declaration> optional_declaration = find_declaration_using_import_alias(
            database,
            current_module_name,
            import_alias_name,
            declaration_name
        );
        if (!optional_declaration.has_value())
            return std::nullopt;

        return get_underlying_declaration(
            database,
            optional_declaration.value()
        );
    }

    struct Integer_value
    {
        std::int64_t value = 0;
        std::uint32_t number_of_bits = 32;
        bool is_signed = true;
    };

    // Constants that are defined by each other would never end.
    static constexpr std::uint32_t maximum_evaluation_depth = 64;

    struct Evaluate_integer_parameters
    {
        Declaration_database const& database;
        std::string_view module_name;
        // The values of the enum that come before the one being evaluated, which it can name.
        std::span<Enum_value const> enum_values;
        std::span<std::int32_t const> enum_numbers;
        std::uint32_t depth = 0;
    };

    // Keeps only the bits of the type, as the generated code does.
    static Integer_value create_integer_value(std::uint64_t const bits, std::uint32_t const number_of_bits, bool const is_signed)
    {
        if (number_of_bits >= 64)
            return { static_cast<std::int64_t>(bits), number_of_bits, is_signed };

        std::uint64_t const mask = (std::uint64_t{1} << number_of_bits) - 1;
        std::uint64_t value = bits & mask;
        if (is_signed && ((value >> (number_of_bits - 1)) & 1) != 0)
            value |= ~mask;

        return { static_cast<std::int64_t>(value), number_of_bits, is_signed };
    }

    static Integer_value create_bool_value(bool const value)
    {
        return { value ? 1 : 0, 1, false };
    }

    // The type of the values of a type that evaluate_integer_expression can calculate.
    static std::optional<Integer_value> get_zero_of_type(Declaration_database const& database, Type_reference const& type)
    {
        std::optional<Type_reference> const underlying_type = get_underlying_type(database, type);
        if (!underlying_type.has_value())
            return std::nullopt;

        if (is_enum_type(database, underlying_type.value()))
            return Integer_value{ 0, 32, true };

        if (std::holds_alternative<Integer_type>(underlying_type->data))
        {
            Integer_type const& integer_type = std::get<Integer_type>(underlying_type->data);
            return Integer_value{ 0, integer_type.number_of_bits, integer_type.is_signed };
        }

        if (!std::holds_alternative<Fundamental_type>(underlying_type->data))
            return std::nullopt;

        // The size of C_long depends on the target.
        bool const is_signed = is_signed_integer(underlying_type.value());
        switch (std::get<Fundamental_type>(underlying_type->data))
        {
        case Fundamental_type::Byte:
        case Fundamental_type::C_char:
        case Fundamental_type::C_schar:
        case Fundamental_type::C_uchar: return Integer_value{ 0, 8, is_signed };
        case Fundamental_type::C_short:
        case Fundamental_type::C_ushort: return Integer_value{ 0, 16, is_signed };
        case Fundamental_type::C_int:
        case Fundamental_type::C_uint: return Integer_value{ 0, 32, is_signed };
        case Fundamental_type::C_longlong:
        case Fundamental_type::C_ulonglong: return Integer_value{ 0, 64, is_signed };
        default: return std::nullopt;
        }
    }

    // A character as it is written in the source: `a` or `\\n`.
    static std::optional<char> evaluate_character(std::string_view const text)
    {
        if (text.size() == 1 && text[0] != '\\')
            return text[0];
        if (text.size() != 2 || text[0] != '\\')
            return std::nullopt;

        switch (text[1])
        {
        case '\\':
        case '"':
        case '\'': return text[1];
        case 'n': return '\n';
        case 't': return '\t';
        case 'r': return '\r';
        case '0': return '\0';
        default: return std::nullopt;
        }
    }

    static std::optional<Integer_value> evaluate_integer_binary_operation(
        Binary_operation const operation,
        Integer_value const& left,
        Integer_value const& right
    )
    {
        std::uint64_t const left_bits = static_cast<std::uint64_t>(left.value);
        std::uint64_t const right_bits = static_cast<std::uint64_t>(right.value);

        auto const create_result = [&](std::uint64_t const bits) -> Integer_value
        {
            return create_integer_value(bits, left.number_of_bits, left.is_signed);
        };

        switch (operation)
        {
        case Binary_operation::Add: return create_result(left_bits + right_bits);
        case Binary_operation::Subtract: return create_result(left_bits - right_bits);
        case Binary_operation::Multiply: return create_result(left_bits * right_bits);
        case Binary_operation::Bitwise_and: return create_result(left_bits & right_bits);
        case Binary_operation::Bitwise_or: return create_result(left_bits | right_bits);
        case Binary_operation::Bitwise_xor: return create_result(left_bits ^ right_bits);
        case Binary_operation::Divide:
        case Binary_operation::Modulus:
        {
            bool const is_division = operation == Binary_operation::Divide;
            if (right.value == 0 || (left.is_signed && right.value == -1 && left.value == std::numeric_limits<std::int64_t>::min()))
                return std::nullopt;
            if (left.is_signed)
                return create_result(static_cast<std::uint64_t>(is_division ? left.value / right.value : left.value % right.value));
            return create_result(is_division ? left_bits / right_bits : left_bits % right_bits);
        }
        case Binary_operation::Bit_shift_left:
        case Binary_operation::Bit_shift_right:
        {
            if (right_bits >= left.number_of_bits)
                return std::nullopt;
            if (operation == Binary_operation::Bit_shift_left)
                return create_result(left_bits << right_bits);
            return create_result(left.is_signed ? static_cast<std::uint64_t>(left.value >> right_bits) : left_bits >> right_bits);
        }
        case Binary_operation::Equal: return create_bool_value(left_bits == right_bits);
        case Binary_operation::Not_equal: return create_bool_value(left_bits != right_bits);
        case Binary_operation::Less_than: return create_bool_value(left.is_signed ? left.value < right.value : left_bits < right_bits);
        case Binary_operation::Less_than_or_equal_to: return create_bool_value(left.is_signed ? left.value <= right.value : left_bits <= right_bits);
        case Binary_operation::Greater_than: return create_bool_value(left.is_signed ? left.value > right.value : left_bits > right_bits);
        case Binary_operation::Greater_than_or_equal_to: return create_bool_value(left.is_signed ? left.value >= right.value : left_bits >= right_bits);
        case Binary_operation::Logical_and: return create_bool_value(left.value != 0 && right.value != 0);
        case Binary_operation::Logical_or: return create_bool_value(left.value != 0 || right.value != 0);
        default:
            return std::nullopt;
        }
    }

    static std::optional<Integer_value> evaluate_integer_expression(
        Statement const& statement,
        Expression_index const expression_index,
        Evaluate_integer_parameters const& parameters
    );

    static std::optional<Integer_value> evaluate_integer_constant(
        std::optional<Declaration> const& declaration,
        Evaluate_integer_parameters const& parameters
    )
    {
        if (parameters.depth >= maximum_evaluation_depth || !declaration.has_value() || !std::holds_alternative<Global_variable_declaration const*>(declaration->data))
            return std::nullopt;

        Global_variable_declaration const& variable = *std::get<Global_variable_declaration const*>(declaration->data);
        if (variable.global_type == Global_variable_type::Mutable)
            return std::nullopt;

        return evaluate_integer_expression(
            variable.initial_value,
            { .expression_index = 0 },
            { .database = parameters.database, .module_name = declaration->module_name, .depth = parameters.depth + 1 }
        );
    }

    static std::optional<std::pmr::vector<std::int32_t>> evaluate_enum_values(
        Declaration_database const& database,
        std::string_view const module_name,
        Enum_declaration const& declaration,
        std::uint32_t const depth,
        std::pmr::polymorphic_allocator<> const& output_allocator
    );

    // Evaluates `Kind.Circle`, where `declaration` is `Kind`.
    static std::optional<Integer_value> evaluate_enum_member(
        std::optional<Declaration> const& declaration,
        std::string_view const member_name,
        Evaluate_integer_parameters const& parameters
    )
    {
        if (parameters.depth >= maximum_evaluation_depth || !declaration.has_value() || !std::holds_alternative<Enum_declaration const*>(declaration->data))
            return std::nullopt;

        Enum_declaration const& enum_declaration = *std::get<Enum_declaration const*>(declaration->data);
        auto const location = std::find_if(
            enum_declaration.values.begin(),
            enum_declaration.values.end(),
            [&](Enum_value const& value) -> bool { return value.name == member_name; }
        );
        if (location == enum_declaration.values.end())
            return std::nullopt;

        std::optional<std::pmr::vector<std::int32_t>> const numbers = evaluate_enum_values(parameters.database, declaration->module_name, enum_declaration, parameters.depth + 1, {});
        if (!numbers.has_value())
            return std::nullopt;

        return Integer_value{ .value = numbers.value()[std::distance(enum_declaration.values.begin(), location)] };
    }

    std::optional<Integer_value> evaluate_integer_expression(
        Statement const& statement,
        Expression_index const expression_index,
        Evaluate_integer_parameters const& parameters
    )
    {
        if (expression_index.expression_index >= statement.expressions.size())
            return std::nullopt;

        Expression const& expression = statement.expressions[expression_index.expression_index];

        if (std::holds_alternative<Constant_expression>(expression.data))
        {
            Constant_expression const& constant = std::get<Constant_expression>(expression.data);
            if (is_bool(constant.type))
                return create_bool_value(constant.data == "true");

            std::optional<Integer_value> const zero = get_zero_of_type(parameters.database, constant.type);
            if (!zero.has_value())
                return std::nullopt;

            if (constant.type == create_fundamental_type_type_reference(Fundamental_type::C_char))
            {
                std::optional<char> const character = evaluate_character(constant.data);
                return character.has_value() ? std::optional<Integer_value>{ create_integer_value(static_cast<unsigned char>(character.value()), zero->number_of_bits, zero->is_signed) } : std::nullopt;
            }

            std::optional<std::uint64_t> const value = parse_integer_constant(constant.data);
            if (!value.has_value())
                return std::nullopt;

            return create_integer_value(value.value(), zero->number_of_bits, zero->is_signed);
        }

        if (std::holds_alternative<Parenthesis_expression>(expression.data))
            return evaluate_integer_expression(statement, std::get<Parenthesis_expression>(expression.data).expression, parameters);

        if (std::holds_alternative<Cast_expression>(expression.data))
        {
            Cast_expression const& cast = std::get<Cast_expression>(expression.data);
            std::optional<Integer_value> const zero = get_zero_of_type(parameters.database, cast.destination_type);
            if (!zero.has_value())
                return std::nullopt;

            std::optional<Integer_value> const source = evaluate_integer_expression(statement, cast.source, parameters);
            if (!source.has_value())
                return std::nullopt;

            return create_integer_value(static_cast<std::uint64_t>(source->value), zero->number_of_bits, zero->is_signed);
        }

        if (std::holds_alternative<Unary_expression>(expression.data))
        {
            Unary_expression const& unary = std::get<Unary_expression>(expression.data);
            std::optional<Integer_value> const operand = evaluate_integer_expression(statement, unary.expression, parameters);
            if (!operand.has_value())
                return std::nullopt;

            std::uint64_t const bits = static_cast<std::uint64_t>(operand->value);
            if (unary.operation == Unary_operation::Minus)
                return create_integer_value(0 - bits, operand->number_of_bits, operand->is_signed);
            if (unary.operation == Unary_operation::Not)
                return create_bool_value(bits == 0);
            if (unary.operation == Unary_operation::Bitwise_not)
                return create_integer_value(~bits, operand->number_of_bits, operand->is_signed);
            return std::nullopt;
        }

        if (std::holds_alternative<Binary_expression>(expression.data))
        {
            Binary_expression const& binary = std::get<Binary_expression>(expression.data);
            // Values that are defined by each other fail on the left side, and trying the right side too would take very long.
            std::optional<Integer_value> const left = evaluate_integer_expression(statement, binary.left_hand_side, parameters);
            if (!left.has_value())
                return std::nullopt;

            std::optional<Integer_value> const right = evaluate_integer_expression(statement, binary.right_hand_side, parameters);
            if (!right.has_value())
                return std::nullopt;

            return evaluate_integer_binary_operation(binary.operation, left.value(), right.value());
        }

        if (std::holds_alternative<Variable_expression>(expression.data))
        {
            std::string_view const name = std::get<Variable_expression>(expression.data).name;

            for (std::size_t index = 0; index < parameters.enum_numbers.size(); ++index)
            {
                if (parameters.enum_values[index].name == name)
                    return Integer_value{ .value = parameters.enum_numbers[index] };
            }

            return evaluate_integer_constant(find_declaration(parameters.database, parameters.module_name, name), parameters);
        }

        if (std::holds_alternative<Access_expression>(expression.data))
        {
            Access_expression const& access = std::get<Access_expression>(expression.data);
            if (access.expression.expression_index >= statement.expressions.size())
                return std::nullopt;

            Expression const& left = statement.expressions[access.expression.expression_index];

            // `alias.Kind.Circle`
            if (std::holds_alternative<Access_expression>(left.data))
            {
                Access_expression const& enum_access = std::get<Access_expression>(left.data);
                if (enum_access.expression.expression_index >= statement.expressions.size())
                    return std::nullopt;

                Expression const& module_alias = statement.expressions[enum_access.expression.expression_index];
                if (!std::holds_alternative<Variable_expression>(module_alias.data))
                    return std::nullopt;

                return evaluate_enum_member(
                    find_enum_or_tag_enum(parameters.database, find_underlying_declaration_using_import_alias(parameters.database, parameters.module_name, std::get<Variable_expression>(module_alias.data).name, enum_access.member_name)),
                    access.member_name,
                    parameters
                );
            }

            if (!std::holds_alternative<Variable_expression>(left.data))
                return std::nullopt;

            std::string_view const left_name = std::get<Variable_expression>(left.data).name;

            // `Kind.Circle`
            std::optional<Declaration> const enum_declaration = find_enum_or_tag_enum(parameters.database, find_underlying_declaration(parameters.database, parameters.module_name, left_name));
            if (enum_declaration.has_value())
                return evaluate_enum_member(enum_declaration, access.member_name, parameters);

            // `alias.g_constant`
            return evaluate_integer_constant(
                find_declaration_using_import_alias(parameters.database, parameters.module_name, left_name, access.member_name),
                parameters
            );
        }

        return std::nullopt;
    }

    std::optional<std::int64_t> evaluate_integer_expression(
        Declaration_database const& database,
        std::string_view const module_name,
        Statement const& statement,
        Expression_index const expression_index
    )
    {
        std::optional<Integer_value> const value = evaluate_integer_expression(statement, expression_index, { .database = database, .module_name = module_name });
        return value.has_value() ? std::optional<std::int64_t>{ value->value } : std::nullopt;
    }

    bool is_enum_member_expression(
        Declaration_database const& database,
        std::string_view const module_name,
        Statement const& statement,
        Expression_index const expression_index
    )
    {
        auto const get_access_expression = [&](std::size_t const index) -> Access_expression const*
        {
            return index < statement.expressions.size() ? std::get_if<Access_expression>(&statement.expressions[index].data) : nullptr;
        };
        auto const get_variable_expression = [&](std::size_t const index) -> Variable_expression const*
        {
            return index < statement.expressions.size() ? std::get_if<Variable_expression>(&statement.expressions[index].data) : nullptr;
        };

        Access_expression const* const access = get_access_expression(expression_index.expression_index);
        if (access == nullptr)
            return false;

        std::optional<Declaration> declaration;
        if (Variable_expression const* const type_name = get_variable_expression(access->expression.expression_index))
        {
            declaration = find_underlying_declaration(database, module_name, type_name->name);
        }
        else if (Access_expression const* const type_access = get_access_expression(access->expression.expression_index))
        {
            if (Variable_expression const* const module_alias = get_variable_expression(type_access->expression.expression_index))
                declaration = find_underlying_declaration_using_import_alias(database, module_name, module_alias->name, type_access->member_name);
        }

        declaration = find_enum_or_tag_enum(database, declaration);
        if (!declaration.has_value())
            return false;

        std::pmr::vector<Enum_value> const& values = std::get<Enum_declaration const*>(declaration->data)->values;
        return std::any_of(values.begin(), values.end(), [&](Enum_value const& value) -> bool { return value.name == access->member_name; });
    }

    std::optional<std::pmr::vector<std::int32_t>> evaluate_enum_values(
        Declaration_database const& database,
        std::string_view const module_name,
        Enum_declaration const& declaration,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        return evaluate_enum_values(database, module_name, declaration, 0, output_allocator);
    }

    static std::pmr::vector<std::int32_t> evaluate_leading_enum_values(
        Declaration_database const& database,
        std::string_view const module_name,
        Enum_declaration const& declaration,
        std::uint32_t const depth,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        std::pmr::vector<std::int32_t> numbers{output_allocator};
        numbers.reserve(declaration.values.size());

        for (Enum_value const& enum_value : declaration.values)
        {
            if (!enum_value.value.has_value())
            {
                // One more than the value before it.
                std::uint32_t const previous = numbers.empty() ? std::uint32_t{0} - 1 : static_cast<std::uint32_t>(numbers.back());
                numbers.push_back(static_cast<std::int32_t>(previous + 1));
                continue;
            }

            std::optional<Integer_value> const value = evaluate_integer_expression(
                enum_value.value.value(),
                { .expression_index = 0 },
                { .database = database, .module_name = module_name, .enum_values = declaration.values, .enum_numbers = numbers, .depth = depth }
            );
            if (!value.has_value())
                return numbers;

            numbers.push_back(static_cast<std::int32_t>(value->value));
        }

        return numbers;
    }

    std::pmr::vector<std::int32_t> evaluate_leading_enum_values(
        Declaration_database const& database,
        std::string_view const module_name,
        Enum_declaration const& declaration,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        return evaluate_leading_enum_values(database, module_name, declaration, 0, output_allocator);
    }

    static std::optional<std::pmr::vector<std::int32_t>> evaluate_enum_values(
        Declaration_database const& database,
        std::string_view const module_name,
        Enum_declaration const& declaration,
        std::uint32_t const depth,
        std::pmr::polymorphic_allocator<> const& output_allocator
    )
    {
        std::pmr::vector<std::int32_t> numbers = evaluate_leading_enum_values(database, module_name, declaration, depth, output_allocator);
        if (numbers.size() != declaration.values.size())
            return std::nullopt;

        return numbers;
    }

    std::optional<Declaration> find_tag_enum(
        Declaration_database const& database,
        std::optional<Declaration> const& tagged_union_declaration
    )
    {
        if (!tagged_union_declaration.has_value())
            return std::nullopt;

        // The tag is the same enum in every instance of a type constructor.
        Tagged_union_declaration const* const tagged_union =
            std::holds_alternative<Type_constructor const*>(tagged_union_declaration->data) ?
            find_tagged_union_of_type_constructor(*std::get<Type_constructor const*>(tagged_union_declaration->data)) :
            std::holds_alternative<Tagged_union_declaration const*>(tagged_union_declaration->data) ?
            std::get<Tagged_union_declaration const*>(tagged_union_declaration->data) :
            nullptr;
        if (tagged_union == nullptr)
            return std::nullopt;

        std::optional<Declaration> tag_declaration = find_underlying_declaration(database, tagged_union->tag_type);
        if (!tag_declaration.has_value() || !std::holds_alternative<Enum_declaration const*>(tag_declaration->data))
            return std::nullopt;

        return tag_declaration;
    }

    std::optional<Declaration> find_enum_or_tag_enum(
        Declaration_database const& database,
        std::optional<Declaration> const& declaration
    )
    {
        if (declaration.has_value() && std::holds_alternative<Enum_declaration const*>(declaration->data))
            return declaration;

        return find_tag_enum(database, declaration);
    }

    Tagged_union_declaration const* find_tagged_union_of_type_constructor(
        Type_constructor const& type_constructor
    )
    {
        for (Statement const& statement : type_constructor.statements)
        {
            for (Expression const& expression : statement.expressions)
            {
                if (std::holds_alternative<Tagged_union_expression>(expression.data))
                    return &std::get<Tagged_union_expression>(expression.data).declaration;
            }
        }

        return nullptr;
    }

    Union_declaration const* find_union_of_type_constructor(
        Type_constructor const& type_constructor
    )
    {
        for (Statement const& statement : type_constructor.statements)
        {
            for (Expression const& expression : statement.expressions)
            {
                if (std::holds_alternative<Union_expression>(expression.data))
                    return &std::get<Union_expression>(expression.data).declaration;
            }
        }

        return nullptr;
    }

    std::shared_ptr<Tagged_union_declaration const> find_tagged_union(
        Declaration_database const& database,
        Type_reference const& type_reference
    )
    {
        if (!database.has_tagged_unions)
            return nullptr;

        std::optional<Declaration> const declaration = find_underlying_declaration(database, type_reference);
        if (!declaration.has_value())
            return nullptr;

        // The database owns this one.
        if (std::holds_alternative<Tagged_union_declaration const*>(declaration->data))
            return std::shared_ptr<Tagged_union_declaration const>{ std::shared_ptr<void>{}, std::get<Tagged_union_declaration const*>(declaration->data) };

        // Until the instantiate pass runs, a type instance only has its type constructor.
        if (!std::holds_alternative<Type_constructor const*>(declaration->data) || find_tagged_union_of_type_constructor(*std::get<Type_constructor const*>(declaration->data)) == nullptr)
            return nullptr;

        std::optional<Type_reference> const underlying_type = get_underlying_type(database, type_reference);
        if (!underlying_type.has_value() || !std::holds_alternative<Type_instance>(underlying_type->data))
            return nullptr;

        Declaration_instance_storage storage = instantiate_type_instance(database, std::get<Type_instance>(underlying_type->data));
        if (!std::holds_alternative<Tagged_union_declaration>(storage.data))
            return nullptr;

        return std::make_shared<Tagged_union_declaration const>(std::move(std::get<Tagged_union_declaration>(storage.data)));
    }

    std::optional<std::size_t> find_member_index(
        Tagged_union_declaration const& declaration,
        std::string_view const member_name
    )
    {
        auto const location = std::find(declaration.member_names.begin(), declaration.member_names.end(), member_name);
        if (location == declaration.member_names.end())
            return std::nullopt;

        return static_cast<std::size_t>(std::distance(declaration.member_names.begin(), location));
    }

    std::optional<Type_reference> get_member_type(
        Tagged_union_declaration const& declaration,
        std::string_view const member_name
    )
    {
        if (member_name == "tag")
            return declaration.tag_type;

        std::optional<std::size_t> const member_index = find_member_index(declaration, member_name);
        return member_index.has_value() ? declaration.member_types[member_index.value()] : std::nullopt;
    }

    std::pmr::vector<Type_reference> get_data_member_types(
        Tagged_union_declaration const& declaration
    )
    {
        std::pmr::vector<Type_reference> types;
        for (std::optional<Type_reference> const& type : declaration.member_types)
        {
            if (type.has_value())
                types.push_back(type.value());
        }
        return types;
    }

    static std::pmr::string get_tagged_union_value_name(std::string_view const tagged_union_name)
    {
        return std::pmr::string{ std::format("{}__value", tagged_union_name) };
    }

    Struct_declaration create_tagged_union_struct_declaration(
        std::string_view const module_name,
        Tagged_union_declaration const& declaration
    )
    {
        Struct_declaration output{ .is_packed = false, .is_literal = false };
        output.name = declaration.name;
        output.unique_name = declaration.unique_name;
        output.member_types = { declaration.tag_type, create_custom_type_reference(module_name, get_tagged_union_value_name(declaration.name)) };
        output.member_names = { "tag", "value" };
        output.member_bit_fields = { std::nullopt, std::nullopt };
        output.member_default_values = { Statement{}, Statement{} };
        output.source_location = declaration.source_location;
        return output;
    }

    Union_declaration create_tagged_union_value_declaration(
        Tagged_union_declaration const& declaration
    )
    {
        Union_declaration output{};
        output.name = get_tagged_union_value_name(declaration.name);
        if (declaration.unique_name.has_value())
            output.unique_name = get_tagged_union_value_name(declaration.unique_name.value());
        output.source_location = declaration.source_location;
        if (declaration.member_source_positions.has_value())
            output.member_source_positions.emplace();

        for (std::size_t index = 0; index < declaration.member_types.size(); ++index)
        {
            if (!declaration.member_types[index].has_value())
                continue;

            output.member_types.push_back(declaration.member_types[index].value());
            output.member_names.push_back(declaration.member_names[index]);
            if (declaration.member_source_positions.has_value())
                output.member_source_positions->push_back(declaration.member_source_positions.value()[index]);
        }

        return output;
    }

    void add_tagged_union_layout_declarations(
        Module& core_module
    )
    {
        auto const add_to = [&](auto& declarations) -> void
        {
            for (Tagged_union_declaration const& declaration : declarations.tagged_union_declarations)
            {
                declarations.struct_declarations.push_back(create_tagged_union_struct_declaration(core_module.name, declaration));
                declarations.union_declarations.push_back(create_tagged_union_value_declaration(declaration));
            }
        };

        add_to(core_module.export_declarations);
        add_to(core_module.internal_declarations);
    }

    std::optional<Declaration> find_declaration_in_instanced_module_declarations(
        iris::Module_instanced_declarations const& declarations,
        std::string_view const module_name,
        std::string_view const declaration_name
    )
    {
        auto const create_declaration = [module_name](auto const& declaration_pointer) -> Declaration
        {
            return Declaration{
                .data = declaration_pointer,
                .module_name = std::pmr::string{ module_name },
                .is_export = false
            };
        };

        auto const find_declaration_in_list = [declaration_name, &create_declaration]<typename T>(std::pmr::deque<T> const& declaration_list) -> std::optional<Declaration>
        {
            auto const location = std::find_if(
                declaration_list.begin(),
                declaration_list.end(),
                [declaration_name](T const& declaration) -> bool { return declaration.name == declaration_name; }
            );
            if (location == declaration_list.end())
                return std::nullopt;

            return create_declaration(&*location);
        };

        if (std::optional<Declaration> declaration = find_declaration_in_list(declarations.function_declarations); declaration.has_value())
            return declaration;

        // Before the structs, because the struct with the layout of a tagged union has the same name.
        if (std::optional<Declaration> declaration = find_declaration_in_list(declarations.tagged_union_declarations); declaration.has_value())
            return declaration;

        if (std::optional<Declaration> declaration = find_declaration_in_list(declarations.struct_declarations); declaration.has_value())
            return declaration;

        if (std::optional<Declaration> declaration = find_declaration_in_list(declarations.union_declarations); declaration.has_value())
            return declaration;

        return std::nullopt;
    }

    namespace
    {
        struct Alias_visit_frame
        {
            Alias_type_declaration const* alias = nullptr;
            Alias_visit_frame const* previous = nullptr;
        };

        bool was_alias_visited(Alias_visit_frame const* frame, Alias_type_declaration const* const alias)
        {
            for (; frame != nullptr; frame = frame->previous)
            {
                if (frame->alias == alias)
                    return true;
            }

            return false;
        }
    }

    static std::optional<Type_reference> get_underlying_type(
        Declaration_database const& declaration_database,
        Type_reference const& type_reference,
        Alias_visit_frame const* const visited
    );

    static std::optional<Type_reference> get_underlying_type(
        Declaration_database const& declaration_database,
        Alias_type_declaration const& declaration,
        Alias_visit_frame const* const visited
    )
    {
        if (declaration.type.empty())
            return std::nullopt;

        return get_underlying_type(declaration_database, declaration.type[0], visited);
    }

    static std::optional<Type_reference> get_underlying_type(
        Declaration_database const& declaration_database,
        Type_reference const& type_reference,
        Alias_visit_frame const* const visited
    )
    {
        if (std::holds_alternative<Custom_type_reference>(type_reference.data))
        {
            Custom_type_reference const& data = std::get<Custom_type_reference>(type_reference.data);
            std::string_view const module_name = data.module_reference.name;

            std::optional<Declaration> const declaration = find_declaration(declaration_database, module_name, data.name);

            if (declaration.has_value() && std::holds_alternative<Alias_type_declaration const*>(declaration->data))
            {
                Alias_type_declaration const* alias_declaration = std::get<Alias_type_declaration const*>(declaration->data);

                // A cycle has no underlying type. Validation reports it against the alias itself.
                if (was_alias_visited(visited, alias_declaration))
                    return std::nullopt;

                Alias_visit_frame const frame{ .alias = alias_declaration, .previous = visited };

                std::optional<Type_reference> alias_type = get_underlying_type(declaration_database, *alias_declaration, &frame);
                return alias_type;
            }
            else
            {
                return type_reference;
            }
        }
        if (std::holds_alternative<Pointer_type>(type_reference.data))
        {
            Pointer_type const& data = std::get<Pointer_type>(type_reference.data);
            if (data.element_type.empty())
                return type_reference;

            std::optional<Type_reference> const underlying_element_type = get_underlying_type(declaration_database, data.element_type[0], visited);

            Pointer_type output{ .element_type = {}, .is_mutable = data.is_mutable, .is_owned = data.is_owned };
            if (underlying_element_type.has_value())
                output.element_type.push_back(underlying_element_type.value());

            return Type_reference{ .data = std::move(output) };
        }
        else
        {
            return type_reference;
        }
    }

    std::optional<Type_reference> get_underlying_type(
        Declaration_database const& declaration_database,
        Type_reference const& type_reference
    )
    {
        return get_underlying_type(declaration_database, type_reference, nullptr);
    }

    std::optional<Type_reference> get_underlying_type(
        Declaration_database const& declaration_database,
        std::optional<Type_reference> const& type_reference
    )
    {
        if (!type_reference.has_value())
            return std::nullopt;

        return get_underlying_type(declaration_database, type_reference.value(), nullptr);
    }

    std::optional<Type_reference> get_underlying_type(
        Declaration_database const& declaration_database,
        Alias_type_declaration const& declaration
    )
    {
        Alias_visit_frame const frame{ .alias = &declaration, .previous = nullptr };
        return get_underlying_type(declaration_database, declaration, &frame);
    }

    static std::optional<Declaration> get_underlying_declaration(
        Declaration_database const& declaration_database,
        Alias_type_declaration const& declaration,
        Alias_visit_frame const* const visited
    )
    {
        if (was_alias_visited(visited, &declaration))
            return std::nullopt;

        Alias_visit_frame const frame{ .alias = &declaration, .previous = visited };

        std::optional<Type_reference> const type_reference = get_underlying_type(declaration_database, declaration, &frame);
        if (type_reference.has_value())
        {
            if (std::holds_alternative<Custom_type_reference>(type_reference.value().data))
            {
                Custom_type_reference const& data = std::get<Custom_type_reference>(type_reference.value().data);
                std::string_view const module_name = data.module_reference.name;

                std::optional<Declaration> const underlying_declaration = find_declaration(declaration_database, module_name, data.name);
                if (underlying_declaration.has_value())
                {
                    Declaration const& underlying_declaration_value = underlying_declaration.value();
                    if (std::holds_alternative<Alias_type_declaration const*>(underlying_declaration_value.data))
                    {
                        Alias_type_declaration const* underlying_alias = std::get<Alias_type_declaration const*>(underlying_declaration_value.data);
                        return get_underlying_declaration(declaration_database, *underlying_alias, &frame);
                    }
                    else
                    {
                        return underlying_declaration;
                    }
                }
            }
            else if (std::holds_alternative<Type_instance>(type_reference.value().data))
            {
                std::optional<Declaration> const underlying_declaration = find_declaration(declaration_database, type_reference.value());
                return underlying_declaration;
            }
        }

        return std::nullopt;
    }

    std::optional<Declaration> get_underlying_declaration(
        Declaration_database const& declaration_database,
        Declaration const& declaration
    )
    {
        if (std::holds_alternative<Alias_type_declaration const*>(declaration.data))
        {
            Alias_type_declaration const& alias_type_declaration = *std::get<Alias_type_declaration const*>(declaration.data);
            return get_underlying_declaration(
                declaration_database,
                alias_type_declaration,
                nullptr
            );
        }
        else
        {
            return declaration;
        }
    }

    std::optional<Declaration> get_underlying_declaration(
        Declaration_database const& declaration_database,
        Alias_type_declaration const& declaration
    )
    {
        return get_underlying_declaration(declaration_database, declaration, nullptr);
    }

    Declaration_instance_storage instantiate_type_instance(
        Declaration_database const& declaration_database,
        Type_instance const& type_instance
    )
    {
        std::optional<Declaration> const declaration = find_declaration(declaration_database, type_instance.type_constructor.module_reference.name, type_instance.type_constructor.name);

        if (!declaration.has_value())
            throw std::runtime_error{"Could not find declaration when instantiating type!"};

        if (!std::holds_alternative<Type_constructor const*>(declaration.value().data))
            throw std::runtime_error{"Declaration to instantiate is not a type constructor!"};

        Type_constructor const& type_constructor = *std::get<Type_constructor const*>(declaration.value().data);

        std::pmr::polymorphic_allocator<> allocator = {}; // TODO

        iris::execution_engine::Execution_engine engine = iris::execution_engine::create_execution_engine(
            allocator
        );

        iris::execution_engine::Value_storage const created_declaration = iris::execution_engine::evaluate_type_constructor(
            engine,
            type_constructor,
            type_instance.arguments
        );

        if (std::holds_alternative<Struct_declaration>(created_declaration.data))
        {
            Struct_declaration struct_declaration = std::get<Struct_declaration>(created_declaration.data);
            struct_declaration.name = mangle_type_instance_name(type_instance);
            struct_declaration.unique_name = struct_declaration.name;

            return Declaration_instance_storage{.data = struct_declaration};
        }

        if (std::holds_alternative<Union_declaration>(created_declaration.data))
        {
            Union_declaration union_declaration = std::get<Union_declaration>(created_declaration.data);
            union_declaration.name = mangle_type_instance_name(type_instance);
            union_declaration.unique_name = union_declaration.name;

            return Declaration_instance_storage{.data = std::move(union_declaration)};
        }

        if (std::holds_alternative<Tagged_union_declaration>(created_declaration.data))
        {
            Tagged_union_declaration tagged_union_declaration = std::get<Tagged_union_declaration>(created_declaration.data);
            tagged_union_declaration.name = mangle_type_instance_name(type_instance);
            tagged_union_declaration.unique_name = tagged_union_declaration.name;

            return Declaration_instance_storage{.data = std::move(tagged_union_declaration)};
        }

        throw std::runtime_error{"Could not instantiate type instance!"};
    }

    std::optional<Declaration> find_underlying_declaration_or_instance(
        Declaration_database const& declaration_database,
        Type_reference const& type_reference,
        std::optional<Declaration_instance_storage>& instance_storage
    )
    {
        std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, type_reference);
        if (!declaration.has_value() || !std::holds_alternative<Type_constructor const*>(declaration->data))
            return declaration;

        std::optional<Type_reference> const underlying_type = get_underlying_type(declaration_database, type_reference);
        if (!underlying_type.has_value() || !std::holds_alternative<Type_instance>(underlying_type->data))
            return declaration;

        instance_storage = instantiate_type_instance(declaration_database, std::get<Type_instance>(underlying_type->data));

        Declaration instance = declaration.value();
        if (std::holds_alternative<Struct_declaration>(instance_storage->data))
            instance.data = &std::get<Struct_declaration>(instance_storage->data);
        else if (std::holds_alternative<Union_declaration>(instance_storage->data))
            instance.data = &std::get<Union_declaration>(instance_storage->data);
        else if (std::holds_alternative<Tagged_union_declaration>(instance_storage->data))
            instance.data = &std::get<Tagged_union_declaration>(instance_storage->data);
        return instance;
    }

    std::pmr::string mangle_type_instance_name(
        Type_instance const& type_instance
    )
    {
        std::size_t const type_instance_hash = Type_instance_hash{}(type_instance);
        return std::pmr::string{std::format(
            "{}{}{}{}{}",
            type_instance.type_constructor.module_reference.name,
            mangled_instance_separator,
            type_instance.type_constructor.name,
            mangled_instance_separator,
            type_instance_hash
        )};
    }

    std::string_view get_mangled_instance_separator()
    {
        return mangled_instance_separator;
    }

    std::optional<iris::Custom_type_reference> unmangle_type_instance_name(
        std::string_view const name
    )
    {
        std::optional<std::pair<std::string_view, std::string_view>> const parsed_name = parse_mangled_instance_name(name);
        if (!parsed_name.has_value())
            return std::nullopt;

        return iris::Custom_type_reference{
            .module_reference { .name = std::pmr::string{parsed_name->first} },
            .name = std::pmr::string{parsed_name->second}
        };
    }

    std::optional<Custom_type_reference> get_function_constructor_type_reference(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        Expression const& expression,
        Statement const& statement
    )
    {
        if (std::holds_alternative<Variable_expression>(expression.data))
        {
            Variable_expression const& variable_expression = std::get<Variable_expression>(expression.data);
            std::optional<Declaration> const declaration = find_declaration(declaration_database, module_name, variable_expression.name);
            if (!declaration.has_value() || !std::holds_alternative<Function_constructor const*>(declaration.value().data))
                return std::nullopt;

            return Custom_type_reference
            {
                .module_reference = {
                    .name = std::pmr::string{module_name}
                },
                .name = variable_expression.name
            };
        }
        else if (std::holds_alternative<Access_expression>(expression.data))
        {
            Access_expression const& access_expression = std::get<Access_expression>(expression.data);
            Expression const& left_hand_side_expression = statement.expressions[access_expression.expression.expression_index];
            if (!std::holds_alternative<Variable_expression>(left_hand_side_expression.data))
                return std::nullopt;

            Variable_expression const& variable_expression = std::get<Variable_expression>(left_hand_side_expression.data);
            Module_dependencies const& dependencies = get_module_dependencies(declaration_database, module_name);
            std::optional<std::string_view> const accessed_module_name = find_module_name_using_import_alias(dependencies, variable_expression.name);
            if (!accessed_module_name.has_value())
                return std::nullopt;

            return Custom_type_reference
            {
                .module_reference = {
                    .name = std::pmr::string{ accessed_module_name.value() }
                },
                .name = access_expression.member_name
            };
        }
        else if (std::holds_alternative<iris::Instance_call_expression>(expression.data))
        {
            Instance_call_expression const& data = std::get<iris::Instance_call_expression>(expression.data);

            return get_function_constructor_type_reference(
                declaration_database,
                module_name,
                statement.expressions[data.left_hand_side.expression_index],
                statement
            );
        }

        return std::nullopt;
    }

    Instance_call_key create_instance_call_key(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        Instance_call_expression const& expression,
        Statement const& statement
    )
    {
        std::optional<Custom_type_reference> const custom_type_reference = get_function_constructor_type_reference(
            declaration_database,
            module_name,
            statement.expressions[expression.left_hand_side.expression_index],
            statement
        );
        if (!custom_type_reference.has_value())
            throw std::runtime_error("Could not find function constructor for instance call");

        return Instance_call_key
        {
            .module_name = std::pmr::string{ custom_type_reference->module_reference.name },
            .function_constructor_name = custom_type_reference->name,
            .arguments = expression.arguments
        };
    }

    std::optional<Type_reference> get_reflection_element_type(
        Declaration_database const& declaration_database,
        Type_reference const& type_reference
    )
    {
        std::optional<Type_reference> const underlying_type = get_underlying_type(declaration_database, type_reference);
        Type_reference const& resolved_type = underlying_type.has_value() ? underlying_type.value() : type_reference;

        std::pmr::vector<Type_reference> const* element_type = nullptr;
        if (std::holds_alternative<Pointer_type>(resolved_type.data))
            element_type = &std::get<Pointer_type>(resolved_type.data).element_type;
        else if (std::holds_alternative<Array_slice_type>(resolved_type.data))
            element_type = &std::get<Array_slice_type>(resolved_type.data).element_type;
        else if (std::holds_alternative<Constant_array_type>(resolved_type.data))
            element_type = &std::get<Constant_array_type>(resolved_type.data).value_type;
        else if (std::holds_alternative<Fixed_capacity_array_type>(resolved_type.data))
            element_type = &std::get<Fixed_capacity_array_type>(resolved_type.data).value_type;

        if (element_type == nullptr || element_type->empty())
            return std::nullopt;

        return element_type->front();
    }

    std::optional<Type_reference> get_reflection_member_type(
        Declaration_database const& declaration_database,
        Type_reference const& type_reference,
        std::uint64_t const member_index
    )
    {
        auto const get_member_type = [&](std::pmr::vector<Type_reference> const& member_types) -> std::optional<Type_reference>
        {
            if (member_index >= member_types.size())
                return std::nullopt;

            return member_types[member_index];
        };

        std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, type_reference);
        if (!declaration.has_value())
            return std::nullopt;

        if (std::holds_alternative<Struct_declaration const*>(declaration->data))
            return get_member_type(std::get<Struct_declaration const*>(declaration->data)->member_types);

        if (std::holds_alternative<Union_declaration const*>(declaration->data))
            return get_member_type(std::get<Union_declaration const*>(declaration->data)->member_types);

        if (std::holds_alternative<Tagged_union_declaration const*>(declaration->data))
        {
            // Only the members that carry data. The enum of the tag has the names of all members.
            return get_member_type(get_data_member_types(*std::get<Tagged_union_declaration const*>(declaration->data)));
        }

        // Until the instantiate pass runs, a type instance only has its type constructor.
        if (std::holds_alternative<Type_constructor const*>(declaration->data))
        {
            std::optional<Type_reference> const underlying_type = get_underlying_type(declaration_database, type_reference);
            if (!underlying_type.has_value() || !std::holds_alternative<Type_instance>(underlying_type->data))
                return std::nullopt;

            Declaration_instance_storage const storage = instantiate_type_instance(declaration_database, std::get<Type_instance>(underlying_type->data));
            if (std::holds_alternative<Struct_declaration>(storage.data))
                return get_member_type(std::get<Struct_declaration>(storage.data).member_types);
            if (std::holds_alternative<Union_declaration>(storage.data))
                return get_member_type(std::get<Union_declaration>(storage.data).member_types);
            if (std::holds_alternative<Tagged_union_declaration>(storage.data))
                return get_member_type(get_data_member_types(std::get<Tagged_union_declaration>(storage.data)));
        }

        return std::nullopt;
    }

    static std::optional<Type_reference> resolve_reflection_type(
        Declaration_database const& declaration_database,
        Statement const& statement,
        Reflection_expression const& expression
    )
    {
        if (expression.type_arguments.size() != 1)
            return std::nullopt;

        if (expression.name == "element_type")
            return get_reflection_element_type(declaration_database, expression.type_arguments[0]);

        if (expression.name == "member_type" && expression.arguments.size() == 1)
        {
            Expression const& index_expression = statement.expressions[expression.arguments[0].expression_index];
            if (!std::holds_alternative<Constant_expression>(index_expression.data))
                return std::nullopt;

            std::optional<std::uint64_t> const member_index = parse_integer_constant(std::get<Constant_expression>(index_expression.data).data);
            if (!member_index.has_value())
                return std::nullopt;

            return get_reflection_member_type(declaration_database, expression.type_arguments[0], member_index.value());
        }

        return std::nullopt;
    }

    std::optional<std::pmr::vector<Statement>> resolve_instance_call_arguments(
        Declaration_database const& declaration_database,
        std::span<Statement const> const arguments
    )
    {
        std::pmr::vector<Statement> resolved_arguments{ arguments.begin(), arguments.end() };

        for (Statement& argument : resolved_arguments)
        {
            if (argument.expressions.empty() || !std::holds_alternative<Reflection_expression>(argument.expressions[0].data))
                continue;

            std::optional<Type_reference> type = resolve_reflection_type(
                declaration_database,
                argument,
                std::get<Reflection_expression>(argument.expressions[0].data)
            );
            if (!type.has_value())
                return std::nullopt;

            // Only the type is left, so that the argument hashes like one that names the type itself.
            Expression type_expression{ .data = Type_expression{ .type = std::move(type.value()) }, .source_range = argument.expressions[0].source_range };
            argument.expressions.clear();
            argument.expressions.push_back(std::move(type_expression));
        }

        return resolved_arguments;
    }

    Function_constructor const* get_function_constructor(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        std::string_view const declaration_name
    )
    {
        std::optional<Declaration> const declaration = find_declaration(declaration_database, module_name, declaration_name);
        if (!declaration.has_value() || !std::holds_alternative<Function_constructor const*>(declaration.value().data))
            return nullptr;

        return std::get<Function_constructor const*>(declaration.value().data);
    }

    Function_constructor const* get_function_constructor(
        Declaration_database const& declaration_database,
        Custom_type_reference const& custom_type_reference
    )
    {
        return get_function_constructor(declaration_database, custom_type_reference.module_reference.name, custom_type_reference.name);
    }

    Function_constructor const* get_function_constructor(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        Expression const& expression,
        Statement const& statement
    )
    {
        std::optional<Custom_type_reference> const custom_type_reference = get_function_constructor_type_reference(
            declaration_database,
            module_name,
            expression,
            statement
        );
        if (!custom_type_reference.has_value())
            return nullptr;

        return get_function_constructor(declaration_database, *custom_type_reference);
    }

    std::optional<Function_expression> get_instance_call_function_expression(
        Declaration_database const& declaration_database,
        Module const& core_module,
        Instance_call_key const& key
    )
    {
        std::string const mangled_name = mangle_instance_call_name(key);
        std::optional<Declaration> const declaration = find_declaration(declaration_database, key.module_name, mangled_name);
        if (!declaration.has_value() || !std::holds_alternative<Function_declaration const*>(declaration->data))
            return std::nullopt;

        Function_declaration const& function_declaration = *std::get<Function_declaration const*>(declaration->data);

        for (Function_definition const& definition : core_module.definitions.function_definitions)
        {
            if (definition.name == function_declaration.name)
            {
                return Function_expression{ .declaration = function_declaration, .definition = definition };
            }
        }

        return std::nullopt;
    }

    std::string mangle_instance_call_name(
        Instance_call_key const& key
    )
    {
        std::size_t const instance_call_hash = Instance_call_key_hash{}(key);
        return std::format(
            "{}{}{}{}{}",
            key.module_name,
            mangled_instance_separator,
            key.function_constructor_name,
            mangled_instance_separator,
            instance_call_hash
        );
    }

    std::optional<iris::Custom_type_reference> unmangle_instance_call_name(
        std::string_view const name
    )
    {
        std::optional<std::pair<std::string_view, std::string_view>> const parsed_name = parse_mangled_instance_name(name);
        if (!parsed_name.has_value())
            return std::nullopt;

        return iris::Custom_type_reference{
            .module_reference { .name = std::pmr::string{parsed_name->first} },
            .name = std::pmr::string{parsed_name->second}
        };
    }

    Function_expression create_instance_call_expression_value(
        Function_constructor const& function_constructor,
        std::span<Statement const> const arguments,
        Instance_call_key const& key
    )
    {
        std::pmr::polymorphic_allocator<> allocator = {}; // TODO

        iris::execution_engine::Execution_engine engine = iris::execution_engine::create_execution_engine(
            allocator
        );

        Function_expression function_expression = iris::execution_engine::evaluate_function_constructor(
            engine,
            function_constructor,
            arguments
        );

        Function_declaration& function_declaration = function_expression.declaration;

        std::string const mangled_name = mangle_instance_call_name(key);
        function_declaration.name = std::pmr::string{mangled_name};
        function_declaration.unique_name = function_declaration.name;
        function_expression.definition.name = function_declaration.name;

        return function_expression;
    }

    std::pair<Instance_call_key, Function_expression> create_instance_call_expression_value(
        Declaration_database const& declaration_database,
        std::string_view const module_name,
        Instance_call_expression const& expression,
        Statement const& statement
    )
    {
        Function_constructor const* function_constructor = get_function_constructor(
            declaration_database,
            module_name,
            statement.expressions[expression.left_hand_side.expression_index],
            statement
        );
        if (function_constructor == nullptr)
            throw std::runtime_error{ "Could not find function constructor!" };

        Instance_call_key const key = create_instance_call_key(
            declaration_database,
            module_name,
            expression,
            statement
        );

        Function_expression const function_expression = create_instance_call_expression_value(
            *function_constructor,
            expression.arguments,
            key
        );
        return std::make_pair(key, function_expression);
    }

    std::optional<std::string_view> get_declaration_unique_name(
        Declaration const& declaration
    )
    {
        if (std::holds_alternative<Alias_type_declaration const*>(declaration.data))
        {
            Alias_type_declaration const& data = *std::get<Alias_type_declaration const*>(declaration.data);
            if (data.unique_name.has_value())
                return data.unique_name.value();
        }
        else if (std::holds_alternative<Enum_declaration const*>(declaration.data))
        {
            Enum_declaration const& data = *std::get<Enum_declaration const*>(declaration.data);
            if (data.unique_name.has_value())
                return data.unique_name.value();
        }
        else if (std::holds_alternative<Forward_declaration const*>(declaration.data))
        {
            Forward_declaration const& data = *std::get<Forward_declaration const*>(declaration.data);
            if (data.unique_name.has_value())
                return data.unique_name.value();
        }
        else if (std::holds_alternative<Function_declaration const*>(declaration.data))
        {
            Function_declaration const& data = *std::get<Function_declaration const*>(declaration.data);
            if (data.unique_name.has_value())
                return data.unique_name.value();
        }
        else if (std::holds_alternative<Global_variable_declaration const*>(declaration.data))
        {
            Global_variable_declaration const& data = *std::get<Global_variable_declaration const*>(declaration.data);
            if (data.unique_name.has_value())
                return data.unique_name.value();
        }
        else if (std::holds_alternative<Struct_declaration const*>(declaration.data))
        {
            Struct_declaration const& data = *std::get<Struct_declaration const*>(declaration.data);
            if (data.unique_name.has_value())
                return data.unique_name.value();
        }
        else if (std::holds_alternative<Union_declaration const*>(declaration.data))
        {
            Union_declaration const& data = *std::get<Union_declaration const*>(declaration.data);
            if (data.unique_name.has_value())
                return data.unique_name.value();
        }
        else if (std::holds_alternative<Tagged_union_declaration const*>(declaration.data))
        {
            Tagged_union_declaration const& data = *std::get<Tagged_union_declaration const*>(declaration.data);
            if (data.unique_name.has_value())
                return data.unique_name.value();
        }

        return std::nullopt;
    }

    std::string_view get_declaration_name(
        Declaration const& declaration
    )
    {
        std::string_view name;

        std::visit([&](auto const& data) -> void {
            name = data->name;
        }, declaration.data);

        return name;
    }

    std::optional<iris::Source_range_location> get_declaration_source_location(
        Declaration const& declaration
    )
    {
       std::optional<iris::Source_range_location> source_location;

        std::visit([&](auto const& data) -> void {
            source_location = data->source_location;
        }, declaration.data);

        return source_location;
    }

    void visit_declarations(
        Declaration_database const& database,
        std::string_view const module_name,
        std::function<bool(Declaration const& declaration)> const& visitor
    )
    {
        auto const location = database.map.find(module_name);
        if (location == database.map.end())
            return;

        for (auto const& pair : location->second)
        {
            bool const done = visitor(pair.second);
            if (done)
                return;
        }
    }

    bool is_enum_type(
        Declaration_database const& declaration_database,
        Type_reference const& type
    )
    {
        std::optional<Declaration> const declaration = find_underlying_declaration(
            declaration_database,
            type
        );
        if (!declaration.has_value())
            return false;
        
        return std::holds_alternative<Enum_declaration const*>(declaration->data);
    }
}
