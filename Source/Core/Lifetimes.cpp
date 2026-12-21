module iris.core.lifetimes;

import std;

import iris.core;
import iris.core.declarations;
import iris.core.types;

namespace iris
{
    Pointer_type_cache::Pointer_type_cache(Declaration_database const& declaration_database)
        : m_declaration_database{declaration_database}
    {
    }

    template <typename Function_t>
    bool Pointer_type_cache::find_or_compute(std::string key, Function_t const& compute)
    {
        // A type that contains itself by value is invalid. The entry added first stops the recursion.
        auto const [location, inserted] = m_results.try_emplace(key, false);
        if (!inserted)
            return location->second;

        bool const result = compute();
        m_results[key] = result;
        return result;
    }

    bool Pointer_type_cache::holds_pointer(Type_reference const& type)
    {
        std::optional<Type_reference> const underlying_type = get_underlying_type(m_declaration_database, type);
        if (!underlying_type.has_value())
            return false;

        Type_reference const& value = underlying_type.value();

        if (is_pointer(value) || is_lambda_type(value) || is_string_view_type_reference(value) || is_c_string_type_reference(value))
            return true;

        if (std::holds_alternative<Array_slice_type>(value.data) || std::holds_alternative<Soa_array_view_type>(value.data))
            return true;

        if (std::holds_alternative<Optional_type>(value.data))
            return any_holds_pointer(std::get<Optional_type>(value.data).value_type);

        if (std::holds_alternative<Constant_array_type>(value.data))
            return any_holds_pointer(std::get<Constant_array_type>(value.data).value_type);

        if (std::holds_alternative<Fixed_capacity_array_type>(value.data))
            return any_holds_pointer(std::get<Fixed_capacity_array_type>(value.data).value_type);

        if (std::holds_alternative<Soa_array_type>(value.data))
            return any_holds_pointer(std::get<Soa_array_type>(value.data).value_type);

        if (std::holds_alternative<Custom_type_reference>(value.data))
        {
            Custom_type_reference const& custom_type = std::get<Custom_type_reference>(value.data);
            std::string key{custom_type.module_reference.name};
            key += '.';
            key += custom_type.name;

            return find_or_compute(std::move(key), [&]() -> bool { return declaration_holds_pointer(custom_type); });
        }

        if (std::holds_alternative<Type_instance>(value.data))
        {
            Type_instance const& type_instance = std::get<Type_instance>(value.data);
            std::string key{type_instance.type_constructor.module_reference.name};
            key += '.';
            key += mangle_type_instance_name(type_instance);

            return find_or_compute(std::move(key), [&]() -> bool { return instance_holds_pointer(type_instance); });
        }

        return false;
    }

    bool Pointer_type_cache::any_holds_pointer(std::span<Type_reference const> const types)
    {
        return std::any_of(types.begin(), types.end(), [&](Type_reference const& type) -> bool { return holds_pointer(type); });
    }

    bool Pointer_type_cache::declaration_holds_pointer(Custom_type_reference const& custom_type)
    {
        std::optional<Declaration> const declaration = find_underlying_declaration(m_declaration_database, custom_type.module_reference.name, custom_type.name);
        if (!declaration.has_value())
            return false;

        if (std::holds_alternative<Lambda_declaration const*>(declaration->data))
            return true;

        if (std::holds_alternative<Struct_declaration const*>(declaration->data))
            return any_holds_pointer(std::get<Struct_declaration const*>(declaration->data)->member_types);

        if (std::holds_alternative<Union_declaration const*>(declaration->data))
            return any_holds_pointer(std::get<Union_declaration const*>(declaration->data)->member_types);

        return false;
    }

    bool Pointer_type_cache::instance_holds_pointer(Type_instance const& type_instance)
    {
        Declaration_instance_storage const storage = instantiate_type_instance(m_declaration_database, type_instance);

        if (std::holds_alternative<Struct_declaration>(storage.data))
            return any_holds_pointer(std::get<Struct_declaration>(storage.data).member_types);

        if (std::holds_alternative<Union_declaration>(storage.data))
            return any_holds_pointer(std::get<Union_declaration>(storage.data).member_types);

        if (std::holds_alternative<Alias_type_declaration>(storage.data))
            return any_holds_pointer(std::get<Alias_type_declaration>(storage.data).type);

        return false;
    }

    bool is_dependency_input(
        Function_dependency const& dependency,
        std::string_view const parameter_name,
        bool const is_indirection
    )
    {
        return std::any_of(
            dependency.inputs.begin(),
            dependency.inputs.end(),
            [&](Function_dependency_input const& input) -> bool { return input.parameter_name == parameter_name && (is_indirection || !input.is_indirection); }
        );
    }

    Function_dependency const* find_dependency(
        Function_declaration const& declaration,
        std::string_view const output_parameter_name
    )
    {
        auto const location = std::find_if(
            declaration.dependencies.begin(),
            declaration.dependencies.end(),
            [&](Function_dependency const& dependency) -> bool { return dependency.output_parameter_name == output_parameter_name; }
        );
        return location != declaration.dependencies.end() ? &*location : nullptr;
    }

    Function_dependency const* find_result_dependency(Function_declaration const& declaration)
    {
        return !declaration.output_parameter_names.empty() ? find_dependency(declaration, declaration.output_parameter_names[0]) : nullptr;
    }

    std::pmr::vector<std::size_t> get_result_dependencies(
        Function_declaration const& declaration,
        Pointer_type_cache& pointer_types
    )
    {
        if (declaration.type.output_parameter_types.empty() || !pointer_types.holds_pointer(declaration.type.output_parameter_types[0]))
            return {};

        Function_dependency const* const dependency = find_result_dependency(declaration);

        std::pmr::vector<std::size_t> indices;
        for (std::size_t index = 0; index < declaration.input_parameter_names.size(); ++index)
        {
            bool const is_dependency = dependency != nullptr ?
                is_dependency_input(*dependency, declaration.input_parameter_names[index], false) :
                pointer_types.holds_pointer(declaration.type.input_parameter_types[index]);

            if (is_dependency)
                indices.push_back(index);
        }

        if (dependency == nullptr && indices.size() > 1)
            return {};

        return indices;
    }
}
