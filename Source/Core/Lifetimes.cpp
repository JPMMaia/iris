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

        if (is_pointer(value))
            return !is_opaque_handle(value);

        if (is_lambda_type(value) || is_string_view_type_reference(value) || is_c_string_type_reference(value))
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

    // Nothing for a type without a name.
    static std::optional<std::string> create_type_key(Type_reference const& type)
    {
        if (std::holds_alternative<Custom_type_reference>(type.data))
        {
            Custom_type_reference const& custom_type = std::get<Custom_type_reference>(type.data);
            return std::format("{}.{}", std::string_view{custom_type.module_reference.name}, std::string_view{custom_type.name});
        }

        if (std::holds_alternative<Type_instance>(type.data))
        {
            Type_instance const& type_instance = std::get<Type_instance>(type.data);
            return std::format("{}.{}", std::string_view{type_instance.type_constructor.module_reference.name}, std::string_view{mangle_type_instance_name(type_instance)});
        }

        return std::nullopt;
    }

    bool Pointer_type_cache::is_owned(Type_reference const& type)
    {
        if (!holds_pointer(type))
            return false;

        std::optional<std::string> key = create_type_key(type);
        if (!key.has_value())
            return is_owned_type(m_declaration_database, type);

        auto const location = m_owned_results.find(key.value());
        if (location != m_owned_results.end())
            return location->second;

        bool const result = is_owned_type(m_declaration_database, type);
        m_owned_results.emplace(std::move(key.value()), result);
        return result;
    }

    enum class Part_kind
    {
        // Stored in the value itself.
        Value,
        // Stored in the value, as the member of a tagged union.
        Tagged_union_member,
        // Stored where the value points.
        Pointee
    };

    // Calls `on_part` with the type of each part of a type: its members, its elements and what it points to.
    template <typename Function_t>
    static void visit_type_parts(Declaration_database const& declaration_database, Type_reference const& underlying_type, Function_t const& on_part)
    {
        auto const visit = [&](std::span<Type_reference const> const types, Part_kind const kind) -> void
        {
            for (Type_reference const& type : types)
                on_part(type, kind);
        };

        auto const visit_declaration = [&](auto const& declaration) -> void
        {
            using Declaration_type = std::remove_cvref_t<decltype(declaration)>;
            if constexpr (std::is_same_v<Declaration_type, Struct_declaration> || std::is_same_v<Declaration_type, Union_declaration>)
                visit(declaration.member_types, Part_kind::Value);
            else if constexpr (std::is_same_v<Declaration_type, Tagged_union_declaration>)
                visit(get_data_member_types(declaration), Part_kind::Tagged_union_member);
            else if constexpr (std::is_same_v<Declaration_type, Alias_type_declaration>)
                visit(declaration.type, Part_kind::Value);
        };

        if (std::holds_alternative<Pointer_type>(underlying_type.data))
        {
            visit(std::get<Pointer_type>(underlying_type.data).element_type, Part_kind::Pointee);
        }
        else if (std::holds_alternative<Array_slice_type>(underlying_type.data))
        {
            visit(std::get<Array_slice_type>(underlying_type.data).element_type, Part_kind::Pointee);
        }
        else if (std::holds_alternative<Soa_array_view_type>(underlying_type.data))
        {
            visit(std::get<Soa_array_view_type>(underlying_type.data).value_type, Part_kind::Pointee);
        }
        else if (std::holds_alternative<Optional_type>(underlying_type.data))
        {
            visit(std::get<Optional_type>(underlying_type.data).value_type, Part_kind::Value);
        }
        else if (std::holds_alternative<Constant_array_type>(underlying_type.data))
        {
            visit(std::get<Constant_array_type>(underlying_type.data).value_type, Part_kind::Value);
        }
        else if (std::holds_alternative<Fixed_capacity_array_type>(underlying_type.data))
        {
            visit(std::get<Fixed_capacity_array_type>(underlying_type.data).value_type, Part_kind::Value);
        }
        else if (std::holds_alternative<Soa_array_type>(underlying_type.data))
        {
            visit(std::get<Soa_array_type>(underlying_type.data).value_type, Part_kind::Value);
        }
        else if (std::holds_alternative<Type_instance>(underlying_type.data))
        {
            Declaration_instance_storage const storage = instantiate_type_instance(declaration_database, std::get<Type_instance>(underlying_type.data));
            std::visit(visit_declaration, storage.data);
        }
        else if (std::holds_alternative<Custom_type_reference>(underlying_type.data))
        {
            std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, underlying_type);
            if (declaration.has_value())
                std::visit([&](auto const* const value) -> void { visit_declaration(*value); }, declaration->data);
        }
    }

    bool Pointer_type_cache::contains_tagged_union(Type_reference const& type)
    {
        if (!m_declaration_database.has_tagged_unions)
            return false;

        std::optional<Type_reference> const underlying_type = get_underlying_type(m_declaration_database, type);
        if (!underlying_type.has_value())
            return false;

        std::optional<std::string> const key = create_type_key(underlying_type.value());
        if (key.has_value())
        {
            // The entry stops a type that contains itself.
            auto const [location, inserted] = m_tagged_union_results.try_emplace(key.value(), false);
            if (!inserted)
                return location->second;
        }

        bool result = false;
        visit_type_parts(m_declaration_database, underlying_type.value(), [&](Type_reference const& part, Part_kind const kind) -> void
        {
            result = result || kind == Part_kind::Tagged_union_member || (kind == Part_kind::Value && contains_tagged_union(part));
        });

        if (key.has_value())
            m_tagged_union_results[key.value()] = result;
        return result;
    }

    std::vector<Type_reference> const& Pointer_type_cache::get_types_in_tagged_unions(Type_reference const& type)
    {
        // A pointer leads to the same tagged unions as what it points to.
        if (std::holds_alternative<Pointer_type>(type.data) && !std::get<Pointer_type>(type.data).element_type.empty())
            return get_types_in_tagged_unions(std::get<Pointer_type>(type.data).element_type[0]);

        std::optional<std::string> const cache_key = create_type_key(type);
        auto const location = cache_key.has_value() ? m_types_in_tagged_unions.find(cache_key.value()) : m_types_in_tagged_unions.end();
        if (location != m_types_in_tagged_unions.end())
            return location->second;

        std::vector<Type_reference> output;
        std::set<std::pair<std::string, bool>> visited;

        auto const collect = [&](auto const& self, Type_reference const& current, bool const is_in_tagged_union) -> void
        {
            std::optional<Type_reference> const underlying_type = get_underlying_type(m_declaration_database, current);
            if (!underlying_type.has_value())
                return;

            std::optional<std::string> key = create_type_key(underlying_type.value());
            if (key.has_value() && !visited.insert({ std::move(key.value()), is_in_tagged_union }).second)
                return;

            if (is_in_tagged_union && std::find(output.begin(), output.end(), underlying_type.value()) == output.end())
                output.push_back(underlying_type.value());

            visit_type_parts(m_declaration_database, underlying_type.value(), [&](Type_reference const& part, Part_kind const kind) -> void
            {
                self(self, part, kind == Part_kind::Tagged_union_member || (kind == Part_kind::Value && is_in_tagged_union));
            });
        };
        collect(collect, type, false);

        return m_types_in_tagged_unions.insert_or_assign(cache_key.value_or(std::string{}), std::move(output)).first->second;
    }

    static bool is_byte(Type_reference const& type)
    {
        if (std::holds_alternative<Integer_type>(type.data))
            return std::get<Integer_type>(type.data).number_of_bits == 8;

        if (!std::holds_alternative<Fundamental_type>(type.data))
            return false;

        Fundamental_type const fundamental_type = std::get<Fundamental_type>(type.data);
        return
            fundamental_type == Fundamental_type::Byte ||
            fundamental_type == Fundamental_type::C_char ||
            fundamental_type == Fundamental_type::C_schar ||
            fundamental_type == Fundamental_type::C_uchar;
    }

    bool Pointer_type_cache::may_point_into_tagged_union(Type_reference const& result, Type_reference const& argument)
    {
        if (!m_declaration_database.has_tagged_unions)
            return false;

        std::vector<Type_reference> const& types = get_types_in_tagged_unions(argument);
        if (types.empty())
            return false;

        std::set<std::string> visited;
        auto const may_point = [&](auto const& self, Type_reference const& current) -> bool
        {
            std::optional<Type_reference> const underlying_type = get_underlying_type(m_declaration_database, current);
            if (!underlying_type.has_value())
                return false;

            Type_reference const& value = underlying_type.value();

            if (is_string_view_type_reference(value) || is_c_string_type_reference(value))
                return std::any_of(types.begin(), types.end(), is_byte);

            // What a lambda captured, the elements of a structure of arrays, and '*Void' can be anything.
            if (is_lambda_type(value) || std::holds_alternative<Soa_array_view_type>(value.data))
                return true;
            if (std::holds_alternative<Pointer_type>(value.data) && std::get<Pointer_type>(value.data).element_type.empty())
                return true;

            std::optional<std::string> key = create_type_key(value);
            if (key.has_value() && !visited.insert(std::move(key.value())).second)
                return false;

            bool output = false;
            visit_type_parts(m_declaration_database, value, [&](Type_reference const& part, Part_kind const kind) -> void
            {
                if (output)
                    return;

                if (kind != Part_kind::Pointee)
                {
                    output = self(self, part);
                    return;
                }

                std::optional<Type_reference> const pointee = get_underlying_type(m_declaration_database, part);
                output = pointee.has_value() && std::find(types.begin(), types.end(), pointee.value()) != types.end();
            });
            return output;
        };
        return may_point(may_point, result);
    }

    bool Pointer_type_cache::may_borrow(Type_reference const& type)
    {
        std::optional<Type_reference> const underlying_type = get_underlying_type(m_declaration_database, type);
        if (!underlying_type.has_value() || !holds_pointer(underlying_type.value()))
            return false;

        Type_reference const& value = underlying_type.value();

        auto const any_may_borrow = [&](std::span<Type_reference const> const types) -> bool
        {
            return std::any_of(types.begin(), types.end(), [&](Type_reference const& current) -> bool { return may_borrow(current); });
        };

        // What the owned memory contains may point somewhere else.
        if (std::holds_alternative<Pointer_type>(value.data))
            return !std::get<Pointer_type>(value.data).is_owned || any_holds_pointer(std::get<Pointer_type>(value.data).element_type);

        if (std::holds_alternative<Array_slice_type>(value.data))
            return !std::get<Array_slice_type>(value.data).is_owned || any_holds_pointer(std::get<Array_slice_type>(value.data).element_type);

        if (std::holds_alternative<Soa_array_view_type>(value.data))
            return !std::get<Soa_array_view_type>(value.data).is_owned || any_holds_pointer(std::get<Soa_array_view_type>(value.data).value_type);

        if (std::holds_alternative<Optional_type>(value.data))
            return any_may_borrow(std::get<Optional_type>(value.data).value_type);

        // Without this, a type that contains itself by value, which is reported elsewhere, would never end.
        if (!is_owned_type(m_declaration_database, value))
            return true;

        if (std::holds_alternative<Custom_type_reference>(value.data))
        {
            std::optional<Declaration> const declaration = find_underlying_declaration(m_declaration_database, value);
            if (declaration.has_value() && std::holds_alternative<Struct_declaration const*>(declaration->data))
                return any_may_borrow(std::get<Struct_declaration const*>(declaration->data)->member_types);
            if (declaration.has_value() && std::holds_alternative<Tagged_union_declaration const*>(declaration->data))
                return any_may_borrow(get_data_member_types(*std::get<Tagged_union_declaration const*>(declaration->data)));
        }

        if (std::holds_alternative<Type_instance>(value.data))
        {
            Declaration_instance_storage const storage = instantiate_type_instance(m_declaration_database, std::get<Type_instance>(value.data));
            if (std::holds_alternative<Struct_declaration>(storage.data))
                return any_may_borrow(std::get<Struct_declaration>(storage.data).member_types);
            if (std::holds_alternative<Tagged_union_declaration>(storage.data))
                return any_may_borrow(get_data_member_types(std::get<Tagged_union_declaration>(storage.data)));
        }

        return true;
    }

    bool Pointer_type_cache::any_holds_pointer(std::span<Type_reference const> const types)
    {
        return std::any_of(types.begin(), types.end(), [&](Type_reference const& type) -> bool { return holds_pointer(type); });
    }

    // Another header may define a type that this one only declares. Then a variable can have that type, and
    // a pointer to it may point to a local variable.
    bool Pointer_type_cache::is_opaque_handle(Type_reference const& pointer_type)
    {
        if (!std::holds_alternative<Pointer_type>(pointer_type.data))
            return false;

        Pointer_type const& pointer = std::get<Pointer_type>(pointer_type.data);
        if (pointer.element_type.empty() || !std::holds_alternative<Custom_type_reference>(pointer.element_type[0].data))
            return false;

        std::optional<Declaration> const declaration = find_underlying_declaration(m_declaration_database, pointer.element_type[0]);
        if (!declaration.has_value() || !std::holds_alternative<Forward_declaration const*>(declaration->data))
            return false;

        Forward_declaration const& forward_declaration = *std::get<Forward_declaration const*>(declaration->data);
        std::string const unique_name{forward_declaration.unique_name.has_value() ? *forward_declaration.unique_name : forward_declaration.name};

        auto const [location, inserted] = m_opaque_types.try_emplace(unique_name, true);
        if (!inserted)
            return location->second;

        auto const defines_type = [&](auto const& type_declaration) -> bool
        {
            return type_declaration.unique_name.has_value() && std::string_view{*type_declaration.unique_name} == unique_name;
        };

        // The name of a declaration differs from its unique name when the header's prefix was removed.
        for (auto const& [module_name, declarations] : m_declaration_database.map)
        {
            for (std::string_view const name : { std::string_view{forward_declaration.name}, std::string_view{unique_name} })
            {
                auto const candidate = declarations.find(name);
                if (candidate == declarations.end())
                    continue;

                Declaration const& definition = candidate->second;
                if ((std::holds_alternative<Struct_declaration const*>(definition.data) && defines_type(*std::get<Struct_declaration const*>(definition.data))) ||
                    (std::holds_alternative<Union_declaration const*>(definition.data) && defines_type(*std::get<Union_declaration const*>(definition.data))) ||
                    (std::holds_alternative<Tagged_union_declaration const*>(definition.data) && defines_type(*std::get<Tagged_union_declaration const*>(definition.data))))
                {
                    location->second = false;
                    return false;
                }
            }
        }

        return true;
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

        if (std::holds_alternative<Tagged_union_declaration const*>(declaration->data))
            return any_holds_pointer(get_data_member_types(*std::get<Tagged_union_declaration const*>(declaration->data)));

        return false;
    }

    bool Pointer_type_cache::instance_holds_pointer(Type_instance const& type_instance)
    {
        Declaration_instance_storage const storage = instantiate_type_instance(m_declaration_database, type_instance);

        if (std::holds_alternative<Struct_declaration>(storage.data))
            return any_holds_pointer(std::get<Struct_declaration>(storage.data).member_types);

        if (std::holds_alternative<Union_declaration>(storage.data))
            return any_holds_pointer(std::get<Union_declaration>(storage.data).member_types);

        if (std::holds_alternative<Tagged_union_declaration>(storage.data))
            return any_holds_pointer(get_data_member_types(std::get<Tagged_union_declaration>(storage.data)));

        if (std::holds_alternative<Alias_type_declaration>(storage.data))
            return any_holds_pointer(std::get<Alias_type_declaration>(storage.data).type);

        return false;
    }

    static bool is_owned_type(Declaration_database const& declaration_database, Type_reference const& type, std::uint32_t const depth)
    {
        // A type that contains itself by value is invalid, and is reported elsewhere.
        if (depth > 16)
            return false;

        if (std::holds_alternative<Pointer_type>(type.data))
            return std::get<Pointer_type>(type.data).is_owned;

        if (std::holds_alternative<Fundamental_type>(type.data) || std::holds_alternative<Integer_type>(type.data))
            return false;

        std::optional<Type_reference> const underlying_type = get_underlying_type(declaration_database, type);
        if (!underlying_type.has_value())
            return false;

        Type_reference const& value = underlying_type.value();

        auto const any_is_owned = [&](std::span<Type_reference const> const types) -> bool
        {
            return std::any_of(types.begin(), types.end(), [&](Type_reference const& current) -> bool { return is_owned_type(declaration_database, current, depth + 1); });
        };

        if (std::holds_alternative<Pointer_type>(value.data))
            return std::get<Pointer_type>(value.data).is_owned;

        if (std::holds_alternative<Array_slice_type>(value.data))
            return std::get<Array_slice_type>(value.data).is_owned;

        if (std::holds_alternative<Soa_array_view_type>(value.data))
            return std::get<Soa_array_view_type>(value.data).is_owned;

        if (std::holds_alternative<Optional_type>(value.data))
            return any_is_owned(std::get<Optional_type>(value.data).value_type);

        if (std::holds_alternative<Constant_array_type>(value.data))
            return any_is_owned(std::get<Constant_array_type>(value.data).value_type);

        if (std::holds_alternative<Fixed_capacity_array_type>(value.data))
            return any_is_owned(std::get<Fixed_capacity_array_type>(value.data).value_type);

        if (std::holds_alternative<Soa_array_type>(value.data))
            return any_is_owned(std::get<Soa_array_type>(value.data).value_type);

        if (std::holds_alternative<Type_instance>(value.data))
        {
            Declaration_instance_storage const storage = instantiate_type_instance(declaration_database, std::get<Type_instance>(value.data));

            if (std::holds_alternative<Struct_declaration>(storage.data))
                return any_is_owned(std::get<Struct_declaration>(storage.data).member_types);

            if (std::holds_alternative<Union_declaration>(storage.data))
                return any_is_owned(std::get<Union_declaration>(storage.data).member_types);

            if (std::holds_alternative<Tagged_union_declaration>(storage.data))
                return any_is_owned(get_data_member_types(std::get<Tagged_union_declaration>(storage.data)));

            if (std::holds_alternative<Alias_type_declaration>(storage.data))
                return any_is_owned(std::get<Alias_type_declaration>(storage.data).type);

            return false;
        }

        if (!std::holds_alternative<Custom_type_reference>(value.data))
            return false;

        std::optional<Declaration> const declaration = find_underlying_declaration(declaration_database, value);
        if (!declaration.has_value())
            return false;

        if (std::holds_alternative<Struct_declaration const*>(declaration->data))
            return any_is_owned(std::get<Struct_declaration const*>(declaration->data)->member_types);

        if (std::holds_alternative<Union_declaration const*>(declaration->data))
            return any_is_owned(std::get<Union_declaration const*>(declaration->data)->member_types);

        if (std::holds_alternative<Tagged_union_declaration const*>(declaration->data))
            return any_is_owned(get_data_member_types(*std::get<Tagged_union_declaration const*>(declaration->data)));

        return false;
    }

    bool is_owned_type(Declaration_database const& declaration_database, Type_reference const& type)
    {
        return is_owned_type(declaration_database, type, 0);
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
        std::string_view const output_parameter_name,
        bool const is_output_indirection
    )
    {
        auto const location = std::find_if(
            declaration.dependencies.begin(),
            declaration.dependencies.end(),
            [&](Function_dependency const& dependency) -> bool { return dependency.is_output_indirection == is_output_indirection && dependency.output_parameter_name == output_parameter_name; }
        );
        return location != declaration.dependencies.end() ? &*location : nullptr;
    }

    Function_dependency const* find_result_dependency(Function_declaration const& declaration)
    {
        return !declaration.output_parameter_names.empty() ? find_dependency(declaration, declaration.output_parameter_names[0]) : nullptr;
    }

    Function_invalidation const* find_invalidation(
        Function_declaration const& declaration,
        std::string_view const parameter_name,
        bool const is_indirection
    )
    {
        auto const location = std::find_if(
            declaration.invalidations.begin(),
            declaration.invalidations.end(),
            [&](Function_invalidation const& invalidation) -> bool { return invalidation.parameter_name == parameter_name && (is_indirection || !invalidation.is_indirection); }
        );
        return location != declaration.invalidations.end() ? &*location : nullptr;
    }

    void add_result_dependency(Function_declaration& declaration, std::size_t const parameter_index)
    {
        if (declaration.output_parameter_names.empty() || parameter_index >= declaration.input_parameter_names.size())
            return;

        // C allows a parameter without a name, but a clause needs one.
        std::pmr::string& parameter_name = declaration.input_parameter_names[parameter_index];
        if (parameter_name.empty())
            parameter_name = std::format("parameter_{}", parameter_index);

        std::pmr::string const& output_name = declaration.output_parameter_names[0];
        auto location = std::find_if(
            declaration.dependencies.begin(),
            declaration.dependencies.end(),
            [&](Function_dependency const& dependency) -> bool { return !dependency.is_output_indirection && dependency.output_parameter_name == output_name; }
        );
        if (location == declaration.dependencies.end())
            location = declaration.dependencies.insert(location, Function_dependency{ .output_parameter_name = output_name });

        if (!is_dependency_input(*location, parameter_name, false))
            location->inputs.push_back({ .parameter_name = parameter_name });
    }

    std::optional<std::string> apply_c_function_lifetimes(Module& core_module, std::span<C_function_lifetime const> const lifetimes)
    {
        for (C_function_lifetime const& lifetime : lifetimes)
        {
            bool is_found = false;

            for (Module_declarations* const declarations : { &core_module.export_declarations, &core_module.internal_declarations })
            {
                for (Function_declaration& declaration : declarations->function_declarations)
                {
                    std::pmr::string const& c_name = declaration.unique_name.has_value() ? *declaration.unique_name : declaration.name;
                    if (c_name != lifetime.function_name)
                        continue;

                    is_found = true;

                    if (declaration.output_parameter_names.empty())
                        return std::format("The function '{}' in 'lifetimes' does not return a value.", std::string_view{lifetime.function_name});

                    for (std::size_t const parameter_index : lifetime.parameter_indices)
                    {
                        if (parameter_index >= declaration.input_parameter_names.size())
                        {
                            return std::format(
                                "The function '{}' in 'lifetimes' has {} parameters, so {} is not the index of one.",
                                std::string_view{lifetime.function_name},
                                declaration.input_parameter_names.size(),
                                parameter_index
                            );
                        }

                        add_result_dependency(declaration, parameter_index);
                    }
                }
            }

            if (!is_found)
                return std::format("The header does not declare the function '{}' in 'lifetimes'.", std::string_view{lifetime.function_name});
        }

        return std::nullopt;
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

        if (dependency == nullptr && (indices.size() > 1 || !pointer_types.may_borrow(declaration.type.output_parameter_types[0])))
            return {};

        return indices;
    }
}
