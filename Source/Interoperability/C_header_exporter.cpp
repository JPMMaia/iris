module iris.c_header_exporter;

import std;

import iris.core;
import iris.core.declarations;
import iris.core.formatter;
import iris.core.lifetimes;
import iris.core.types;

namespace iris::c
{
    static bool contains_declaration(
        std::span<iris::Declaration const> const declarations,
        iris::Declaration const& declaration
    )
    {
        for (iris::Declaration const& element : declarations)
        {
            if (element.data == declaration.data)
                return true;
        }

        return false;
    }

    static std::optional<iris::Declaration> find_alias_for_type_instance(
        iris::Declaration_database const& declaration_database,
        iris::Type_instance const& type_instance
    )
    {
        for (auto const& module_pair : declaration_database.map)
        {
            for (auto const& declaration_pair : module_pair.second)
            {
                iris::Declaration const& declaration = declaration_pair.second;
                if (!std::holds_alternative<iris::Alias_type_declaration const*>(declaration.data))
                    continue;

                iris::Alias_type_declaration const& alias_type_declaration = *std::get<iris::Alias_type_declaration const*>(declaration.data);
                if (alias_type_declaration.type.empty())
                    continue;

                if (!std::holds_alternative<iris::Type_instance>(alias_type_declaration.type[0].data))
                    continue;

                iris::Type_instance const& alias_type_instance = std::get<iris::Type_instance>(alias_type_declaration.type[0].data);
                if (alias_type_instance == type_instance)
                    return declaration;
            }
        }

        return std::nullopt;
    }

    static std::pmr::vector<iris::Type_reference> get_instance_member_types(
        iris::Declaration_instance_storage const& storage
    )
    {
        if (std::holds_alternative<iris::Tagged_union_declaration>(storage.data))
            return iris::get_data_member_types(std::get<iris::Tagged_union_declaration>(storage.data));

        if (std::holds_alternative<iris::Union_declaration>(storage.data))
            return std::get<iris::Union_declaration>(storage.data).member_types;

        return std::get<iris::Struct_declaration>(storage.data).member_types;
    }

    static void add_alias_type_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Alias_type_declaration const& declaration
    );

    static void add_struct_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Struct_declaration const& declaration
    );

    static void add_union_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Union_declaration const& declaration
    );

    static void add_tagged_union_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Tagged_union_declaration const& declaration
    );

    static void add_lambda_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Lambda_declaration const& declaration
    );

    static void add_type_reference_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Type_reference const& type_reference
    )
    {
        if (std::holds_alternative<iris::Constant_array_type>(type_reference.data))
        {
            iris::Constant_array_type const& constant_array_type = std::get<iris::Constant_array_type>(type_reference.data);
            if (!constant_array_type.value_type.empty())
                add_type_reference_declaration(sorted_declarations, declaration_database, core_module, constant_array_type.value_type[0]);
        }
        else if (std::holds_alternative<iris::Optional_type>(type_reference.data))
        {
            iris::Optional_type const& optional_type = std::get<iris::Optional_type>(type_reference.data);
            if (!optional_type.value_type.empty())
                add_type_reference_declaration(sorted_declarations, declaration_database, core_module, optional_type.value_type[0]);
        }
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(type_reference.data))
        {
            iris::Fixed_capacity_array_type const& fixed_capacity_array_type = std::get<iris::Fixed_capacity_array_type>(type_reference.data);
            if (!fixed_capacity_array_type.value_type.empty())
                add_type_reference_declaration(sorted_declarations, declaration_database, core_module, fixed_capacity_array_type.value_type[0]);
        }
        else if (std::holds_alternative<iris::Custom_type_reference>(type_reference.data))
        {
            iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(type_reference.data);
            if (custom_type_reference.module_reference.name == core_module.name)
            {
                std::optional<Alias_type_declaration const*> const alias_type = find_alias_type_declaration(core_module, custom_type_reference.name);
                if (alias_type.has_value())
                {
                    add_alias_type_declaration(sorted_declarations, declaration_database, core_module, *alias_type.value());
                    return;
                }

                std::optional<Struct_declaration const*> const struct_type = find_struct_declaration(core_module, custom_type_reference.name);
                if (struct_type.has_value())
                {
                    add_struct_declaration(sorted_declarations, declaration_database, core_module, *struct_type.value());
                    return;
                }

                std::optional<Union_declaration const*> const union_type = find_union_declaration(core_module, custom_type_reference.name);
                if (union_type.has_value())
                {
                    add_union_declaration(sorted_declarations, declaration_database, core_module, *union_type.value());
                    return;
                }

                std::optional<Tagged_union_declaration const*> const tagged_union_type = find_tagged_union_declaration(core_module, custom_type_reference.name);
                if (tagged_union_type.has_value())
                {
                    add_tagged_union_declaration(sorted_declarations, declaration_database, core_module, *tagged_union_type.value());
                    return;
                }

                std::optional<Lambda_declaration const*> const lambda_type = find_lambda_declaration(core_module, custom_type_reference.name);
                if (lambda_type.has_value())
                {
                    add_lambda_declaration(sorted_declarations, declaration_database, core_module, *lambda_type.value());
                    return;
                }
            }
        }
        else if (std::holds_alternative<iris::Type_instance>(type_reference.data))
        {
            // The struct of an instance is written where its alias is.
            std::optional<iris::Declaration> const alias_declaration = find_alias_for_type_instance(declaration_database, std::get<iris::Type_instance>(type_reference.data));
            if (alias_declaration.has_value() && alias_declaration->module_name == core_module.name)
                add_alias_type_declaration(sorted_declarations, declaration_database, core_module, *std::get<iris::Alias_type_declaration const*>(alias_declaration->data));
        }
        else if (std::holds_alternative<iris::Function_pointer_type>(type_reference.data))
        {
            iris::Function_pointer_type const& function_pointer_type = std::get<iris::Function_pointer_type>(type_reference.data);
            for (iris::Type_reference const& type : function_pointer_type.type.input_parameter_types)
                add_type_reference_declaration(sorted_declarations, declaration_database, core_module, type);
            for (iris::Type_reference const& type : function_pointer_type.type.output_parameter_types)
                add_type_reference_declaration(sorted_declarations, declaration_database, core_module, type);
        }
        else if (std::holds_alternative<iris::Lambda_type>(type_reference.data))
        {
            iris::Lambda_type const& lambda_type = std::get<iris::Lambda_type>(type_reference.data);
            for (iris::Type_reference const& type : lambda_type.input_parameter_types)
                add_type_reference_declaration(sorted_declarations, declaration_database, core_module, type);
            for (iris::Type_reference const& type : lambda_type.output_parameter_types)
                add_type_reference_declaration(sorted_declarations, declaration_database, core_module, type);
        }
    }

    static void add_alias_type_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Alias_type_declaration const& declaration
    )
    {
        if (contains_declaration(sorted_declarations, iris::Declaration{.data = &declaration}))
            return;

        if (!declaration.type.empty() && std::holds_alternative<iris::Type_instance>(declaration.type[0].data))
        {
            // This alias is written as a struct or a union, so the types of its members come first.
            iris::Declaration_instance_storage const storage = iris::instantiate_type_instance(declaration_database, std::get<iris::Type_instance>(declaration.type[0].data));
            for (iris::Type_reference const& member_type : get_instance_member_types(storage))
                add_type_reference_declaration(sorted_declarations, declaration_database, core_module, member_type);
        }
        else if (!declaration.type.empty())
        {
            add_type_reference_declaration(sorted_declarations, declaration_database, core_module, declaration.type[0]);
        }

        sorted_declarations.push_back(iris::Declaration{.data = &declaration});
    }

    void add_struct_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Struct_declaration const& declaration
    )
    {
        if (contains_declaration(sorted_declarations, iris::Declaration{.data = &declaration}))
            return;

        for (iris::Type_reference const& member_type : declaration.member_types)
            add_type_reference_declaration(sorted_declarations, declaration_database, core_module, member_type);

        sorted_declarations.push_back(iris::Declaration{.data = &declaration});
    }

    void add_union_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Union_declaration const& declaration
    )
    {
        if (contains_declaration(sorted_declarations, iris::Declaration{.data = &declaration}))
            return;

        for (iris::Type_reference const& member_type : declaration.member_types)
            add_type_reference_declaration(sorted_declarations, declaration_database, core_module, member_type);

        sorted_declarations.push_back(iris::Declaration{.data = &declaration});
    }

    // Its tag does not need to be added, because enums come first.
    void add_tagged_union_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Tagged_union_declaration const& declaration
    )
    {
        if (contains_declaration(sorted_declarations, iris::Declaration{.data = &declaration}))
            return;

        for (std::optional<iris::Type_reference> const& member_type : declaration.member_types)
        {
            if (member_type.has_value())
                add_type_reference_declaration(sorted_declarations, declaration_database, core_module, member_type.value());
        }

        sorted_declarations.push_back(iris::Declaration{.data = &declaration});
    }

    void add_lambda_declaration(
        std::pmr::vector<iris::Declaration>& sorted_declarations,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Lambda_declaration const& declaration
    )
    {
        if (contains_declaration(sorted_declarations, iris::Declaration{.data = &declaration}))
            return;

        for (iris::Type_reference const& parameter_type : declaration.input_parameter_types)
            add_type_reference_declaration(sorted_declarations, declaration_database, core_module, parameter_type);

        for (iris::Type_reference const& parameter_type : declaration.output_parameter_types)
            add_type_reference_declaration(sorted_declarations, declaration_database, core_module, parameter_type);

        sorted_declarations.push_back(iris::Declaration{.data = &declaration});
    }

    static std::pmr::vector<iris::Declaration> sort_declarations(
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::Declaration> sorted_declarations{temporaries_allocator};

        for (iris::Enum_declaration const& declaration : core_module.export_declarations.enum_declarations)
        {
            sorted_declarations.push_back(iris::Declaration{.data = &declaration});
        }

        for (iris::Enum_declaration const& declaration : core_module.internal_declarations.enum_declarations)
        {
            sorted_declarations.push_back(iris::Declaration{.data = &declaration});
        }

        for (iris::Alias_type_declaration const& declaration : core_module.export_declarations.alias_type_declarations)
        {
            add_alias_type_declaration(sorted_declarations, declaration_database, core_module, declaration);
        }

        for (iris::Alias_type_declaration const& declaration : core_module.internal_declarations.alias_type_declarations)
        {
            add_alias_type_declaration(sorted_declarations, declaration_database, core_module, declaration);
        }

        for (iris::Lambda_declaration const& declaration : core_module.export_declarations.lambda_declarations)
        {
            add_lambda_declaration(sorted_declarations, declaration_database, core_module, declaration);
        }

        for (iris::Lambda_declaration const& declaration : core_module.internal_declarations.lambda_declarations)
        {
            add_lambda_declaration(sorted_declarations, declaration_database, core_module, declaration);
        }

        for (iris::Struct_declaration const& declaration : core_module.export_declarations.struct_declarations)
        {
            add_struct_declaration(sorted_declarations, declaration_database, core_module, declaration);
        }

        for (iris::Struct_declaration const& declaration : core_module.internal_declarations.struct_declarations)
        {
            add_struct_declaration(sorted_declarations, declaration_database, core_module, declaration);
        }

        for (iris::Union_declaration const& declaration : core_module.export_declarations.union_declarations)
        {
            add_union_declaration(sorted_declarations, declaration_database, core_module, declaration);
        }

        for (iris::Union_declaration const& declaration : core_module.internal_declarations.union_declarations)
        {
            add_union_declaration(sorted_declarations, declaration_database, core_module, declaration);
        }

        for (iris::Tagged_union_declaration const& declaration : core_module.export_declarations.tagged_union_declarations)
        {
            add_tagged_union_declaration(sorted_declarations, declaration_database, core_module, declaration);
        }

        for (iris::Tagged_union_declaration const& declaration : core_module.internal_declarations.tagged_union_declarations)
        {
            add_tagged_union_declaration(sorted_declarations, declaration_database, core_module, declaration);
        }

        return std::pmr::vector<iris::Declaration>{sorted_declarations.begin(), sorted_declarations.end(), output_allocator};
    }

    using String_stream = std::basic_stringstream<char, std::char_traits<char>, std::pmr::polymorphic_allocator<char>>;

    static void write_module_namespace(
        String_stream& stream,
        std::string_view const core_module_name
    )
    {
        for (char const character : core_module_name)
        {
            if (character == '.')
                stream << "_";
            else
                stream << character;
        }
    }

    static void write_header_start(
        String_stream& stream,
        std::string_view const core_module_name,
        std::string_view const suffix
    )
    {
        // The prefix keeps the guard different from every name in the header. A guard that is only the module name
        // would erase parameters and members with that name.
        stream << "#ifndef IRIS_HEADER_";
        write_module_namespace(stream, core_module_name);
        stream << suffix;
        stream << "\n#define IRIS_HEADER_";
        write_module_namespace(stream, core_module_name);
        stream << suffix;
        stream << "\n\n";
    }

    static void write_header_end(
        String_stream& stream
    )
    {
        stream << "#endif\n";
    }

    static void write_includes(
        String_stream& stream,
        iris::Module const& core_module,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const& dependencies_c_file_paths,
        std::filesystem::path const& include_directory
    )
    {
        stream << "#include <iris_builtin.h>\n\n";

        for (iris::Import_module_with_alias const& import_module : core_module.dependencies.alias_imports)
        {
            auto const location = dependencies_c_file_paths.find(import_module.module_name);
            if (location != dependencies_c_file_paths.end())
            {
                std::filesystem::path const relative_path = std::filesystem::relative(location->second, include_directory);
                stream << "#include <";
                stream << relative_path.generic_string();
                stream << ">\n";
            }
        }
        if (!core_module.dependencies.alias_imports.empty())
            stream << '\n';

        stream << "#include <stdint.h>\n\n";
    }

    static void write_extern_c_begin(
        String_stream& stream
    )
    {
        stream << "#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n";
    }

    static void write_extern_c_end(
        String_stream& stream
    )
    {
        stream << "#ifdef __cplusplus\n}\n#endif\n\n";
    }

    static void write_c_declaration_name(
        String_stream& stream,
        std::string_view const core_module_name,
        std::string_view const declaration_name,
        std::optional<std::string_view> const unique_name
    )
    {
        if (unique_name.has_value())
        {
            stream << unique_name.value();
            return;
        }

        write_module_namespace(stream, core_module_name);

        stream << '_';
        stream << declaration_name;
    }

    // The slices that are not a plain Array_slice::<T>. C uses the same struct for all of them, so their names are
    // listed in the IRIS_META comment.
    //
    // A slice has the name of the member or parameter that has it. The result of a function is called `return`, and
    // the type of an alias or global `type`. The slices inside another type have a number too, counted from the
    // outside to the inside: `rows.1` is the slice of Int32 in `rows: Array_slice::<Array_slice::<mutable Int32>>`.
    struct Special_slices
    {
        std::pmr::vector<std::pmr::string> mutable_slices;
        std::pmr::vector<std::pmr::string> owned_slices;

        void add(std::string_view const name, iris::Type_reference type)
        {
            std::size_t index = 0;
            iris::visit_array_slice_types(type, [&](iris::Array_slice_type& slice) -> void
            {
                std::pmr::string slice_name{name};
                if (index > 0)
                    slice_name += std::format(".{}", index);

                if (slice.is_mutable)
                    mutable_slices.push_back(slice_name);
                if (slice.is_owned)
                    owned_slices.push_back(slice_name);

                index += 1;
            });
        }

        void add(std::span<std::pmr::string const> const names, std::span<iris::Type_reference const> const types)
        {
            for (std::size_t index = 0; index < names.size() && index < types.size(); ++index)
                add(names[index], types[index]);
        }

        void add(iris::Function_declaration const& declaration)
        {
            add(declaration.input_parameter_names, declaration.type.input_parameter_types);

            if (!declaration.type.output_parameter_types.empty())
                add("return", declaration.type.output_parameter_types[0]);
        }
    };

    static void write_iris_meta_list(
        String_stream& stream,
        std::string_view const key,
        std::span<std::pmr::string const> const names
    )
    {
        if (names.empty())
            return;

        stream << ' ' << key << '=';
        for (std::size_t index = 0; index < names.size(); ++index)
        {
            if (index > 0)
                stream << ' ';
            stream << names[index];
        }
    }

    static void write_iris_meta_comment(
        String_stream& stream,
        std::string_view const module_name,
        std::string_view const declaration_name,
        std::string_view const declaration_kind,
        std::optional<std::string_view> const data = std::nullopt,
        std::span<std::pmr::string const> const raw_pointer_members = {},
        Special_slices const& special_slices = {}
    )
    {
        stream << "/** IRIS_META v=1 module=";
        stream << module_name;
        stream << " name=";
        stream << declaration_name;
        stream << " kind=";
        stream << declaration_kind;
        write_iris_meta_list(stream, "raw_pointer_members", raw_pointer_members);
        write_iris_meta_list(stream, "mutable_slices", special_slices.mutable_slices);
        write_iris_meta_list(stream, "owned_slices", special_slices.owned_slices);
        // `data=` stays last: its value may contain spaces.
        if (data.has_value())
        {
            stream << " data=";
            stream << data.value();
        }
        stream << " */\n";
    }

    // An alias of a type instance has the keyword of what its type constructor returns.
    static std::string_view get_type_instance_keyword(iris::Declaration_database const& declaration_database, iris::Type_instance const& type_instance)
    {
        iris::Custom_type_reference const& type_constructor = type_instance.type_constructor;
        std::optional<iris::Declaration> const declaration = iris::find_declaration(declaration_database, type_constructor.module_reference.name, type_constructor.name);
        bool const is_union =
            declaration.has_value() &&
            std::holds_alternative<iris::Type_constructor const*>(declaration->data) &&
            iris::find_union_of_type_constructor(*std::get<iris::Type_constructor const*>(declaration->data)) != nullptr;
        return is_union ? "union" : "struct";
    }

    static std::optional<std::string_view> get_declaration_type(iris::Declaration const& declaration)
    {
        if (std::holds_alternative<Struct_declaration const*>(declaration.data))
            return "struct";
        else if (std::holds_alternative<Union_declaration const*>(declaration.data))
            return "union";
        else if (std::holds_alternative<Lambda_declaration const*>(declaration.data) || std::holds_alternative<Tagged_union_declaration const*>(declaration.data))
            return "struct";
        else
            return std::nullopt;
    }

    static void write_c_type_name(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        iris::Type_reference const& type_reference,
        std::optional<std::string_view> const variable_name
    );

    static void write_c_type_name(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        std::span<iris::Type_reference const> const type_reference,
        std::optional<std::string_view> const variable_name
    );

    // IRIS_NONNULL and IRIS_NULLABLE come from iris_builtin.h and are empty unless
    // IRIS_ENABLE_NULLABILITY is defined.
    static void write_c_pointer_type_name(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        iris::Pointer_type const& pointer_type,
        std::optional<std::string_view> const variable_name,
        std::string_view const nullability
    )
    {
        write_c_type_name(stream, declaration_database, pointer_type.element_type, std::nullopt);
        if (!pointer_type.is_mutable)
            stream << " const";
        stream << "* " << nullability;

        if (variable_name.has_value())
            stream << ' ' << variable_name.value();
    }

    static void write_fundamental_type_name(
        String_stream& stream,
        iris::Fundamental_type const value
    )
    {
        switch (value)
        {
            case iris::Fundamental_type::Bool: {
                stream << "bool";
                break;
            }
            case iris::Fundamental_type::Byte: {
                stream << "uint8_t";
                break;
            }
            case iris::Fundamental_type::Float16: {
                stream << "_Float16";
                break;
            }
            case iris::Fundamental_type::Float32: {
                stream << "float";
                break;
            }
            case iris::Fundamental_type::Float64: {
                stream << "double";
                break;
            }
            case iris::Fundamental_type::String_view: {
                stream << "String_view";
                break;
            }
            case iris::Fundamental_type::Any_type: {
                stream << "void* IRIS_NULLABLE";
                break;
            }
            case iris::Fundamental_type::C_bool: {
                stream << "bool";
                break;
            }
            case iris::Fundamental_type::C_char: {
                stream << "char";
                break;
            }
            case iris::Fundamental_type::C_schar: {
                stream << "schar";
                break;
            }
            case iris::Fundamental_type::C_uchar: {
                stream << "uchar";
                break;
            }
            case iris::Fundamental_type::C_short: {
                stream << "short";
                break;
            }
            case iris::Fundamental_type::C_ushort: {
                stream << "ushort";
                break;
            }
            case iris::Fundamental_type::C_int: {
                stream << "int";
                break;
            }
            case iris::Fundamental_type::C_uint: {
                stream << "unsigned int";
                break;
            }
            case iris::Fundamental_type::C_long: {
                stream << "long";
                break;
            }
            case iris::Fundamental_type::C_ulong: {
                stream << "unsigned long";
                break;
            }
            case iris::Fundamental_type::C_longlong: {
                stream << "long long";
                break;
            }
            case iris::Fundamental_type::C_ulonglong: {
                stream << "unsigned long long";
                break;
            }
            case iris::Fundamental_type::C_longdouble: {
                stream << "long double";
                break;
            }
            case iris::Fundamental_type::C_string: {
                stream << "C_string";
                break;
            }
        }
    }

    static void write_integer_type_name(
        String_stream& stream,
        iris::Integer_type const& value
    )
    {
        if (!value.is_signed)
            stream << "u";
        stream << "int";
        stream << value.number_of_bits;
        stream << "_t";
    }

    static void write_decimal_type_name(
        String_stream& stream,
        iris::Decimal_type const& value
    )
    {
        stream << "Decimal";
        stream << value.scale;
    }

    // Whether every type inside `type_reference` can be written in C, and has a name of its own.
    static bool is_c_array_slice_element_type(iris::Type_reference const& type_reference)
    {
        if (std::holds_alternative<iris::Simd_type>(type_reference.data))
            return std::get<iris::Simd_type>(type_reference.data).lane_count.has_value();

        bool const is_unsupported =
            std::holds_alternative<iris::Builtin_type_reference>(type_reference.data) ||
            std::holds_alternative<iris::Function_pointer_type>(type_reference.data) ||
            std::holds_alternative<iris::Lambda_type>(type_reference.data) ||
            std::holds_alternative<iris::Null_pointer_type>(type_reference.data) ||
            std::holds_alternative<iris::Parameter_type>(type_reference.data) ||
            std::holds_alternative<iris::Simd_mask_type>(type_reference.data) ||
            std::holds_alternative<iris::Soa_array_type>(type_reference.data) ||
            std::holds_alternative<iris::Soa_array_view_type>(type_reference.data);
        if (is_unsupported)
            return false;

        std::span<iris::Type_reference const> element_types;
        if (std::holds_alternative<iris::Pointer_type>(type_reference.data))
            element_types = std::get<iris::Pointer_type>(type_reference.data).element_type;
        else if (std::holds_alternative<iris::Array_slice_type>(type_reference.data))
            element_types = std::get<iris::Array_slice_type>(type_reference.data).element_type;
        else if (std::holds_alternative<iris::Constant_array_type>(type_reference.data))
            element_types = std::get<iris::Constant_array_type>(type_reference.data).value_type;
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(type_reference.data))
            element_types = std::get<iris::Fixed_capacity_array_type>(type_reference.data).value_type;
        else if (std::holds_alternative<iris::Optional_type>(type_reference.data))
            element_types = std::get<iris::Optional_type>(type_reference.data).value_type;

        return std::ranges::all_of(element_types, is_c_array_slice_element_type);
    }

    // An alias that names a type instance is a struct or a union in C. Every other alias is a typedef, unless it names a
    // type that C does not have.
    static bool is_c_typedef(iris::Declaration_database const& declaration_database, iris::Alias_type_declaration const& declaration)
    {
        if (!declaration.type.empty() && std::holds_alternative<iris::Type_instance>(declaration.type[0].data))
            return false;

        // The aliases of C headers have a unique name. They exist in C, whatever type they name.
        if (declaration.unique_name.has_value())
            return true;

        if (declaration.type.empty())
            return false;

        iris::Type_reference const& type = declaration.type[0];
        if (std::holds_alternative<iris::Function_pointer_type>(type.data))
            return true;

        if (!is_c_array_slice_element_type(type))
            return false;

        if (!std::holds_alternative<iris::Custom_type_reference>(type.data))
            return true;

        // An alias of an alias.
        iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(type.data);
        std::optional<iris::Declaration> const aliased = iris::find_declaration(declaration_database, custom_type_reference.module_reference.name, custom_type_reference.name);
        if (!aliased.has_value() || !std::holds_alternative<iris::Alias_type_declaration const*>(aliased->data))
            return true;

        iris::Alias_type_declaration const& alias = *std::get<iris::Alias_type_declaration const*>(aliased->data);
        bool const is_struct = !alias.type.empty() && std::holds_alternative<iris::Type_instance>(alias.type[0].data);
        return is_struct || is_c_typedef(declaration_database, alias);
    }

    static void write_array_slice_type_name(
        String_stream& stream,
        std::span<iris::Type_reference const> const array_slice_element_type,
        std::function<void(String_stream&, std::string_view, std::string_view)> const& write_declaration_name
    )
    {
        auto const write_array_slice_element_type = [&](std::span<iris::Type_reference const> const type_reference) -> void
        {
            if (type_reference.empty())
            {
                stream << "void";
                return;
            }

            if (std::holds_alternative<iris::Custom_type_reference>(type_reference[0].data))
            {
                iris::Custom_type_reference const custom_type_reference = std::get<iris::Custom_type_reference>(type_reference[0].data);
                write_declaration_name(stream, custom_type_reference.module_reference.name, custom_type_reference.name);
            }
            else if (std::holds_alternative<iris::Fundamental_type>(type_reference[0].data))
            {
                iris::Fundamental_type const fundamental_type = std::get<iris::Fundamental_type>(type_reference[0].data);
                std::string_view const type_name = format_fundamental_type(fundamental_type);
                stream << type_name;
            }
            else if (std::holds_alternative<iris::Integer_type>(type_reference[0].data))
            {
                iris::Integer_type const integer_type = std::get<iris::Integer_type>(type_reference[0].data);
                std::pmr::string const type_name = iris::format_integer_type(integer_type);
                stream << type_name;
            }
            else
            {
                if (!is_c_array_slice_element_type(type_reference[0]))
                    throw Export_error{ std::format("Cannot export a slice of '{}' to a C header.", iris::format_type_reference({}, type_reference[0], {}, {})), std::nullopt };

                stream << iris::mangle_type_name(type_reference[0]);
            }
        };

        stream << "Array_slice_";
        write_array_slice_element_type(array_slice_element_type);
    }

    static std::pmr::string create_c_type_instance_name(
        iris::Type_instance const& type_instance
    )
    {
        std::pmr::string const mangled_name = iris::mangle_type_instance_name(type_instance);
        std::string_view const separator = iris::get_mangled_instance_separator();

        std::string_view suffix = mangled_name;
        std::size_t const first_separator_location = mangled_name.find(separator);
        if (first_separator_location != std::string_view::npos)
        {
            suffix = std::string_view{mangled_name}.substr(first_separator_location + separator.size());
        }

        std::pmr::string result;
        result.reserve(type_instance.type_constructor.module_reference.name.size() + 1 + suffix.size());

        for (char const character : type_instance.type_constructor.module_reference.name)
        {
            result.push_back(character == '.' ? '_' : character);
        }

        result.push_back('_');

        for (char const character : suffix)
        {
            result.push_back(character == '.' ? '_' : character);
        }

        return result;
    }

    static void write_c_type_instance_name(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        iris::Type_instance const& type_instance
    )
    {
        std::optional<iris::Declaration> const alias_declaration = find_alias_for_type_instance(declaration_database, type_instance);
        if (alias_declaration.has_value())
        {
            iris::Alias_type_declaration const& alias_type_declaration = *std::get<iris::Alias_type_declaration const*>(alias_declaration->data);
            std::optional<std::string_view> const unique_name = iris::get_declaration_unique_name(alias_declaration.value());
            write_c_declaration_name(stream, alias_declaration->module_name, alias_type_declaration.name, unique_name);
            return;
        }

        std::pmr::string const type_instance_name = create_c_type_instance_name(type_instance);
        stream << type_instance_name;
    }

    static void write_c_array_slice_type_name(
        String_stream& stream,
        iris::Declaration_database const& declaration_database,
        std::span<iris::Type_reference const> const array_slice_element_type
    )
    {
        if (!array_slice_element_type.empty() && std::holds_alternative<iris::Type_instance>(array_slice_element_type[0].data))
        {
            iris::Type_instance const& type_instance = std::get<iris::Type_instance>(array_slice_element_type[0].data);
            stream << "Array_slice_";
            write_c_type_instance_name(stream, declaration_database, type_instance);
            return;
        }

        if (!array_slice_element_type.empty() && std::holds_alternative<iris::Decimal_type>(array_slice_element_type[0].data))
        {
            iris::Decimal_type const& decimal_type = std::get<iris::Decimal_type>(array_slice_element_type[0].data);
            stream << "Array_slice_";
            write_decimal_type_name(stream, decimal_type);
            return;
        }

        auto const write_declaration_name = [&](String_stream& stream, std::string_view const module_name, std::string_view const declaration_name) -> void 
        {
            std::optional<Declaration> const declaration = find_declaration(declaration_database, module_name, declaration_name);
            std::optional<std::string_view> const unique_name = declaration.has_value() ? get_declaration_unique_name(declaration.value()) : std::optional<std::string_view>{std::nullopt};
            write_c_declaration_name(stream, module_name, declaration_name, unique_name);
        };

        write_array_slice_type_name(stream, array_slice_element_type, write_declaration_name);
    }

    static void write_c_type_name(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        std::span<iris::Type_reference const> const type_reference,
        std::optional<std::string_view> const variable_name
    )
    {
        if (type_reference.empty())
        {
            stream << "void";
            return;
        }

        return write_c_type_name(stream, declaration_database, type_reference[0], variable_name);
    }

    static void write_c_type_name(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        iris::Type_reference const& type_reference,
        std::optional<std::string_view> const variable_name
    )
    {
        if (std::holds_alternative<iris::Array_slice_type>(type_reference.data))
        {
            iris::Array_slice_type const& data = std::get<iris::Array_slice_type>(type_reference.data);
            stream << "struct ";
            write_c_array_slice_type_name(stream, declaration_database, data.element_type);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Optional_type>(type_reference.data))
        {
            iris::Optional_type const& data = std::get<iris::Optional_type>(type_reference.data);

            // Optional::<*T> is the bare pointer at the ABI level, so it is spelled as the pointer.
            if (iris::is_optional_represented_as_pointer(type_reference))
            {
                if (iris::is_c_string_type_reference(data.value_type[0]))
                {
                    stream << "Optional_C_string";
                    if (variable_name.has_value())
                        stream << ' ' << variable_name.value();
                    return;
                }

                write_c_pointer_type_name(stream, declaration_database, std::get<iris::Pointer_type>(data.value_type[0].data), variable_name, "IRIS_NULLABLE");
                return;
            }

            stream << "struct " << iris::mangle_optional_type_name(data.value_type);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(type_reference.data))
        {
            iris::Fixed_capacity_array_type const& data = std::get<iris::Fixed_capacity_array_type>(type_reference.data);
            stream << "struct " << iris::mangle_fixed_capacity_array_type_name(data.value_type, data.capacity);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Simd_type>(type_reference.data))
        {
            // A GCC/Clang vector, which the C ABI passes in vector registers like Iris does. MSVC
            // has no portable equivalent. A native width depends on the target CPU, which a header
            // cannot know, so only explicit widths are exported.
            iris::Simd_type const& data = std::get<iris::Simd_type>(type_reference.data);
            if (!data.lane_count.has_value())
                throw Export_error{"Cannot export a Simd type with the native width to a C header. Use an explicit width such as Simd::<Float32, 4>.", std::nullopt};

            write_c_type_name(stream, declaration_database, data.element_type, std::nullopt);
            stream << " __attribute__((vector_size(" << data.lane_count.value() << " * sizeof(";
            write_c_type_name(stream, declaration_database, data.element_type, std::nullopt);
            stream << "))))";

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Simd_mask_type>(type_reference.data))
        {
            throw Export_error{"Cannot export a Simd_mask type to a C header.", std::nullopt};
        }
        else if (std::holds_alternative<iris::Builtin_type_reference>(type_reference.data))
        {
            stream << std::get<iris::Builtin_type_reference>(type_reference.data).value;

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Constant_array_type>(type_reference.data))
        {
            iris::Constant_array_type const& data = std::get<iris::Constant_array_type>(type_reference.data);

            // The size comes after the name, and before the sizes of the arrays inside: `int32_t values[3][2]`.
            if (variable_name.has_value())
            {
                write_c_type_name(stream, declaration_database, data.value_type, std::format("{}[{}]", variable_name.value(), data.size));
                return;
            }

            write_c_type_name(stream, declaration_database, data.value_type, std::nullopt);
            stream << '[' << data.size << ']';
        }
        else if (std::holds_alternative<iris::Custom_type_reference>(type_reference.data))
        {
            iris::Custom_type_reference const& data = std::get<iris::Custom_type_reference>(type_reference.data);
            std::optional<Declaration> const declaration = find_declaration(declaration_database, data.module_reference.name, data.name);
            std::optional<Declaration> const underlying_declaration = find_underlying_declaration(declaration_database, data.module_reference.name, data.name);

            if (
                declaration.has_value() &&
                std::holds_alternative<iris::Alias_type_declaration const*>(declaration->data)
            )
            {
                iris::Alias_type_declaration const& alias_type_declaration = *std::get<iris::Alias_type_declaration const*>(declaration->data);
                if (!alias_type_declaration.type.empty() && std::holds_alternative<iris::Type_instance>(alias_type_declaration.type[0].data))
                    stream << get_type_instance_keyword(declaration_database, std::get<iris::Type_instance>(alias_type_declaration.type[0].data)) << " ";
                else if (!is_c_typedef(declaration_database, alias_type_declaration))
                    throw Export_error{ std::format("Cannot export the type '{}' to a C header.", data.name), std::nullopt };
            }
            else if (underlying_declaration.has_value())
            {
                std::optional<std::string_view> const declaration_type = get_declaration_type(underlying_declaration.value());
                if (declaration_type.has_value())
                    stream << declaration_type.value() << " ";
            }

            std::optional<std::string_view> const unique_name = declaration.has_value() ? get_declaration_unique_name(declaration.value()) : std::optional<std::string_view>{std::nullopt};
            write_c_declaration_name(stream, data.module_reference.name, data.name, unique_name);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Fundamental_type>(type_reference.data))
        {
            iris::Fundamental_type const& data = std::get<iris::Fundamental_type>(type_reference.data);
            write_fundamental_type_name(stream, data);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Function_pointer_type>(type_reference.data))
        {
            iris::Function_pointer_type const& data = std::get<iris::Function_pointer_type>(type_reference.data);
            write_c_type_name(stream, declaration_database, data.type.output_parameter_types, std::nullopt);
            // clang expects the nullability of every pointer in a header that has any.
            stream << "(* IRIS_NULLABLE";
            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
            stream << ")(";
            for (std::size_t index = 0; index < data.input_parameter_names.size(); ++index)
            {
                std::string_view const input_parameter_name = data.input_parameter_names[index];
                iris::Type_reference const& input_parameter_type = data.type.input_parameter_types[index];
                write_c_type_name(stream, declaration_database, input_parameter_type, input_parameter_name);

                if (index + 1 < data.input_parameter_names.size())
                    stream << ", ";
            }
            stream << ")";
        }
        else if (std::holds_alternative<iris::Integer_type>(type_reference.data))
        {
            iris::Integer_type const& data = std::get<iris::Integer_type>(type_reference.data);
            write_integer_type_name(stream, data);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Pointer_type>(type_reference.data))
        {
            iris::Pointer_type const& data = std::get<iris::Pointer_type>(type_reference.data);
            write_c_pointer_type_name(stream, declaration_database, data, variable_name, "IRIS_NONNULL");
        }
        else if (std::holds_alternative<iris::Type_instance>(type_reference.data))
        {
            iris::Type_instance const& data = std::get<iris::Type_instance>(type_reference.data);
            stream << get_type_instance_keyword(declaration_database, data) << " ";
            write_c_type_instance_name(stream, declaration_database, data);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else if (std::holds_alternative<iris::Decimal_type>(type_reference.data))
        {
            iris::Decimal_type const& data = std::get<iris::Decimal_type>(type_reference.data);
            write_decimal_type_name(stream, data);

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        }
        else
        {
            throw Export_error{ std::format("Cannot export the type '{}' to a C header.", iris::format_type_reference({}, type_reference, {}, {})), std::nullopt };
        }
    }

    // Emits `struct Optional_<T> { <T> value; bool has_value; };` or
    // `struct Fixed_capacity_array_<T>_<N> { <T> values[N]; uint64_t length; };`. Both the member
    // names and their types come from the same synthetic declaration the compiler lays out, so the
    // exported header and the compiled type cannot drift apart.
    // Two headers can use the same type, so each struct has its own include guard.
    void write_c_builtin_struct(
        String_stream& stream,
        iris::Declaration_database const& declaration_database,
        iris::Type_reference const& builtin_type_reference
    )
    {
        std::optional<iris::Struct_declaration> const struct_declaration = iris::try_get_builtin_struct_declaration(builtin_type_reference);
        if (!struct_declaration.has_value())
            return;

        stream << "#ifndef IRIS_DEFINED_" << struct_declaration->name << '\n';
        stream << "#define IRIS_DEFINED_" << struct_declaration->name << '\n';
        stream << "struct " << struct_declaration->name << "\n{\n";

        for (std::size_t member_index = 0; member_index < struct_declaration->member_names.size(); ++member_index)
        {
            stream << "    ";
            write_c_type_name(stream, declaration_database, struct_declaration->member_types[member_index], struct_declaration->member_names[member_index]);
            stream << ";\n";
        }

        stream << "};\n#endif\n\n";
    }

    void write_c_array_slice_struct(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        std::string_view const declaration_type,
        std::string_view const core_module_name,
        std::string_view const declaration_name,
        std::optional<std::pmr::string> const unique_name
    )
    {
        iris::Type_reference const element_type = iris::create_custom_type_reference(core_module_name, declaration_name);

        stream << "struct ";
        
        write_c_array_slice_type_name(stream, declaration_database, {&element_type, 1});
        stream << "\n{\n";
        
        // An enum is a typedef, so its name has no 'struct' or 'union' before it.
        stream << "    ";
        if (!declaration_type.empty())
            stream << declaration_type << " ";
        write_c_declaration_name(stream, core_module_name, declaration_name, unique_name);
        // IRIS_COUNTED_BY comes from iris_builtin.h and is empty unless IRIS_ENABLE_COUNTED_BY is defined.
        // The data of an empty slice is null.
        stream << "* IRIS_NULLABLE data IRIS_COUNTED_BY(size);\n";

        stream << "    uint64_t size;\n";

        stream << "};\n\n";
    }

    void write_c_struct_or_union_declaration(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        std::string_view const declaration_type,
        std::string_view const core_module_name,
        std::string_view const declaration_name,
        std::optional<std::pmr::string> const unique_name,
        std::span<std::pmr::string const> const member_names,
        std::span<iris::Type_reference const> const member_types,
        std::span<std::optional<std::uint32_t> const> const member_bit_fields
    )
    {
        std::pmr::vector<std::pmr::string> raw_pointer_members;
        for (std::size_t member_index = 0; member_index < member_names.size(); ++member_index)
        {
            if (std::holds_alternative<iris::Pointer_type>(member_types[member_index].data))
                raw_pointer_members.push_back(member_names[member_index]);
        }

        Special_slices special_slices;
        special_slices.add(member_names, member_types);

        write_iris_meta_comment(stream, core_module_name, declaration_name, declaration_type, std::nullopt, raw_pointer_members, special_slices);
        stream << declaration_type << " ";
        write_c_declaration_name(stream, core_module_name, declaration_name, unique_name);
        stream << "\n{\n";
        
        for (std::size_t member_index = 0; member_index < member_names.size(); ++member_index)
        {
            iris::Type_reference const& member_type = member_types[member_index];

            stream << "    ";
            write_c_type_name(stream, declaration_database, member_type, member_names[member_index]);
            if (!member_bit_fields.empty() && member_bit_fields[member_index].has_value())
                stream << " : " << member_bit_fields[member_index].value();
            stream << ";\n";
        }
        
        stream << "};\n\n";
    }

    void write_c_enum_declaration(
        String_stream& stream,
        iris::Declaration_database const& declaration_database,
        std::string_view const core_module_name,
        iris::Enum_declaration const& declaration
    )
    {
        // The values are written as numbers, since the expressions in Iris can use names that C does not have.
        std::optional<std::pmr::vector<std::int32_t>> const numbers = iris::evaluate_enum_values(declaration_database, core_module_name, declaration, {});
        if (!numbers.has_value())
            throw Export_error{ std::format("Cannot export the enum '{}' to a C header. Its values can only use integer constants, operators and casts.", declaration.name), declaration.source_location };

        write_iris_meta_comment(stream, core_module_name, declaration.name, "enum");
        stream << "typedef enum ";
        write_c_declaration_name(stream, core_module_name, declaration.name, declaration.unique_name);
        stream << "\n{\n";

        for (std::size_t index = 0; index < declaration.values.size(); ++index)
        {
            std::int32_t const number = numbers.value()[index];

            stream << "    ";
            write_c_declaration_name(stream, core_module_name, declaration.name, declaration.unique_name);
            stream << '_' << declaration.values[index].name << " = ";
            // In C, -2147483648 is a minus sign and a number that does not fit in an int.
            if (number == std::numeric_limits<std::int32_t>::min())
                stream << "-2147483647 - 1";
            else
                stream << number;
            stream << ",\n";
        }

        stream << "} ";
        write_c_declaration_name(stream, core_module_name, declaration.name, declaration.unique_name);
        stream << ";\n\n";
    }

    // The text of a type in an IRIS_META comment. It has the full names of other modules, because the reader does not know
    // the aliases of the imports. An instance such as `Pair::<Int32>` is the struct of its alias in C, so it has that name.
    static std::pmr::string format_iris_meta_type(
        iris::Declaration_database const& declaration_database,
        std::string_view const core_module_name,
        iris::Type_reference type
    )
    {
        iris::Module_dependencies full_names;

        auto const process_type = [&](iris::Type_reference const& nested_type) -> bool
        {
            if (std::holds_alternative<iris::Type_instance>(nested_type.data))
            {
                std::optional<iris::Declaration> const alias_declaration = find_alias_for_type_instance(declaration_database, std::get<iris::Type_instance>(nested_type.data));
                if (alias_declaration.has_value())
                {
                    iris::Alias_type_declaration const& alias = *std::get<iris::Alias_type_declaration const*>(alias_declaration->data);
                    const_cast<iris::Type_reference&>(nested_type) = iris::create_custom_type_reference(alias_declaration->module_name, alias.name);
                }
            }

            if (std::holds_alternative<iris::Custom_type_reference>(nested_type.data))
            {
                std::pmr::string const& module_name = std::get<iris::Custom_type_reference>(nested_type.data).module_reference.name;
                if (!module_name.empty() && module_name != core_module_name)
                    full_names.alias_imports.push_back(iris::Import_module_with_alias{ .module_name = module_name, .alias = module_name });
            }

            return false;
        };
        iris::visit_type_references_recursively(type, process_type);

        return iris::format_type_reference(full_names, type, {}, {});
    }

    // The `data=` payload of a tagged union's IRIS_META comment: the declaration as it was written in Iris, after its
    // name. The C union has no members without data, and its types lose what C does not have, such as `owned`.
    static std::pmr::string create_tagged_union_text(
        iris::Declaration_database const& declaration_database,
        std::string_view const core_module_name,
        iris::Tagged_union_declaration const& declaration
    )
    {
        std::pmr::string result = format_iris_meta_type(declaration_database, core_module_name, declaration.tag_type);
        result += " {";

        for (std::size_t index = 0; index < declaration.member_names.size(); ++index)
        {
            result += " ";
            result += declaration.member_names[index];
            if (declaration.member_types[index].has_value())
            {
                result += ": ";
                result += format_iris_meta_type(declaration_database, core_module_name, declaration.member_types[index].value());
            }
            result += ";";
        }

        result += " }";
        return result;
    }

    void write_c_tagged_union_declaration(
        String_stream& stream,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Tagged_union_declaration const& declaration
    )
    {
        write_iris_meta_comment(stream, core_module.name, declaration.name, "tagged_union", create_tagged_union_text(declaration_database, core_module.name, declaration));

        stream << "struct ";
        write_c_declaration_name(stream, core_module.name, declaration.name, declaration.unique_name);
        stream << "\n{\n    ";
        write_c_type_name(stream, declaration_database, declaration.tag_type, "tag");
        stream << ";\n    union\n    {\n";

        for (std::size_t index = 0; index < declaration.member_names.size(); ++index)
        {
            if (!declaration.member_types[index].has_value())
                continue;

            stream << "        ";
            write_c_type_name(stream, declaration_database, declaration.member_types[index].value(), declaration.member_names[index]);
            stream << ";\n";
        }

        stream << "    } value;\n};\n\n";
    }

    // The `data=` payload of a lambda's IRIS_META comment: the signature as it was written in Iris,
    // which is what the importer reads back to rebuild the Lambda_declaration. The C struct below it
    // is the ABI, and cannot be inverted into Iris types on its own (Int32 and C_int are both int32_t).
    static std::pmr::string create_lambda_signature_text(
        iris::Declaration_database const& declaration_database,
        std::string_view const core_module_name,
        iris::Lambda_declaration const& declaration
    )
    {
        std::pmr::string result;

        auto const add_parameters = [&](
            std::span<std::pmr::string const> const parameter_names,
            std::span<iris::Type_reference const> const parameter_types
        ) -> void
        {
            result += "(";

            for (std::size_t index = 0; index < parameter_names.size(); ++index)
            {
                result += parameter_names[index];
                result += ": ";
                result += format_iris_meta_type(declaration_database, core_module_name, parameter_types[index]);

                if (index + 1 < parameter_names.size())
                    result += ", ";
            }

            result += ")";
        };

        add_parameters(declaration.input_parameter_names, declaration.input_parameter_types);
        result += " -> ";
        add_parameters(declaration.output_parameter_names, declaration.output_parameter_types);

        return result;
    }

    void write_c_lambda_declaration(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        iris::Module const& core_module,
        iris::Lambda_declaration const& declaration
    )
    {
        std::pmr::string const signature_text = create_lambda_signature_text(declaration_database, core_module.name, declaration);

        write_iris_meta_comment(stream, core_module.name, declaration.name, "lambda", signature_text);

        stream << "struct ";
        write_c_declaration_name(stream, core_module.name, declaration.name, declaration.unique_name);
        stream << "\n{\n";

        // A lambda value is a function pointer plus the environment it was created with, and the
        // generated function takes that environment as a trailing parameter.
        stream << "    ";
        write_c_type_name(stream, declaration_database, declaration.output_parameter_types, std::nullopt);
        stream << " (* IRIS_NULLABLE function_pointer)(";

        for (std::size_t index = 0; index < declaration.input_parameter_names.size(); ++index)
        {
            write_c_type_name(stream, declaration_database, declaration.input_parameter_types[index], declaration.input_parameter_names[index]);
            stream << ", ";
        }

        stream << "void* IRIS_NULLABLE user_data);\n";
        stream << "    void* IRIS_NULLABLE user_data;\n";
        stream << "};\n\n";
    }

    void write_c_declaration(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        iris::Module const& core_module,
        iris::Declaration const& declaration
    )
    {
        std::string_view const core_module_name = core_module.name;

        if (std::holds_alternative<iris::Alias_type_declaration const*>(declaration.data))
        {
            iris::Alias_type_declaration const& alias_type_declaration = *std::get<iris::Alias_type_declaration const*>(declaration.data);
            if (!alias_type_declaration.type.empty() && std::holds_alternative<iris::Type_instance>(alias_type_declaration.type[0].data))
            {
                iris::Type_instance const& type_instance = std::get<iris::Type_instance>(alias_type_declaration.type[0].data);
                iris::Declaration_instance_storage const storage = iris::instantiate_type_instance(declaration_database, type_instance);

                if (std::holds_alternative<iris::Tagged_union_declaration>(storage.data))
                {
                    // C has no type constructors, so the instance is a tagged union with the name of the alias.
                    iris::Tagged_union_declaration instantiated = std::get<iris::Tagged_union_declaration>(storage.data);
                    instantiated.name = alias_type_declaration.name;
                    instantiated.unique_name = std::nullopt;
                    write_c_tagged_union_declaration(stream, declaration_database, core_module, instantiated);
                    return;
                }

                if (std::holds_alternative<iris::Union_declaration>(storage.data))
                {
                    iris::Union_declaration const& instantiated = std::get<iris::Union_declaration>(storage.data);
                    write_c_struct_or_union_declaration(
                        stream,
                        declaration_database,
                        "union",
                        core_module_name,
                        alias_type_declaration.name,
                        std::nullopt,
                        instantiated.member_names,
                        instantiated.member_types,
                        {}
                    );
                    return;
                }

                iris::Struct_declaration const& instantiated = std::get<iris::Struct_declaration>(storage.data);
                write_c_struct_or_union_declaration(
                    stream,
                    declaration_database,
                    "struct",
                    core_module_name,
                    alias_type_declaration.name,
                    std::nullopt,
                    instantiated.member_names,
                    instantiated.member_types,
                    instantiated.member_bit_fields
                );
            }
            else if (is_c_typedef(declaration_database, alias_type_declaration))
            {
                String_stream name_stream;
                write_c_declaration_name(name_stream, core_module_name, alias_type_declaration.name, alias_type_declaration.unique_name);

                Special_slices special_slices;
                special_slices.add("type", alias_type_declaration.type[0]);

                write_iris_meta_comment(stream, core_module_name, alias_type_declaration.name, "alias", std::nullopt, {}, special_slices);
                stream << "typedef ";
                write_c_type_name(stream, declaration_database, alias_type_declaration.type[0], name_stream.view());
                stream << ";\n\n";
            }
        }
        else if (std::holds_alternative<iris::Enum_declaration const*>(declaration.data))
        {
            write_c_enum_declaration(stream, declaration_database, core_module_name, *std::get<iris::Enum_declaration const*>(declaration.data));
        }
        else if (std::holds_alternative<iris::Struct_declaration const*>(declaration.data))
        {
            iris::Struct_declaration const& struct_declaration = *std::get<iris::Struct_declaration const*>(declaration.data);
            write_c_struct_or_union_declaration(
                stream, 
                declaration_database,
                "struct",
                core_module_name, 
                struct_declaration.name,
                struct_declaration.unique_name,
                struct_declaration.member_names,
                struct_declaration.member_types,
                struct_declaration.member_bit_fields
            );
        }
        else if (std::holds_alternative<iris::Union_declaration const*>(declaration.data))
        {
            iris::Union_declaration const& union_declaration = *std::get<iris::Union_declaration const*>(declaration.data);
            write_c_struct_or_union_declaration(
                stream, 
                declaration_database, 
                "union",
                core_module_name, 
                union_declaration.name,
                union_declaration.unique_name,
                union_declaration.member_names,
                union_declaration.member_types,
                {}
            );
        }
        else if (std::holds_alternative<iris::Lambda_declaration const*>(declaration.data))
        {
            iris::Lambda_declaration const& lambda_declaration = *std::get<iris::Lambda_declaration const*>(declaration.data);
            write_c_lambda_declaration(stream, declaration_database, core_module, lambda_declaration);
        }
        else if (std::holds_alternative<iris::Tagged_union_declaration const*>(declaration.data))
        {
            write_c_tagged_union_declaration(stream, declaration_database, core_module, *std::get<iris::Tagged_union_declaration const*>(declaration.data));
        }
    }

    // The types that the C declaration written by write_c_declaration uses.
    static std::pmr::vector<iris::Type_reference> get_c_declaration_types(
        iris::Declaration_database const& declaration_database,
        iris::Declaration const& declaration
    )
    {
        if (std::holds_alternative<iris::Struct_declaration const*>(declaration.data))
            return std::get<iris::Struct_declaration const*>(declaration.data)->member_types;

        if (std::holds_alternative<iris::Union_declaration const*>(declaration.data))
            return std::get<iris::Union_declaration const*>(declaration.data)->member_types;

        if (std::holds_alternative<iris::Tagged_union_declaration const*>(declaration.data))
            return iris::get_data_member_types(*std::get<iris::Tagged_union_declaration const*>(declaration.data));

        if (std::holds_alternative<iris::Lambda_declaration const*>(declaration.data))
        {
            iris::Lambda_declaration const& lambda_declaration = *std::get<iris::Lambda_declaration const*>(declaration.data);
            std::pmr::vector<iris::Type_reference> types = lambda_declaration.input_parameter_types;
            types.insert(types.end(), lambda_declaration.output_parameter_types.begin(), lambda_declaration.output_parameter_types.end());
            return types;
        }

        if (std::holds_alternative<iris::Alias_type_declaration const*>(declaration.data))
        {
            iris::Alias_type_declaration const& alias_type_declaration = *std::get<iris::Alias_type_declaration const*>(declaration.data);
            if (is_c_typedef(declaration_database, alias_type_declaration))
                return alias_type_declaration.type;

            if (alias_type_declaration.type.empty() || !std::holds_alternative<iris::Type_instance>(alias_type_declaration.type[0].data))
                return {};

            iris::Declaration_instance_storage const storage = iris::instantiate_type_instance(declaration_database, std::get<iris::Type_instance>(alias_type_declaration.type[0].data));
            return get_instance_member_types(storage);
        }

        return {};
    }

    // Writes the structs that other declarations need, such as Array_slice_<T> and Optional_<T>, and
    // knows which types the header has declared until now.
    struct C_type_writer
    {
        String_stream& stream;
        iris::Declaration_database const& declaration_database;
        iris::Module const& core_module;

        // C names of the structs and unions that have been named or defined.
        std::pmr::unordered_set<std::pmr::string> declared_names;
        std::pmr::unordered_set<std::pmr::string> defined_names;
        // Optional_<T> and Fixed_capacity_array_<T>_<N> that wait until T is defined.
        std::pmr::vector<iris::Type_reference> postponed_types;

        // A struct, union, lambda or enum that this header defines.
        struct Own_declaration
        {
            std::string_view keyword;
            std::string_view name;
            std::optional<std::pmr::string> unique_name;
            std::pmr::string c_name;
        };

        std::optional<Own_declaration> get_own_declaration(iris::Declaration const& declaration) const
        {
            std::optional<std::string_view> const name = get_c_declaration_name(declaration);
            if (!name.has_value())
                return std::nullopt;

            // The struct or union of an alias to a type instance is written without the unique name of the alias.
            bool const is_alias = std::holds_alternative<iris::Alias_type_declaration const*>(declaration.data);
            std::string_view const keyword =
                is_alias ?
                get_type_instance_keyword(declaration_database, std::get<iris::Type_instance>(std::get<iris::Alias_type_declaration const*>(declaration.data)->type[0].data)) :
                get_declaration_type(declaration).value_or("");
            std::optional<std::string_view> const unique_name = is_alias ? std::nullopt : iris::get_declaration_unique_name(declaration);

            String_stream name_stream;
            write_c_declaration_name(name_stream, core_module.name, name.value(), unique_name);

            return Own_declaration
            {
                .keyword = keyword,
                .name = name.value(),
                .unique_name = unique_name.has_value() ? std::optional<std::pmr::string>{unique_name.value()} : std::nullopt,
                .c_name = std::pmr::string{name_stream.view()},
            };
        }

        std::optional<Own_declaration> find_own_declaration(iris::Type_reference const& type_reference) const
        {
            std::optional<iris::Declaration> declaration;
            if (std::holds_alternative<iris::Custom_type_reference>(type_reference.data))
            {
                iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(type_reference.data);
                declaration = iris::find_declaration(declaration_database, custom_type_reference.module_reference.name, custom_type_reference.name);
            }
            else if (std::holds_alternative<iris::Type_instance>(type_reference.data))
            {
                declaration = find_alias_for_type_instance(declaration_database, std::get<iris::Type_instance>(type_reference.data));
            }

            if (!declaration.has_value() || declaration->module_name != core_module.name)
                return std::nullopt;

            return get_own_declaration(declaration.value());
        }

        // An alias is only a struct or a union in C if it names a type instance.
        static std::optional<std::string_view> get_c_declaration_name(iris::Declaration const& declaration)
        {
            if (std::holds_alternative<iris::Alias_type_declaration const*>(declaration.data))
            {
                iris::Alias_type_declaration const& alias = *std::get<iris::Alias_type_declaration const*>(declaration.data);
                if (alias.type.empty() || !std::holds_alternative<iris::Type_instance>(alias.type[0].data))
                    return std::nullopt;
                return alias.name;
            }

            if (std::holds_alternative<iris::Enum_declaration const*>(declaration.data))
                return std::get<iris::Enum_declaration const*>(declaration.data)->name;
            if (std::holds_alternative<iris::Struct_declaration const*>(declaration.data))
                return std::get<iris::Struct_declaration const*>(declaration.data)->name;
            if (std::holds_alternative<iris::Union_declaration const*>(declaration.data))
                return std::get<iris::Union_declaration const*>(declaration.data)->name;
            if (std::holds_alternative<iris::Tagged_union_declaration const*>(declaration.data))
                return std::get<iris::Tagged_union_declaration const*>(declaration.data)->name;
            if (std::holds_alternative<iris::Lambda_declaration const*>(declaration.data))
                return std::get<iris::Lambda_declaration const*>(declaration.data)->name;

            return std::nullopt;
        }

        // An alias of this module that is a typedef in C.
        std::optional<iris::Declaration> find_own_typedef(iris::Type_reference const& type_reference) const
        {
            if (!std::holds_alternative<iris::Custom_type_reference>(type_reference.data))
                return std::nullopt;

            iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(type_reference.data);
            if (custom_type_reference.module_reference.name != core_module.name)
                return std::nullopt;

            std::optional<iris::Declaration> const declaration = iris::find_declaration(declaration_database, core_module.name, custom_type_reference.name);
            if (!declaration.has_value() || !std::holds_alternative<iris::Alias_type_declaration const*>(declaration->data))
                return std::nullopt;

            return is_c_typedef(declaration_database, *std::get<iris::Alias_type_declaration const*>(declaration->data)) ? declaration : std::nullopt;
        }

        // C needs a typedef before every use, even if only a pointer to it is used.
        void write_typedef(iris::Declaration const& declaration)
        {
            iris::Alias_type_declaration const& alias = *std::get<iris::Alias_type_declaration const*>(declaration.data);

            // It cannot be the name of a type, because of the space.
            if (!defined_names.insert("typedef " + alias.name).second)
                return;

            write_used_types(alias.type[0]);
            write_c_declaration(stream, declaration_database, core_module, declaration);
        }

        // Whether C knows the size of the type at this point of the header.
        bool is_defined(iris::Type_reference const& type_reference) const
        {
            if (std::holds_alternative<iris::Constant_array_type>(type_reference.data))
                return std::ranges::all_of(std::get<iris::Constant_array_type>(type_reference.data).value_type, [&](iris::Type_reference const& type) { return is_defined(type); });
            if (std::holds_alternative<iris::Fixed_capacity_array_type>(type_reference.data))
                return std::ranges::all_of(std::get<iris::Fixed_capacity_array_type>(type_reference.data).value_type, [&](iris::Type_reference const& type) { return is_defined(type); });
            if (std::holds_alternative<iris::Optional_type>(type_reference.data))
                return std::ranges::all_of(std::get<iris::Optional_type>(type_reference.data).value_type, [&](iris::Type_reference const& type) { return is_defined(type); });

            std::optional<iris::Declaration> const alias = find_own_typedef(type_reference);
            if (alias.has_value())
                return is_defined(std::get<iris::Alias_type_declaration const*>(alias->data)->type[0]);

            std::optional<Own_declaration> const own_declaration = find_own_declaration(type_reference);
            return !own_declaration.has_value() || defined_names.contains(own_declaration->c_name);
        }

        // `struct X;`, so that a pointer to X can be written before X.
        void declare_struct(std::string_view const keyword, std::string_view const c_name)
        {
            if (declared_names.insert(std::pmr::string{c_name}).second)
                stream << keyword << ' ' << c_name << ";\n\n";
        }

        void set_as_defined(std::string_view const c_name)
        {
            declared_names.insert(std::pmr::string{c_name});
            defined_names.insert(std::pmr::string{c_name});
        }

        // Writes everything that has to come before a declaration that uses `type_reference`.
        //
        // In C, a struct that is named for the first time in the parameters of a function is a different type,
        // which only exists there. So it needs a declaration before the function.
        void write_used_types(iris::Type_reference const& type_reference, bool const is_function_parameter = false)
        {
            if (std::holds_alternative<iris::Custom_type_reference>(type_reference.data) || std::holds_alternative<iris::Type_instance>(type_reference.data))
            {
                std::optional<iris::Declaration> const alias = find_own_typedef(type_reference);
                if (alias.has_value())
                {
                    write_typedef(alias.value());
                    return;
                }

                std::optional<Own_declaration> const own_declaration = is_function_parameter ? find_own_declaration(type_reference) : std::nullopt;
                if (own_declaration.has_value() && !own_declaration->keyword.empty())
                    declare_struct(own_declaration->keyword, own_declaration->c_name);
            }
            else if (std::holds_alternative<iris::Pointer_type>(type_reference.data))
            {
                write_used_types(std::get<iris::Pointer_type>(type_reference.data).element_type, is_function_parameter);
            }
            else if (std::holds_alternative<iris::Constant_array_type>(type_reference.data))
            {
                write_used_types(std::get<iris::Constant_array_type>(type_reference.data).value_type, is_function_parameter);
            }
            else if (std::holds_alternative<iris::Function_pointer_type>(type_reference.data))
            {
                iris::Function_type const& function_type = std::get<iris::Function_pointer_type>(type_reference.data).type;
                write_used_types(function_type.input_parameter_types, true);
                write_used_types(function_type.output_parameter_types, is_function_parameter);
            }
            else if (std::holds_alternative<iris::Array_slice_type>(type_reference.data))
            {
                std::pmr::vector<iris::Type_reference> const& element_type = std::get<iris::Array_slice_type>(type_reference.data).element_type;
                write_used_types(element_type);
                write_array_slice_struct(element_type);
            }
            else if (std::holds_alternative<iris::Optional_type>(type_reference.data) && iris::is_optional_represented_as_pointer(type_reference))
            {
                write_used_types(std::get<iris::Optional_type>(type_reference.data).value_type, is_function_parameter);
            }
            else if (std::holds_alternative<iris::Optional_type>(type_reference.data))
            {
                write_used_types(std::get<iris::Optional_type>(type_reference.data).value_type);
                write_builtin_struct(type_reference);
            }
            else if (std::holds_alternative<iris::Fixed_capacity_array_type>(type_reference.data))
            {
                write_used_types(std::get<iris::Fixed_capacity_array_type>(type_reference.data).value_type);
                write_builtin_struct(type_reference);
            }
        }

        void write_used_types(std::span<iris::Type_reference const> const type_references, bool const is_function_parameter = false)
        {
            for (iris::Type_reference const& type_reference : type_references)
                write_used_types(type_reference, is_function_parameter);
        }

        // Every distinct Optional::<T> and Fixed_capacity_array::<T, N> needs its own C struct, written
        // after T and before anything that contains it.
        void write_builtin_struct(iris::Type_reference const& type_reference)
        {
            std::optional<iris::Struct_declaration> const struct_declaration = iris::try_get_builtin_struct_declaration(type_reference);
            if (!struct_declaration.has_value() || defined_names.contains(struct_declaration->name))
                return;

            if (!is_defined(type_reference))
            {
                // Only a pointer to it can be used here, because it contains a type that comes later.
                if (!declared_names.contains(struct_declaration->name))
                    postponed_types.push_back(type_reference);
                declare_struct("struct", struct_declaration->name);
                return;
            }

            set_as_defined(struct_declaration->name);
            write_c_builtin_struct(stream, declaration_database, type_reference);
        }

        void write_postponed_types()
        {
            std::pmr::vector<iris::Type_reference> const types = std::move(postponed_types);
            postponed_types.clear();

            for (iris::Type_reference const& type_reference : types)
            {
                if (is_defined(type_reference))
                    write_builtin_struct(type_reference);
                else
                    postponed_types.push_back(type_reference);
            }
        }

        // Structs, unions, lambdas and enums have their slice struct after them, unless something needs it
        // before. The slices of the types of other modules are in the headers of those modules.
        void write_array_slice_struct(std::span<iris::Type_reference const> const element_type)
        {
            if (!element_type.empty())
            {
                // iris_builtin.h has these.
                if (std::holds_alternative<iris::Integer_type>(element_type[0].data))
                    return;

                std::optional<Own_declaration> const own_declaration = find_own_declaration(element_type[0]);
                if (own_declaration.has_value())
                {
                    if (!own_declaration->keyword.empty())
                        declare_struct(own_declaration->keyword, own_declaration->c_name);
                    write_own_array_slice_struct(own_declaration.value());
                    return;
                }

                if (std::holds_alternative<iris::Type_instance>(element_type[0].data))
                    return;

                if (std::holds_alternative<iris::Custom_type_reference>(element_type[0].data) && !is_typedef(element_type[0]))
                    return;

                if (!is_c_array_slice_element_type(element_type[0]))
                    return;
            }

            String_stream name_stream;
            write_c_array_slice_type_name(name_stream, declaration_database, element_type);
            std::string_view const name = name_stream.view();
            if (defined_names.contains(std::pmr::string{name}))
                return;
            set_as_defined(name);

            // Two headers can use the same type, so the struct has its own include guard.
            stream << "#ifndef IRIS_DEFINED_" << name << '\n';
            stream << "#define IRIS_DEFINED_" << name << '\n';
            stream << "struct " << name << "\n{\n    ";

            if (!element_type.empty() && std::holds_alternative<iris::Constant_array_type>(element_type[0].data))
            {
                write_c_type_name(stream, declaration_database, element_type[0], "(* IRIS_NULLABLE data)");
            }
            else
            {
                write_c_type_name(stream, declaration_database, element_type, std::nullopt);
                stream << "* IRIS_NULLABLE data";
            }

            // The size of void is not known.
            if (!element_type.empty())
                stream << " IRIS_COUNTED_BY(size)";

            stream << ";\n    uint64_t size;\n};\n#endif\n\n";
        }

        bool is_typedef(iris::Type_reference const& type_reference) const
        {
            iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(type_reference.data);
            std::optional<iris::Declaration> const declaration = iris::find_declaration(declaration_database, custom_type_reference.module_reference.name, custom_type_reference.name);
            return
                declaration.has_value() &&
                std::holds_alternative<iris::Alias_type_declaration const*>(declaration->data) &&
                is_c_typedef(declaration_database, *std::get<iris::Alias_type_declaration const*>(declaration->data));
        }

        void write_own_array_slice_struct(Own_declaration const& own_declaration)
        {
            if (defined_names.insert("Array_slice_" + own_declaration.c_name).second)
                write_c_array_slice_struct(stream, declaration_database, own_declaration.keyword, core_module.name, own_declaration.name, own_declaration.unique_name);
        }

        void write_declaration(iris::Declaration const& declaration)
        {
            bool const is_alias = std::holds_alternative<iris::Alias_type_declaration const*>(declaration.data);
            if (is_alias && is_c_typedef(declaration_database, *std::get<iris::Alias_type_declaration const*>(declaration.data)))
            {
                write_typedef(declaration);
                return;
            }

            // The types of a lambda are the parameters of its function pointer.
            bool const is_lambda = std::holds_alternative<iris::Lambda_declaration const*>(declaration.data);
            write_used_types(get_c_declaration_types(declaration_database, declaration), is_lambda);
            write_c_declaration(stream, declaration_database, core_module, declaration);

            std::optional<Own_declaration> const own_declaration = get_own_declaration(declaration);
            if (!own_declaration.has_value())
                return;

            set_as_defined(own_declaration->c_name);
            write_own_array_slice_struct(own_declaration.value());
            write_postponed_types();
        }
    };

    // Runs `write`, and adds the location of the declaration to its errors.
    template <typename Function_t>
    static void write_with_source_location(
        std::optional<iris::Source_range_location> const& source_location,
        Function_t const& write
    )
    {
        try
        {
            write();
        }
        catch (Export_error const& error)
        {
            if (error.source_location.has_value())
                throw;
            throw Export_error{ error.what(), source_location };
        }
    }

    void write_c_function_declaration(
        String_stream& stream,
        iris::Declaration_database const declaration_database,
        std::string_view const core_module_name,
        iris::Function_declaration const& declaration
    )
    {
        Special_slices special_slices;
        special_slices.add(declaration);

        write_iris_meta_comment(stream, core_module_name, declaration.name, "function", std::nullopt, {}, special_slices);
        write_c_type_name(stream, declaration_database, declaration.type.output_parameter_types, std::nullopt);

        stream << " ";
        write_c_declaration_name(stream, core_module_name, declaration.name, declaration.unique_name);

        Pointer_type_cache pointer_types{declaration_database};
        std::pmr::vector<std::size_t> const result_dependencies = get_result_dependencies(declaration, pointer_types);

        stream << '(';
        for (std::size_t index = 0; index < declaration.input_parameter_names.size(); ++index)
        {
            write_c_type_name(stream, declaration_database, declaration.type.input_parameter_types[index], declaration.input_parameter_names[index]);

            // IRIS_LIFETIMEBOUND comes from iris_builtin.h and is empty unless IRIS_ENABLE_LIFETIMEBOUND is defined.
            if (std::ranges::contains(result_dependencies, index))
                stream << " IRIS_LIFETIMEBOUND";

            if (index + 1 < declaration.input_parameter_names.size())
                stream << ", ";
        }
        stream << ");\n";
    }

    // The function that a global such as `export var instance = make::<Float32>;` points to.
    static std::optional<iris::Function_expression> create_c_global_function(
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Global_variable_declaration const& declaration
    )
    {
        for (iris::Expression const& expression : declaration.initial_value.expressions)
        {
            if (!std::holds_alternative<iris::Instance_call_expression>(expression.data))
                continue;

            auto [key, function_expression] = iris::create_instance_call_expression_value(
                declaration_database,
                core_module.name,
                std::get<iris::Instance_call_expression>(expression.data),
                declaration.initial_value
            );
            return std::move(function_expression);
        }

        return std::nullopt;
    }

    static void write_c_global_variable_declaration(
        String_stream& stream,
        iris::Declaration_database const& declaration_database,
        iris::Module const& core_module,
        iris::Global_variable_declaration const& declaration
    )
    {
        std::optional<iris::Function_expression> const function_expression = create_c_global_function(declaration_database, core_module, declaration);
        if (!function_expression.has_value())
            return;

        iris::Function_declaration const& function_declaration = function_expression->declaration;

        // Emit the global as an extern function pointer
        // The global is a pointer to the function, so its slices are the slices of the function type.
        Special_slices special_slices;
        special_slices.add("type", iris::Type_reference{ .data = iris::Function_pointer_type{ .type = function_declaration.type } });

        write_iris_meta_comment(stream, core_module.name, declaration.name, "global", std::nullopt, {}, special_slices);
        stream << "extern ";
        write_c_type_name(stream, declaration_database, function_declaration.type.output_parameter_types, std::nullopt);
        stream << "(* IRIS_NULLABLE ";
        write_c_declaration_name(stream, core_module.name, declaration.name, declaration.unique_name);
        stream << ")(";
        for (std::size_t index = 0; index < function_declaration.input_parameter_names.size(); ++index)
        {
            write_c_type_name(stream, declaration_database, function_declaration.type.input_parameter_types[index], function_declaration.input_parameter_names[index]);
            if (index + 1 < function_declaration.input_parameter_names.size())
                stream << ", ";
        }
        stream << ");\n";
    }

    Exported_c_header export_module_as_c_header(
        iris::Module const& core_module,
        iris::Declaration_database const& declaration_database,
        std::pmr::unordered_map<std::pmr::string, std::filesystem::path> const& dependencies_c_file_paths,
        std::filesystem::path const& include_directory,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::Declaration> const declarations = sort_declarations(declaration_database, core_module, temporaries_allocator, temporaries_allocator);

        String_stream stream{std::ios_base::in | std::ios_base::out, temporaries_allocator};

        write_header_start(stream, core_module.name, "");
        write_includes(stream, core_module, dependencies_c_file_paths, include_directory);
        write_extern_c_begin(stream);

        C_type_writer type_writer{ .stream = stream, .declaration_database = declaration_database, .core_module = core_module };

        for (iris::Declaration const& declaration : declarations)
        {
            write_with_source_location(iris::get_declaration_source_location(declaration), [&]() -> void { type_writer.write_declaration(declaration); });
        }

        for (iris::Function_declaration const& declaration : core_module.export_declarations.function_declarations)
        {
            type_writer.write_used_types(declaration.type.input_parameter_types);
            type_writer.write_used_types(declaration.type.output_parameter_types);
        }

        for (iris::Global_variable_declaration const& declaration : core_module.export_declarations.global_variable_declarations)
        {
            std::optional<iris::Function_expression> const function_expression = create_c_global_function(declaration_database, core_module, declaration);
            if (function_expression.has_value())
            {
                type_writer.write_used_types(function_expression->declaration.type.input_parameter_types);
                type_writer.write_used_types(function_expression->declaration.type.output_parameter_types);
            }
        }

        for (iris::Function_declaration const& declaration : core_module.export_declarations.function_declarations)
            write_with_source_location(declaration.source_location, [&]() -> void { write_c_function_declaration(stream, declaration_database, core_module.name, declaration); });

        if (!core_module.export_declarations.function_declarations.empty())
            stream << '\n';

        for (iris::Global_variable_declaration const& declaration : core_module.export_declarations.global_variable_declarations)
            write_with_source_location(declaration.source_location, [&]() -> void { write_c_global_variable_declaration(stream, declaration_database, core_module, declaration); });

        if (!core_module.export_declarations.global_variable_declarations.empty())
            stream << '\n';

        write_extern_c_end(stream);
        write_header_end(stream);

        std::string_view const content = stream.view();
        return {
            .content = std::pmr::string{content.begin(), content.end(), output_allocator}
        };
    }

    static void write_cpp_module_namespace(
        String_stream& stream,
        std::string_view const core_module_name
    )
    {
        for (char const character : core_module_name)
        {
            if (character == '.')
                stream << "::";
            else
                stream << character;
        }
    }

    struct Cpp_type_parameters
    {
        iris::Declaration_database const& declaration_database;
        iris::Module const& core_module;
    };

    // The types that the module exports have a `using` in its namespace.
    static bool has_cpp_using_declaration(
        Cpp_type_parameters const& parameters,
        iris::Custom_type_reference const& type_reference
    )
    {
        if (type_reference.module_reference.name != parameters.core_module.name)
            return false;

        auto const has_name = [&](auto const& declaration) -> bool { return declaration.name == type_reference.name; };
        iris::Module_declarations const& declarations = parameters.core_module.export_declarations;
        return
            std::ranges::any_of(declarations.alias_type_declarations, has_name) ||
            std::ranges::any_of(declarations.enum_declarations, has_name) ||
            std::ranges::any_of(declarations.lambda_declarations, has_name) ||
            std::ranges::any_of(declarations.struct_declarations, has_name) ||
            std::ranges::any_of(declarations.union_declarations, has_name);
    }

    static void write_cpp_type(
        String_stream& stream,
        Cpp_type_parameters const& parameters,
        iris::Type_reference const& type_reference,
        std::optional<std::string_view> const variable_name
    );

    static void write_cpp_type(
        String_stream& stream,
        Cpp_type_parameters const& parameters,
        std::span<iris::Type_reference const> const type_reference,
        std::optional<std::string_view> const variable_name
    )
    {
        if (type_reference.empty())
        {
            stream << "void";

            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
            return;
        }

        write_cpp_type(stream, parameters, type_reference[0], variable_name);
    }

    static void write_cpp_array_slice_type_name(
        String_stream& stream,
        Cpp_type_parameters const& parameters,
        std::span<iris::Type_reference const> const element_type
    )
    {
        if (!element_type.empty() && std::holds_alternative<iris::Custom_type_reference>(element_type[0].data))
        {
            // An alias has no `using` for its slice.
            iris::Custom_type_reference const& custom_type_reference = std::get<iris::Custom_type_reference>(element_type[0].data);
            bool const is_alias = std::ranges::any_of(
                parameters.core_module.export_declarations.alias_type_declarations,
                [&](iris::Alias_type_declaration const& declaration) -> bool { return declaration.name == custom_type_reference.name; }
            );
            if (has_cpp_using_declaration(parameters, custom_type_reference) && !is_alias)
            {
                stream << "Array_slice_" << custom_type_reference.name;
                return;
            }

            stream << "::";
        }

        write_c_array_slice_type_name(stream, parameters.declaration_database, element_type);
    }

    static void write_cpp_type(
        String_stream& stream,
        Cpp_type_parameters const& parameters,
        iris::Type_reference const& type_reference,
        std::optional<std::string_view> const variable_name
    )
    {
        auto const write_variable_name = [&]() -> void
        {
            if (variable_name.has_value())
                stream << ' ' << variable_name.value();
        };

        if (std::holds_alternative<iris::Array_slice_type>(type_reference.data))
        {
            write_cpp_array_slice_type_name(stream, parameters, std::get<iris::Array_slice_type>(type_reference.data).element_type);
            write_variable_name();
        }
        else if (std::holds_alternative<iris::Optional_type>(type_reference.data))
        {
            iris::Optional_type const& data = std::get<iris::Optional_type>(type_reference.data);
            if (!iris::is_optional_represented_as_pointer(type_reference))
            {
                stream << "::" << iris::mangle_optional_type_name(data.value_type);
                write_variable_name();
            }
            else if (iris::is_c_string_type_reference(data.value_type[0]))
            {
                stream << "Optional_C_string";
                write_variable_name();
            }
            else
            {
                write_cpp_type(stream, parameters, data.value_type, variable_name);
            }
        }
        else if (std::holds_alternative<iris::Fixed_capacity_array_type>(type_reference.data))
        {
            iris::Fixed_capacity_array_type const& data = std::get<iris::Fixed_capacity_array_type>(type_reference.data);
            stream << "::" << iris::mangle_fixed_capacity_array_type_name(data.value_type, data.capacity);
            write_variable_name();
        }
        else if (std::holds_alternative<iris::Constant_array_type>(type_reference.data))
        {
            iris::Constant_array_type const& data = std::get<iris::Constant_array_type>(type_reference.data);
            if (variable_name.has_value())
            {
                write_cpp_type(stream, parameters, data.value_type, std::format("{}[{}]", variable_name.value(), data.size));
                return;
            }

            write_cpp_type(stream, parameters, data.value_type, std::nullopt);
            stream << '[' << data.size << ']';
        }
        else if (std::holds_alternative<iris::Custom_type_reference>(type_reference.data))
        {
            iris::Custom_type_reference const& data = std::get<iris::Custom_type_reference>(type_reference.data);
            if (has_cpp_using_declaration(parameters, data))
            {
                stream << data.name;
            }
            else
            {
                std::optional<Declaration> const declaration = find_declaration(parameters.declaration_database, data.module_reference.name, data.name);
                std::optional<std::string_view> const unique_name = declaration.has_value() ? get_declaration_unique_name(declaration.value()) : std::optional<std::string_view>{std::nullopt};
                stream << "::";
                write_c_declaration_name(stream, data.module_reference.name, data.name, unique_name);
            }
            write_variable_name();
        }
        else if (std::holds_alternative<iris::Function_pointer_type>(type_reference.data))
        {
            iris::Function_pointer_type const& data = std::get<iris::Function_pointer_type>(type_reference.data);
            write_cpp_type(stream, parameters, data.type.output_parameter_types, std::nullopt);
            stream << "(*";
            if (variable_name.has_value())
                stream << variable_name.value();
            stream << ")(";
            for (std::size_t index = 0; index < data.input_parameter_names.size(); ++index)
            {
                write_cpp_type(stream, parameters, data.type.input_parameter_types[index], data.input_parameter_names[index]);

                if (index + 1 < data.input_parameter_names.size())
                    stream << ", ";
            }
            stream << ")";
        }
        else if (std::holds_alternative<iris::Pointer_type>(type_reference.data))
        {
            iris::Pointer_type const& data = std::get<iris::Pointer_type>(type_reference.data);
            write_cpp_type(stream, parameters, data.element_type, std::nullopt);
            if (!data.is_mutable)
                stream << " const";
            stream << "*";
            write_variable_name();
        }
        else if (std::holds_alternative<iris::Type_instance>(type_reference.data))
        {
            stream << create_c_type_instance_name(std::get<iris::Type_instance>(type_reference.data));
            write_variable_name();
        }
        else
        {
            // The others have the same name in C and in C++, or give an error.
            write_c_type_name(stream, parameters.declaration_database, type_reference, variable_name);
        }
    }

    void write_cpp_using_array_slice(
        String_stream& stream,
        std::string_view const core_module_name,
        std::string_view const declaration_name,
        std::optional<std::string_view> const unique_name
    )
    {
        iris::Type_reference const element_type = iris::create_custom_type_reference(core_module_name, declaration_name);

        stream << "    using Array_slice_" << declaration_name << " = ::";

        auto const write_declaration_name = [&](String_stream& stream, std::string_view const module_name, std::string_view const declaration_name) -> void 
        {
            write_c_declaration_name(stream, module_name, declaration_name, unique_name);
        };
        write_array_slice_type_name(stream, {&element_type, 1}, write_declaration_name);

        stream << ";\n";
    }

    void write_cpp_using_declaration(
        String_stream& stream,
        std::string_view const core_module_name,
        std::string_view const declaration_name,
        std::optional<std::string_view> const unique_name,
        bool const write_builtin_structs
    )
    {
        stream << "    using " << declaration_name << " = ::";
        write_c_declaration_name(stream, core_module_name, declaration_name, unique_name);
        stream << ";\n";

        if (write_builtin_structs)
        {
            write_cpp_using_array_slice(stream, core_module_name, declaration_name, unique_name);
        }
    }

    void write_cpp_function_declaration(
        String_stream& stream,
        Cpp_type_parameters const& parameters,
        iris::Function_declaration const& declaration
    )
    {
        stream << "    inline auto " << declaration.name << "(";
        for (std::size_t index = 0; index < declaration.input_parameter_names.size(); ++index)
        {
            write_cpp_type(stream, parameters, declaration.type.input_parameter_types[index], declaration.input_parameter_names[index]);
            if (index + 1 < declaration.input_parameter_names.size())
                stream << ", ";
        }
        stream << ") -> ";
        
        write_cpp_type(stream, parameters, declaration.type.output_parameter_types, std::nullopt);
        
        stream << " { ";
        if (!declaration.type.output_parameter_types.empty())
            stream << "return ";
        stream << "::";
        write_c_declaration_name(stream, parameters.core_module.name, declaration.name, declaration.unique_name);
        stream << "(";
        for (std::size_t index = 0; index < declaration.input_parameter_names.size(); ++index)
        {
            stream << declaration.input_parameter_names[index];
            if (index + 1 < declaration.input_parameter_names.size())
                stream << ", ";
        }
        stream << "); }";
        stream << "\n";
    }

    static void write_cpp_global_variable_declaration(
        String_stream& stream,
        std::string_view const core_module_name,
        iris::Global_variable_declaration const& declaration
    )
    {
        for (iris::Expression const& expr : declaration.initial_value.expressions)
        {
            if (!std::holds_alternative<iris::Instance_call_expression>(expr.data))
                continue;

            stream << "    inline auto& " << declaration.name << " = ::";
            write_c_declaration_name(stream, core_module_name, declaration.name, declaration.unique_name);
            stream << ";\n";
            return;
        }
    }

    Exported_cpp_header export_module_as_cpp_header(
        iris::Module const& core_module,
        iris::Declaration_database const& declaration_database,
        std::filesystem::path const& c_header_file_path,
        std::filesystem::path const& include_directory,
        std::pmr::polymorphic_allocator<> const& output_allocator,
        std::pmr::polymorphic_allocator<> const& temporaries_allocator
    )
    {
        std::pmr::vector<iris::Declaration> const declarations = sort_declarations(declaration_database, core_module, temporaries_allocator, temporaries_allocator);

        String_stream stream{std::ios_base::in | std::ios_base::out, temporaries_allocator};

        write_header_start(stream, core_module.name, "_HPP");
        std::filesystem::path const relative_path = std::filesystem::relative(c_header_file_path, include_directory);
        stream << "#include <" << relative_path.generic_string() << ">\n\n";

        stream << "namespace ";
        write_cpp_module_namespace(stream, core_module.name);
        stream << "\n{\n";

        for (iris::Alias_type_declaration const& declaration : core_module.export_declarations.alias_type_declarations)
        {
            // The C header does not have the others.
            bool const is_type_instance = !declaration.type.empty() && std::holds_alternative<iris::Type_instance>(declaration.type[0].data);
            if (is_type_instance || is_c_typedef(declaration_database, declaration))
                write_cpp_using_declaration(stream, core_module.name, declaration.name, declaration.unique_name, false);
        }

        for (iris::Enum_declaration const& declaration : core_module.export_declarations.enum_declarations)
            write_cpp_using_declaration(stream, core_module.name, declaration.name, declaration.unique_name, true);

        for (iris::Struct_declaration const& declaration : core_module.export_declarations.struct_declarations)
            write_cpp_using_declaration(stream, core_module.name, declaration.name, declaration.unique_name, true);

        for (iris::Union_declaration const& declaration : core_module.export_declarations.union_declarations)
            write_cpp_using_declaration(stream, core_module.name, declaration.name, declaration.unique_name, true);

        for (iris::Tagged_union_declaration const& declaration : core_module.export_declarations.tagged_union_declarations)
            write_cpp_using_declaration(stream, core_module.name, declaration.name, declaration.unique_name, true);

        for (iris::Lambda_declaration const& declaration : core_module.export_declarations.lambda_declarations)
            write_cpp_using_declaration(stream, core_module.name, declaration.name, declaration.unique_name, true);

        if (!core_module.export_declarations.function_declarations.empty())
            stream << '\n';

        for (iris::Function_declaration const& declaration : core_module.export_declarations.function_declarations)
            write_with_source_location(declaration.source_location, [&]() -> void { write_cpp_function_declaration(stream, { declaration_database, core_module }, declaration); });

        if (!core_module.export_declarations.global_variable_declarations.empty())
            stream << '\n';

        for (iris::Global_variable_declaration const& declaration : core_module.export_declarations.global_variable_declarations)
            write_cpp_global_variable_declaration(stream, core_module.name, declaration);

        stream << "}\n\n";

        write_header_end(stream);

        std::string_view const content = stream.view();
        return {
            .content = std::pmr::string{content.begin(), content.end(), output_allocator}
        };
    }
}
